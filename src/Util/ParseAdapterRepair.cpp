#include "ParseAdapter.hpp"
#include "CharClass.hpp"
#include "FormatLimitExceeded.hpp"
#include "LineSplice.hpp"
#include "ParsedTree.hpp"
#include "SyntaxParser.hpp"
#include "TextEdit.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Profile/GrammarProfile.hpp"
#include "../Profile/ReadingRules.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
	/**
	 * 解析用の本文に置く，本文の無い囲みのコメントの合成関数
	 * 記号の長さは固定の為 O(1)
	 * @return 囲みの開始記号と終端記号
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 */
	std::string MakeCommentMask() {
		const std::string_view Closer = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
		// 開始記号と終端記号の結合結果の返戻
		return std::string(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)).append(Closer);
	}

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
		std::vector<bool> ExtendedModes{IsExtended};
		enum class ClassHead : uint8_t {Empty, Content, Negated}; // 文字クラスの先頭の読取状態 // 開きの直後 // 内容の後 // 否定の直後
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
	std::vector<Frame> Frames{{Src.GetEnd(Root), Root, Src.GetChildrenOf(Root)}};
	RepairNodeRanges Ranges{{0, Root}};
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
		Frames.push_back({Child.End, Named, Src.GetChildrenAt(Child.Relation)});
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
 * Ruby の右の値を欠く演算子と後続の値の結合の収集関数
 * パーサーが文末と読む改行を，範囲演算子の後では空白，実引数の展開記号の後では密着として読む
 * 間の通常コメントは退避し，解析用の空白を投影で本来のトークン間へデコードする
 * 後続の隙間の長さ L，コメント数 C，領域数 R，初回の領域収集の費用 Q に対し O(L + C log(R + 1) + Q)
 * @param Src ソースコード
 * @param Node 範囲又は展開する実引数
 * @param Ranges 初回の位置照会で収集する原文順の名前付ノードの領域
 * @param Folds 解析用の空白への置換の格納先
 * @param Restorations 空白の保護を解く原文の位置とテキストの格納先
 * @throws std::bad_alloc 編集又は退避するコメントの確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
void ParseAdapter::CollectRubyOperand(
	ParsedTree &Src,
	const TSNode Node,
	std::optional<RepairNodeRanges> &Ranges,
	std::vector<TextEdit> &Folds,
	std::vector<LexemeRestoration> &Restorations
) {
	// 範囲の後で節を開く語の取得
	const std::vector<std::string_view> &ClauseWords = Src.GetReading().ClauseWords;
	const bool IsRange = Src.Is(Node, Core::Role::Range);
	// 式末尾の演算子ノード
	const TSNode Operator = ts_node_child(Node, ts_node_child_count(Node) - 1);
	// 既に終端を持つ範囲の場合の終了
	if(IsRange && (ts_node_is_named(Operator) || !Src.Is(Operator, Core::Role::RangeOperator))) return;
	// 範囲の終端の配列は，左の式への添字と区別して読む
	if(IsRange && Src.GetEnd(Operator) < Src.size() && Src[Src.GetEnd(Operator)] == '[') {
		TextEdit::Push(Src.GetEnd(Operator), Src.GetEnd(Operator), " ", Folds);
		// 配列の直前の境界を確定した終了
		return;
	}
	const auto IsBreak = [&Src](const uint32_t Pos) -> bool {
		// 補間の中にも残る CRLF 又は LF の開始位置かの返戻
		return Pos < Src.size() && (Src[Pos] == '\n' || Src[Pos] == '\r' && Pos + 1 < Src.size() && Src[Pos + 1] == '\n');
	};
	const uint32_t After = TextEdit::SkipSpaceRight(Src, Src.GetReading(), Src.GetEnd(Operator));
	// 次の実引数開始候補
	uint32_t Next = After;
	// 間に在るコメントの本文と種別（畳むと行の残りが其の本文へ入る為，パーサーへ渡さずに退避する）
	std::vector<std::pair<std::string_view, CommentKind>> Between;
	bool HasNewline = false;
	// 空白とコメントを越えて実引数先頭へ移動
	while(Next < Src.size()) {
		// 改行から始まるヒアドキュメントの本文の手前での終了（本文の先頭の行を範囲の終わりへ取り込まない）
		if(
			const TSNode Body = IsBreak(Next) ? RepairNodeAt(Src, Next, Ranges) : TSNode{};
			!ts_node_is_null(Body) && Src.GetStart(Body) == Next &&
			(Src.Is(Body, Core::Role::HeredocBody) || Src.Is(ts_node_parent(Body), Core::Role::HeredocBody))
		) return;
		// 空白と改行の読飛し
		if(IsBreak(Next) || Src[Next] == ' ' || Src[Next] == '\t') {
			HasNewline = HasNewline || Src[Next] == '\n';
			++Next;
			continue;
		}
		// 行継続の記号の読飛し
		if(Src[Next] == '\\' && IsBreak(Next + 1)) {
			++Next;
			continue;
		}
		// 其の位置で始まるノードがコメントでない事の脱出（ヒアドキュメントの本文の `#` をコメントと取り違えない）
		const TSNode At = Src[Next] == '#' || Src[Next] == '=' ? RepairNodeAt(Src, Next, Ranges) : TSNode{};
		if(ts_node_is_null(At) || !Src.Is(At, Core::Role::Comment)) break;
		const uint32_t End = Src.GetEnd(At);
		Between.emplace_back(
			std::string_view(Src.data() + Next, End - Next),
			HasNewline ? CommentKind::OwnLine : CommentKind::Trailing
		);
		Next = End;
	}
	// 演算子の後の行へ続かないか，次の実引数が無いか，閉括弧・区切の場合の終了
	if(!HasNewline || Next >= Src.size() || std::string_view(")]};").find(Src[Next]) != std::string_view::npos) return;
	uint32_t WordEnd = Next;
	// 実引数先頭語の終端迄走査
	while(WordEnd < Src.size() && IsIdentifierChar(Src[WordEnd])) ++WordEnd;
	const std::string_view Word(Src.data() + Next, WordEnd - Next);
	// 実引数の先頭語が節の語か，次の行が末尾のデータ領域の開始のマーカーの場合の終了
	if(
		std::ranges::find(ClauseWords, Word) != ClauseWords.end() ||
		Word == Src.GetReading().TrailingDataMarker && Src[Next - 1] == '\n' && (WordEnd == Src.size() || Src[WordEnd] == '\n')
	) return;
	// コメントを畳んだ空白へ取り込まず，パーサーへ１つの範囲を伝える
	const uint32_t Start = Src.GetEnd(Operator);
	TextEdit::Push(Start, Next, IsRange ? " " : "", Folds);
	// 次が `.` の時だけデコード後も空白を残し，範囲の演算子とのトークンの結合を避ける
	if(IsRange && Src[Next] != '.') Restorations.push_back({Start, Next, "", false});
	// コメントの畳んだ位置への退避（種別を変えず，置けるかと配置はコメント経路が決める，整形仕様 8.5）
	for(const auto &[Text, Kind] : Between) {
		const uint32_t Begin = static_cast<uint32_t>(Text.data() - Src.data()), End = Begin + static_cast<uint32_t>(Text.size());
		// 保護本文が含む原文を２重に出さない為の，退避前の範囲（整形仕様 5.4）
		const std::pair<uint32_t, uint32_t> InputRange(Src.OffsetInInput(Begin), Src.OffsetInInput(End, true));
		Src.EscapedComments.push_back({Start, std::string(Text), Kind, InputRange});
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
	// 三重の引用符の始まりかの判定
	const auto IsTripleQuoteAt = [Text](const size_t At) -> bool {
		// 引用符が３つ続くかの返戻
		return !Text.compare(At, 3, R"(""")");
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
	// 原文の先頭の `#!` の行の，木と同じ行コメントとしての読飛し
	const std::string_view HashBang = Core::CommentRepository::GetOpenerOf(CommentNotation::HashBangLine);
	if(Src.GetRules().Notation.IsAvailable(CommentNotation::HashBangLine) && Text.starts_with(HashBang)) {
		Head = std::min(Text.find('\n', HashBang.size()), Text.size());
		Comments.emplace_back(0, static_cast<uint32_t>(Head));
	}
	for(size_t Pos = Head; Pos < Text.size();) {
		if(!Frames.empty() && Frames.back().IsStr) {
			LexFrame &Str = Frames.back();
			if(Text[Pos] == '\\' && CountHashes(Pos + 1) >= Str.Hashes) {
				// エスケープの次の字の読飛し（`(` なら補間の式の開始）
				Pos += 1 + Str.Hashes;
				if(Pos < Text.size() && Text[Pos] == '(') Frames.push_back({false, false, 0, 1, 0});
				++Pos;
			} else if(IsCloser(Pos, Str)) {
				Pos += (Str.IsMulti ? 3 : 1) + Str.Hashes;
				Strings.emplace_back(Str.Start, static_cast<uint32_t>(Pos));
				Frames.pop_back();
			// `#` の付く三重の引用符で始まり，閉じずに改行へ至る複数行の文字列
			} else if(!Str.IsMulti && Text[Pos] == '\n' && IsTripleQuoteAt(Str.Start + Str.Hashes)) Str.IsMulti = true;
			// 改行で終わる閉じない１行の文字列
			else if(!Str.IsMulti && Text[Pos] == '\n') {
				Strings.emplace_back(Str.Start, static_cast<uint32_t>(Pos));
				Frames.pop_back();
			} else ++Pos;
			continue;
		}
		if(Text[Pos] == '/' && Pos + 1 < Text.size() && (Text[Pos + 1] == '/' || Text[Pos + 1] == '*')) {
			const size_t Start = Pos;
			if(Text[Pos + 1] == '/') Pos = std::min(Text.find('\n', Pos + 2), Text.size());
			// ネストした囲みのコメントの終端迄の読飛し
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
		// 補間の式を含むコードの中で始まった正規表現だけをリテラルの照合に含める
		if(NextRegex < Regexes.size() && Regexes[NextRegex].first == Pos) {
			Strings.push_back(Regexes[NextRegex]);
			Pos = std::max<size_t>(Regexes[NextRegex].second, Pos + 1);
			continue;
		}
		const uint32_t Hashes = CountHashes(Pos);
		if(Pos + Hashes < Text.size() && Text[Pos + Hashes] == '"') {
			// `#` の付く三重の引用符は，其の行で閉じれば引用符を本文に持つ１行の文字列の為，改行に至る迄は１行の文字列とする
			const bool IsMulti = !Hashes && IsTripleQuoteAt(Pos);
			Frames.push_back({true, IsMulti, Hashes, 0, static_cast<uint32_t>(Pos)});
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
 * Ruby の曖昧な実引数の読みの統一関数
 * Ruby の空白で実引数に為る式を構文木へ反映する
 * tree-sitter-ruby は其の一部を二項式・添字・範囲・受信子と読み，整形で空白を揃えると読みが変わる為，他の編集より前に読みを Ruby へ揃える
 * 必須の括弧は実引数列全体へ移し，内側の整理を後段へ委ねる
 * 文法は実引数の始まりの `+` を常に二項の演算子と読み，後続の実引数で木が壊れる為，同じ長さの単項の演算子 `~` へ替えて読み直した木で実引数の範囲を決め，最後の編集で `+` へ戻す
 * 名前と演算子の間の空白を仮に詰め，試行の木でローカル変数の左シフトと確かめた位置を纏めて直す
 * 範囲の終端に続く演算子は，試行の木で全てが範囲の値を始めるヒアドキュメントの開始へ変わる場合に纏める
 * 本文長 B に対し左シフトの候補の収集は O(B) で，試行の解析と原文順の走査を１回加える
 * ノード数 N，最大の祖先数 D，名前・隙間・語の配列の補間外の総長 L，位置照会数 K に対し平均 O(N D + L + K log(N + 1))
 * 其れに，デコードデータと被演算子の囲み G の整列 O(G log(G + 1)) と編集１回分を加える
 * @param Src ソースコード
 * @param Signs `~` へ替えて読んで居る実引数の符号 `+` の位置（昇順，最初の呼出では空）
 * @param UnreadableOffsets 呼出を置けない位置で実引数が始まる原文の位置の格納先
 * @param Shifts 試行の木での候補の終端を，ローカル変数の左シフトと判った候補のインデックスへ置換える列
 * @return 読みを変える編集だけを適用し，読み直した木での再度の呼出を要する場合 `true`
 * @throws FormatLimitExceeded 修復後の解析の期限を超えた場合
 * @throws std::length_error 修復後のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc ローカルの宣言・編集又は本文の境界の確保に失敗した場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::RepairRubyCommandArgs(
	ParsedTree &Src,
	std::vector<uint32_t> &Signs,
	std::vector<uint32_t> &UnreadableOffsets,
	std::vector<uint32_t> *Shifts
) {
	// 文字参照を含む空白の判定
	const auto IsBlank = [&Src](const uint32_t LocalPos) -> bool {
		// 指定位置が空白かの返戻
		return LocalPos < Src.size() && std::isspace(static_cast<unsigned char>(Src[LocalPos]));
	};
	// 実引数の修復の文脈
	using LocalKind = RubyLocalBindings::Kind;
	struct ArgCtx {
		TSNode Top; // 実引数の終端を定める最上位のノード
		TSNode List; // 現在の実引数列
		TSNode Scope; // ローカル名を探索するスコープ
		LocalKind Kind = LocalKind::None; // 名前を導入する子の構造
		bool IsBinding = false; // 現在の子が名前の導入位置か
		TSNode Last{}; // 直前に訪ねた直接の子
	};
	std::optional<RepairNodeRanges> Ranges;
	std::vector<ArgCtx> Contexts = {{Src.GetRoot(), {}, Src.GetRoot()}};
	ArgCtx Cur{};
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
	std::unordered_map<const void *, TSNode> OuterScopes{{Src.GetRoot().id, {}}}; // 根がエラーの木も最も外側のスコープに為る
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
	// 先頭の名前がローカル値でなく呼出を導くかの判定（実引数を取るのはローカル変数でない名前か，定数の名前 (`Foo +1`, `A::Foo +1`)，実引数の無いメソッドの呼出 (`foo.bar +1`)・`yield`・`super`）
	const auto IsCallHead = [&](TSNode Head) -> bool {
		// 文法は否定の `!` を後の名前だけへ結ぶが，言語は呼出の全体を否定する
		if(Src.Is(Head, Core::Role::UnaryVal) && Src.GetView(ts_node_child(Head, 0)) == Src.GetRules().Operators.LogicalNot) {
			Head = Src.GetFieldChild(Head, Core::ChildRole::Operand);
		}
		// 呼出を導く名前かの返戻
		return Src.Is(Head, Core::Role::Identifier) ?
		!IsLocalDefined(Src.GetView(Head), Src.GetStart(Head)) :
		Src.Is(Head, Core::Role::ReceiverCall) ?
		ts_node_is_null(Src.GetFieldChild(Head, Core::ChildRole::Args)) &&
		ts_node_is_null(Src.GetFieldChild(Head, Core::ChildRole::BlockField)) :
		Src.Is(Head, Core::Role::SuperRef) || Src.Is(Head, Core::Role::YieldVal) && !ts_node_named_child_count(Head) || Src.Is(
			Src.Is(Head, Core::Role::PostfixExprHost) ? Src.GetFieldChild(Head, Core::ChildRole::Name) : Head,
			Core::Role::ConstantName
		);
	};
	std::vector<uint32_t> Gaps, NewSigns, RangeGaps;
	bool HasShift = false;
	std::vector<uint32_t> Rejected;
	// 範囲の後の空白を要する最外の式の終わり
	uint32_t GapEnd = 0;
	const size_t EscapedCount = Src.EscapedComments.size();
	// 二項の演算子と読まれた `+` の後に，木が実引数として読めない物が続くかの判定
	const auto IsBrokenSign = [&](const TSNode Operator) -> bool {
		// `+` 以外の演算子の返戻
		if(Src.GetView(Operator) != Src.GetRules().Operators.Plus) return false;
		const uint32_t Next = TextEdit::SkipSpaceRight(Src, Src.GetReading(), ArgEnd());
		// 式の中の読違か，式の外に残る実引数の区切の有無の返戻
		return ts_node_has_error(Cur.Top) || Next < Src.size() && Src[Next] == ',';
	};
	std::vector<TextEdit> Edits;
	ExprGroups UnaryGroups;
	std::vector<LexemeRestoration> TokenRestorations;
	size_t BodyBegin = 0, BodyEnd = 0;
	// シフトと読まれた物がヒアドキュメントの開始なら，其の本文の範囲を記録
	const auto RecordHeredocBody = [&](const TSNode Operator) -> void {
		// 前進する走査位置
		size_t Pos = Src.GetEnd(Operator);
		const bool DoesAllowIndent = Pos < Src.size() && (Src[Pos] == '-' || Src[Pos] == '~');
		if(DoesAllowIndent) ++Pos;
		const unsigned char Quote = Pos < Src.size() && (Src[Pos] == '\'' || Src[Pos] == '"' || Src[Pos] == '`') ? Src[Pos++] : '\0';
		const size_t NameStart = Pos;
		if(Quote) while(Pos < Src.size() && Src[Pos] != Quote && Src[Pos] != '\n') ++Pos;
		else while(Pos < Src.size() && (IsIdentifierChar(Src[Pos]) || static_cast<unsigned char>(Src[Pos]) > 0X7F)) ++Pos;
		const std::string_view Name = std::string_view(Src).substr(NameStart, Pos - NameStart);
		// ヒアドキュメントの開始を持たないシフト式の終了
		if(!Quote && Name.empty() || Quote && (Pos == Src.size() || Src[Pos] != Quote)) return;
		// 試行以外で呼出の実引数に読めない開始は，本文を閉じても文法が受理しない
		if(!Shifts) Rejected.push_back(Src.GetStart(Operator));
		// 同じ開始行の本文は出現順に続く為，直前の終端の次の行から探索する
		if(Pos >= BodyBegin) {
			const size_t HeaderEnd = Src.find('\n', Pos);
			BodyBegin = BodyEnd = HeaderEnd == std::string::npos ? Src.size() : HeaderEnd + 1;
		}
		for(size_t LineStart = BodyEnd; LineStart < Src.size();) {
			const size_t LineEnd = std::min(Src.find('\n', LineStart), Src.size());
			size_t Lead = LineStart;
			if(DoesAllowIndent) while(Lead < LineEnd && (Src[Lead] == ' ' || Src[Lead] == '\t')) ++Lead;
			if(std::string_view(Src).substr(Lead, LineEnd - Lead) == Name) {
				BodyEnd = std::min(LineEnd + 1, Src.size());
				// 原文から本文の終わりを確定した終了
				return;
			}
			LineStart = LineEnd + 1;
		}
		// 閉じの無い本文の終端
		BodyEnd = Src.size();
		// 終了
		return;
	};
	// 数値に密着した `-` を，数値の符号でなく後置の式全体の符号と読み違えたかの判定
	const auto IsMisreadSign = [&Src](const TSNode Operator, const TSNode Operand) -> bool {
		// 言語が数値の一部と読む `-` を，数値を受手とする式の外に置く読みかの返戻
		return Src.GetView(Operator) == Src.GetRules().Operators.Minus && !ts_node_is_null(Operand) &&
		ts_node_named_child_count(Operand) && Src.GetEnd(Operator) == Src.GetStart(Operand) &&
		std::isdigit(static_cast<unsigned char>(Src[Src.GetStart(Operand)])) && !Src.CanAttachRubySign(Operand);
	};
	// 語の配列のエスケープした改行を，語の中の１字として読ませる（整形仕様 5.6）
	// パーサーが語の間の空白へ取り込む物と CR の直後で切る物も，投影で元の綴りへ戻す
	const auto ReadWords = [&](const TSNode Array) -> void {
		uint32_t Pos = Src.GetStart(Array);
		// 補間と区切を除いた本文の走査
		const auto ReadText = [&](const uint32_t End) -> void {
			while(Pos < End) {
				if(Src[Pos++] != '\\' || Pos == End) continue;
				const uint32_t Start = Pos - 1;
				if(Src[Pos] == '\r' && Pos + 1 < End && Src[Pos + 1] == '\n') ++Pos;
				if(Src[Pos++] != '\n') continue;
				TextEdit::Push(Start, Pos, "x", Edits);
				TokenRestorations.push_back({Start, Pos, std::string(Src.data() + Start, Pos - Start), false});
			}
			// 終了
			return;
		};
		ForEachChild(
			Array,
			[&](const TSNode Child) -> void {
				if(!ts_node_is_named(Child)) {
					ReadText(Src.GetStart(Child));
					Pos = Src.GetEnd(Child);
				} else {
					ForEachChild(
						Child,
						[&](const TSNode Part) -> void {
							if(Src.Is(Part, Core::Role::Interpolation)) {
								ReadText(Src.GetStart(Part));
								Pos = Src.GetEnd(Part);
							}
							// 終了
							return;
						}
					);
				}
				// 終了
				return;
			}
		);
		// 終了
		return;
	};
	// 修復対象の部品の収集
	const auto Collect = [&](const TSNode Node) -> void {
		// 同じ論理行で空白を挟む単項の語は，括弧で始まる式全体を被演算子として読む
		if(Src.Is(Node, Core::Role::UnaryVal)) {
			const TSNode Operator = ts_node_child(Node, 0), Operand = Src.GetFieldChild(Node, Core::ChildRole::Operand);
			if(
				Src.Is(Operator, Core::Role::LowPrecUnaryKeyword) && Src.Is(Operand, Core::Role::GroupingParen) &&
				Src.GetEnd(Operator) < Src.GetStart(Operand) && Src.GetEnd(Operand) < Src.GetEnd(Cur.Top)
			) {
				const uint32_t Start = Src.GetStart(Operand);
				const std::string_view Gap = Src.GetCodeText().substr(Src.GetEnd(Operator), Start - Src.GetEnd(Operator));
				size_t Break = Gap.find_first_of("#\n");
				while(Break && Break != std::string_view::npos && Gap[Break] == '\n' && Gap[Break - 1] == '\\') {
					Break = Gap.find_first_of("#\n", Break + 1);
				}
				if(Break == std::string_view::npos) UnaryGroups.emplace(Start, Src.GetEnd(Cur.Top));
			}
			// 前の記号 (`..`, `*`) に密着した符号は，空白で離して数値の符号と読ませる
			if(const uint32_t Pos = Src.GetStart(Operator); Pos && !IsBlank(Pos - 1) && IsMisreadSign(Operator, Operand)) {
				TextEdit::Push(Pos, Pos, " ", Edits);
			}
		}
		// 命令の実引数を持つノードでない場合の終了
		if(!Src.Is(Node, Core::Role::CommandArgHost)) return;
		// 括弧付実引数を持つ候補の場合
		if(Src.Is(Node, Core::Role::ArgListHost)) {
			const bool IsReceiverCall = Src.Is(Node, Core::Role::ReceiverCall);
			const TSNode Method = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::MethodField) : TSNode{};
			// 受手の無い呼出名の束縛の判定
			const auto IsLocalHead = [&] -> bool {
				// ローカル変数の呼出名かの返戻
				return !ts_node_is_null(Method) && ts_node_is_null(Src.GetFieldChild(Node, Core::ChildRole::ReceiverField)) &&
				Src.Is(Method, Core::Role::Identifier) && IsLocalDefined(Src.GetView(Method), Src.GetStart(Node));
			};
			const TSNode Args = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::Args) : ts_node_named_child(Node, 0);
			// 実引数を持たない場合の終了
			if(ts_node_is_null(Args) || !Src.Is(Args, Core::Role::ArgSeq) || !ts_node_named_child_count(Args)) return;
			// 実引数列の子数と範囲
			const uint32_t Count = ts_node_named_child_count(Args), Begin = Src.GetStart(Args), End = Src.GetEnd(Args);
			const TSNode First = ts_node_named_child(Args, 0);
			// 明示括弧を持つ実引数列の場合の終了
			if(Src.GetStart(First) != Begin) return;
			const TSNode Block = IsReceiverCall ? Src.GetFieldChild(Node, Core::ChildRole::BlockField) : TSNode{};
			// 波括弧のブロックは実引数の中の呼出に結合し，実引数全体を括弧で囲む時だけ外の呼出に結合する
			const bool HasBraceBlock = !ts_node_is_null(Block) && Src.Is(Block, Core::Role::ClosureBlock);
			if(HasBraceBlock && (Count != 1 || !Src.Is(First, Core::Role::GroupingParen))) {
				Rejected.push_back(Src.GetStart(Block));
				// 終了
				return;
			}
			// 親の子の１回走査に依る前兄弟の取得（根からの引直の２乗費用を回避）
			TSNode Name{}, Prev{};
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
			// ローカル変数は裸の実引数を取らない為，先頭のヒアドキュメントの開始を左シフトと右辺に分けて読み直す
			if(
				Src[Begin] == '<' && Src.Is(ts_node_descendant_for_byte_range(First, Begin, Begin + 1), Core::Role::DeferredLiteralStart) &&
				IsLocalHead()
			) {
				HasShift = true;
				Gaps.push_back(Begin + 2); // 左シフトの記号の直後
				// 終了
				return;
			}
			// 行コメントに密着する記号は呼出の実引数を展開し，ローカル変数の後では二項演算子に為る
			if(
				Src.Is(First, Core::Role::TightAnonymousForward) && Src.GetProfile().IsSpelling(Src.GetView(First), Core::Word::BareCapture) &&
				Src.GetEnd(First) == End && End < Src.size() && Src[End] == '#'
			) {
				if(IsLocalHead()) TextEdit::Push(End, End, " ", Edits);
				else CollectRubyOperand(Src, First, Ranges, Edits, TokenRestorations);
				// 記号の読みを決めた終了
				return;
			}
			// 先頭が曖昧で，語の括弧で囲める実引数か（値を取る語の複数の実引数は囲めない）
			const bool IsSigned = std::ranges::binary_search(Signs, Begin);
			const bool IsJumpList = Count > 1 && Src.Is(Node, Core::Role::ValTakingJump);
			const bool IsAmbiguous = (IsSigned || Src.HasAmbiguousRubyLead(First)) && !IsJumpList;
			// 語の後の `+` は二項の演算子と読まれる為，値を取る語の複数の実引数は最初の値だけを保護
			if(IsSigned && IsJumpList) {
				TextEdit::Push(Src.GetEnd(Name), Begin, " (", Edits);
				TextEdit::Push(Src.GetEnd(First), Src.GetEnd(First), ")", Edits);
			// 裸の実引数列を括弧で保護（ローカル変数の後は，括弧で始まる物だけが実引数に為る）
			} else if((Src[Begin] == '(' ? IsAmbiguous || IsLocalHead() : IsAmbiguous && !IsLocalHead()) || HasBraceBlock) {
				Wrap(Src.GetEnd(Name), Begin, End, Edits);
			// 名前に密着する `:` をラベルと誤認させない空白の挿入
			} else if(Src[Begin] == ':') {
				if(Src.GetEnd(Name) == Begin) TextEdit::Push(Begin, Begin, " ", Edits);
			// 名前に密着する `&` と，ローカル変数の後の演算子を二項の演算子と読ませる空白の挿入
			} else if(
				const TSNode Operator = ts_node_descendant_for_byte_range(First, Begin, Begin + 1);
				Src[Begin] != '[' && Src.Is(Operator, Core::Role::ArgStartToken) &&
				(Src[Begin] == '&' && Src.GetEnd(Name) == Begin || IsLocalHead())
			) TextEdit::Push(Src.GetEnd(Operator), Src.GetEnd(Operator), " ", Edits);
			// 裸の実引数の修復の終了
			return;
		}
		const TSNode Head = ts_node_named_child(Node, 0);
		const bool IsBinary = Src.Is(Node, Core::Role::Binary);
		TSNode Next{};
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
		// 範囲の記号の直後の演算子は次の値の始まり（正規表現の `/`）である為，空白で離して値と読ませる
		if(IsBinary && Src.Is(Head, Core::Role::Range) && Src.GetEnd(Head) == Src.GetStart(Operator)) {
			const TSNode Last = ts_node_child(Head, ts_node_child_count(Head) - 1);
			if(!ts_node_is_named(Last) && Src.Is(Last, Core::Role::RangeOperator)) {
				// 同じ式では最も左の位置を採り，後の値の始まりを試行で照合する為に全候補を控える
				RangeGaps.push_back(Src.GetStart(Operator));
				if(Src.GetStart(Node) < GapEnd) Gaps.back() = std::min(Gaps.back(), Src.GetStart(Operator));
				else {
					Gaps.push_back(Src.GetStart(Operator));
					GapEnd = Src.GetEnd(Node);
				}
				// 後の値の読みを決めた終了
				return;
			}
		}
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
			if(IsBinary && !ts_node_named_child_count(Head) && IsBrokenSign(Operator)) {
				NewSigns.push_back(Src.GetStart(Operator));
				// 符号の読みを決めた終了
				return;
			}
			// 実引数を解析済の場合と，後続の実引数を読めない場合（此の後で `return` 後の実引数を修復し，`+`・範囲・数値始りは括弧化し，他は符号を密着）の終了
			if(ts_node_named_child_count(Head) || ts_node_has_error(Node)) return;
			if(
				// 曖昧なキーワード引数を括弧で保護
				const TSNode Right = IsBinary ? Src.GetFieldChild(Node, Core::ChildRole::Right) : TSNode{};
				OperatorText == Src.GetRules().Operators.Plus || Src.Is(Node, Core::Role::Range) ||
				OperatorText == Src.GetRules().Operators.Minus && !Src.CanAttachRubySign(Right) && !IsMisreadSign(Operator, Right)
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
		const TSNode Operand = IsBinary ? Src.GetFieldChild(Node, Core::ChildRole::Right) : TSNode{};
		// 名前の後に空白が在り演算子の直後に空白が無い形（行継続の記号は空白でなく，添字の `[` は前の空白だけで実引数に為る）でない場合の終了
		// ヒアドキュメントの開始は，演算子の直後に名前を要する
		// 演算子の直後の読めない部分が値で始まらない場合は，符号の被演算子が無い為，実引数の始まりと読まない（値で始まる物は，`,` で続く実引数の先頭である）
		const TSNode Following = IsBinary ? ts_node_first_child_for_byte(Node, ts_node_end_byte(Operator)) : TSNode{};
		// 実引数を取れない呼出先の場合の終了
		if(
			!Src.Is(Operator, Core::Role::ArgStartToken) || !IsBlank(Src.GetStart(Operator) - 1) || IsBinary && (
				ts_node_is_null(Operand) || !Src.GetLen(Operand) || (
					Src.Is(Operator, Core::Role::HeredocAmbiguousShift) ?
					Src.GetStart(Operand) != Src.GetEnd(Operator) :
					IsBlank(Src.GetEnd(Operator)) || ts_node_is_error(Following) && !IsNamedNode(ts_node_child(Following, 0))
				)
			) || !IsCallHead(Head)
		) return;
		if(IsBrokenSign(Operator)) {
			NewSigns.push_back(Src.GetStart(Operator));
			// 符号の読みを決めた終了
			return;
		}
		// シフト以外の曖昧な実引数を括弧で保護
		if(!Src.Is(Operator, Core::Role::HeredocAmbiguousShift)) {
			const uint32_t From = Src.GetEnd(Head), To = Src.GetStart(Operator), End = ArgEnd();
			Wrap(From, To, End, Edits);
			// 文法が文の位置で括弧無の実引数の始まりと読む記号は，他の位置の読違だけに補った括弧を出力へ残さない
			if(
				!Src.Is(Cur.List, Core::Role::TailValFunction) && OperatorText != Src.GetRules().Operators.Plus &&
				(OperatorText != Src.GetRules().Operators.Minus || Src.CanAttachRubySign(Operand))
			) for(const std::pair<uint32_t, uint32_t> &Paren : {std::pair{From, To}, std::pair{End, End}}) {
				TokenRestorations.push_back({Paren.first, Paren.second, "", true});
			}
		// ヒアドキュメントの開始と本文を記録
		} else RecordHeredocBody(Operator);
		// 終了
		return;
	};
	std::vector<std::string_view> CaptureNames;
	size_t Candidate = 0, ShiftCount = 0;
	const auto CanDescendAfterRecording = [&](const TSNode Node, const TSNode Parent, const size_t Depth) -> bool {
		// 誤読で後続のヒアドキュメントの開始が隠れると，其の本文もコードに見える為，以後の判定は試行の木へ委ねる
		if(HasShift) return false;
		// 試行ではエラーノードの中の束縛と演算子を使わない
		if(Shifts && Src.IsError(Node)) return false;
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
		Contexts.back().Last = Node;
		Contexts.push_back(Cur);
		// 誤読された逐語本文の式と宣言を取り込まない事の返戻
		if(const uint32_t Start = Src.GetStart(Node); BodyBegin <= Start && Start < BodyEnd) return false;
		const TSNode Scope = Cur.Scope;
		// 式の先頭の名前に続く後置演算は，代入先として名前を導入する前の束縛から決める
		if(!Shifts && ts_node_is_null(Above.Last) && Src.Is(Node, Core::Role::Identifier)) {
			const uint32_t From = Src.GetEnd(Node), To = TextEdit::SkipSpaceRight(Src, Src.GetReading(), From);
			if(
				From < To && To < Src.GetEnd(Parent) && (Src[To] == '[' || Src[To] == ':') &&
				IsLocalDefined(Src.GetView(Node), Src.GetStart(Node))
			) {
				const TSNode Token = ts_node_descendant_for_byte_range(Parent, To, To + 1);
				if(Src.Is(Token, Core::Role::DoubleColonToken) || Src.Is(Token, Core::Role::OpeningBracketToken)) {
					TextEdit::Push(From, To, "", Edits);
				}
			}
		}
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
		// 試行中は演算子を訪ねた順に左辺の束縛を確認し，他の修復を行わない
		if(Shifts) {
			if(Src.Is(Node, Core::Role::HeredocAmbiguousShift) && Src.Is(Parent, Core::Role::Binary)) {
				const uint32_t End = Src.GetEnd(Node);
				while(Candidate < Shifts->size() && (*Shifts)[Candidate] < End) ++Candidate;
				if(Candidate < Shifts->size() && (*Shifts)[Candidate] == End) {
					const TSNode Left = Src.GetFieldChild(Parent, Core::ChildRole::Left);
					if(!ts_node_is_null(Left)) {
						// 呼出の実引数なら後続の本文を束縛と候補の探索から除く
						if(IsCallHead(Left)) RecordHeredocBody(Node);
						else if(Src.Is(Left, Core::Role::Identifier)) (*Shifts)[ShiftCount++] = static_cast<uint32_t>(Candidate);
					}
					++Candidate;
				}
			}
			// 子の探索の継続の返戻
			return true;
		}
		// 呼出を置ける位置では文法が実引数として読む為，呼出名と離れた定数の参照が演算子として残るのは入力のエラー
		if(
			Src.Is(Node, Core::Role::DoubleColonToken) && !ts_node_is_null(Above.Last) && Src.GetEnd(Above.Last) < Src.GetStart(Node) &&
			!IsBlank(Src.GetEnd(Node)) && IsCallHead(Above.Last)
		) Rejected.push_back(Src.GetStart(Node));
		// 壊れた木に演算子だけが残る，呼出の頭の後の符号の収集
		if(
			const uint32_t Start = Src.GetStart(Node);
			Src.IsError(Parent) && !ts_node_is_named(Node) && Src.GetView(Node) == Src.GetRules().Operators.Plus &&
			!IsBlank(Src.GetEnd(Node)) && !ts_node_is_null(Above.Last) && Src.GetEnd(Above.Last) < Start &&
			TextEdit::SkipSpaceRight(Src, Src.GetReading(), Src.GetEnd(Above.Last)) == Start &&
			(Src.Is(Above.Last, Core::Role::ValTakingJump) || IsCallHead(Above.Last))
		) NewSigns.push_back(Start);
		// 誤読した本文が後の構文を呑んだ木に残る，ローカル変数の後の左シフトの収集
		if(
			const uint32_t Start = Src.GetStart(Node);
			(Src.IsError(Parent) || Src.IsError(Node)) && Start < Src.size() && Src[Start] == '<' && !ts_node_is_null(Above.Last) &&
			Src.Is(Above.Last, Core::Role::Identifier) && Src.GetEnd(Above.Last) < Start &&
			TextEdit::SkipSpaceRight(Src, Src.GetReading(), Src.GetEnd(Above.Last)) == Start &&
			Src.Is(ts_node_descendant_for_byte_range(Node, Start, Start + 1), Core::Role::DeferredLiteralStart) &&
			IsLocalDefined(Src.GetView(Above.Last), Src.GetStart(Above.Last))
		) {
			// 受手を持つ名前はメソッドの呼出である
			const char Lead = Src[Src.find_last_not_of(" \t", Src.GetStart(Above.Last) - 1)];
			if(Lead != '.' && Lead != ':') {
				HasShift = true;
				Gaps.push_back(Start + 2);
			}
		}
		if(Src.Is(Node, Core::Role::WordArray)) ReadWords(Node);
		else if(Src.Is(Node, Core::Role::Range)) CollectRubyOperand(Src, Node, Ranges, Edits, TokenRestorations);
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
		std::vector<Frame> Pending{{Src.GetRoot(), Src.GetChildrenAt(0)}};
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
				Pending.push_back({Record.Node, Children});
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
	// 試行の終了
	if(Shifts) {
		Shifts->resize(ShiftCount);
		// 試行の木は編集しない事の返戻
		return false;
	}
	// 語の境界に空白を置いた試行の木を作る関数
	const auto ProbeGaps = [&Src](const std::vector<uint32_t> &Positions) -> ParsedTree {
		const std::string_view Text = Src.GetCodeText();
		std::string Probe;
		size_t From = 0;
		for(const uint32_t Pos : Positions) {
			Probe.append(Text.substr(From, Pos - From));
			Probe.push_back(' ');
			From = Pos;
		}
		Probe.append(Text.substr(From));
		// 試行の木の返戻
		return ParsedTree(Src.GetProfile(), std::move(Probe));
	};
	// 後続の本文を隠す左シフトを同じ木で探索
	if(HasShift) {
		const std::string_view Text = Src.GetCodeText();
		// 実引数との境界の空白だけを詰める
		// 値を要する位置のヒアドキュメントは開始と本文を保つ
		std::string Probe;
		std::vector<uint32_t> Positions, Ends;
		size_t From = 0;
		for(size_t At = Gaps.back() - 2; (At = Text.find("<<", At)) != std::string_view::npos; At += 2) {
			const uint32_t Start = static_cast<uint32_t>(At), End = Start + 2;
			const uint32_t Left = TextEdit::SkipSpaceLeft(Text, Src.GetReading(), Start);
			if(Left == Start || End == Text.size() || IsBlank(End)) continue;
			Probe.append(Text.substr(From, Left - From));
			From = Start;
			Positions.push_back(End);
			Ends.push_back(static_cast<uint32_t>(Probe.size()) + 2);
		}
		if(Positions.size() > 1) {
			Probe.append(Text.substr(From));
			ParsedTree Trial(Src.GetProfile(), std::move(Probe));
			if(Trial.IsParsed()) {
				// 根がエラーでも其の子の正常な文を使い，元の木で確定した先頭は重ねて加えない
				RepairRubyCommandArgs(Trial, Signs, UnreadableOffsets, &Ends);
				for(const uint32_t Idx : Ends) if(Positions[Idx] > Gaps.back()) Gaps.push_back(Positions[Idx]);
			}
		}
	} else if(RangeGaps.size() > Gaps.size()) {
		std::ranges::sort(RangeGaps);
		const ParsedTree Trial = ProbeGaps(RangeGaps);
		if(Trial.IsParsed()) {
			// 本文の開始は後の行に遅れる為，前の値の本文へ入った候補は開始のトークンと一致しない
			// 根がエラーでも，其の子の正常な文から照合出来た候補は纏めて採り，残りだけを読み直した木から採り直す
			size_t Count = 0;
			uint32_t End = 0;
			WalkChildrenCursor(
				Trial.GetRoot(),
				[&](const TSNode Node, const TSNode Parent) -> bool {
					// エラーの内側の候補は採らない
					if(Trial.IsError(Node)) return false;
					if(Trial.Is(Node, Core::Role::RangeOperator) && Trial.Is(Parent, Core::Role::Range)) End = Trial.GetEnd(Node);
					else if(
						Count < RangeGaps.size() && End == RangeGaps[Count] + Count && Trial.GetStart(Node) == End + 1 &&
						Trial.Is(Node, Core::Role::DeferredLiteralStart)
					) ++Count;
					// 未照合の候補が残る間の降下の返戻
					return Count < RangeGaps.size();
				}
			);
			std::vector<uint32_t> Merged;
			std::ranges::set_union(Gaps, std::span(RangeGaps).first(Count), std::back_inserter(Merged));
			Gaps = std::move(Merged);
		}
	}
	// 読みを変える編集が有れば，変える前の木から集めた他の編集と退避を捨てて読み直す
	if(!Gaps.empty() || !NewSigns.empty()) {
		Src.EscapedComments.erase(Src.EscapedComments.begin() + static_cast<ptrdiff_t>(EscapedCount), Src.EscapedComments.end());
		Edits.clear();
		// 範囲と左シフトの後の値の読みで符号の有無も変わる為，空白を先に決める
		if(!Gaps.empty()) {
			for(const uint32_t Pos : Gaps) TextEdit::Push(Pos, Pos, " ", Edits);
			for(uint32_t &Sign : Signs) Sign += static_cast<uint32_t>(std::ranges::upper_bound(Gaps, Sign) - Gaps.begin());
		} else {
			for(const uint32_t Pos : NewSigns) TextEdit::Push(Pos, Pos + 1, "~", Edits);
			Signs.insert(Signs.end(), NewSigns.begin(), NewSigns.end());
			std::ranges::sort(Signs);
		}
		TextEdit::Apply(Src, Edits);
		// 読み直した木での再度の呼出を要する事の返戻
		return true;
	}
	for(const uint32_t Pos : Rejected) UnreadableOffsets.push_back(Src.OffsetInInput(Pos));
	for(const uint32_t Pos : Signs) TextEdit::Push(Pos, Pos + 1, std::string(Src.GetRules().Operators.Plus), Edits);
	if(UnaryGroups.empty()) TextEdit::Apply(Src, Edits);
	else WrapExprs(Src, UnaryGroups, Edits);
	if(!TokenRestorations.empty()) {
		// 左の式に在る範囲も含め，受理済の編集の位置と１度だけ対応付ける
		std::ranges::sort(TokenRestorations, std::less<uint32_t>(), &LexemeRestoration::Start);
		std::vector<LexemeRestoration> Added; // 編集後の位置の順
		size_t Idx = 0;
		for(const AppliedEdit &Edit : Src.EditBatches.back()) {
			while(Idx < TokenRestorations.size() && TokenRestorations[Idx].Start < Edit.Start) ++Idx;
			if(Idx == TokenRestorations.size()) break;
			if(LexemeRestoration &Restoration = TokenRestorations[Idx]; Restoration.Start == Edit.Start && Restoration.End == Edit.End) {
				Added.push_back({Edit.NewStart, Edit.NewEnd, std::move(Restoration.Original), Restoration.HasKindRestoration});
				++Idx;
			}
		}
		MergeLexemeRestorations(Src, Added);
	}
	// 全ての編集を適用した事の返戻
	return false;
}

/**
 * ========== パーサーの読違に対する修復 ==========
 */
/**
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
			return std::pair<char32_t, size_t>{Point, Next - Pos};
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
				for(const size_t Pos : {Tail, size_t{0}}) {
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
	std::optional<uint32_t> WordEnd; // 続きを待つ非同期の語の終わり
	uint32_t ReadEnd = 0; // 語の後の，読み終えた位置
	// 非同期の語の子の有無の返戻
	return HasChildOf(
		Node,
		[&Src, &WordEnd, &ReadEnd](const TSNode Child) -> bool {
			const uint32_t End = ts_node_end_byte(Child);
			// 語の後のコメントと，パーサーが補った長さの無いトークンは，語の続きに数えない
			if(WordEnd && End > ReadEnd) {
				ReadEnd = End;
				if(!ts_node_is_extra(Child)) {
					const std::string_view Gap = std::string_view(Src).substr(*WordEnd, Src.GetStart(Child) - *WordEnd);
					// 間隙の行の区切はコメントの内外で同じ様に読み，改行で分離するフィールドを非同期の関数と読まない事の返戻
					if(
						std::ranges::none_of(
							Src.GetReading().CommentLineBreaks,
							[Gap](const std::string_view Break) -> bool {
								// 登録した行の区切の有無の返戻
								return Gap.find(Break) != std::string_view::npos;
							}
						)
					) return true;
					WordEnd.reset();
				}
			}
			// 同名のフィールドや通常の名前は非同期の関数を作らない
			if(!ts_node_is_named(Child) && Src.GetProfile().IsSpelling(Src.GetView(Child), Core::Word::AsyncModifier)) {
				WordEnd = ReadEnd = End;
			}
			// 後の子の走査の継続の返戻
			return false;
		}
	);
}

/**
 * ソースを読む文法の判定関数（整形仕様 3.1）
 * 拡張子・要素の型が定めるモジュール，最上位のインポート・公開の文を持つソースと位置を問わず `import.meta` を持つソースをモジュールとする
 * 目標が定まらないソースは，関数の外の待機の語を古典スクリプトの名前とモジュールの単項の演算子へ置き換えた同じ長さの試行解析で，何方か一方の文法だけで読めるかを決める
 * 結果は同じ木の後の照会が共有する
 * ノード数 N と試行解析の費用 P に対し O(N + P)
 * @param Src 解析結果
 * @return 読みの目標（両方の文法で読めるソース，何方の文法でも読めないソースと，モジュールと古典スクリプトを分けない文法のソースは `Undetermined`）
 * @throws std::bad_alloc 走査又は試行解析のメモリーを確保出来ない場合
 * @throws std::length_error 作業列又は本文の長さが上限を超える場合
 * @throws std::out_of_range 記録済の子列が表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
Lang::SrcGoal ParseAdapter::DecideSrcGoal(const ParsedTree &Src) {
	// 確定済の読みの返戻
	if(Src.DecidedGoal) return *Src.DecidedGoal;
	const ReadingRules &Reading = Src.GetReading();
	Lang::SrcGoal Goal = Reading.SrcGoal;
	if(Goal != Lang::SrcGoal::Module && !Reading.ScriptAwaitStandIn.empty()) {
		const Core::SyntaxRules &Rules = Src.GetRules();
		const std::string_view Await = Rules.GetSpelling(Core::Word::AwaitName), Export = Rules.GetSpelling(Core::Word::ExportName);
		// 関数の外の待機の語の位置，関数の外の反復の見出・リソースの宣言の待機の語（古典スクリプトでは読めない）と，非同期でない関数の中の待機の語（モジュールでは読めない）の有無
		std::vector<uint32_t> Outside;
		bool HasAwaitMark = false, HasPlainAwait = false, IsModule = false;
		std::vector<std::optional<bool>> Scopes = {std::nullopt};
		Src.RecordNodeRelations();
		WalkRecordedChildren(
			Src,
			Src.GetRoot(),
			[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				// 最も内側の関数が非同期かの復帰と，子へ渡す有効範囲の追加
				Scopes.resize(Ancestors.size());
				const std::optional<bool> Scope = Scopes.back();
				Scopes.push_back(Src.Is(Node, Core::Role::FunctionScope) ? std::optional<bool>(IsAsyncFunctionScope(Src, Node)) : Scope);
				// 最上位のインポート・公開の文（予約語の `export` は，後の改行でパーサーが名前だけの式文と読む物を含む）と，位置を問わない `import.meta` の確定
				if(
					Ancestors.size() == 1 && Src.Is(Node, Core::Role::ModuleStmt) || Src.Is(Node, Core::Role::ModuleMetaWord) ||
					Ancestors.size() == 2 && Src.Is(Ancestors.back(), Core::Role::ExprStmt) && Src.Is(Node, Core::Role::Identifier) &&
					Src.GetView(Node) == Export
				) IsModule = true;
				if(
					!ts_node_child_count(Node) && (Src.Is(Node, Core::Role::Identifier) || Src.Is(Node, Core::Role::AwaitVal)) &&
					Src.GetView(Node) == Await
				) {
					if(Scope) HasPlainAwait |= !*Scope;
					else if(!ts_node_is_named(Node) && Src.Is(Ancestors.back(), Core::Role::AwaitMarked)) HasAwaitMark = true;
					else Outside.push_back(Src.GetStart(Node));
				}
				// コメントの本文へ降りず，モジュールと確定する迄の走査の継続の返戻
				return !IsModule && !Src.Is(Node, Core::Role::Comment);
			}
		);
		// 目標が定まらないソースの関数の外の待機の語の読みの試行
		if(IsModule) Goal = Lang::SrcGoal::Module;
		else if(Goal == Lang::SrcGoal::Undetermined && (HasAwaitMark || !Outside.empty())) {
			// 待機の語を同じ長さの語へ置き換えた試行の破損の開始位置（昇順，解析を終えれなければ無い）
			const auto GetErrorStarts = [&](const std::string_view StandIn) -> std::optional<std::vector<uint32_t>> {
				std::string Text(Src.GetCodeText());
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
			bool CanReadScript = !HasAwaitMark, CanReadModule = !HasPlainAwait;
			if(!Outside.empty()) {
				const std::optional<std::vector<uint32_t>> Script = GetErrorStarts(Reading.ScriptAwaitStandIn);
				const std::optional<std::vector<uint32_t>> Module = GetErrorStarts(Reading.ModuleAwaitStandIn);
				CanReadScript = CanReadScript && Script && Module && std::ranges::includes(*Module, *Script);
				CanReadModule = CanReadModule && Script && Module && std::ranges::includes(*Script, *Module);
			}
			if(CanReadScript != CanReadModule) Goal = CanReadModule ? Lang::SrcGoal::Module : Lang::SrcGoal::Script;
		}
	}
	Src.DecidedGoal = Goal;
	// 確定した読みの返戻
	return Goal;
}

/**
 * JS / TS の１世代の木の文境界と文脈依存の名前の読みと JSX の本文の統一関数
 * アロー関数は括弧で包まない限り参照・添字・呼出の被演算子に為れず，`() => {}[0]` は言語処理系が拒むが，パーサーは此れをエラーを立てずに１つの式と読む為，文の区切を補って読み直させる（整形仕様 5.2）
 * 区切を補った木，改行で分かれた文・メンバーを繋いだ木と，名前を読み直した木では継目と JSX の本文を集め直し，其の他の継目と JSX の本文の編集は同じ世代の木から集めて１度に適用する
 * 同じ行の名前へだけ掛かる語（TypeScript の `asserts`，`interface`）は，後で行が終わるか記号が続けば其れ自身が名前である為，名前と読み直す（整形仕様 5.2）
 * ノード数 N，直接子の最大数 C，祖先数 D，位置照会数 K，JSX の本文の長さ L，テキスト処理・編集の費用 Q に対し O(N (C + D) + K log(N + 1) + L + Q)
 * @param LocalSrc ソースコード
 * @param CanSplitArrowChains アロー関数を被演算子と読んだ式の後へ文の区切を補うか（補えば偽へ変える）
 * @return 改行が文法に違反する場合の見送理由，又は修復の完了（読み直した木で継目と JSX の本文を集め直す場合は無）
 * @throws FormatLimitExceeded 未反映の編集の解析が時間の上限を超えた場合
 * @throws std::length_error 未反映の編集のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc 走査の道筋・領域又は編集を確保出来ない場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<FailureReason> ParseAdapter::RepairJavaScriptJoints(ParsedTree &LocalSrc, bool &CanSplitArrowChains) {
	// 全てのノードを訪ねる走査は，編集が無ければ以後の工程も読む此の世代の親子表で行う
	LocalSrc.RecordNodeRelations();
	// 対象トークンの有無と編集状態の準備
	const std::string &Src = LocalSrc;
	const Core::SyntaxRules &Rules = LocalSrc.GetRules();
	const std::string_view Let = Rules.GetSpelling(Core::Word::ReassignableBinding);
	const std::string_view Await = Rules.GetSpelling(Core::Word::AwaitName), Export = Rules.GetSpelling(Core::Word::ExportName);
	const std::string_view Construct = Rules.GetSpelling(Core::Word::Construct), Yield = Rules.GetSpelling(Core::Word::YieldName);
	const bool HasAwait = Src.find(Await) != std::string::npos, HasYield = Src.find(Yield) != std::string::npos;
	const ReadingRules &Reading = LocalSrc.GetReading();
	// 入力側で１度だけ確定する読みの目標（後の投影も同じ結果を読む）
	const Lang::SrcGoal Goal = DecideSrcGoal(LocalSrc);
	// 対象自身を含めず，最も内側の関数の非同期のマーカーの子へ受渡
	std::vector<std::optional<bool>> AwaitScopes = {std::nullopt};
	std::optional<bool> IsAwaitInFunction;
	std::vector<bool> GeneratorScopes{false};
	bool IsGenerator = false;
	std::vector<LexemeRestoration> KeywordNames;
	// ジェネレーターの有効範囲かの判定
	const auto IsGeneratorScope = [](const ParsedTree &Tree, const TSNode Node) -> bool {
		// 実体を持つ無名のジェネレーターの記号の有無の返戻
		return HasChildOf(
			Node,
			[&Tree](const TSNode Child) -> bool {
				// 記号かの返戻
				return !ts_node_is_named(Child) && Tree.GetStart(Child) < Tree.GetEnd(Child) && Tree.Is(Child, Core::Role::AsteriskToken);
			}
		);
	};
	// 未確定の最上位では，束縛の位置の名前が在る場合だけスクリプトと確定する
	std::optional<bool> HasAwaitBinding;
	// 未確定の最上位の待機名の判定
	const auto IsScriptAwaitName = [&] -> bool {
		// 確定した読取目標の返戻
		if(Goal != Lang::SrcGoal::Undetermined) return Goal == Lang::SrcGoal::Script;
		if(!HasAwaitBinding) {
			HasAwaitBinding = false;
			std::vector<bool> BindingScopes{false};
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
	const auto IsAwaitOperator = [&IsAwaitInFunction, &IsScriptAwaitName] -> bool {
		// 最も内側の関数の非同期のマーカーの有無の返戻
		if(IsAwaitInFunction) return *IsAwaitInFunction;
		// 古典スクリプトと定まらない最上位の語かの返戻
		return !IsScriptAwaitName();
	};
	// JS の文境界と名前の修復の編集列
	std::vector<TextEdit> Edits;
	// 語を名前と読み直す編集の記録（位置で対応付ける識別子のエスケープは，他の名前を置換せず元の綴りへ戻す）
	const auto ReadAsName = [&](const TSNode Word) -> void {
		static constexpr std::string_view Digits = "0123456789ABCDEF";
		const uint32_t Start = LocalSrc.GetStart(Word), End = LocalSrc.GetEnd(Word);
		std::string Text(LocalSrc.GetView(Word));
		const unsigned char Head = static_cast<unsigned char>(Text.front());
		TextEdit::Push(Start, End, std::string("\\u00") + Digits[Head >> 4] + Digits[Head & 0XF] + Text.substr(1), Edits);
		KeywordNames.push_back({Start, End, std::move(Text)});
		// 終了
		return;
	};
	// 直前のトークンと次のトークンの間のコメント
	std::vector<TSNode> Comments;
	// 文・メンバーを繋ぐ編集と，繋ぐ隙間に本文の無い囲みで残すコメント
	std::vector<TextEdit> Joints;
	std::vector<EscapedComment> Escaped;
	// 語が表に在るかの判定
	const auto IsListed = [](const std::span<const std::string_view> Words, const std::string_view Text) -> bool {
		// 表の照合結果の返戻
		return std::ranges::find(Words, Text) != Words.end();
	};
	enum class WordReach : uint8_t {None, Operand, Binding, Member, Accessor, AccessorToken, MappedType}; // 後の改行でパーサーが文・メンバーを終えたと読む語の，次のトークンへの掛かり方 // 掛からない // 後の式・宣言を常に取る語 // 後の束縛だけを取る語 // メンバーの修飾語 // メンバーの名前の修飾語 // パーサーも修飾語と読んだ名前の修飾語 // マッピング型の修飾語
	// 直前のトークン
	struct LastToken {
		std::string_view Text; // テキスト
		uint32_t End = 0; // 後の改行を除いた終わり
		WordReach Reach = WordReach::None; // 次のトークンへの掛かり方
		bool HasLineBreak = false; // 後の改行を含むトークンか
	};
	LastToken Last;
	// 直前のトークンの後に，パーサーが補った幅０のノードが在るか
	bool HasEmptyNode = false;
	// 改行を越えて続き得る構文の終わりと，其の構文を続ける語
	struct ContinuingSyntax {
		uint32_t End; // 構文の終わり
		std::span<const std::string_view> Words; // 構文を続ける語
	};
	std::vector<ContinuingSyntax> Continuing;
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
	// 直前のトークンと次のトークンの間を詰め，間のコメントを其の隙間に残す（所属と配置は他のコメントと同じ経路が決める，整形仕様 8.1.1，8.5）
	// 改行を除くと種類の変わる独立・行末コメントと，中の改行でパーサーが文・メンバーを分ける文中コメントは，本文の無い囲みで読ませ，種類とテキストを記録から読む（整形仕様 8.6）
	const auto Join = [&](const TSNode Next) -> void {
		// 閉じの無いコメントの開きの後は処理系が全てコメントと読み，囲みを置くと其の開きを閉じる為，繋がない事の終了（整形仕様 5.4）
		if(const std::optional<uint32_t> Open = SyntaxParser::UnclosedCommentAt(LocalSrc); Open && *Open < Last.End) return;
		uint32_t GapStart = Last.End;
		for(const TSNode Comment : Comments) {
			const uint32_t Start = LocalSrc.GetStart(Comment), End = LocalSrc.GetEnd(Comment);
			// 後に同じ行の次のノードが続く文中コメント・行にコメントだけが在る独立コメント・語の後で行が終わる行末コメント
			const CommentKind Kind = LocalSrc.GetKindOf(Comment);
			// 行末コメントの前置区切は，水平タブの数を記録する為に保つ（整形仕様 8.1.1）
			if(Kind != CommentKind::Trailing) TextEdit::Push(GapStart, Start, " ", Joints);
			GapStart = End;
			if(Kind == CommentKind::Inline && !HasGapLineBreak(Start, End)) continue;
			TextEdit::Push(Start, End, MakeCommentMask(), Joints);
			Escaped.push_back(
				{Start, DecodeLexeme(LocalSrc, std::string(LocalSrc.GetView(Comment)), Start), Kind, std::nullopt, false, Start}
			);
		}
		TextEdit::Push(GapStart, LocalSrc.GetStart(Next), " ", Joints);
		// 終了
		return;
	};
	// 改行を越えて掛からない修飾語を，同名のフィールド又は仮引数へ戻す
	const auto SeparateModifiers = [&](const TSNode Body) -> void {
		ForEachNamedChild(
			Body,
			// メンバー候補の処理
			[&](const TSNode Member) -> void {
				// 注記等の余分な子の場合の終了
				if(ts_node_is_extra(Member)) return;
				const std::span<const ParsedChild> Parts = LocalSrc.GetChildrenOf(Member);
				// マッピング型の修飾語の後の改行が本体の唯一のメンバーを区切らない場合の終了
				if(
					std::ranges::any_of(
						Parts,
						[&LocalSrc](const ParsedChild &Part) -> bool {
							// マッピング型の節かの返戻
							return LocalSrc.Is(Part.Node, Core::Role::MappedTypeClause);
						}
					)
				) return;
				// メンバー末尾より前の子を走査
				for(size_t Idx = 0; Idx + 1 < Parts.size(); ++Idx) {
					// 場を持つ名前とコメントを除き，修飾語の後だけを辿る
					if(Parts[Idx].Field || !IsListed(Reading.SeparatingModifiers, LocalSrc.GetView(Parts[Idx].Node))) continue;
					size_t Following = Idx + 1;
					while(Following + 1 < Parts.size() && LocalSrc.Is(Parts[Following].Node, Core::Role::Comment)) ++Following;
					if(const uint32_t Gap = Parts[Idx].End; HasGapLineBreak(Gap, LocalSrc.GetStart(Parts[Following].Node))) {
						// 仮引数の間には自動セミコロン挿入が無い為，名前として読み直す
						if(LocalSrc.Is(Body, Core::Role::ParamContainer)) ReadAsName(Parts[Idx].Node);
						else TextEdit::Push(Gap, Gap, std::string(Rules.GetSpelling(Core::Word::StmtEnd)), Edits);
					}
				}
				// 終了
				return;
			}
		);
		// メンバー・仮引数の走査の終了
		return;
	};
	// 直前のトークンが改行を越えて次のトークンへ続くかの判定
	const auto IsContinued = [&](const TSNode Node, const Core::RoleSet &Roles, const std::span<const TSNode> Ancestors) -> bool {
		// 次のトークンの役割を判定する関数
		const auto Has = [&Roles](const Core::Role Wanted) -> bool {
			// 記録済の記号の役割の返戻
			return Roles.test(static_cast<size_t>(Wanted));
		};
		// 文・メンバーを区切る記号と閉括弧へは掛からない
		const bool IsBoundary = Has(Core::Role::StmtTerminatorToken) || Has(Core::Role::CommaToken) || Has(Core::Role::CloserToken);
		// 語の掛かり方に依る判定の返戻
		switch(Last.Reach) {
		case WordReach::Operand:
		case WordReach::Member:
			if(!IsBoundary) return true;
			break;
		case WordReach::Binding:
			// 識別子（TS の型注釈の付く名前はラベルと誤読する）又は分割の束縛の始まりの場合の返戻
			if(ts_node_is_named(Node) ? Has(Core::Role::SplitBindingHead) : Has(Core::Role::OpeningBraceToken)) return true;
			break;
		case WordReach::Accessor:
			// 名前を挟まない `*` は，修飾語と同じ綴りの名前のフィールドの後のジェネレーターを始める
			if(!IsBoundary && !Has(Core::Role::AsteriskToken)) return true;
			break;
		case WordReach::AccessorToken:
			if(Last.HasLineBreak && !Has(Core::Role::AsteriskToken)) return true;
			break;
		case WordReach::MappedType:
			if(LocalSrc.Is(ts_node_child(Ancestors.back(), 1), Core::Role::MappedTypeClause)) return true;
			break;
		case WordReach::None:
			break;
		}
		for(size_t Idx = Continuing.size(); Idx-- && Continuing[Idx].End == Last.End;) {
			// 直前のトークンで終わる構文を続ける語の返戻
			if(IsListed(Continuing[Idx].Words, LocalSrc.GetView(Node))) return true;
		}
		// 名前と仮引数の並びの間で分かれ，パーサーが仮引数の側の名前を補ったメソッドかの返戻
		return HasEmptyNode && Has(Core::Role::OpeningParenToken) && Ancestors.size() > 1 &&
		LocalSrc.Is(Ancestors[Ancestors.size() - 2], Core::Role::MethodDef);
	};
	// 語の表と文法の役割で，改行が区切る文の境界を同じ葉の走査に記録する
	TSNode Restricted{};
	TSNode NameHead{}; // 次のトークンを待つ，同じ行の名前へだけ掛かる語
	std::vector<bool> MemberScopes{false}; // 祖先毎の，クラス・型の本体か（子の訪問毎に祖先の役割を引き直さない）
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
			const Core::KindDef &Kind = LocalSrc.GetProfile().GetKindOf(Record.Symbol);
			const Core::RoleSet &Roles = Kind.Roles;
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
			// クラス・型の本体のスコープの復帰
			MemberScopes.resize(Ancestors.size());
			MemberScopes.push_back(Has(Core::Role::ClassMembers) || Has(Core::Role::TypeMembers));
			// 改行を越えて続き得る構文の記録（変数の宣言は反復の見出の先頭だけで続く）
			if(!Kind.ContinuingWords.empty() && (!Has(Core::Role::VarDecl) || Last.Text == "(")) {
				Continuing.push_back({Record.End, Kind.ContinuingWords});
			}
			// 待機式とジェネレーターのスコープの復帰
			if(HasAwait || HasYield) {
				AwaitScopes.resize(Ancestors.size());
				IsAwaitInFunction = AwaitScopes.back();
				AwaitScopes.push_back(Has(Core::Role::FunctionScope) ? IsAsyncFunctionScope(LocalSrc, Node) : IsAwaitInFunction);
				GeneratorScopes.resize(Ancestors.size());
				IsGenerator = GeneratorScopes.back();
				GeneratorScopes.push_back(Has(Core::Role::FunctionScope) ? IsGeneratorScope(LocalSrc, Node) : IsGenerator);
			}
			const bool IsLeaf = !ts_node_child_count(Node);
			// 同じ行の名前へだけ掛かる語の，次のトークンに依る読みの確定（`export default` の後の語は，後で行が終わっても宣言を始める）
			if(IsLeaf && LocalSrc.GetLen(Node) && !Has(Core::Role::Comment)) {
				if(!ts_node_is_null(NameHead) && (!Record.IsNamed || HasGapLineBreak(LocalSrc.GetEnd(NameHead), LocalSrc.GetStart(Node)))) {
					ReadAsName(NameHead);
				}
				const bool IsHead = !Record.IsNamed && Record.Symbol < Reading.SameLineWords.size() &&
				IsListed(Reading.SameLineWords[Record.Symbol], LocalSrc.GetView(Node)) &&
				!(Ancestors.size() > 1 && LocalSrc.Is(Ancestors[Ancestors.size() - 2], Core::Role::ExportDecl));
				NameHead = IsHead ? Node : TSNode{};
			}
			// 語の役割は最内の関数で決まり，外側の非同期・ジェネレーターの状態を引き継がない
			if(IsLeaf && (Has(Core::Role::Identifier) || Has(Core::Role::AwaitVal) || Has(Core::Role::YieldVal))) {
				if(
					const std::string_view Text = LocalSrc.GetView(Node);
					(Text == Await && !IsAwaitOperator() || Text == Yield && !IsGenerator) && Goal != Lang::SrcGoal::Module
				) ReadAsName(Node);
			}
			// コメントの本文をトークンとして読まない事の返戻
			if(Has(Core::Role::Comment)) {
				Comments.push_back(Node);
				// コメント内部へ降りない事の返戻
				return false;
			}
			if(IsLeaf && !LocalSrc.GetLen(Node)) HasEmptyNode = true;
			else if(IsLeaf) {
				const uint32_t Start = LocalSrc.GetStart(Node);
				while(!Continuing.empty() && Continuing.back().End < Last.End) Continuing.pop_back();
				// パーサーが文・メンバーを終えた改行の内，言語では次のトークンへ続く物を繋ぐ
				bool IsJoined = false;
				if(IsContinued(Node, Roles, Ancestors) && HasGapLineBreak(Last.End, Start)) {
					Join(Node);
					IsJoined = true;
				} else if(Last.Reach == WordReach::AccessorToken && Has(Core::Role::AsteriskToken) && HasGapLineBreak(Last.End, Start)) {
					// 名前を挟まない `*` の前で，修飾語と同じ綴りの名前のフィールドを終える
					TextEdit::Push(Last.End, Last.End, std::string(Rules.GetSpelling(Core::Word::StmtEnd)), Joints);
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
				LastToken Current = {.Text = Text, .End = Record.End};
				if(Has(Core::Role::Identifier)) {
					// 予約語と演算子の待機の語は後の式・宣言を常に取り，`let` は名前とも読める為に後の束縛だけを取る
					if(Text == Await ? IsAwaitOperator() && !IsName : Text == Construct || Text == Export) Current.Reach = WordReach::Operand;
					else if(Text == Let && LocalSrc.Is(Parent, Core::Role::ExprStmt)) Current.Reach = WordReach::Binding;
				} else if(Ancestors.size() > 1 && MemberScopes[Ancestors.size() - 2]) {
					// メンバーの名前と読まれた修飾語（同じ修飾語が前に在る語は名前）
					if(!Record.Field || Record.End < LocalSrc.GetEnd(Parent)) {
						// 名前の修飾語と，前の修飾語・後の改行を含めて１つに読まれたトークン (`static get\n`)
						if(!Record.IsNamed) for(const std::string_view Word : Reading.AccessorModifiers) {
							const size_t At = Text.rfind(Word);
							if(At == std::string_view::npos) continue;
							Current.Reach = WordReach::AccessorToken;
							Current.End = Start + static_cast<uint32_t>(At + Word.size());
							Current.HasLineBreak = Current.End < Record.End;
						}
					} else if(IsListed(Reading.AccessorModifiers, Text)) Current.Reach = WordReach::Accessor;
					else if(IsListed(Reading.SeparatingModifiers, Text)) Current.Reach = WordReach::MappedType;
					else if(
						IsListed(Reading.JoiningModifiers, Text) && !(IsJoined && Last.Text == Text) && std::ranges::none_of(
							LocalSrc.GetChildrenOf(Parent),
							[&](const ParsedChild &Part) -> bool {
								// 前に在る同じ語かの返戻
								return Part.GetStart() < Start && LocalSrc.GetView(Part.Node) == Text;
							}
						)
					) Current.Reach = WordReach::Member;
				}
				if(Has(Core::Role::StmtTerminatorToken)) while(!Continuing.empty() && Continuing.back().End <= Record.End) {
					Continuing.pop_back();
				}
				Last = Current;
				HasEmptyNode = false;
				Comments.clear();
				if(
					!ts_node_is_named(Node) && !IsName && (
						Has(Core::Role::RestrictedLineWord) && (
							!LocalSrc.GetProfile().IsSpelling(Text, Core::Word::AsyncModifier) || LocalSrc.Is(Parent, Core::Role::ArrowFunctionNode) ||
							LocalSrc.Is(Parent, Core::Role::MethodDef) && !LocalSrc.Is(Ancestors[Ancestors.size() - 2], Core::Role::ClassMembers)
						) || LocalSrc.Is(Parent, Core::Role::AccessOrderedClass) && IsListed(Reading.SeparatingModifiers, Text)
					)
				) {
					Restricted = Node;
					IsRestrictedAsync = LocalSrc.GetProfile().IsSpelling(Text, Core::Word::AsyncModifier);
					IsRestrictedThrow = LocalSrc.Is(Parent, Core::Role::ThrowStmt) || LocalSrc.Is(Parent, Core::Role::ThrowVal);
					IsRestrictedYield = LocalSrc.GetProfile().IsSpelling(Text, Core::Word::YieldName);
				}
			}
			if(MemberScopes.back() || Has(Core::Role::ParamContainer)) SeparateModifiers(Node);
			// 全ての子へ関数の事実を渡す事の返戻
			return true;
		}
	);
	// 後にトークンの無い語の名前の読直し
	if(!ts_node_is_null(NameHead)) ReadAsName(NameHead);
	if(!ArrowEdits.empty()) {
		TextEdit::Apply(LocalSrc, ArrowEdits);
		CanSplitArrowChains = false;
		// 区切を補った木から継目と JSX の本文を集め直す事の返戻
		return std::nullopt;
	}
	// 語と切り離された後の部分は別の構文と読み違えられて居る為，繋いだ木で残りを集め直す（隙間のテキストが変わらない物は，繋いでも読みが変わらない）
	const size_t BatchCount = LocalSrc.EditBatches.size();
	LocalSrc.EscapedComments.insert(
		LocalSrc.EscapedComments.end(),
		std::make_move_iterator(Escaped.begin()),
		std::make_move_iterator(Escaped.end())
	);
	TextEdit::Apply(LocalSrc, Joints, true);
	// 繋いだ木から残りの継目と JSX の本文を集め直す事の返戻
	if(LocalSrc.EditBatches.size() > BatchCount) return std::nullopt;
	if(BoundaryFailure.Val != FailureReason::None) {
		if(!LocalSrc.IssueOffset) LocalSrc.IssueOffset = BoundaryAt;
		// 文法で禁じた改行を含む原文の見送理由の返戻
		return BoundaryFailure;
	}
	// 演算子と誤読した名前の後では，除算を正規表現と読み，後続の名前がリテラルの中に隠れ得る（整形仕様 5.2，10.2）
	// 同じ長さの名前で一括して試し，全てがジェネレーターの外の識別子に為る時だけ同じ世代へ纏める
	if(
		HasYield && !KeywordNames.empty() && Edits.size() == KeywordNames.size() && std::ranges::all_of(
			KeywordNames,
			[Yield](const LexemeRestoration &Name) -> bool {
				// ジェネレーターの語を名前と読んだ物かの返戻
				return Name.Original == Yield;
			}
		)
	) {
		std::vector<uint32_t> Starts;
		for(size_t Pos = Src.find(Yield); Pos != std::string::npos; Pos = Src.find(Yield, Pos + Yield.size())) {
			Starts.push_back(static_cast<uint32_t>(Pos));
		}
		if(Starts.size() > KeywordNames.size()) {
			std::string Text(Src);
			for(const uint32_t Start : Starts) Text[Start] = '_';
			const ParsedTree Trial(LocalSrc.GetProfile(), std::move(Text));
			if(Trial.IsParsed() && !ts_node_has_error(Trial.GetRoot())) {
				std::vector<TSNode> Names;
				GeneratorScopes.resize(1);
				WalkChildrenCursor(
					Trial.GetRoot(),
					[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
						GeneratorScopes.resize(Ancestors.size());
						const bool Inside = GeneratorScopes.back();
						GeneratorScopes.push_back(Trial.Is(Node, Core::Role::FunctionScope) ? IsGeneratorScope(Trial, Node) : Inside);
						if(
							!Inside && Names.size() < Starts.size() && Trial.GetStart(Node) == Starts[Names.size()] && Trial.GetLen(Node) == Yield.size() &&
							Trial.Is(Node, Core::Role::Identifier) && !ts_node_child_count(Node)
						) Names.push_back(Node);
						// 子を調べる事の返戻
						return true;
					}
				);
				if(Names.size() == Starts.size()) {
					Edits.clear();
					KeywordNames.clear();
					for(const TSNode Name : Names) ReadAsName(Name);
				}
			}
		}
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
				Restored.push_back({Edit.NewStart, Edit.NewEnd, std::move(KeywordNames[Next++].Original), true, true});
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
		// 名前と読み直した木に現れる継目と JSX の本文を集め直す事の返戻
		return std::nullopt;
	}
	// 継目の修復を完了した事の返戻
	return FailureReason();
}

/**
 * エラーの中のコメントと末尾の改行の有無で変わる構文の読直関数（整形仕様 2.3, 5.2, 5.4）
 * パーサーの回復は，読み飛ばすコメントの長さと行の数，本文の末尾の改行の有無で範囲を変え，整形が補うドキュメントと末尾の改行で次の読みの範囲が変わる
 * エラーの中の行を終えるコメントを其の行の改行へ換え，末尾の改行を補った本文を１度読み，エラーの外の構文が変わる時だけ其の読みを採って，コメントを退避する
 * 解析用の字を持つコメントと，読取が読めないと定めたコメントは換えない
 * 本文長 B，ノード数 N，エラーの中のコメント数 C，読めないと定めた位置の数 U，記録の照会費用 Q，１回の解析の費用 P に対し平均 O(B + N + U + C Q + P)（エラーの無い入力は O(1)，換える字の無い入力は解析しない）
 * @param Input 読取済の入力（採る読みの本文と木へ差し替え，コメントを退避する）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairCommentedErrors(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const ReadingRules &Reading = Src.GetReading();
	// エラーの無い入力と，コメントが内容である文法の入力の終了
	if(!ts_node_has_error(Src.GetRoot()) || Reading.HasCommentDocContent) return;
	const std::string_view Code = Src.GetCodeText();
	const std::vector<ParsedTree::CommentSpan> &Spans = Src.GetCommentSpans();
	const std::unordered_set<uint32_t> Unreadable(Input.UnreadableOffsets.begin(), Input.UnreadableOffsets.end());
	std::vector<TextEdit> Edits;
	std::vector<EscapedComment> Escaped;
	uint32_t ErrorEnd = Src.IsError(Src.GetRoot()) ? static_cast<uint32_t>(Code.size()) : 0; // 其処迄に始まったエラーの終わり
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			const bool IsInError = Src.GetStart(Node) < ErrorEnd;
			if(!Src.Is(Node, Core::Role::Comment)) {
				if(Src.IsError(Node)) ErrorEnd = std::max(ErrorEnd, Src.GetEnd(Node));
				// エラーを含むか，エラーの中に在る構文へ降りる事の返戻
				return IsInError || ts_node_has_error(Node);
			}
			const auto [Start, End] = Src.GetCommentRangeOf(Node);
			// エラーの外のコメント，解析用の字に換えたコメント，読めないと定めたコメントを残す事の返戻
			if(
				!IsInError || Start >= End || Src.GetRestorationAt(Start, End, true) || Src.Is(Node, Core::Role::UnsupportedComment) ||
				Unreadable.contains(Src.OffsetInInput(Start))
			) return false;
			uint32_t From = TextEdit::SkipSpaceLeft(Code, Reading, Start), To = TextEdit::SkipSpaceRight(Code, Reading, End);
			// 同じ行に後のコードが続くコメントを残す事の返戻
			if(To < Code.size() && Code[To] != '\n') return false;
			// 独立した行の物は前の改行から，行末の物は前の空白から，後の改行迄を１つの改行へ換える
			if(From && Code[From - 1] == '\n') --From;
			if(To < Code.size()) ++To;
			// 前に換えたコメントと同じ隙間に在るコメントは，１つの編集に纏める
			if(!Edits.empty() && From < Edits.back().EndPos) Edits.back().EndPos = To;
			else TextEdit::Push(From, To, "\n", Edits);
			Escaped.push_back(
				{
					Start,
					DecodeLexeme(Src, std::string(Code.substr(Start, End - Start)), Start),
					Src.ClassifyComment(Spans, Start, End),
					std::pair(Src.OffsetInInput(Start), Src.OffsetInInput(End, true))
				}
			);
			if(Escaped.back().Kind == CommentKind::Trailing) {
				Escaped.back().LeadingTabCount = TextEdit::SeparatorBefore(Code, Reading, Start).second;
			}
			// コメントの中へ降りない事の返戻
			return false;
		}
	);
	// 逐語データ・地の文・行継続の記法で終わらない本文の，末尾の改行の補完
	const uint32_t Size = static_cast<uint32_t>(Code.size());
	const Core::NotationRules &Notation = Src.GetRules().Notation;
	if(
		!Code.empty() && Code.back() != '\n' && (Edits.empty() || Edits.back().EndPos < Size) &&
		Src.GetHaltedDataStart() == std::string::npos && GetOuterTextBounds(Src).second == Size &&
		EndsLogicalLine(std::string(Code.substr(Code.rfind('\n') + 1)) + '\n', Notation.LineSplices, Notation.CanSpliceAfterSpaces)
	) TextEdit::Push(Size, Size, "\n", Edits);
	// 換える字の無い入力の終了
	if(Edits.empty()) return;
	std::string Text;
	Text.reserve(Code.size() + 1);
	uint32_t Copied = 0;
	for(const TextEdit &Edit : Edits) {
		Text.append(Code.substr(Copied, Edit.StartPos - Copied)).append(Edit.NewText);
		Copied = Edit.EndPos;
	}
	Text.append(Code.substr(Copied));
	ParsedTree Trial(Src.GetProfile(), std::move(Text));
	if(!Trial.IsParsed()) throw FormatLimitExceeded("commented error reading probe did not complete", GetTrialFailure(Trial).Val);
	// エラーを１つの葉とし，コメントを除いた構文の先行順の並び
	struct OutlineNode {
		size_t Depth;
		TSSymbol Symbol;
		bool IsMissing;

		bool operator==(const OutlineNode &) const = default;
	};
	const auto GetOutline = [](const ParsedTree &Read) -> std::vector<OutlineNode> {
		std::vector<OutlineNode> Outline{{0, Read.GetSymbol(Read.GetRoot()), false}};
		WalkChildrenCursor(
			Read.GetRoot(),
			[&Read, &Outline](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				const TSSymbol Symbol = ts_node_symbol(Node);
				// コメント（マクロのトークン列の中の物を含み，親子表の収集の有無に依らない）を並びに加えない事の返戻
				if(Read.GetProfile().GetKindOf(Symbol).Roles.test(static_cast<size_t>(Core::Role::Comment))) return false;
				Outline.push_back({Ancestors.size(), Symbol, ts_node_is_missing(Node)});
				// エラーの中へ降りない事の返戻
				return !Read.IsError(Node);
			}
		);
		// 構文の並びの返戻
		return Outline;
	};
	// エラーの外の構文が変わらない入力の終了
	if(GetOutline(Src) == GetOutline(Trial)) return;
	Src.EscapedComments.insert(
		Src.EscapedComments.end(),
		std::make_move_iterator(Escaped.begin()),
		std::make_move_iterator(Escaped.end())
	);
	AdoptTrial(Src, Trial, std::move(Edits));
	// 終了
	return;
}

/**
 * 改行を含むブロックコメントの行の区切の修復関数（整形仕様 5.2）
 * 行の区切をパーサーが読み落とす場合に，同じ行のコードが続くブロックコメントの後へ改行を補う
 * 文の区切 (`;`) が続くコメントの後は，改行が無くても其の区切で文を終える為，補わない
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
		const uint32_t LineRest = TextEdit::SkipSpaceRight(Src, Reading, Src.GetEnd(Node));
		// 直後に原文の行が終わる，文中でないコメントの返戻（コメントの範囲の表を作らない）
		if(LineRest == Src.size() || Src[LineRest] == '\n' && !std::ranges::binary_search(Src.InsertedBreaks, LineRest)) return false;
		// 後のコメントを飛ばした，同じ行に続くコードの位置
		uint32_t After = 0;
		// 同じ行にコードが続き，改行で読みが変わる改行を含むブロックコメントの後への改行の追加
		if(
			Src.ClassifyComment(Src.GetCommentSpans(), Src.GetStart(Node), Src.GetEnd(Node), nullptr, &After) == CommentKind::Inline &&
			!Src.GetProfile().IsSpelling(std::string_view(Src).substr(After, 1), Core::Word::StmtEnd) && (
				!Reading.CanDeclSpanLines || Src.Is(Parent, Core::Role::StmtOrMemberSeq) || (
					Reading.HasRestrictedLineWords ?
					Src.CanChangeReadingAt(TextEdit::SkipSpaceLeft(Src, Reading, Src.GetStart(Node)), After) :
					ts_node_has_error(Parent)
				)
			)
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
		// 型又は値を欠く候補の場合の読飛し
		if(ts_node_is_null(Type) || ts_node_is_null(Val)) continue;
		// 閉括弧の直後のトークンが演算子・区切の記号でなく，型変換を許す物（`~`・`!`・`(`・識別子・リテラル・キーワード）の場合の読飛し
		// 要素アクセスの添字は空に出来ない為，空の角括弧が続く型 (`(A)[]`) も，空のコレクション式の型変換として読み飛ばす（C# 言語仕様 12.8.12）
		TSNode First = Val, Holder = Node;
		while(ts_node_child_count(First)) {
			Holder = First;
			First = ts_node_child(First, 0);
		}
		const auto IsEmptyIndex = [&LocalSrc, Holder] -> bool {
			const std::span<const ParsedChild> Parts = LocalSrc.GetChildrenOf(Holder).subspan(1);
			const std::span<const ParsedChild>::iterator Next = std::ranges::find_if(
				Parts,
				[](const ParsedChild &Part) -> bool {
					// コメント等の余分なノードでない子かの返戻
					return !ts_node_is_extra(Part.Node);
				}
			);
			// 角括弧の直後の閉括弧の有無の返戻
			return Next != Parts.end() && LocalSrc.GetView(Next->Node) == "]";
		};
		// 定数パターンの後のガードを始める語は型変換の被演算子に含めない
		const std::string_view Follower = LocalSrc.GetView(First);
		const ParsedChild *const Pattern = Follower == "when" ? LocalSrc.FindRecordedNode(LocalSrc.GetParentOf(Node)) : nullptr;
		const ParsedChild *const Guard = Pattern && LocalSrc.Is(Pattern->Node, Core::Role::ConstantPattern) ?
		SyntaxParser::GetNextCodeSibling(LocalSrc, Pattern->Relation) :
		nullptr;
		if(
			!(Guard && LocalSrc.Is(Guard->Node, Core::Role::CaseGuard)) && (
				ts_node_is_named(First) || Follower.empty() || Follower == "~" || Follower == "!" ||
				!IsOperatorChar(Follower.front()) && Follower.front() != '[' && Follower.front() != '.' || Follower == "[" && IsEmptyIndex()
			)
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
		// 式の文法に適わない型（`::` の限定だけの名前，階数だけを持つ配列，名前付の要素を持つ組等）は，C# 言語仕様の型変換の曖昧さの解消規則で型変換の為に保持
		if(
			const ParsedChild *const Part = LocalSrc.FindRecordedNode(Name);
			!Part || ExprNames[Part->Relation] != 1 || !ts_node_eq(Name, Type) && !HasIndex
		) continue;
		const std::span<const ParsedChild> Parts = LocalSrc.GetChildrenAt(Relation);
		const std::span<const ParsedChild>::iterator Close = std::ranges::find_if(
			Parts,
			[&LocalSrc](const ParsedChild &Part) -> bool {
				// 型の閉括弧かの返戻
				return LocalSrc.Is(Part.Node, Core::Role::ClosingParenToken);
			}
		);
		// 閉括弧が無い場合の読飛し
		if(Close == Parts.end()) continue;
		// 原文の括弧を消さずに値の読みを伝え，追加した外側の囲みだけを投影時に外す
		const uint32_t Start = LocalSrc.GetStart(Parts.front().Node), End = LocalSrc.GetEnd(Close->Node);
		TextEdit::Push(Start, Start, "(", Edits);
		TextEdit::Push(End, End, ")", Edits);
		Groups.emplace_back(Start, End);
	}
	TextEdit::Apply(LocalSrc, Edits, false, &Groups);
	// 終了
	return;
}

/**
 * C# の比較を型引数と誤読した解析結果の修復関数
 * 閉じの山括弧の後に，C# の言語仕様が型引数の続きと定めないトークンが在る並びを，比較の被演算子と読ませる
 * 前後の被演算子が式の文法にも適う並びだけを対象とし，最初の被演算子だけを解析用に囲む
 * ノード数 N と修復適用の総費用 Q に対し O(N + Q)
 * @param LocalSrc ソースコード
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairCSharpMisreadTypeArgs(ParsedTree &LocalSrc) {
	// 型引数の無い入力の終了
	if(LocalSrc.GetCodeText().find('<') == std::string_view::npos) return;
	LocalSrc.RecordNodeRelations();
	const size_t Count = LocalSrc.Syntax.Relations->Parents.Records.size();
	const auto ParentOf = [&LocalSrc](const uint32_t Relation) -> uint32_t {
		// 直接親の記録番号の返戻
		return LocalSrc.Syntax.Relations->Parents.Records[Relation].Parent;
	};
	const GrammarProfile &Profile = LocalSrc.GetProfile();
	const auto Has = [&LocalSrc, &Profile](const uint32_t Relation, const Core::Role Wanted) -> bool {
		// 根の外でない記録の，親子表が記録した記号の役割の返戻（ノード毎に記号を引き直さない）
		return Relation != std::numeric_limits<uint32_t>::max() &&
		Profile.GetKindOf(LocalSrc.GetNodeAt(Relation).Symbol).Roles.test(static_cast<size_t>(Wanted));
	};
	// 型と式の両方の文法に適う型引数かの判定
	const auto IsExprName = [&LocalSrc](TSNode Node) -> bool {
		while(LocalSrc.Is(Node, Core::Role::ArrayTypeSyntax)) {
			for(const ParsedChild &Part : LocalSrc.GetChildrenOf(Node)) {
				// 添字の無い階数を持つ配列の型の返戻
				if(LocalSrc.Is(Part.Node, Core::Role::ArrayRank) && !ts_node_named_child_count(Part.Node)) return false;
			}
			Node = LocalSrc.GetFieldChild(Node, Core::ChildRole::Type);
		}
		// 単独名・型引数付の名前・限定した名前かの返戻
		return LocalSrc.Is(Node, Core::Role::Identifier) || LocalSrc.Is(Node, Core::Role::GenericName) ||
		LocalSrc.Is(Node, Core::Role::QualifiedNameNode);
	};
	// 言語仕様が型を先に読む型検査の右と，文の構造を確定出来ないエラーの中
	std::vector<bool> IsTypeFirst(Count), IsBroken(Count);
	const bool HasTreeError = ts_node_has_error(LocalSrc.GetRoot());
	// 最初の被演算子を指定する解析用の囲み
	std::vector<TextEdit> Edits;
	std::vector<std::pair<uint32_t, uint32_t>> Groups;
	uint32_t Closed = std::numeric_limits<uint32_t>::max(); // 直前に閉じた型引数の並び
	for(uint32_t Relation = 0; Relation < Count; ++Relation) {
		const ParsedChild &Record = LocalSrc.GetNodeAt(Relation);
		const uint32_t Parent = ParentOf(Relation);
		if(Parent != std::numeric_limits<uint32_t>::max()) {
			IsTypeFirst[Relation] = Has(Relation, Core::Role::ConstantPattern) ||
			IsTypeFirst[Parent] && !Has(Relation, Core::Role::GroupingParen) && !Has(Relation, Core::Role::ArgSeq);
			IsBroken[Relation] = HasTreeError &&
			(LocalSrc.IsError(Record.Node) || (Has(Parent, Core::Role::StmtHost) ? ts_node_has_error(Record.Node) : IsBroken[Parent]));
		}
		if(Has(Relation, Core::Role::Comment)) continue;
		// 前順では，閉じの山括弧の次の記録が直後のトークンから始まる
		const uint32_t List = std::exchange(Closed, std::numeric_limits<uint32_t>::max());
		if(Has(Relation, Core::Role::GreaterThanToken) && Has(Parent, Core::Role::AngleBracketList)) Closed = Parent;
		if(List == std::numeric_limits<uint32_t>::max()) continue;
		const uint32_t Name = ParentOf(List);
		if(!Has(Name, Core::Role::GenericName) || IsBroken[Name]) continue;
		const std::string_view Follower = LocalSrc.GetView(Record.Node);
		const bool IsAttached = LocalSrc.GetStart(Record.Node) == LocalSrc.GetEnd(LocalSrc.GetNodeAt(List).Node);
		// 閉じの山括弧と１つの `>=` を成す代入の記号，加減算・乗算に読まれた前置の記号と，閉じの山括弧と桁移動の記号を成す比較の記号
		bool IsComparison = IsAttached && Follower == "=" || !IsTypeFirst[Name] && Has(Parent, Core::Role::BinaryOperation) &&
		(Follower == "*" || Follower == "+" || Follower == "-" || IsAttached && Follower.starts_with('>'));
		if(!IsComparison) {
			// `out` を伴わない実引数の宣言式に読まれた名前・間接参照（タプルの要素の宣言式は分解の宣言と読む）
			uint32_t Outer = ParentOf(Name);
			while(Has(Outer, Core::Role::QualifiedNameNode) || Has(Outer, Core::Role::PtrType)) Outer = ParentOf(Outer);
			const uint32_t Arg = Has(Outer, Core::Role::DeclExpr) ? ParentOf(Outer) : std::numeric_limits<uint32_t>::max();
			IsComparison = Has(Arg, Core::Role::Arg) && !Has(ParentOf(Arg), Core::Role::TupleExpr) && std::ranges::none_of(
				LocalSrc.GetChildrenAt(Arg),
				[&LocalSrc](const ParsedChild &Part) -> bool {
					// 宣言を許す実引数の修飾子かの返戻
					return LocalSrc.GetProfile().IsSpelling(LocalSrc.GetView(Part.Node), Core::Word::OutputArg);
				}
			);
		}
		if(!IsComparison) continue;
		TSNode First{};
		bool IsExpr = true;
		for(const ParsedChild &Part : LocalSrc.GetChildrenAt(List)) {
			if(!Part.IsNamed || LocalSrc.Is(Part.Node, Core::Role::Comment)) continue;
			if(ts_node_is_null(First)) First = Part.Node;
			IsExpr = IsExpr && IsExprName(Part.Node);
		}
		// 型だけに適う型引数を持つ並びの読飛し
		if(ts_node_is_null(First) || !IsExpr) continue;
		const uint32_t Start = LocalSrc.GetStart(First), End = LocalSrc.GetEnd(First);
		TextEdit::Push(Start, Start, "(", Edits);
		TextEdit::Push(End, End, ")", Edits);
		Groups.emplace_back(Start, End);
	}
	TextEdit::Apply(LocalSrc, Edits, false, &Groups);
	// 終了
	return;
}

/**
 * 型の名前を値と読んだ宣言と型変換の修復関数
 * 式の文の先頭が型の束縛を持つ文法上の名前なら，解析用の型の予約語で宣言子全体を読み直す
 * 直接初期化の宣言子を二項式と読んだ場合は，型の束縛又は型引数を確かめ，型修飾子を仮に補って読み直す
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
	std::vector<uint32_t> Parens(Count, std::numeric_limits<uint32_t>::max());
	std::vector<uint32_t> Followers(Count, std::numeric_limits<uint32_t>::max());
	uint32_t NextToken = std::numeric_limits<uint32_t>::max();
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
	const bool HasReferences = Profile.FindSymbolWithRole(Core::Role::RefDeclarator);
	for(size_t Relation = 0; Relation < Count; ++Relation) {
		const ParsedChild &Record = Src.GetNodeAt(Relation);
		const TSNode Node = Record.Node;
		const Core::RoleSet &Roles = Profile.GetKindOf(Record.Symbol).Roles;
		if(Roles.test(static_cast<size_t>(Core::Role::ExprStmt)) && !Record.HasError) {
			// 宣言を置ける文の先頭だけを辿る
			// 型名を関数形式の変換にも使える文法には適用しない
			const std::vector<Core::Role> &Owners = Src.GetReading().ParenthesizedDeclOwners;
			const TSNode Owner = Src.GetParentOf(Node);
			if(
				!std::ranges::any_of(
					Owners,
					[&Src, Owner](const Core::Role Role) -> bool {
						// 宣言を置ける所有構文かの返戻
						return Src.Is(Owner, Role);
					}
				)
			) continue;
			const ParsedChild *Head = &Record;
			while(!Src.GetChildrenAt(Head->Relation).empty()) Head = &Src.GetChildrenAt(Head->Relation).front();
			if(!Src.Is(Head->Node, Core::Role::Identifier)) continue;
			const std::string_view Name = Src.GetView(Head->Node);
			Src.CollectDeclaredNames();
			if(Src.IsDeclaredTypeName(Name, Head->GetStart())) Repairs[Head->Relation] = true;
			continue;
		}
		const bool IsBinary = Roles.test(static_cast<size_t>(Core::Role::CastLookalikeOperator));
		const bool IsUpdate = Roles.test(static_cast<size_t>(Core::Role::UpdateExpr));
		if(!IsBinary && !IsUpdate || Record.HasError) continue;
		const TSNode Operator = Src.GetFieldChild(Node, Core::ChildRole::OperatorField);
		if(ts_node_is_null(Operator)) continue;
		const std::string_view Spelling = Src.GetView(Operator);
		if(IsBinary && HasReferences && (Spelling == "&" || Spelling == "*" || Spelling == Src.GetRules().Operators.LogicalAnd)) {
			// 初期化子を持つ宣言子とも読める，名前の呼出の実引数の並びの取得（ポインター・参照の宣言子に限る）
			const auto GetInitializer = [&Src](TSNode Item, const bool IsFirst) -> TSNode {
				// ポインター・参照でない２つ目以降の宣言子の返戻
				if(!IsFirst && !Src.Is(Item, Core::Role::AddressOperation)) return {};
				while(Src.Is(Item, Core::Role::AddressOperation)) Item = Src.GetFieldChild(Item, Core::ChildRole::ArgField);
				// 名前の呼出の実引数の返戻
				return Src.Is(Item, Core::Role::CallExpr) &&
				Src.Is(Src.GetFieldChild(Item, Core::ChildRole::FunctionField), Core::Role::DeclaratorCallee) ?
				Src.GetFieldChild(Item, Core::ChildRole::Args) :
				TSNode{};
			};
			// 型の変換の結果の呼出・添字とも読める，関数・配列へのポインターの仮引数 (`T (*name)()`, `T (*name)[N]`) かの判定
			const auto IsPointerParam = [&Src](const TSNode Arg) -> bool {
				// 呼出・添字でない実引数の返戻
				if(!Src.Is(Arg, Core::Role::CallExpr) && !Src.Is(Arg, Core::Role::SubscriptExprNode)) return false;
				const TSNode Cast = ts_node_named_child(Arg, 0);
				const TSNode Target = Src.Is(Cast, Core::Role::CallExpr) ? Src.GetFieldChild(Cast, Core::ChildRole::Args) : TSNode{};
				// 型と確定した名前と間接参照から成るかの返戻
				return !ts_node_is_null(Target) && ts_node_named_child_count(Target) == 1 &&
				Src.Is(ts_node_named_child(Target, 0), Core::Role::AddressOperation) && Src.IsKnownTypeName(ts_node_named_child(Cast, 0));
			};
			if(!ts_node_is_null(GetInitializer(Src.GetFieldChild(Node, Core::ChildRole::Right), true))) {
				// 式文・初期化子の先頭に在る宣言の候補だけを調べる
				TSNode First = Node, Parent = Src.GetParentOf(First);
				while(Src.Is(Parent, Core::Role::CommaExpr) && ts_node_eq(Src.GetFieldChild(Parent, Core::ChildRole::Left), First)) {
					First = Parent;
					Parent = Src.GetParentOf(First);
				}
				if(Src.Is(Parent, Core::Role::ExprStmt) || ts_node_eq(Src.GetFieldChild(Parent, Core::ChildRole::Initializer), First)) {
					TSNode Name = Src.GetFieldChild(Node, Core::ChildRole::Left);
					std::string Text;
					while(Src.Is(Name, Core::Role::QualifiedIdentifier)) {
						Text += Src.GetView(Src.GetFieldChild(Name, Core::ChildRole::ScopeField));
						Text += "::";
						Name = Src.GetFieldChild(Name, Core::ChildRole::Name);
					}
					if(Src.Is(Name, Core::Role::GenericFunction)) Name = Src.GetFieldChild(Name, Core::ChildRole::Name);
					if(Src.Is(Name, Core::Role::Identifier)) {
						Src.CollectDeclaredNames();
						const uint32_t Use = Src.GetStart(Name);
						Text += Src.GetView(Name);
						const ParsedTree::NameBinding *const Binding = Src.GetQualifiedNameBinding(Text, Use);
						// 値のテンプレートとの演算を直接初期化へ読み替えない様に，型の束縛を確認する
						Repairs[Relation] = Binding && Binding->IsKnown && Binding->IsType && !Src.IsMacroUse(Src.GetView(Name), Use);
						// ポインター・参照の宣言子の後の括弧は仮引数の並びと読まれる為，カンマで続く宣言子も含めて初期化子の区切で読む
						TSNode Item = Src.GetFieldChild(Node, Core::ChildRole::Right), Rest = First;
						for(bool IsFirst = true; Repairs[Relation]; IsFirst = false) {
							const TSNode Args = GetInitializer(Item, IsFirst);
							const std::span<const ParsedChild> Parts =
							ts_node_is_null(Args) || !ts_node_named_child_count(Args) ? std::span<const ParsedChild>{} : Src.GetChildrenOf(Args);
							if(
								std::ranges::none_of(
									Parts,
									[&IsPointerParam](const ParsedChild &Part) -> bool {
										// 仮引数と読む実引数かの返戻
										return IsPointerParam(Part.Node);
									}
								)
							) for(const ParsedChild &Part : Parts) {
								if(Src.Is(Part.Node, Core::Role::OpeningParenToken) || Src.Is(Part.Node, Core::Role::ClosingParenToken)) {
									Repairs[Part.Relation] = true;
								}
							}
							if(!Src.Is(Rest, Core::Role::CommaExpr)) break;
							Rest = Src.GetFieldChild(Rest, Core::ChildRole::Right);
							Item = Src.Is(Rest, Core::Role::CommaExpr) ? Src.GetFieldChild(Rest, Core::ChildRole::Left) : Rest;
						}
					}
				}
			}
		}
		if(IsBinary ? Spelling != "&" && Spelling != "*" && Spelling != "+" && Spelling != "-" : Spelling != "++" && Spelling != "--") {
			continue;
		}
		const TSNode Operand = Src.GetFieldChild(Node, IsBinary ? Core::ChildRole::Left : Core::ChildRole::ArgField);
		if(ts_node_is_null(Operand) || Src.GetStart(Operand) >= Src.GetStart(Operator)) continue;
		uint32_t Paren = std::numeric_limits<uint32_t>::max(), OperatorRelation = std::numeric_limits<uint32_t>::max();
		for(const ParsedChild &Child : Src.GetChildrenAt(Relation)) {
			if(ts_node_eq(Child.Node, Operand)) Paren = Parens[Child.Relation];
			if(ts_node_eq(Child.Node, Operator)) OperatorRelation = Child.Relation;
		}
		if(Paren == std::numeric_limits<uint32_t>::max() || OperatorRelation == std::numeric_limits<uint32_t>::max()) continue;
		// 後置更新だけの式は変えず，前置の被演算子が続く誤読だけを修復
		if(IsUpdate) {
			const uint32_t Follower = Followers[OperatorRelation];
			if(Follower == std::numeric_limits<uint32_t>::max()) continue;
			const std::string_view Following = Src.GetView(Src.GetNodeAt(Follower).Node);
			if(Following.empty() || std::string_view("!&(*+-~").find(Following.front()) == std::string_view::npos) continue;
		}
		TSNode Name{};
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
		if(Src.Is(Record.Node, Core::Role::CastLookalikeOperator)) {
			// 型引数を含めて原文の全トークンを宣言の子として残す
			Originals.push_back({Start, Start, {}});
			TextEdit::Push(Start, Start, std::string(Src.GetRules().GetSpelling(Core::Word::ConstQualifier)) + " ", Edits);
			continue;
		}
		const std::string_view Spelling = Src.GetView(Record.Node);
		const bool IsType = Src.Is(Record.Node, Core::Role::Identifier);
		Originals.push_back({Start, End, std::string(Spelling), true, IsType});
		if(IsType) {
			TextEdit::Push(Start, End, std::string(Src.GetRules().GetSpelling(Core::Word::VoidType)), Edits);
			continue;
		}
		if(Spelling == "(" || Spelling == ")") {
			TextEdit::Push(Start, End, Spelling == "(" ? "{" : "}", Edits);
			continue;
		}
		// 加減は既存の単項式，間接参照・アドレス・更新は同じノード種別の前置専用トークン
		TextEdit::Push(Start, End, Spelling == "+" || Spelling == "-" ? "~" : "`" + std::string(Spelling), Edits);
	}
	// 読み直す記号の無い入力の終了
	if(Edits.empty()) return;
	TextEdit::Apply(Src, Edits);
	std::vector<LexemeRestoration> Added;
	size_t Idx = 0;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		LexemeRestoration &Original = Originals[Idx++];
		Original.Start = Edit.NewStart;
		Original.End = Edit.NewEnd - Original.Original.empty();
		Added.push_back(std::move(Original));
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 除算の `/` と条件の `:` を含めて１つの語と読む誤りの修復関数
 * 計算の中の `/` は除算，条件と値の対を並べる関数の `:` は条件の終わりと，条件の中の特性の名前の終わりで，何れも語の一部でない（CSS Values の `<calc-product>` と `if()`）
 * パーサーは空白無で続く物を最長一致で１つの語又は関数の名前と読む (`1px/2`, `else:2`) 為，解析入力の記号の前後へ空白を補ってトークンへ分ける
 * 語に含まれる引用符と波括弧の後は，文字列又は別の処理系のタグの本文 (`{{alpha/beta}}`) である為，分けない
 * 語・名前の長さ B，条件の中のノード数 N と子の照会費用 Q に対し O(B + N + Q)
 * @param Src 解析済の入力
 * @param Node 語又は関数の呼出の候補
 * @param Parent 親のノード
 * @param IsInCalculation 数式の関数の実引数の中か
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @throws std::bad_alloc 作業列又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 作業列又は編集の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
void ParseAdapter::CollectJoinedWords(
	const ParsedTree &Src,
	const TSNode Node,
	const TSNode Parent,
	const bool IsInCalculation,
	std::vector<TextEdit> &Edits
) {
	const bool IsCall = Src.Is(Node, Core::Role::CallExpr);
	// 語でも呼出でもないノードの終了
	if(!IsCall && !Src.Is(Node, Core::Role::UnitText)) return;
	const std::span<const ParsedChild> Children = Src.GetChildrenOf(Node);
	// 名前の無い呼出の終了
	if(IsCall && Children.empty()) return;
	// 前後が空白でない位置への空白の追加
	const auto Separate = [&Edits, &Src](const uint32_t Pos) -> void {
		if(
			Pos && Pos < Src.size() && !std::isspace(static_cast<unsigned char>(Src[Pos - 1])) &&
			!std::isspace(static_cast<unsigned char>(Src[Pos]))
		) TextEdit::Push(Pos, Pos, " ", Edits);
		// 終了
		return;
	};
	// 引用符・波括弧の前迄の語の終わりの取得
	const auto GetWordEnd = [&Src](const TSNode Word) -> uint32_t {
		const std::string_view Text = Src.GetView(Word);
		// 語の本文の終わりの位置の返戻
		return Src.GetStart(Word) + static_cast<uint32_t>(std::min(Text.find_first_of("\"'{}"), Text.size()));
	};
	// 計算の中の語と，関数の名前へ繋がった語の除算の記号の分離（引用符の無い URL の本文を除く）
	if(IsInCalculation && (IsCall || !Src.Is(Parent, Core::Role::CallArgs) || !Src.IsCssUrlArgs(Parent))) {
		const TSNode Word = IsCall ? Children.front().Node : Node;
		const uint32_t End = GetWordEnd(Word);
		for(uint32_t At = Src.GetStart(Word); At < End; ++At) {
			// 名前の途中のコメントの飛越
			if(!Src.compare(At, 2, "/*")) At = static_cast<uint32_t>(std::min<size_t>(Src.find("*/", At + 2), End)) + 1;
			else if(Src[At] == '/' && At && Src[At - 1] != '\\') {
				Separate(At);
				Separate(At + 1);
			}
		}
	}
	const std::string_view CondCallName = Src.GetReading().CondCallName;
	// 条件と値の対を並べる関数でないノードの終了
	if(!IsCall || CondCallName.empty() || Src.GetCallName(Node) != CondCallName) return;
	// 式の先頭の語が含む最初のコロンの分離
	const auto SplitColon = [&GetWordEnd, &Separate, &Src](TSNode Lead) -> bool {
		while(!Src.Is(Lead, Core::Role::UnitText)) {
			const std::span<const ParsedChild> Parts = Src.GetChildrenOf(Lead);
			// 語で始まらない式の返戻
			if(Parts.empty()) return false;
			const bool IsName = Src.Is(Lead, Core::Role::CallExpr);
			Lead = Parts.front().Node;
			if(IsName) break;
		}
		const size_t End = GetWordEnd(Lead);
		size_t Colon = Src.find(':', Src.GetStart(Lead) + 1);
		while(Colon < End && Src[Colon - 1] == '\\') Colon = Src.find(':', Colon + 1);
		// コロンを含まない語の返戻
		if(Colon >= End) return false;
		if(Colon + 1 < Src.size() && Src[Colon + 1] != ')') Separate(static_cast<uint32_t>(Colon + 1));
		// コロンを含む語の返戻
		return true;
	};
	// 括弧の中の最初の式の取得
	const auto GetFirstExpr = [&Src](const std::span<const ParsedChild> Parts) -> TSNode {
		const std::span<const ParsedChild>::iterator First = std::ranges::find_if(
			Parts,
			[&Src](const ParsedChild &Part) -> bool {
				// コメントでない名前付の子かの返戻
				return Part.IsNamed && !Src.Is(Part.Node, Core::Role::Comment);
			}
		);
		// 最初の式の返戻
		return First == Parts.end() ? TSNode{} : First->Node;
	};
	std::vector<std::pair<TSNode, bool>> Pending; // 条件の中のノードと，条件の関数の中に在るか
	for(const ParsedChild &Args : Children) {
		if(!Src.Is(Args.Node, Core::Role::CallArgs)) continue;
		bool IsClauseStart = false;
		for(const ParsedChild &Part : Src.GetChildrenOf(Args.Node)) {
			if(Src.Is(Part.Node, Core::Role::Comment)) continue;
			if(!Part.IsNamed) {
				const std::string_view Mark = Src.GetView(Part.Node);
				IsClauseStart = Mark == "(" || Mark == ";";
				continue;
			}
			// 条件の終わりのコロンを語に含む対と，対の先頭でない値を除く，条件の中の特性の名前のコロンの分離
			if(std::exchange(IsClauseStart, false) && !SplitColon(Part.Node)) Pending.emplace_back(Part.Node, false);
			while(!Pending.empty()) {
				const auto [Group, IsInCall] = Pending.back();
				Pending.pop_back();
				const bool IsGroupCall = Src.Is(Group, Core::Role::CallExpr);
				// 条件の関数の中の値・セレクターの関数と補間は，特性の条件でない
				if(IsInCall && IsGroupCall || Src.Is(Group, Core::Role::Interpolation)) continue;
				const std::span<const ParsedChild> Parts = Src.GetChildrenOf(Group);
				if(!Parts.empty() && Src.GetView(Parts.front().Node) == "(") {
					if(const TSNode First = GetFirstExpr(Parts); !ts_node_is_null(First)) SplitColon(First);
				}
				for(const ParsedChild &Child : Parts) if(Child.IsNamed) Pending.emplace_back(Child.Node, IsInCall || IsGroupCall);
			}
		}
	}
	// 終了
	return;
}

/**
 * 加減算・剰余の字の後の値の照会関数（間の空白・改行とコメントを飛ばす）
 * 間の空白の長さ L，間のコメント数 K，全体のコメント数 C に対し O(L + K + log(C + 1))
 * @param Src 解析済の入力
 * @param Sign 記号の位置
 * @return 記号の後の最初のコメント（無ければ `nullptr`）と，後に値が在るか
 */
std::pair<const ParsedTree::CommentSpan *, bool> ParseAdapter::GetSignedVal(const ParsedTree &Src, const uint32_t Sign) {
	const std::string_view Text = Src.GetCodeText();
	const std::vector<ParsedTree::CommentSpan> &Spans = Src.GetCommentSpans();
	const std::vector<ParsedTree::CommentSpan>::const_iterator First =
	std::ranges::lower_bound(Spans, Sign, {}, &ParsedTree::CommentSpan::Start);
	std::vector<ParsedTree::CommentSpan>::const_iterator Next = First;
	uint32_t Val = Sign + 1;
	// 空白とコメントの飛越
	while(Val < Text.size()) {
		if(std::isspace(static_cast<unsigned char>(Text[Val]))) ++Val;
		else if(Next != Spans.end() && Next->Start == Val) Val = Next++->End;
		else break;
	}
	// コメントと，値を始める字が在るかの返戻
	return {
		Next == First ? nullptr : &*First,
		Val < Text.size() && Core::SyntaxRules::CanStartVal(static_cast<unsigned char>(Text[Val]))
	};
}

/**
 * コメントに続く加減算・剰余の字の読みのエラーの修復関数
 * コメントは前の名前と数を終える為，語・単位と読まれた字の内，名前が続く `-` は其の先頭，CSS の数が続く `-` は其の符号，其の他は中置の記号である（CSS Syntax のトークン化，Dart Sass の `expression`）
 * 解析入力の記号の前へ空白を補って前の値から分け，中置の `%` と，SCSS の数が続く `-` は，後へも補う
 * 他の値へ密着した中置の `-` は，出力で前に空白の在る物（前のコメントの前に空白か補間が在る物）と，本文の無いコメントに接する物だけ，前置の記号・名前の先頭と読まれない様に後へも補う
 * 計算の中の `+`・`-` は両側に空白の無い限り中置の記号と読まれない為，`-` の後へは補わず，コメントの前に空白が在って数の続く `+` は符号と読ませる
 * コメントと記号の後の空白の長さ L，記号の後のコメント数 K，全体のコメント数 C，子の照会費用 Q に対し O(L + K + log(C + 1) + Q)
 * @param Src 解析済の入力
 * @param Node コメント
 * @param IsInCalculation 数式の関数の実引数の中か
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @throws std::bad_alloc 編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集の要素数上限を超える場合
 */
void ParseAdapter::CollectCommentedSign(
	const ParsedTree &Src,
	const TSNode Node,
	const bool IsInCalculation,
	std::vector<TextEdit> &Edits
) {
	const std::string_view Text = Src.GetCodeText();
	const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
	const std::string_view After = Text.substr(End);
	const bool IsBeforeNum = After.size() > 1 && (std::isdigit(static_cast<unsigned char>(After[1])) || After[1] == '.');
	const bool IsNumSign = IsInCalculation && IsBeforeNum && After.front() == '+'; // 計算の中の，数へ密着した `+` か
	// 読みを誤る字の続かないコメントの終了
	if(!IsNumSign && !After.starts_with('-') && !After.starts_with('%')) return;
	// 値の一部でない `-` と，後の値へ密着しない `%` の終了
	if(
		const TSNode Next = Src.GetNextSibling(Node);
		!IsNumSign && !(After.starts_with('-') && Src.Is(Next, Core::Role::PlainValWord)) &&
		!(After.starts_with('%') && ts_node_is_named(Next) && Src.GetEnd(Next) == End + 1)
	) return;
	const Core::SyntaxRules &Rules = Src.GetRules();
	const std::vector<ParsedTree::CommentSpan> &Spans = Src.GetCommentSpans();
	const uint32_t RunStart =
	Rules.SkipEscapeSpace(Text, std::ranges::lower_bound(Spans, Start, {}, &ParsedTree::CommentSpan::Start)->JointStart);
	const unsigned char Before = RunStart ? static_cast<unsigned char>(Text[RunStart - 1]) : ' '; // コメントの前の字
	// 前の値へ密着するコメントの後の `+` の終了
	if(IsNumSign && !std::isspace(Before)) return;
	// 出力で除く，本文の無いコメントかの判定
	const auto IsEmptyComment = [&Rules, Text](const uint32_t From, const uint32_t To) -> bool {
		const std::string_view Comment = Text.substr(From, To - From);
		// 本文の無い囲みかの返戻
		return Core::CommentRepository::IsEmptyBlock(Core::CommentRepository::NotationOf(Rules.Notation, Comment, !From), Comment);
	};
	const std::pair<const ParsedTree::CommentSpan *, bool> Val = GetSignedVal(Src, End);
	// 後に値の無い記号の終了
	if(!Val.second) return;
	// 補わなければ，出力で `-` の後だけが値へ密着するか
	const bool DoesLeadVal = std::isspace(Before) || Before == '}' || IsEmptyComment(Start, End) ||
	Val.first && IsEmptyComment(Val.first->Start, Val.first->End);
	TextEdit::Push(End, End, " ", Edits);
	// 値へ密着した中置の記号の後への追加
	if(
		!std::isspace(static_cast<unsigned char>(After[1])) && (
			After.front() == '%' || After.front() == '-' && !IsInCalculation &&
			(IsBeforeNum ? Rules.DoesSpaceSetSignReading : DoesLeadVal && !Core::SyntaxRules::IsSignedName(After))
		)
	) TextEdit::Push(End + 1, End + 1, " ", Edits);
	// 終了
	return;
}

/**
 * CSS / SCSS のコメント境界と，区切を含む語の修復関数
 * 処理系はコメントの前後の空白を子孫結合子と読み（Sass は字の儘渡す値と条件の外のセレクターの中のコメント其の物も空白と読む），パーサーはコメントに密着した後のセレクターを前のセレクターへ繋げる為，コメントの後へ空白を補う
 * 値の名前と `(` は密着する時だけ関数の呼出で，パーサーはコメントを挟む物も関数と読む為，同じく空白を補って名前と括弧の値へ分ける
 * 評価しない値では，コメントはトークンの境界で，後の `+`・`-` は後の値の一部だが，パーサーは前の値へ密着した物と読む為，同じく空白を補う（CSS Syntax のトークン化）
 * 後に値の無い `-` は，空白の後では右の値の欠けた減算と読まれる為，密着した儘の語と読ませる
 * ノード数 N，名前と引数・コメントの総長 B，コメント数 C，子の照会費用 Q に対し O(N + B + C log(C + 1) + Q)
 * @param Src 解析済のソース
 * @throws FormatLimitExceeded 未反映の編集の解析が時間の上限を超えた場合
 * @throws std::length_error 未反映の編集のテキストがパーサーの位置の範囲を超えた場合
 * @throws std::bad_alloc 祖先の事実又は編集を確保出来ない場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 */
void ParseAdapter::RepairCssReading(ParsedTree &Src) {
	// 文法の読違の対応の取得
	const ReadingRules &Reading = Src.GetReading();
	// コメント境界の修復を持たない文法の終了
	if(!Reading.CanMisreadSelectorCommentBoundary) return;
	// セレクターの編集列と祖先の文脈の準備
	std::vector<TextEdit> Edits;
	std::vector<bool> SelectorContexts = {false}, ValContexts = {false};
	std::vector<ParsedTree::SpacedInfixReach> Reaches(1);
	std::vector<TSNode> HeadPrevs; // 祖先毎の，訪問済の最後のコメントでない子（無ければ空のノード）
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 祖先のセレクター文脈の復帰
			SelectorContexts.resize(Ancestors.size());
			ValContexts.resize(Ancestors.size());
			const TSNode Parent = Ancestors.back();
			// 本体の祖先で打ち切り，其の内側で最初のセレクターと，Sass が字の儘渡す値と条件を認める
			const bool IsInBody = Src.Is(Parent, Core::Role::ScopeBody);
			const bool IsInSelectors = !IsInBody && (Src.Is(Parent, Core::Role::SelectorList) || SelectorContexts.back());
			const bool IsInVal = !IsInBody && (Src.Is(Parent, Core::Role::SpacedValue) || ValContexts.back());
			SelectorContexts.push_back(IsInSelectors);
			ValContexts.push_back(IsInVal);
			// 計算の範囲の継承と，トークンの区切を含む語の分離
			Reaches.resize(Ancestors.size());
			CollectJoinedWords(Src, Node, Parent, Reaches.back().IsInScope, Edits);
			Reaches.push_back(Src.GetSpacedInfixReach(Node, Reaches.back()));
			HeadPrevs.resize(Ancestors.size());
			if(!Src.Is(Node, Core::Role::Comment)) {
				HeadPrevs.back() = Node;
				// コメントでないノードの子を辿る事の返戻
				return true;
			}
			const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
			const bool IsSplitCall = Src.Is(Parent, Core::Role::CallExpr) && End < Src.size() && Src[End] == '('; // 値の名前と括弧を分けるコメントか
			// 空白と読む境界のコメントに密着した後のセレクター・値と，関数の実引数と誤読した括弧の前への空白の追加
			if(
				const bool IsSpaceBefore =
				Start && std::isspace(static_cast<unsigned char>(Src[Src.GetRules().SkipEscapeSpace(Src.GetCodeText(), Start) - 1])),
				IsGluedAfter = End < Src.size() && !std::isspace(static_cast<unsigned char>(Src[End])) && Src[End] != ',' && Src[End] != '{';
				IsSplitCall || IsGluedAfter && (
					IsInSelectors ?
					(IsSpaceBefore || Reading.CanSelectorCommentActAsSpace && !IsInVal) && !Src.IsAfterSelectorMark(HeadPrevs.back(), Parent) :
					Reaches.back().IsInRawVal && !IsCloseBracketChar(static_cast<unsigned char>(Src[End])) && Src[End] != ';' &&
					(Src[End] != '-' || GetSignedVal(Src, End).second) && !Src.Is(Src.GetNextSibling(Node), Core::Role::Comment)
				)
			) TextEdit::Push(End, End, " ", Edits);
			// 誤読した記号の分離（呼出の名前の中の物は，呼出の外の計算の範囲に従う）
			else if(!Reaches.back().IsInRawVal) {
				const size_t Depth = Ancestors.size();
				const bool IsInCallName =
				Depth > 2 && Src.Is(Ancestors[Depth - 2], Core::Role::CallExpr) && !Src.Is(Parent, Core::Role::CallArgs);
				CollectCommentedSign(Src, Node, Reaches[Depth - (IsInCallName ? 3 : 1)].IsInScope, Edits);
			}
			// コメントの中へ降りない事の返戻
			return false;
		}
	);
	TextEdit::Apply(Src, Edits);
	// 終了
	return;
}

/**
 * Swift のパーサーの読違の補正関数
 * ソース長 N，ノード数 V，見出式の照会と編集の適用の費用 Q に対し O(N + V + Q)
 * @param Src ソースコード
 * @throws std::bad_alloc 編集・解析又は照会のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード・位置又は作業表の添字が範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairSwiftMisreads(ParsedTree &Src) {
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
			// 後続クロージャー又は呼出接尾辞に依る誤読終端の検出
			if(
				!ts_node_is_null(Parent) && Src.Is(Parent, Core::Role::Error) && Src.GetEnd(Child) == Src.GetEnd(Parent) &&
				Src.Is(GetNextNamedSibling(ParentNext > 1 ? Ancestors[ParentNext - 2] : TSNode{}, Parent), Core::Role::LambdaLiteral)
			) MisreadEnd = Src.GetEnd(Parent);
			else if(
				const TSNode Follower = GetNextNamedSibling(Parent, Child);
				!ts_node_is_null(Follower) && Src.Is(Follower, Core::Role::Error) && Src[Src.GetStart(Follower)] == '{' &&
				Src.find_first_not_of(" \t", Src.GetEnd(Child)) == Src.GetStart(Follower)
			) MisreadEnd = Src.GetEnd(Child);
			// 呼出の先頭側に連なる祖先から後続クロージャーを探索
			else while(!ts_node_is_null(Parent) && ts_node_eq(ts_node_child(Parent, 0), Child)) {
				if(
					const TSNode Suffix = ts_node_child(Parent, ts_node_child_count(Parent) - 1);
					Src.Is(Parent, Core::Role::CallExpr) && Src.Is(Suffix, Core::Role::CallSuffix)
				) {
					// 実引数の並びは見出の呼出に含め，後続のクロージャーから本体とする
					uint32_t End = Src.GetEnd(Child);
					ForEachChild(
						Suffix,
						[&](const TSNode Part) -> bool {
							if(Src.Is(Part, Core::Role::LambdaLiteral)) {
								MisreadEnd = End;
								// 本体の始まりで走査を終える事の返戻
								return false;
							}
							if(!Src.Is(Part, Core::Role::Comment)) End = Src.GetEnd(Part);
							// 走査を続ける事の返戻
							return true;
						}
					);
				}
				Child = Parent;
				Parent = --ParentNext ? Ancestors[ParentNext - 1] : TSNode{};
			}
		}
		// 見出部の式候補走査
		TSNode Prev = {}, Last = {};
		ForEachChild(
			Node,
			[&](const TSNode Child) -> bool {
				// 本体に達した所で走査を打ち切る事の返戻
				if(IsNamedNode(Child) ? Src.Is(Child, Core::Role::Else) : Src.Is(Child, Core::Role::OpeningBraceToken)) return false;
				// 見出の構文に含まれないトークンを飛ばす事の返戻
				if(ts_node_is_extra(Child)) return true;
				// 見出語の後に続く式の抽出（`case` の後の式も，束縛のパターンと異なり本体と紛れる）
				if(
					const TSNode Expr = Src.Is(Child, Core::Role::WhereClauseNode) ?
					ts_node_named_child(Child, 1) :
					ts_node_is_named(Child) && !ts_node_is_null(Prev) && !ts_node_is_named(Prev) && (
						Src.Is(Prev, Core::Role::HeaderExprLead) ||
						Src.GetProfile().IsSpelling(Src.GetView(Prev), Core::Word::Case) && !Src.Is(Child, Core::Role::Pattern)
					) ? Child : TSNode{};
					!ts_node_is_null(Expr)
				) {
					if(!ts_node_is_null(Last) && IsExposed(Last)) Wrap(Src.GetStart(Last), GetCodeEnd(Src, Last));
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
		else if(!ts_node_is_null(Last) && IsExposed(Last)) Wrap(Src.GetStart(Last), GetCodeEnd(Src, Last));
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
	// 見出式の補正の一括適用
	TextEdit::Apply(Src, Edits);
	// 終了
	return;
}

/**
 * 論理行を越えた前処理の見出の終端の取得関数
 * 準備時の論理トークン走査で確定した範囲を共有し，コメント・リテラル内の改行で終端を作らない
 * 条件分岐の本体は調べず，見出のフィールドだけを修復前の位置で照合する
 * 見出又は分岐の閉じが論理行の途中で終わり，残りを別の構文と読んだ行と，行の途中の `#` から読んだディレクティブを含む行は，１論理行を成す指示の誤読とし，行の全体を保護する範囲へ加える（整形仕様 5.3，5.4）
 * 見出数 P，本文長 B と位置の逆変換の費用 Q に対し O(P(log(P + 1) + Q) + B + 1)（親子表が未収集なら，ノード数 N に対し O(N) を加える）
 * @param Input 前処理の見出の範囲を持つ読取済の入力（読み違えた見出と論理行を，保護する位置と範囲へ加える）
 * @return 見出が確定済の論理行を越えた場合の最初の終端の修復前の位置，其の他は無
 * @throws std::bad_alloc ノードの走査のメモリーを確保出来ない場合
 * @throws std::length_error 走査列の要素数が上限を超える場合
 * @throws std::out_of_range ノード又は範囲の識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<uint32_t> ParseAdapter::GetMisreadDirectiveEnd(ParseInput &Input) {
	const ParsedTree &Src = *Input.Src;
	const std::string_view Text = Src.GetCodeText();
	const char Mark = static_cast<char>(Src.GetRules().SpaceableDirectiveMark);
	// 前処理の指示の記号が無いソースの返戻
	if(!Mark || Text.find(Mark) == std::string_view::npos) return std::nullopt;
	std::optional<uint32_t> LostAt;
	// 位置を含む物理行の最初の字の位置の取得
	const auto LineHeadOf = [Text](const uint32_t Pos) -> uint32_t {
		const size_t Break = Pos ? Text.rfind('\n', Pos - 1) : std::string_view::npos;
		// 行頭の水平空白の後の位置の返戻
		return static_cast<uint32_t>(Text.find_first_not_of(" \t\f\v", Break == std::string_view::npos ? 0 : Break + 1));
	};
	// 指示の論理行の修復前の終わりの取得（準備で前処理を走査しない文法では物理行の終わり，論理行の始まりでなければ無）
	const auto GetLineEnd = [&](const uint32_t Start) -> std::optional<uint32_t> {
		if(!Src.GetReading().HasPreprocMacros) {
			// 行の最初の記号で始まる物理行の終わりの返戻
			return LineHeadOf(Start) == Start ?
			std::optional<uint32_t>(Src.OffsetInInput(static_cast<uint32_t>(std::min(Text.find('\n', Start), Text.size())), true)) :
			std::nullopt;
		}
		const uint32_t Origin = Src.OffsetInInput(Start);
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Line =
		std::ranges::lower_bound(std::as_const(Input.DirectiveLines), Origin, {}, &std::pair<uint32_t, uint32_t>::first);
		// 準備時に指示と読んだ論理行の終わりの返戻
		return Line != Input.DirectiveLines.end() && Line->first == Origin ? std::optional<uint32_t>(Line->second) : std::nullopt;
	};
	// 位置から論理行の修復前の終わり迄に，コメントと空白以外の字が在るかの判定
	const auto HasCode = [&Src, Text](size_t From, const uint32_t End) -> bool {
		const std::string_view Opener = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
		const std::string_view Closer = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
		const std::string_view LineOpener = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
		while((From = Text.find_first_not_of(" \t\r\n", From)) < Text.size() && Src.OffsetInInput(static_cast<uint32_t>(From)) < End) {
			// 行コメントの後にコードが無い事の返戻
			if(!Text.compare(From, LineOpener.size(), LineOpener)) return false;
			// コードの字の返戻
			if(Text.compare(From, Opener.size(), Opener)) return true;
			const size_t Close = Text.find(Closer, From + Opener.size());
			// 閉じの無いコメントの後にコードが無い事の返戻
			if(Close == std::string_view::npos) return false;
			From = Close + Closer.size();
		}
		// コードの字が無い事の返戻
		return false;
	};
	// 行の始まりから修復前の終わり迄の，保護する範囲への追加
	const auto AddLine = [&Input, &Src](const uint32_t Begin, const uint32_t End) -> void {
		// 行の範囲の格納
		Input.UnreadableOffsets.push_back(Src.OffsetInInput(Begin));
		Input.UnreadableSpans.push_back({Input.UnreadableOffsets.back(), End});
		// 終了
		return;
	};
	// 前処理の見出の欠落位置の収集
	const auto Visit = [&](const TSNode Node) -> void {
		const uint32_t Start = Src.GetStart(Node), Count = ts_node_child_count(Node);
		// 指示の記号で始まらない前処理の部品と，準備がマーカーへ置き換えたリンケージ指定（入力ではコードで，指示の論理行の範囲を持たない）の終了
		if(!Count || Start >= Text.size() || Text[Start] != Mark || IsLinkageGuard(Src, Node)) return;
		const std::optional<uint32_t> End = GetLineEnd(Start);
		if(!End) {
			// 行の途中の記号で始まる指示は，其の行の最初のトークンから行の終わり迄を１つの範囲とする
			if(const uint32_t Head = LineHeadOf(Start); Head < Start) {
				AddLine(Head, Src.OffsetInInput(static_cast<uint32_t>(std::min(Text.find('\n', Start), Text.size())), true));
			}
			// 論理行を成さない指示の終了
			return;
		}
		// 指示の部品の終わり（本体を持つ分岐は，名前と見出のフィールドと行の残りの終わり）
		// 文法が別名を付けた子の中のフィールドも照会に現れる為，指示の直接の子だけを部品とする
		const bool IsBranch = Src.Is(Node, Core::Role::PreprocBranch);
		uint32_t HeaderEnd = Src.GetEnd(IsBranch ? ts_node_child(Node, 0) : Node);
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
		) if(
			const TSNode Header = Src.GetFieldChild(Node, Field);
			!ts_node_is_null(Header) && ts_node_eq(Src.GetParentOf(Header), Node)
		) {
			HeaderEnd = std::max(HeaderEnd, Src.GetEnd(Header));
			if(Src.OffsetInInput(Src.GetEnd(Header), true) <= *End) continue;
			if(!LostAt || *End < *LostAt) LostAt = *End;
			Input.UnreadableOffsets.push_back(Src.OffsetInInput(Start));
			break;
		}
		// 本体の前に読んだ，行の残りのトークンの列も見出に属する
		if(IsBranch) for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
			if(Src.OffsetInInput(Child.GetStart()) >= *End) break;
			if(Src.Is(Child.Node, Core::Role::MacroBody)) HeaderEnd = std::max(HeaderEnd, Child.End);
		}
		if(HasCode(HeaderEnd, *End)) AddLine(Start, *End);
		// 分岐を閉じる指示の行の残り
		if(!IsBranch) return;
		const TSNode Close = ts_node_child(Node, Count - 1);
		const uint32_t CloseStart = Src.GetStart(Close);
		// 閉じの指示を持たない分岐の終了
		if(Count < 2 || Src.IsMissing(Close) || ts_node_is_named(Close) || CloseStart >= Text.size() || Text[CloseStart] != Mark) {
			return;
		}
		if(const std::optional<uint32_t> CloseEnd = GetLineEnd(CloseStart); CloseEnd && HasCode(Src.GetEnd(Close), *CloseEnd)) {
			AddLine(CloseStart, *CloseEnd);
		}
		// 終了
		return;
	};
	// 後の修復も読む親子表を先に作り，其の走査が選んだ見出だけを照合する（木を別に辿らない）
	Src.RecordNodeRelations();
	for(const uint32_t Relation : Src.Syntax.Relations->DirectiveParts) Visit(Src.GetNodeAt(Relation).Node);
	// 最初の読違の位置の返戻
	return LostAt;
}

/**
 * 幅指定の前の名前を型へ，又は初期化子を幅の定数式へ取り込むメンバー宣言の読違の修復関数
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
	std::unordered_map<uint32_t, std::string> Names;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// メンバーの幅を包む種別をエラー回復が落とした場合も，同じ構造の候補とする
			const bool IsBrokenClause = Src.Is(Node, Core::Role::Error) && Src.Is(Src.GetParentOf(Node), Core::Role::FieldDef);
			// 幅を指定しない構文の子へ降りる事の返戻
			if(Src.GetSymbol(Node) != Clause && !IsBrokenClause) return true;
			TSNode Width{}, Colon{};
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
			// 幅指定の直前で符号・長さの指定へ取り込まれた，型の予約語でない名前を宣言子として読む
			if(Src.Is(Name, Core::Role::SizedTypeSpecifier)) {
				const TSNode Base = Src.GetFieldChild(Name, Core::ChildRole::Type);
				Src.CollectMacroStates();
				// 基底型の予約語と，置換前の綴りで宣言子と確定出来ないマクロの返戻
				if(
					!Src.Is(Base, Core::Role::PrimitiveType) || Src.GetProfile().IsReservedTypeWord(Src.GetView(Base)) ||
					Src.HasMacroBinding(Src.GetView(Base), Src.GetStart(Base)) && !Src.IsFunctionMacro(Src.GetView(Base), Src.GetStart(Base))
				) return true;
				Names.emplace(Src.GetStart(Base), Src.GetView(Base));
				TextEdit::Push(Src.GetStart(Base), Src.GetEnd(Base), "x", Edits);
			// 無名の幅指定は初期化子を持たず，配列の宣言子へ読み替えない事の返戻
			} else if(ts_node_is_null(Name) || Src.IsMissing(Name) || !Src.Is(Name, Core::Role::FieldName)) return true;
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
		if(const std::unordered_map<uint32_t, std::string>::iterator Hit = Names.find(Edit.Start); Hit != Names.end()) {
			Added.push_back({Edit.NewStart, Edit.NewEnd, std::move(Hit->second), false, true});
		} else Added.push_back({Edit.NewStart, Edit.NewEnd, Edit.Start == Edit.End ? "" : ":"});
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
 * 試行で確かめた編集の適用と，試行の木の引継の関数
 * 確かめた木を其の儘使い，同じ本文を再び解析しない
 * 編集の適用と，既存の木の控えの破棄の費用 Q，既存の復元データ数 R，今回の復元データ数 A に対し O(Q + R + A)
 * @param Src 編集を適用する解析結果
 * @param Trial 同じ編集を適用した本文の試行（木の所有権を移す）
 * @param Edits 適用する編集（１つ以上）
 * @param Added 適用後の位置で始まりの順に並べた復元データ
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParseAdapter::AdoptTrial(
	ParsedTree &Src,
	ParsedTree &Trial,
	std::vector<TextEdit> &&Edits,
	std::vector<LexemeRestoration> &&Added
) {
	TextEdit::Apply(Src, Edits);
	Src.ReplaceTree(Trial.Syntax.Tree.release());
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

// 解析用の綴りへ読み替える前の本文と控え
struct ParseAdapter::EditSnapshot {
	size_t BatchCount; // 編集の組の数
	std::string Text; // 本文
	std::vector<uint32_t> Breaks; // 解析用の区切
	std::vector<std::pair<uint32_t, uint32_t>> Groups; // 解析用の囲み
	std::vector<std::pair<uint32_t, uint32_t>> Chains; // 逐語で保つ演算子の連鎖
	std::vector<LexemeRestoration> Restorations; // 復元データ
	std::vector<EscapedComment> Escaped; // 退避したコメント

	/**
	 * 保存した後の１組の編集を取り消す関数
	 * 本文長 B，控えの要素数 R，編集数 E に対し O(B + R + E)
	 * @param Src 保存の後に１組の編集を適用した解析用の本文（保存した状態へ戻す）
	 * @throws std::bad_alloc 本文又は控えを確保出来ない場合
	 * @throws std::length_error 本文又は控えの要素数上限を超える場合
	 */
	void Restore(ParsedTree &Src) const {
		std::vector<AppliedEdit> Inverse;
		Inverse.reserve(Src.EditBatches.back().size());
		for(const AppliedEdit &Edit : Src.EditBatches.back()) Inverse.push_back({Edit.NewStart, Edit.NewEnd, Edit.Start, Edit.End});
		Src.AssignEdited(
			std::string(Text),
			std::vector<uint32_t>(Breaks),
			std::vector<std::pair<uint32_t, uint32_t>>(Groups),
			std::vector<LexemeRestoration>(Restorations),
			std::move(Inverse)
		);
		Src.EditBatches.resize(BatchCount);
		Src.EscapedComments = Escaped;
		Src.ProtectedOperatorChains = Chains;
		// 終了
		return;
	}

	/**
	 * 本文と控えの保存
	 * 本文長 B，控えの要素数 R に対し O(B + R)
	 * @param Src 読み替える前の解析用の本文
	 * @throws std::bad_alloc 控えを確保出来ない場合
	 */
	explicit EditSnapshot(const ParsedTree &Src) : BatchCount(Src.EditBatches.size()),
	Text(Src),
	Breaks(Src.InsertedBreaks),
	Groups(Src.SyntheticGroups),
	Chains(Src.ProtectedOperatorChains),
	Restorations(Src.LexemeRestorations),
	Escaped(Src.EscapedComments) {}
};

// 構文木の葉を原文順に読み，宣言の構文が要る名前を後ろから取って，残る名前を未展開のマクロの呼出と読む読取の状態
struct ParseAdapter::DeclarationReader {
	enum class TokenKind : uint8_t {
		Name, // 名前
		Type, // 型を決める語
		Head, // クラス・名前空間等の種別の語
		Word, // 其の他の語
		Pointer, // ポインター・参照の演算子
		Scope, // 有効範囲の区切
		Tilde, // デストラクターの記号
		Operator, // 演算子の関数の名前の語
		Angle, // 山括弧で囲む範囲
		Less, // 山括弧の開き
		Literal, // 文字列のリテラル
		Open, // 丸括弧の開き
		Index, // 添字の開き
		Attribute, // 標準の属性の開き
		Close, // 括弧の閉じ
		Comma, // 区切
		Colon, // コロン
		Assign, // 初期値の記号
		Arrow, // 後置の戻値型の記号
		Body, // 波括弧で囲む範囲
		End, // 文の終端
		Other // 宣言の名前の並びに現れないトークン
	}; // 葉から読むトークンの種別

	enum class ScopeKind : uint8_t {Decl, Class, Enum, Block, Opaque}; // 波括弧の中の読み（関数の外の宣言，メンバー，列挙子，文，宣言を読まない式）
	enum class FunctionFit : uint8_t {None, Possible, Empty, Certain, Qualified}; // 丸括弧を伴う名前を関数の宣言子と読む優先順位（仮引数と読めない，名前だけの並び，空の並び，宣言と確定する並び，マクロに為り得ない名前）
	enum class Expansion : uint8_t {Other, Cond, Empty, Loop, Terminated}; // 置換列の構文 // 其の他 // 条件分岐を含む見出 // 空 // ループの見出 // 終端付の項目

	// 宣言のトークン
	struct Token {
		TokenKind Kind; // 種別
		uint32_t Start; // 本文の始まり
		uint32_t End; // 本文の終わり
		uint32_t Match = 0; // 対の括弧の番号（無ければ０）
	};

	// 名前・語・括弧の単位
	struct Unit {
		TokenKind Kind; // 単位の種別（要る名前として取った物は語）
		uint32_t First; // 最初のトークンの番号
		uint32_t Last; // 最後のトークンの番号
		uint32_t Params = 0; // 名前に続く丸括弧の開きの番号（無ければ０）
		bool IsQualified = false; // 修飾・型引数・演算子を持つか，コンストラクターか，非マクロの事実を持つ型の名前の候補であり，マクロの名前に為り得ないか
		bool IsTypeless = false; // 型を前に置かない関数（コンストラクター，デストラクター，変換の演算子）の名前か
		bool IsMacro = false; // 使用位置の入力の定義で置き換わるか，他の仮引数にも在り，仮引数の名前に為り得ないか
	};

	// 読取中の宣言子の並び又は仮引数の並び
	struct Sequence {
		uint32_t Idx; // 次に読む宣言子の最初のトークンの番号（最後の宣言子の後は，範囲の終わりより大きい）
		uint32_t End; // 範囲の終わりの番号
		size_t ValCount; // 並びの前で見える変数の数
		std::vector<std::string_view> Shared{}; // 仮引数の名前に為り得ない名前（綴りの順）
		std::vector<uint32_t> Params{}; // 読取中の宣言子の，未だ読んで居ない仮引数の丸括弧の開きの番号（原文の逆順）
		std::vector<Unit> Group{}; // 仮引数の後に残りを読む，括弧で囲む宣言子を含む並び（無ければ空）
		bool IsNext = false; // 読取中の宣言子が２つ目以降か
	};

	// 未展開のマクロの呼出と読む範囲（列挙子の値の記号の挿入は幅０）
	struct Macro {
		uint32_t Start; // 原文の始まり
		uint32_t End; // 原文の終わり
		uint32_t NameEnd; // 名前の終わり
		size_t Owner; // 属する宣言の番号
		std::string_view Reading; // 解析用の綴り
		std::string_view Head{}; // 後の文を本体として従える項目の前に補う制御の語（本体を従えなければ空）
		bool IsSettledEnd = false; // 使用位置で確定した置換列が終端で終わる項目か
		bool IsSplitEnd = false; // 独立した宣言と後の宣言の指定子の両方に読める項目か
		std::vector<uint32_t> Declarators{}; // 実引数の型名に続く宣言子の始まり
	};

	// エラーの無い宣言・式の文の先頭の，マクロの項目とも読める名前又は呼出
	struct LineItem {
		uint32_t Start; // 原文の始まり
		uint32_t End; // 原文の終わり
		uint32_t NameEnd; // 名前の終わり
		uint32_t StmtEnd; // 宣言・式の文の終わり
		bool IsSplit = false; // 後の宣言の一部とも読めるか
		bool IsHead; // 後の `else` に依り，条件分岐の見出と確定するか
	};

	// 読取中の宣言
	struct Declaration {
		std::vector<Token> Tokens{}; // 原文順のトークン
		std::vector<uint32_t> Opens{}; // 閉じて居ない括弧の開きの番号
		std::optional<ScopeKind> HeadBody{}; // 種別の語で始まる見出の本体の読み（見出を読んで居なければ無）
		uint32_t StmtStart = 0; // 制御の見出を除いた文の先頭の番号
		uint32_t NameCount = 0; // 括弧の外の名前と型の数
		uint32_t Questions = 0; // 括弧の外でコロンを待つ条件演算子の数
		uint32_t MissingEnd = 0; // 終端を欠く構文の，最後のコードの終わり（無ければ０）
		bool HasError = false; // エラーの在る宣言か
		bool HasBrokenDirective = false; // 直前のディレクティブにエラーが在り，宣言の始まりが定まらないか
		bool HasOnlyWords = true; // 語だけの並びか
		bool HasParen = false; // 括弧の外に丸括弧が在るか
		bool HasAssign = false; // 括弧の外に初期値の記号が在るか
		bool HasMemberInits = false; // 関数の宣言子の後に，メンバーの初期化子の並びが在るか
		bool IsTypedef = false; // 型の別名の宣言か
		std::optional<uint32_t> Body{}; // 見出の後の本体の開きの位置（本体を持たなければ無）
		bool HasFalseHead = false; // 元の文法が途中迄を旧式の定義の見出と読み，後の宣言が其の仮引数を宣言しないか
		bool IsUncertain = false; // 終端を忘れた２つの宣言とも読めるか
	};

	// 開いた波括弧の中の状態
	struct Scope {
		ScopeKind Kind; // 中の読み
		uint32_t Start = 0; // 波括弧の開きの位置
		std::string_view Name{}; // メンバーの並びを持つ型の名前
		size_t ValCount = 0; // 波括弧の外で宣言した変数の数
		bool IsInit = false; // 宣言子の後の初期値の波括弧か
		std::optional<size_t> Suffixed{}; // 旧式の定義の見出に為り得る（実引数を伴う名前又は関数の宣言子の後をマクロと読んだ）最後の宣言の番号（次の本体迄）
		Declaration Current{}; // 読取中の宣言
		std::optional<size_t> BodyItem{}; // 直前に終えた，波括弧の本体を従えるマクロの項目の番号（無ければ無）
	};

	// 解析用の綴り（元の文法が其の位置で受理する属性・指定子）
	static constexpr std::string_view Specifier = "__declspec(x)"; // 指定子の並び（宣言子の後に受理されず，前の宣言へ結合しない）
	static constexpr std::string_view Attribute = "__attribute__((x))"; // クラス等の見出・関数の宣言子の後
	static constexpr std::string_view Qualifier = "alignas(x)"; // 型の別名の指定子の並び・ポインターの演算子の後
	static constexpr std::string_view Suffix = "[[x]]"; // 変数の宣言子，括弧で囲む宣言子と，型の別名の関数の宣言子の後
	static constexpr std::string_view Convention = "__cdecl"; // 括弧の中のポインターの前・２つ目以降の宣言子の前
	static constexpr std::string_view Val = "(x)"; // 列挙子の値の記号の後
	static constexpr std::string_view Prefix = "!"; // メンバー参照の前のマクロ（式を１つの文として読む為の前置演算子）
	static constexpr std::string_view Item = "x"; // 終端の無いマクロの項目（綴りの儘読めれば，後へ終端だけを補う）
	static constexpr std::string_view Empty = "/*x*/"; // 文の境界を作らない空の置換列
	static constexpr std::string_view Label = "public"; // メンバーの並びのラベル
	static constexpr std::string_view Return = "return"; // 返戻の語へ置き換わる名前
	static constexpr std::string_view LoopHead = "while"; // 本体を従えるマクロの項目の前（項目を囲む括弧と共に補い，投影で除く）
	static constexpr std::string_view CondHead = "if"; // 条件分岐の見出を含むと確定した，本体を従えるマクロの項目の前（偽枝も取る）
	const ParsedTree &Src; // 解析済のソース
	std::function<bool(uint32_t, uint32_t, bool)> HasFact; // 範囲の名前が非マクロの事実を持つか（真を渡せば，型と確定した名前だけ）
	std::vector<uint32_t> KnownStarts{}; // 読直すマクロで始まる文の開始位置（原文順）
	size_t NextKnown = 0; // 次に照合するマクロの使用の番号
	std::span<const std::pair<uint32_t, uint32_t>> Defs; // 関数の宣言子を確認出来ない定義の範囲（原文順）
	std::vector<Scope> Scopes{{ScopeKind::Decl}}; // 外側からの波括弧の状態
	std::vector<Macro> Macros{}; // 宣言毎に纏めたマクロの呼出
	std::unordered_map<const ParsedTree::MacroBody *, Expansion> Expansions{}; // 定義毎の置換列の構文
	std::vector<std::vector<std::pair<uint32_t, uint32_t>>> Readings{}; // マクロの呼出を読んだ宣言の，波括弧の中を除く範囲
	std::vector<size_t> Uncertain{}; // 終端を忘れた２つの宣言とも読める為に，構造だけを確定して保護する宣言の番号
	std::vector<std::string_view> Vals{}; // マクロの呼出を読んだ宣言の，読取中の位置から見える変数の名前（原文順）
	std::pair<uint32_t, uint32_t> ValFreeRange{}; // 現在の宣言で値の名前が無いと確認した括弧の組
	size_t SoundBegin = 0; // エラーの無い宣言・式の文から読んだ項目の番号の始まり
	size_t NextDef = 0; // 次に照合する定義の番号
	uint32_t ErrorEnd = 0; // 訪問したエラーと，関数の宣言子を確認出来ない定義の終わりの最大
	uint32_t DirectiveEnd = 0; // 訪問した前処理のディレクティブの論理行の改行の後

	/**
	 * 本体を従えるマクロの項目の前に補う語の取得関数
	 * O(1)
	 * @param Kind 使用位置で確定した置換列の構文
	 * @return 制御の語（見出でなければ空）
	 */
	static constexpr std::string_view GetHead(const Expansion Kind) {
		// 見出の種別に対応する語の返戻
		return Kind == Expansion::Cond ? CondHead : Kind == Expansion::Loop ? LoopHead : std::string_view();
	}

	/**
	 * 解析用の綴りの全体を１つの構文と読んだかの判定関数
	 * 投影は，綴りの範囲と一致する構文を元の語へ戻す為，別々の構文に分れた綴りは元の語へ戻せない
	 * 木の深さ D に対し O(D)
	 * @param Src 綴りを適用した解析済のソース
	 * @param Start 綴りの始まり
	 * @param End 綴りの終わり
	 * @return 範囲の一致する構文が在れば `true`
	 */
	static bool IsReadAsOne(const ParsedTree &Src, const uint32_t Start, const uint32_t End) {
		const TSNode Node = ts_node_descendant_for_byte_range(Src.GetRoot(), Start, End);
		// 範囲を含む最小の構文が綴りと一致するかの返戻
		return !ts_node_is_null(Node) && Src.GetStart(Node) == Start && Src.GetEnd(Node) == End;
	}

	/**
	 * 名前の記号の葉かの判定関数
	 * O(1)
	 * @param Src 解析済のソース
	 * @param Node 葉
	 * @return 識別子，ラベル，又は型・メンバー・名前空間の名前なら `true`
	 */
	static bool IsName(const ParsedTree &Src, const TSNode Node) {
		// 名前の記号の葉かの返戻
		return Src.Is(Node, Core::Role::NameToken) || Src.Is(Node, Core::Role::TypeName) || Src.Is(Node, Core::Role::NamespaceName);
	}

	/**
	 * 其れだけで完結するマクロの呼出とも読める，単独の行に在る宣言の先頭の名前かの判定関数
	 * コメントの総数 C，次のコード迄の長さ G と，展開の性質の照会の費用 Q に対し平均 O(G + log(C + 1) + Q)
	 * @param Src 解析済のソース
	 * @param Declaration 名前を含む宣言
	 * @param Name 判定する名前（無ければ空のノード）
	 * @return 宣言の続きが次の行から始まれば `true`
	 */
	static bool IsBeforeLine(const ParsedTree &Src, const TSNode Declaration, const TSNode Name) {
		// 宣言の先頭でない名前と，後の宣言の一部と確定する名前の返戻
		if(
			ts_node_is_null(Name) || Src.GetStart(Name) != Src.GetStart(Declaration) ||
			Src.IsStmtPart(Src.GetView(Name), Src.GetStart(Name))
		) return false;
		const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Src.FindRecordedNode(Name)->Relation);
		// 宣言の続きが次の行から始まるかの返戻
		return Next && Src.FindLineBreak(Src.GetEnd(Name), Next->GetStart());
	}

	/**
	 * マクロの項目とも読める，宣言の先頭の名前又は呼出の取得関数
	 * 初期値を伴う宣言子（代入又は呼出の形）か，仮引数の全てが実引数とも読める関数の宣言子（呼出の形）が，次の行から続く物に限る
	 * 仮引数に為り得ない実引数は，文法が仮引数の並びの中のエラーとして読む
	 * コメントの総数 C，仮引数の数 P と，次のコード迄の長さ G に対し平均 O(P + G + log(C + 1))
	 * @param Src 直接子を記録済のソース
	 * @param Declaration 宣言
	 * @return 名前又は呼出（該当しなければ空）
	 */
	static const ParsedChild *FindDeclItem(const ParsedTree &Src, const ParsedChild &Declaration) {
		// 先頭の型の確認
		const ParsedChild &Type = Src.GetChildrenAt(Declaration.Relation).front();
		// 型の名前と，型と読んだマクロの呼出の何れでも始まらない宣言と，１行の宣言の返戻
		if(
			!Src.Is(Type.Node, Core::Role::TypeName) && !Src.Is(Type.Node, Core::Role::MacroTypeSpec) ||
			!IsBeforeLine(Src, Declaration.Node, Type.Node) || Src.GetProfile().IsReservedTypeWord(Src.GetView(Type.Node))
		) return nullptr;
		const TSNode Next = SyntaxParser::GetNextCodeSibling(Src, Type.Relation)->Node;
		const bool CanReadStmt = !Declaration.HasError && Src.Is(Next, Core::Role::InitDeclarator) ||
		Src.Is(Next, Core::Role::FunctionDeclarator) && std::ranges::all_of(
			Src.GetChildrenOf(Src.GetFieldChild(Next, Core::ChildRole::ParamsField)),
			[&Src](const ParsedChild &Param) -> bool {
				// 括弧・カンマ・コメントと，仮引数に為り得ない実引数の返戻
				if(!Param.IsNamed || Param.HasError || Src.Is(Param.Node, Core::Role::Comment)) return true;
				const std::span<const ParsedChild> Parts = Src.GetChildrenOf(Param.Node);
				// 名前だけの仮引数かの返戻
				return Src.Is(Param.Node, Core::Role::ParamDecl) && Parts.size() == 1 && Src.Is(Parts.front().Node, Core::Role::TypeName);
			}
		);
		// 残りが其れだけで文と読める名前又は呼出の返戻
		return CanReadStmt ? &Type : nullptr;
	}

	/**
	 * マクロの項目とも読める，式の文の先頭の名前又は呼出の取得関数
	 * 次の行の `*` 又は丸括弧から始まる残りが代入・増減の形の物に限る（積への代入と，使わない積の中の増減は，式として意味を持たない）
	 * 文の長さ B，式の先頭の深さ H と，コメントの総数 C に対し平均 O(B + H + log(C + 1))
	 * @param Src 直接子を記録済のソース
	 * @param Stmt エラーの無い式の文
	 * @return 名前又は呼出（該当しなければ空）
	 */
	static const ParsedChild *FindExprItem(const ParsedTree &Src, const ParsedChild &Stmt) {
		// １行の文の返戻
		if(!std::memchr(Src.data() + Stmt.GetStart(), '\n', Stmt.End - Stmt.GetStart())) return nullptr;
		// カンマで続く式の最初の式の取得
		const ParsedChild *Lead = &Src.GetChildrenAt(Stmt.Relation).front();
		while(Src.Is(Lead->Node, Core::Role::CommaExpr)) Lead = &Src.GetChildrenAt(Lead->Relation).front();
		const auto IsUpdate = [&Src](const TSNode Expr) -> bool {
			// 代入又は増減の式かの返戻
			return Src.Is(Expr, Core::Role::AssignmentOperation) || Src.Is(Expr, Core::Role::UpdateExpr);
		};
		const std::span<const ParsedChild> Operands = Src.GetChildrenAt(Lead->Relation);
		const bool IsProduct = Src.Is(Lead->Node, Core::Role::BinaryOperation) && IsUpdate(Operands.back().Node);
		// 代入の形でない文の返戻
		if(!IsProduct && !IsUpdate(Lead->Node)) return nullptr;
		// 次の行へ続く名前又は呼出迄の，先頭の子の探索
		for(std::span<const ParsedChild> Parts = Operands; !Parts.empty(); Parts = Src.GetChildrenAt(Lead->Relation)) {
			Lead = &Parts.front();
			const bool IsName = Src.Is(Lead->Node, Core::Role::Identifier);
			if(
				!IsName && !(Src.Is(Lead->Node, Core::Role::CallExpr) && Src.Is(ts_node_child(Lead->Node, 0), Core::Role::Identifier)) ||
				!IsBeforeLine(Src, Stmt.Node, Lead->Node)
			) continue;
			const TSNode Next = SyntaxParser::GetNextCodeSibling(Src, Lead->Relation)->Node;
			// 残りが其れだけで文と読める名前又は呼出の返戻
			return (IsProduct ? Lead == &Operands.front() && Src.Is(Next, Core::Role::AsteriskToken) : Src.Is(Next, Core::Role::ArgSeq)) ?
			Lead :
			nullptr;
		}
		// 次の行へ続く名前・呼出の無い事の返戻
		return nullptr;
	}

	/**
	 * 構文の先頭の語の取得関数
	 * 語の長さ L に対し O(L)
	 * @param Text 構文の綴り
	 * @return 先頭の語（語で始まらなければ空）
	 */
	static std::string_view GetFirstWord(const std::string_view Text) {
		// 識別子を成す文字の走査
		size_t Length = 0;
		while(Length < Text.size() && IsIdentifierChar(static_cast<unsigned char>(Text[Length]))) ++Length;
		// 語の返戻
		return Text.substr(0, Length);
	}

	/**
	 * 後に `else` が続く構文かの判定関数
	 * 後の語の長さ L と，コメントの総数 C に対し平均 O(L + log(C + 1))
	 * @param Src 直接子を記録済のソース
	 * @param Relation 構文の記録番号
	 * @return コメントを除く次の構文が `else` で始まるか
	 */
	static bool IsBeforeElse(const ParsedTree &Src, const uint32_t Relation) {
		// 次の構文の先頭の語の確認
		const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Relation);
		const std::string_view Text = Next ? Src.GetView(Next->Node) : std::string_view();
		// 語が `else` かの返戻
		return Src.GetProfile().IsSpelling(GetFirstWord(Text), Core::Word::AlternateBranch);
	}

	/**
	 * 後に `else` が続く為に，見出と確定する未確定の名前又は呼出の取得関数（整形仕様 5.4）
	 * 直前のエラーは文の途中で在り得て，後の `else` が其の前の見出に属し得る為，エラーの直後の文は見出と確定しない
	 * 名前の長さ L，直前に続くコメントの数 P，定義数 D と，コメントの総数 C に対し平均 O(L + P + log(C + D + 2))
	 * @param Src 直接子を記録済のソース
	 * @param Stmt 宣言又はエラーの無い式の文
	 * @param IsDeclaration 宣言か
	 * @return 名前又は呼出（該当しなければ空）
	 */
	static const ParsedChild *FindHeadItem(const ParsedTree &Src, const ParsedChild &Stmt, const bool IsDeclaration) {
		// 先頭の子と，其の子の取得
		const ParsedChild &Lead = Src.GetChildrenAt(Stmt.Relation).front();
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Lead.Relation);
		if(
			IsDeclaration ?
			!Src.Is(Lead.Node, Core::Role::TypeName) && !Src.Is(Lead.Node, Core::Role::MacroTypeSpec) :
			!Src.Is(Lead.Node, Core::Role::CallExpr) || !Src.Is(Parts.front().Node, Core::Role::Identifier)
		// 名前と呼出の何れでも始まらない文の場合の返戻
		) return nullptr;
		const std::string_view Name = Src.GetView(Parts.empty() ? Lead.Node : Parts.front().Node);
		// `else` が続かない文と，マクロに為り得ない名前の返戻
		if(
			!IsBeforeElse(Src, Stmt.Relation) || Src.GetProfile().IsReservedTypeWord(Name) ||
			Src.GetMacroDef(Name, Stmt.GetStart()).State != ParsedTree::MacroState::Unknown
		) return nullptr;
		// 直前の，コメントでない兄弟の探索
		const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
		const uint32_t Owner = Records[Stmt.Relation].Parent;
		const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Owner);
		size_t Prev = Records[Stmt.Relation].Slot - Records[Owner].Begin;
		while(Prev && Src.Is(Siblings[Prev - 1].Node, Core::Role::Comment)) --Prev;
		// エラーの直後でない見出の返戻
		return Prev && Src.IsError(Siblings[Prev - 1].Node) ? nullptr : &Lead;
	}

	/**
	 * マクロの呼出の範囲の取得関数
	 * O(1)
	 * @param Name マクロの呼出
	 * @return 原文の始まりと終わり
	 */
	static std::pair<uint32_t, uint32_t> GetRange(const Macro &Name) {
		// 原文の範囲の返戻
		return {Name.Start, Name.End};
	}

	/**
	 * 波括弧の並びが，値を持つ初期値かの判定関数
	 * 関数の本体は文の終わりを要する為，エラー無く値だけを含む並びは初期値である
	 * 直接の子の数 C に対し O(C)
	 * @param Src 解析済のソース
	 * @param Node 判定するノード
	 * @return コメントでない値を持つ初期値の並びか
	 */
	static bool HasInitVal(const ParsedTree &Src, const TSNode Node) {
		// 値の有無の返戻
		return Src.Is(Node, Core::Role::InitializerExpr) && std::ranges::any_of(
			Src.GetChildrenOf(Node),
			[&Src](const ParsedChild &Part) -> bool {
				// コメントでない値かの返戻
				return Part.IsNamed && !Src.Is(Part.Node, Core::Role::Comment);
			}
		);
	}

	/**
	 * 後ろから，構文が要る名前を取る関数
	 * マクロの名前に為り得ない名前は型の名前として優先し，仮引数の名前に為り得ないマクロは宣言子の名前として取らない
	 * 単位の数 N に対し O(N)
	 * @param Units 名前を取る範囲（取った名前は語とする）
	 * @param IsType 型の名前を取るか（偽なら宣言子の名前）
	 * @return 取った名前（無ければ無）
	 */
	static const Unit *TakeName(const std::span<Unit> Units, const bool IsType) {
		// 実引数を伴わない名前の，後ろからの探索
		Unit *Taken = nullptr;
		for(Unit &Part : Units | std::views::reverse) {
			if(Part.Kind != TokenKind::Name || Part.Params || !IsType && Part.IsMacro) continue;
			if(!Taken || IsType && Part.IsQualified && !Taken->IsQualified) Taken = &Part;
		}
		if(Taken) Taken->Kind = TokenKind::Word;
		// 取った名前の返戻
		return Taken;
	}

	/**
	 * 宣言の構文での記号の種別の取得関数
	 * 綴りの長さ L に対し O(L)
	 * @param Text 記号の綴り
	 * @return 宣言での種別（登録の無い記号は Other）
	 */
	static TokenKind GetSymbolKind(const std::string_view Text) {
		// 記号の綴りと，宣言の構文での働き
		static constexpr std::pair<std::string_view, TokenKind> Kinds[]{
			{"&", TokenKind::Pointer},
			{"&&", TokenKind::Pointer},
			{"(", TokenKind::Open},
			{")", TokenKind::Close},
			{"*", TokenKind::Pointer},
			{",", TokenKind::Comma},
			{"->", TokenKind::Arrow},
			{"...", TokenKind::Word},
			{":", TokenKind::Colon},
			{"::", TokenKind::Scope},
			{";", TokenKind::End},
			{"<", TokenKind::Less},
			{"=", TokenKind::Assign},
			{"[", TokenKind::Index},
			{"[[", TokenKind::Attribute},
			{"]", TokenKind::Close},
			{"]]", TokenKind::Close},
			{"class", TokenKind::Head},
			{"enum", TokenKind::Head},
			{"namespace", TokenKind::Head},
			{"operator", TokenKind::Operator},
			{"struct", TokenKind::Head},
			{"union", TokenKind::Head},
			{"~", TokenKind::Tilde}
		};
		const std::pair<std::string_view, TokenKind> *const Found =
		std::ranges::find(Kinds, Text, &std::pair<std::string_view, TokenKind>::first);
		// 宣言の構文で働く記号の返戻
		return Found != std::end(Kinds) ? Found->second : TokenKind::Other;
	}

	/**
	 * 宣言が，直前の名前の並びの仮引数を宣言する旧式の物かの照会関数
	 * 名前の数 N と宣言の本文長 B に対し O(N B)
	 * @param Text 宣言の本文
	 * @return 名前だけの並びの何れかの名前が本文に在るか（読取中の宣言が名前だけの並びの括弧で終わらなければ無）
	 */
	std::optional<bool> IsOldStyleParam(const std::string_view Text) const {
		// 名前だけの並びの確認
		const Declaration &Current = Scopes.back().Current;
		const std::vector<Token> &Tokens = Current.Tokens;
		// 名前の並びで終わらない宣言の返戻
		if(
			Tokens.empty() || !Current.Opens.empty() || Tokens.back().Kind != TokenKind::Close ||
			Tokens[Tokens.back().Match].Kind != TokenKind::Open || GetParamsFit(Tokens.back().Match) != FunctionFit::Possible
		) return std::nullopt;
		for(uint32_t Idx = Tokens.back().Match + 1; Idx + 1 < Tokens.size(); ++Idx) {
			if(Tokens[Idx].Kind != TokenKind::Name) continue;
			const std::string_view Name = GetText(Tokens[Idx]);
			for(size_t At = Text.find(Name); At != std::string_view::npos; At = Text.find(Name, At + 1)) {
				const size_t End = At + Name.size();
				// 語の境界で一致した名前の返戻
				if(
					(!At || !IsIdentifierChar(static_cast<unsigned char>(Text[At - 1]))) &&
					(End == Text.size() || !IsIdentifierChar(static_cast<unsigned char>(Text[End])))
				) return true;
			}
		}
		// 並びの名前を宣言しない事の返戻
		return false;
	}

	/**
	 * 型と確定した単位かの判定関数
	 * 事実の照会の費用 Q に対し O(Q)
	 * @param Part 単位
	 * @return 型を決める語か，マクロに為り得ない型の名前か
	 */
	bool IsKnownType(const Unit &Part) const {
		// 型の語と，修飾又は型の事実を持つ名前かの返戻
		const Token &Name = Scopes.back().Current.Tokens[Part.First];
		return Part.Kind == TokenKind::Type ||
		!Part.Params && (Part.IsQualified || Part.Kind == TokenKind::Name && HasFact(Name.Start, Name.End, true));
	}

	/**
	 * 宣言子１つ分の並びが，終端又は区切を忘れた２つの宣言と読めるかの判定関数
	 * 型と宣言子の揃う並びの後に，更に型と宣言子が続けば，間の名前をマクロと確定出来ない
	 * 型の確定した関数の宣言子の後の，名前と名前だけの実引数の並びは，後置のマクロと読む
	 * 単位の数 N，仮引数のトークン数 P と事実の照会の費用 Q に対し O(N Q + P)
	 * @param Units 指定子（最初の宣言子だけ）と宣言子の並び
	 * @param IsParam 仮引数か
	 * @param IsNext ２つ目以降の宣言子か
	 * @return ２つの宣言と読めるか
	 */
	bool HasSecondDeclaration(const std::span<const Unit> Units, const bool IsParam, const bool IsNext) const {
		// 型と宣言子の揃う位置迄の走査と，其の後の型と宣言子の探索
		bool HasType = IsNext, IsTypeKnown = IsNext, HasFirst = false, IsFirstKnown = false, IsFunction = false;
		for(size_t Idx = 0; Idx < Units.size(); ++Idx) {
			if(Units[Idx].Kind == TokenKind::Head) {
				// 本体の在る見出は，全体を１つの型とする
				const std::span<const Unit>::iterator Body = std::ranges::find(Units.subspan(Idx), TokenKind::Body, &Unit::Kind);
				if(Body == Units.end()) continue;
				Idx = static_cast<size_t>(Body - Units.begin());
			}
			const Unit &Part = Units[Idx];
			// 名前を導入しない指定子を型名や宣言子に数えない（整形仕様 2.1，5.7.2）
			if(Part.Kind == TokenKind::Name && !Part.Params && !Part.IsQualified) {
				const Token &Name = Scopes.back().Current.Tokens[Part.First];
				if(Src.IsStmtPart(GetText(Name), Name.Start) && Src.IsNamelessMacro(GetText(Name), Name.Start)) continue;
			}
			const bool IsBody = Part.Kind == TokenKind::Body, IsGroup = Part.Kind == TokenKind::Index || Part.Kind == TokenKind::Open;
			const FunctionFit Fit = Part.Params ? GetParamsFit(Part.Params) : FunctionFit::None;
			if(IsBody || IsKnownType(Part)) {
				// 型の本体は，型の別名と仮引数を除き，宣言子が無くても宣言である
				// 本体を持つ２つ目の宣言の返戻
				if(HasFirst && IsBody) return true;
				HasType = IsTypeKnown = true;
				if(IsBody && !IsParam && !Scopes.back().Current.IsTypedef) {
					HasFirst = IsFirstKnown = true;
					HasType = IsTypeKnown = false;
				}
			} else if(
				HasFirst && !HasType && Part.Kind == TokenKind::Pointer &&
				(!IsFunction || Scopes.back().Kind != ScopeKind::Block && GetText(Scopes.back().Current.Tokens[Part.First]) == "*")
			) {
				// 前の名前は，宣言子でなく型又はマクロである（文の並びの外では，`*` から次の宣言は始まらない）
				HasFirst = false;
				HasType = IsTypeKnown = true;
			} else if(HasFirst && !HasType && (IsGroup || !Part.IsTypeless && Fit > FunctionFit::Possible)) {
				// 前の名前に続く添字・仮引数と，前の名前を型又はマクロとする関数の宣言子
				IsFirstKnown = IsFirstKnown || IsGroup;
				IsFunction = IsFunction || !IsGroup;
			} else if(HasFirst) {
				const bool IsCall = Fit != FunctionFit::None && (HasType || Part.IsTypeless);
				const bool IsName = Part.Kind == TokenKind::Name && !Part.Params;
				if(HasType && (IsName || Part.Kind == TokenKind::Open || Part.Kind == TokenKind::Pointer) || IsCall) {
					// 関数の宣言子の後置のマクロと読める並びを除く，２つ目の宣言の返戻
					return !IsFunction || !IsFirstKnown || IsTypeKnown || !IsCall || Fit == FunctionFit::Certain;
				}
				HasType = HasType || IsName;
			} else if(Part.Kind == TokenKind::Pointer) IsTypeKnown = HasType;
			else if(IsGroup || Fit != FunctionFit::None && (HasType || Part.IsTypeless)) {
				HasFirst = true;
				IsFirstKnown = IsGroup || IsTypeKnown;
				IsFunction = !IsGroup;
				HasType = IsTypeKnown = false;
			} else if(Part.Kind == TokenKind::Name && !Part.Params) {
				if(HasType) {
					HasFirst = true;
					IsFirstKnown = IsTypeKnown;
					HasType = IsTypeKnown = false;
				} else HasType = true;
			}
		}
		// ２つ目の宣言の無い事の返戻
		return false;
	}

	/**
	 * 使用位置の入力の定義で置き換わり，仮引数の名前に為り得ない名前かの判定関数（整形仕様 5.7.2）
	 * 関数形式の定義は，括弧の続く名前だけを置き換える
	 * 別の名前へ展開する定義は，仮引数の名前に為り得る
	 * 名前の長さ B と同名の記録数 N に対し O(B + log(N + 1))
	 * @param Part 名前の単位
	 * @return 仮引数の名前に為り得ないマクロか
	 */
	bool IsDefinedMacro(const Unit &Part) const {
		// 名前でない単位の返戻
		if(Part.Kind != TokenKind::Name || Part.IsQualified) return false;
		const Token &Name = Scopes.back().Current.Tokens[Part.First];
		const ParsedTree::MacroDef *const Def = Src.FindMacroDef(GetText(Name), Name.Start);
		// 名前の使方に合う定義が在り，展開が１つの名前でないかの返戻
		return Def && Def->InputState != ParsedTree::MacroState::Undefined && Def->IsFunctionLike == static_cast<bool>(Part.Params) &&
		(Def->Alias.empty() || Src.GetProfile().GetTokenSymbol(Def->Alias));
	}

	/**
	 * 型の後に在り，仮引数の名前に為り得る名前の収集関数
	 * 型が決まる迄の最初の名前は型の名前とする（仮引数の名前に為り得ないマクロは，型だけに為り得る）
	 * 単位の数 N と，事実の照会の費用 Q に対し O(N Q)
	 * @param Units 仮引数の並び
	 * @return 名前のトークンの番号（原文順）
	 * @throws std::bad_alloc 番号の列を確保出来ない場合
	 * @throws std::length_error 番号の列の要素数上限を超える場合
	 */
	std::vector<uint32_t> CollectParamNames(const std::span<const Unit> Units) const {
		// 型と，ポインターの演算子の後の名前の走査
		std::vector<uint32_t> Names;
		bool HasType = false;
		for(const Unit &Part : Units) {
			if(Part.Kind == TokenKind::Pointer || IsKnownType(Part)) {
				Names.clear();
				HasType = true;
			} else if(Part.Kind == TokenKind::Name && !Part.Params) {
				// 型修飾子に展開する名前は型を与えない
				if(!HasType && Part.IsMacro) {
					const Token &Name = Scopes.back().Current.Tokens[Part.First];
					const ParsedTree::MacroDef Def = Src.GetMacroDef(GetText(Name), Name.Start);
					if(Def.State == ParsedTree::MacroState::Defined && !Def.IsFunctionLike && IsTypeQualifier(Def.Alias)) continue;
				}
				if(std::exchange(HasType, true) && !Part.IsMacro) Names.push_back(Part.First);
			}
		}
		// 名前の返戻
		return Names;
	}

	/**
	 * 同じ並びの２つ以上の仮引数で，仮引数の名前の候補に為る名前の収集関数
	 * １つの並びの仮引数の名前は重ならず，マクロは何れの仮引数でも置き換わる為，何れの仮引数の名前でもない
	 * トークン数 N と，事実の照会の費用 Q に対し O(N Q + N log N)
	 * @param Idx 最初のトークンの番号
	 * @param End 範囲の終わりの番号
	 * @return 綴りの順の名前（単位へ纏めれない並びは空）
	 * @throws std::bad_alloc 名前又は単位の列を確保出来ない場合
	 * @throws std::length_error 名前又は単位の列の要素数上限を超える場合
	 */
	std::vector<std::string_view> CollectSharedNames(uint32_t Idx, const uint32_t End) const {
		// 仮引数毎の候補の収集
		std::vector<std::string_view> Names, Shared;
		while(true) {
			std::vector<Unit> Units;
			// 単位へ纏めれない並びの返戻
			if(!CanReadUnits(Idx, End, Units)) return {};
			const std::ptrdiff_t Count = static_cast<std::ptrdiff_t>(Names.size());
			for(const uint32_t Name : CollectParamNames(Units)) Names.push_back(GetText(Scopes.back().Current.Tokens[Name]));
			std::sort(Names.begin() + Count, Names.end());
			Names.erase(std::unique(Names.begin() + Count, Names.end()), Names.end());
			if(Idx == End) break;
			++Idx;
		}
		// 重なる名前の抽出
		std::ranges::sort(Names);
		for(size_t Pos = 1; Pos < Names.size(); ++Pos) {
			if(Names[Pos - 1] == Names[Pos] && (Shared.empty() || Shared.back() != Names[Pos])) Shared.push_back(Names[Pos]);
		}
		// 重なる名前の返戻
		return Shared;
	}

	/**
	 * 定義の仮引数の名前と，マクロの名前を区別出来ないかの判定関数
	 * 定義のドキュメントは仮引数の名前を項目に使う為，名前を決めれなければ誤った項目を加える（整形仕様 8.4）
	 * 単位の数 N と，事実の照会の費用 Q に対し O(N Q)
	 * @param Units 仮引数の並び
	 * @return 型の後に，仮引数の名前の外に名前が余るか
	 */
	bool HasUncertainName(const std::span<const Unit> Units) const {
		// 添字の前の最後の名前と囲みの中の名前は仮引数の名前である為，何れも無く名前が余るかの返戻
		return std::ranges::none_of(
			Units,
			[](const Unit &Part) -> bool {
				// 添字又は囲みかの返戻
				return Part.Kind == TokenKind::Index || Part.Kind == TokenKind::Open;
			}
		) && CollectParamNames(Units).size() > 1;
	}

	/**
	 * 括弧の外のマクロを，前の未確定の名前と分けて読めるかの判定関数
	 * 宣言の先頭の名前は，其れだけで完結するマクロの呼出とも読める為，後の並びと１つの宣言であると確定出来ない
	 * 同じ行で，宣言の語かデストラクターの名前が続く名前は，宣言の修飾である
	 * 文の並びの外では，型と，マクロでない名前が続く物も含める
	 * 括弧の外のトークン数 N とマクロの数 M，最初の２つのトークンの間隔 L，コメントの総数 C，事実の照会の費用 Q に対し O(N log(M + 1) + L + log(C + 1) + Q)
	 * @param First 宣言の最初のトークンの番号
	 * @param End 範囲の終わりの番号
	 * @param Names 宣言の中のマクロ（原文順）
	 * @return 並びが１つの宣言と確定しないか
	 */
	bool HasUncertainHead(const uint32_t First, const uint32_t End, const std::span<const Macro> Names) const {
		// 宣言の最初の語と，其の後のマクロの走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		const auto IsMacro = [&](const uint32_t Idx) -> bool {
			// マクロの名前かの返戻
			return std::ranges::binary_search(Names, Tokens[Idx].Start, std::less<uint32_t>(), &Macro::Start);
		};
		const auto HasNext = [&](const uint32_t Idx, const TokenKind Kind) -> bool {
			// 次のトークンが指定した種別かの返戻
			return Idx + 1 < End && Tokens[Idx + 1].Kind == Kind;
		};
		const auto IsModifier = [&](const uint32_t Idx) -> bool {
			// 宣言の続かない名前の返戻
			if(!IsMacro(Idx) || Idx + 1 == End || Src.FindLineBreak(Tokens[Idx].End, Tokens[Idx + 1].Start)) return false;
			// 宣言を始めるトークンが続くかの返戻
			return HasNext(Idx, TokenKind::Word) || HasNext(Idx, TokenKind::Tilde) ||
			Scopes.back().Kind != ScopeKind::Block && (HasNext(Idx, TokenKind::Type) || HasNext(Idx, TokenKind::Name) && !IsMacro(Idx + 1));
		};
		// 後の宣言の一部と確定する名前を除いた先頭
		uint32_t Head = First;
		while(Head < End && IsMacro(Head) && Src.IsStmtPart(GetText(Tokens[Head]), Tokens[Head].Start)) ++Head;
		uint32_t Idx = Head;
		for(bool HasMacro = false; Idx < End; Idx = std::max(Idx, Tokens[Idx].Match) + 1) {
			const TokenKind Kind = Tokens[Idx].Kind;
			// 文の並びの語は制御構文の見出でもあり，後の名前は其れだけで文に為り得る
			if(Idx > Head && Scopes.back().Kind != ScopeKind::Block && IsMacro(Idx)) HasMacro = true;
			else if(
				Kind != TokenKind::Word && Kind != TokenKind::Angle && Kind != TokenKind::Literal && Kind != TokenKind::Open &&
				Kind != TokenKind::Attribute
			) break;
			// １つの宣言に２度現れない同じ指定子で，次の宣言が始まる事の返戻
			else if(HasMacro && GetText(Tokens[Idx]) == GetText(Tokens[Head])) return true;
		}
		// 文の並びの語の後の，其れだけで完結し得るマクロの返戻
		if(Idx > Head) return Idx < End && IsMacro(Idx);
		// 型と確定した名前で始まる宣言の返戻
		if(
			Idx == End || Tokens[Idx].Kind != TokenKind::Name || HasNext(Idx, TokenKind::Scope) || HasNext(Idx, TokenKind::Angle) ||
			HasNext(Idx, TokenKind::Pointer) || IsModifier(Idx) || !IsMacro(Idx) && HasFact(Tokens[Idx].Start, Tokens[Idx].End, true)
		) return false;
		while(Idx < End && !IsMacro(Idx)) Idx = std::max(Idx, Tokens[Idx].Match) + 1;
		// 未確定の名前で始まる宣言の，括弧の外にマクロが在るかの返戻
		return Idx < End;
	}

	/**
	 * 葉の種別の取得関数
	 * エラーの中では語も名前の記号で読まれる為，綴りに対応する文法の記号で見分ける
	 * 綴りの長さ L に対し平均 O(L)
	 * @param Node 葉
	 * @return トークンの種別
	 */
	TokenKind GetKind(const TSNode Node) const {
		const std::string_view Text = Src.GetView(Node);
		const GrammarProfile &Profile = Src.GetProfile();
		// 組込型と型を推論する語の返戻
		if(
			Src.Is(Node, Core::Role::PrimitiveType) || Src.Is(Node, Core::Role::DeducedTypeKeyword) ||
			GrammarProfile::IsBuiltinCastType(Text)
		) return TokenKind::Type;
		const TSSymbol Symbol = Profile.GetTokenSymbol(Text);
		const unsigned char Head = static_cast<unsigned char>(Text.front());
		const TokenKind Rest = IsIdentifierChar(Head) && !std::isdigit(Head) ? TokenKind::Word : TokenKind::Other;
		// 名前の記号の葉と，文法が綴りと別の記号で持つ葉の返戻
		if(!Symbol) return IsName(Src, Node) ? TokenKind::Name : Rest;
		// 式の型を取得する語の返戻
		if(Profile.GetKindOf(Symbol).Roles.test(static_cast<size_t>(Core::Role::ValCategoryType))) return TokenKind::Type;
		const TokenKind Kind = GetSymbolKind(Text);
		// 其の他の語と記号の返戻
		return Kind == TokenKind::Other ? Rest : Kind;
	}

	/**
	 * トークンの本文の取得関数
	 * O(1)
	 * @param Part トークン
	 * @return 本文
	 */
	std::string_view GetText(const Token &Part) const {
		// 本文の範囲の返戻
		return Src.GetCodeText().substr(Part.Start, Part.End - Part.Start);
	}

	/**
	 * 型修飾子の語かの判定関数
	 * 綴りの長さ L に対し平均 O(L)
	 * @param Text 語の綴り
	 * @return 型修飾子か
	 */
	bool IsTypeQualifier(const std::string_view Text) const {
		// 綴りに対応する固定のトークンの照会
		const Core::KindDef *const Def = Src.GetProfile().ReadTokenDef(Text);
		// 型修飾子の役割の返戻
		return Def && (
			Def->Roles.test(static_cast<size_t>(Core::Role::ImmutableTypeQualifier)) ||
			Def->Roles.test(static_cast<size_t>(Core::Role::VolatileTypeQualifier))
		);
	}

	/**
	 * 並びの先頭の語と名前だけで，文の並びの宣言の始まりかを判定する関数
	 * 丸括弧の初期値を持つ宣言は，仮引数の並びとして読めない為，型と名前の隣接で見分ける
	 * 文の並びには型の無い関数の宣言が無い為，修飾名の直後の実引数は呼出である
	 * 括弧の外のトークン数 N と，事実の照会の費用 Q に対し O(N + Q)
	 * @param First 並びの最初のトークンの番号
	 * @param End 範囲の終わりの番号
	 * @return 宣言の始まりか（先頭だけでは確定しなければ `std::nullopt`）
	 */
	std::optional<bool> ReadDeclarationHead(const uint32_t First, const uint32_t End) const {
		// 先頭の語の走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		uint32_t Idx = First;
		bool IsTyped = false;
		// 静的なアサーションの宣言の返戻
		if(First < End && Src.GetProfile().IsSpelling(GetText(Tokens[First]), Core::Word::StaticAssertion)) return true;
		for(; Idx < End && (Tokens[Idx].Kind == TokenKind::Word || Tokens[Idx].Kind == TokenKind::Type); ++Idx) {
			// 型修飾子の返戻
			if(IsTypeQualifier(GetText(Tokens[Idx]))) return true;
			IsTyped = Tokens[Idx].Kind == TokenKind::Type;
		}
		if(IsTyped) while(Idx < End && Tokens[Idx].Kind == TokenKind::Pointer) ++Idx;
		else {
			// 型を表す修飾名の走査
			const uint32_t Head = Idx;
			for(bool HasScope = true; Idx < End && HasScope;) {
				if(Tokens[Idx].Kind == TokenKind::Scope) ++Idx;
				// 名前でない並びの返戻
				if(Idx == End || Tokens[Idx].Kind != TokenKind::Name) return std::nullopt;
				++Idx;
				if(Idx < End && Tokens[Idx].Kind == TokenKind::Angle) ++Idx;
				HasScope = Idx < End && Tokens[Idx].Kind == TokenKind::Scope;
			}
			// 値と確定した名前の積の返戻
			if(
				Idx == Head + 1 && Idx < End && Tokens[Idx].Kind == TokenKind::Pointer &&
				HasFact(Tokens[Head].Start, Tokens[Head].End, false) && !HasFact(Tokens[Head].Start, Tokens[Head].End, true)
			) return false;
			// 修飾名の呼出の返戻
			if(Head == First && Idx > Head + 1 && Idx < End && Tokens[Idx].Kind == TokenKind::Open && !IsDeclaratorGroup(Idx)) return false;
		}
		// 型の直後に宣言する名前が続く並びの返戻
		if(Idx < End && (Tokens[Idx].Kind == TokenKind::Name || IsTyped && Tokens[Idx].Kind == TokenKind::Index)) return true;
		// 先頭だけでは確定しない並びの返戻
		return std::nullopt;
	}

	/**
	 * 丸括弧がポインターの宣言子を囲むかの判定関数
	 * 囲みの後には仮引数又は添字が続く
	 * 括弧の外のトークン数 N に対し O(N)
	 * @param Open 丸括弧の開きの番号
	 * @return 宣言子を囲むか
	 */
	bool IsDeclaratorGroup(const uint32_t Open) const {
		// 後に続く括弧と，名前だけの前置を持つ `*` の確認
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		const uint32_t Close = Tokens[Open].Match;
		// 後に仮引数又は添字が続かない括弧の返戻
		if(Close + 1 >= Tokens.size() || Tokens[Close + 1].Kind != TokenKind::Open && Tokens[Close + 1].Kind != TokenKind::Index) {
			return false;
		}
		for(uint32_t Idx = Open + 1; Idx < Close; ++Idx) {
			const TokenKind Kind = Tokens[Idx].Kind;
			// ポインターの宣言子の返戻
			if(Kind == TokenKind::Pointer) return true;
			if(Kind == TokenKind::Open) Idx = Tokens[Idx].Match;
			// 式の返戻
			else if(Kind != TokenKind::Name && Kind != TokenKind::Word && Kind != TokenKind::Scope && Kind != TokenKind::Angle) {
				return false;
			}
		}
		// `*` の無い括弧の返戻
		return false;
	}

	/**
	 * 丸括弧の中を仮引数の並びと読めるかの判定関数
	 * 括弧の外のトークン数 N に対し O(N)
	 * @param Open 丸括弧の開きの番号
	 * @return 読めなければ `None`，名前だけの並びなら `Possible`，空なら `Empty`，宣言と確定すれば `Certain`
	 */
	FunctionFit GetParamsFit(const uint32_t Open) const {
		// 仮引数毎の名前と型の確認
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		const uint32_t Close = Tokens[Open].Match;
		// 空の仮引数の返戻
		if(Close == Open + 1) return FunctionFit::Empty;
		FunctionFit Fit = FunctionFit::Possible;
		TokenKind Previous = TokenKind::Comma;
		bool HasCall = false, IsCertain = false;
		for(uint32_t Idx = Open + 1; Idx < Close + 1; ++Idx) {
			const TokenKind Kind = Tokens[Idx].Kind;
			switch(Kind) {
			case TokenKind::Comma:
			case TokenKind::Close:
				// 空の仮引数と，型の無い呼出の返戻
				if(Previous == TokenKind::Comma || HasCall && !IsCertain) return FunctionFit::None;
				if(IsCertain) Fit = FunctionFit::Certain;
				HasCall = IsCertain = false;
				Previous = TokenKind::Comma;
				continue;
			case TokenKind::Assign:
				// 既定値は次の仮引数の前迄飛ばす
				Idx = GetNext(Idx, Close, TokenKind::Comma) - 1;
				break;
			case TokenKind::Type:
			case TokenKind::Head:
			case TokenKind::Word:
				IsCertain = true;
				break;
			case TokenKind::Name:
				IsCertain = IsCertain || Previous == TokenKind::Name || Previous == TokenKind::Angle || Previous == TokenKind::Close;
				break;
			case TokenKind::Pointer:
				// 前に型の無い演算子の返戻
				if(Previous == TokenKind::Comma) return FunctionFit::None;
				break;
			case TokenKind::Scope:
			case TokenKind::Angle:
				break;
			case TokenKind::Open:
			case TokenKind::Index:
			case TokenKind::Attribute:
				if(Kind == TokenKind::Open && !IsDeclaratorGroup(Idx)) {
					// 式の括弧の返戻
					if(Previous != TokenKind::Name && Previous != TokenKind::Word && Previous != TokenKind::Type && Previous != TokenKind::Close) {
						return FunctionFit::None;
					}
					HasCall = HasCall || Previous == TokenKind::Name;
				}
				Idx = Tokens[Idx].Match;
				Previous = TokenKind::Close;
				continue;
			default:
				// 宣言に現れないトークンの返戻
				return FunctionFit::None;
			}
			Previous = Kind;
		}
		// 並びの読みの返戻
		return Fit;
	}

	/**
	 * 読取中の宣言の最後の丸括弧を，仮引数の並びと読めるかの判定関数
	 * 宣言のトークン数 N に対し O(N)
	 * @return 仮引数の並びと読めるか
	 */
	bool EndsWithParams() const {
		// 括弧の外の最後の丸括弧の探索
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		for(uint32_t Idx = static_cast<uint32_t>(Tokens.size()); Idx;) if(Tokens[--Idx].Kind == TokenKind::Close) {
			Idx = Tokens[Idx].Match;
			// 最後の丸括弧の読みの返戻
			if(Tokens[Idx].Kind == TokenKind::Open) return GetParamsFit(Idx) != FunctionFit::None;
		}
		// 丸括弧の無い宣言の返戻
		return false;
	}

	/**
	 * 丸括弧の中に，型を示すトークンが在るかの判定関数
	 * 括弧の中のトークン数 P と，事実の照会の費用 Q に対し O(P Q)
	 * @param Open 丸括弧の開きの番号
	 * @return ポインターの演算子又は型と確定した名前が在るか
	 */
	bool HasTypeEvidence(const uint32_t Open) const {
		// 括弧の中のトークンの範囲
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		// 型を示すトークンの有無の返戻
		return std::ranges::any_of(
			std::span(Tokens).subspan(Open + 1, Tokens[Open].Match - Open - 1),
			[this](const Token &Part) -> bool {
				// ポインターの演算子か，型と確定した名前かの返戻
				return Part.Kind == TokenKind::Pointer || Part.Kind == TokenKind::Name && HasFact(Part.Start, Part.End, true);
			}
		);
	}

	/**
	 * 丸括弧の中が，名前を宣言しない型１つと読めるかの判定関数
	 * 前のエラーの回復に含まれる呼出は構文木に型の構文が無い為，トークンだけで決める
	 * 括弧の中のトークン数 P に対し，囲みのネストの深さ D を掛けて O(P D)
	 * @param Open 丸括弧の開きの番号
	 * @return 型１つと読めるか
	 */
	bool IsTypeArg(const uint32_t Open) const {
		// 型と，其の前後の修飾子・演算子の走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		bool HasType = false, IsBuiltin = false;
		for(uint32_t Idx = Open + 1; Idx < Tokens[Open].Match; ++Idx) {
			const TokenKind Kind = Tokens[Idx].Kind;
			switch(Kind) {
			case TokenKind::Name:
			case TokenKind::Type:
				// 型の後の名前の返戻（組込型は複数の語で書ける）
				if(HasType && !(IsBuiltin && Kind == TokenKind::Type)) return false;
				HasType = true;
				IsBuiltin = Kind == TokenKind::Type;
				break;
			case TokenKind::Head:
				// 型の後の種別の語の返戻
				if(HasType) return false;
				break;
			case TokenKind::Word:
				// 型修飾子でない語の返戻
				if(!IsTypeQualifier(GetText(Tokens[Idx]))) return false;
				break;
			case TokenKind::Pointer:
				// 前に型の無い演算子の返戻
				if(!HasType) return false;
				IsBuiltin = false;
				break;
			case TokenKind::Index:
			case TokenKind::Open:
				// 型に続かない括弧の返戻
				if(!HasType) return false;
				// 宣言子の囲みは，中も読む
				if(Kind == TokenKind::Open && IsDeclaratorGroup(Idx)) break;
				// 仮引数と読めない括弧の返戻
				if(Kind == TokenKind::Open && GetParamsFit(Idx) == FunctionFit::None) return false;
				Idx = Tokens[Idx].Match;
				break;
			case TokenKind::Close:
				break;
			default:
				// 型に現れないトークンの返戻
				return false;
			}
		}
		// 型が在るかの返戻
		return HasType;
	}

	/**
	 * 括弧の外で指定した種別のトークンの探索関数
	 * 括弧の外のトークン数 N に対し O(N)
	 * @param Idx 探索を始める番号
	 * @param End 探索を終える番号
	 * @param Kind 探す種別
	 * @return 最初のトークンの番号（無ければ `End`）
	 */
	uint32_t GetNext(uint32_t Idx, const uint32_t End, const TokenKind Kind) const {
		// 括弧の対を飛ばす走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		while(Idx < End && Tokens[Idx].Kind != Kind) Idx = std::max(Idx, Tokens[Idx].Match) + 1;
		// 見付けた番号の返戻
		return Idx;
	}

	/**
	 * 演算子の関数の名前を読む関数
	 * 名前のトークン数 N に対し O(N)
	 * @param Idx `operator` の番号（読んだ後の番号へ更新する）
	 * @param End 範囲の終わりの番号
	 * @param Part 名前の格納先
	 * @return 仮引数の丸括弧迄を読めたか
	 */
	bool CanReadOperator(uint32_t &Idx, const uint32_t End, Unit &Part) const {
		// 記号又は変換先の型の後の丸括弧の探索
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		++Idx;
		const bool IsConversion = Idx < End && Tokens[Idx].Kind != TokenKind::Other && Tokens[Idx].Kind != TokenKind::Literal;
		for(; Idx < End && Tokens[Idx].Kind != TokenKind::Open; ++Idx) {
			Part.IsTypeless =
			Part.IsTypeless || IsConversion && (Tokens[Idx].Kind == TokenKind::Name || Tokens[Idx].Kind == TokenKind::Type);
		}
		Part.IsQualified = true;
		// 仮引数を伴うかの返戻
		return Idx < End;
	}

	/**
	 * 修飾名と，続く丸括弧を読む関数
	 * 囲む型又は前の修飾と同じ名前の関数は，コンストラクターである
	 * 名前の本文長 B と続く括弧の中のトークン数 P に対し O(B + P)
	 * @param Idx 最初のトークンの番号（読んだ後の番号へ更新する）
	 * @param End 範囲の終わりの番号
	 * @param Part 名前の格納先
	 * @return 名前を読めたか
	 */
	bool CanReadName(uint32_t &Idx, const uint32_t End, Unit &Part) const {
		// 有効範囲の区切で続く名前の走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		std::string_view Name = Scopes.back().Name;
		bool IsConstructor = false;
		for(bool HasName = false; !HasName;) {
			// 名前の無い並びの返戻
			if(Idx == End) return false;
			switch(Tokens[Idx].Kind) {
			case TokenKind::Name:
				IsConstructor = GetText(Tokens[Idx]) == Name;
				Name = GetText(Tokens[Idx]);
				Part.Last = Idx++;
				if(Idx < End && Tokens[Idx].Kind == TokenKind::Angle) {
					Part.IsQualified = true;
					Part.Last = Idx++;
				}
				HasName = Idx == End || Tokens[Idx].Kind != TokenKind::Scope;
				break;
			case TokenKind::Scope:
			case TokenKind::Word:
				// 区切と，型引数を伴う名前の前の語
				Part.IsQualified = true;
				++Idx;
				break;
			case TokenKind::Tilde:
				Part.IsQualified = Part.IsTypeless = true;
				++Idx;
				break;
			case TokenKind::Operator:
				// 仮引数を伴わない演算子の返戻
				if(!CanReadOperator(Idx, End, Part)) return false;
				HasName = true;
				break;
			case TokenKind::Pointer:
				// メンバーへのポインターの所属は，演算子の一部とする
				Part.Kind = TokenKind::Word;
				Part.Last = Idx - 1;
				// 所属を読めた事の返戻
				return true;
			default:
				// 名前に続かないトークンの返戻
				return false;
			}
		}
		// 名前を作るマクロの呼出の後には，更に仮引数の括弧が続く
		while(Idx < End && Tokens[Idx].Kind == TokenKind::Open && !IsDeclaratorGroup(Idx)) {
			Part.Params = Idx;
			Part.Last = Tokens[Idx].Match;
			Idx = Part.Last + 1;
		}
		if(IsConstructor && Part.Params) Part.IsQualified = Part.IsTypeless = true;
		// 名前を読めた事の返戻
		return true;
	}

	/**
	 * 宣言子１つ分の並びを単位へ纏める関数
	 * 初期値・ビット幅・基底・後置の戻値型・メンバーの初期化子の並びは飛ばす
	 * 括弧の外のトークン数 N に対し O(N)
	 * @param Idx 最初のトークンの番号（次の区切又は範囲の終わりへ更新する）
	 * @param End 範囲の終わりの番号
	 * @param Units 単位の格納先
	 * @return 宣言の並びと読めたか
	 * @throws std::bad_alloc 単位の列を確保出来ない場合
	 * @throws std::length_error 単位の列の要素数上限を超える場合
	 */
	bool CanReadUnits(uint32_t &Idx, const uint32_t End, std::vector<Unit> &Units) const {
		// 区切迄の単位の走査
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		bool HasFunction = false, IsInHead = false;
		while(Idx < End && Tokens[Idx].Kind != TokenKind::Comma) {
			const TokenKind Kind = Tokens[Idx].Kind, Previous = Units.empty() ? TokenKind::Comma : Units.back().Kind;
			switch(Kind) {
			case TokenKind::Name:
			case TokenKind::Scope:
			case TokenKind::Tilde:
			case TokenKind::Operator:
				Units.push_back({TokenKind::Name, Idx, Idx});
				// 名前と読めない並びの返戻
				if(!CanReadName(Idx, End, Units.back())) return false;
				HasFunction = HasFunction || Units.back().Params;
				continue;
			case TokenKind::Attribute:
				Idx = Tokens[Idx].Match + 1;
				continue;
			case TokenKind::Open:
			case TokenKind::Literal:
				if(Kind == TokenKind::Literal || !IsDeclaratorGroup(Idx)) {
					if(Previous == TokenKind::Word || Previous == TokenKind::Type) {
						// 語の実引数（`extern "C"`, `alignas(…)`, `decltype(…)`）
						Units.back().Last = std::max(Idx, Tokens[Idx].Match);
						Idx = Units.back().Last + 1;
						continue;
					}
					// 宣言子の囲みの仮引数以外の返戻
					if(Kind == TokenKind::Literal || Previous != TokenKind::Open) return false;
				}
				break;
			case TokenKind::Assign:
				Units.push_back({Kind, Idx, Idx});
				Idx = GetNext(Idx, End, TokenKind::Comma);
				continue;
			case TokenKind::Colon:
			case TokenKind::Arrow:
				// 関数の後の並びは宣言の終わり迄，基底は本体迄，ビット幅は次の区切迄飛ばす
				Idx = !IsInHead && HasFunction ? End : GetNext(Idx, End, IsInHead ? TokenKind::Body : TokenKind::Comma);
				continue;
			case TokenKind::Close:
			case TokenKind::End:
			case TokenKind::Other:
				// 宣言に現れないトークンの返戻
				return false;
			default:
				IsInHead = Kind == TokenKind::Head || IsInHead && Kind != TokenKind::Body;
			}
			Units.push_back({Kind == TokenKind::Angle ? TokenKind::Word : Kind, Idx, std::max(Idx, Tokens[Idx].Match)});
			Idx = Units.back().Last + 1;
		}
		const std::span<Unit> Head(std::ranges::find(Units, TokenKind::Head, &Unit::Kind), Units.end());
		if(std::ranges::find(Head, TokenKind::Body, &Unit::Kind) == Head.end()) {
			// 本体の無い見出は，種別の語と其の後の名前で型を決める（マクロの名前に為り得ない修飾名を優先する）
			Unit *Name = nullptr;
			for(Unit &Part : Head) {
				if(Part.Kind != TokenKind::Head && Part.Kind != TokenKind::Name && Part.Kind != TokenKind::Word) break;
				if(Part.Kind == TokenKind::Name && !Part.Params && (!Name || Part.IsQualified && !Name->IsQualified)) Name = &Part;
			}
			if(Name) Name->Kind = TokenKind::Type;
		}
		// 次の区切の前又は範囲の終わり迄読めた事の返戻
		return true;
	}

	/**
	 * 置換列の終端と制御の見出の判定関数
	 * 置換列の長さ B に対し O(B)
	 * @param Body 使用位置で確定したマクロの本体
	 * @return 置換列の構文
	 * @throws std::bad_alloc トークン列を確保出来ない場合
	 * @throws std::length_error トークン列の要素数上限を超える場合
	 * @throws std::out_of_range 本体の位置が本文の範囲外の場合
	 */
	Expansion ReadExpansion(const ParsedTree::MacroBody &Body) const {
		// 置換列の最後のトークンと囲みの対応の確認
		const std::string_view Text = Src.GetView(Src.GetFieldChild(Body.Def, Core::ChildRole::Val));
		const std::vector<ParsedTree::MacroToken> Tokens = Src.TokenizeMacroBody(Text);
		const auto IsControlWord = [](const std::string_view Word) -> bool {
			// 括弧の対だけを見出に持つ制御の語かの返戻
			return Word == "for" || Word == "if" || Word == "while";
		};
		// ループと条件分岐の見出の連なりは，制御の語と括弧の対だけから成る
		if(Tokens.empty()) return Expansion::Empty;
		const bool IsControl = IsControlWord(Tokens.front().Text) && Tokens.back().Text == ")";
		// 終端も見出も無い置換列の返戻
		if(!IsControl && Tokens.back().Text != ";") return Expansion::Other;
		std::string Closes;
		for(size_t Idx = 0; Idx < Tokens.size(); ++Idx) {
			const ParsedTree::MacroToken &Token = Tokens[Idx];
			// 見出の外に他のトークンを持つ置換列の返戻
			if(
				IsControl && Closes.empty() && (Idx && IsControlWord(Tokens[Idx - 1].Text) ? Token.Text != "(" : !IsControlWord(Token.Text))
			) return Expansion::Other;
			if(Token.Text == "(") Closes.push_back(')');
			else if(Token.Text == "[") Closes.push_back(']');
			else if(Token.Text == "{") Closes.push_back('}');
			else if(Token.Text == ")" || Token.Text == "]" || Token.Text == "}") {
				// 外の囲みを閉じる置換列の返戻
				if(Closes.empty() || Closes.back() != Token.Text.front()) return Expansion::Other;
				Closes.pop_back();
			}
		}
		// 全ての囲みが閉じたかの返戻
		if(!Closes.empty()) return Expansion::Other;
		// 制御文の見出を持たない置換の返戻
		if(!IsControl) return Expansion::Terminated;
		// 条件分岐の見出を含むかの返戻
		return std::ranges::find(Tokens, "if", &ParsedTree::MacroToken::Text) == Tokens.end() ? Expansion::Loop : Expansion::Cond;
	}

	/**
	 * 返戻の語だけへ置き換わる名前かの判定関数
	 * 置換先の語の長さ L に対し O(L)
	 * @param Def 使用位置の定義
	 * @return 置換先が返戻の語と確定するか
	 */
	bool IsReturn(const ParsedTree::MacroDef &Def) const {
		// オブジェクト形式の１語の別名の照合結果の返戻
		return Def.State == ParsedTree::MacroState::Defined && Src.GetProfile().IsSpelling(Def.Alias, Core::Word::Return);
	}

	/**
	 * マクロの項目と後の文にも読める宣言と，エラーの無い式の文の収集関数（整形仕様 5.4）
	 * 文の並びでは残りを文と読める時も拾い，宣言では先頭を型に出来ない時に拾う
	 * 宣言の候補の数 D，候補と初めて読む置換列の長さの和 B，辿る祖先の延数 H，コメントとマクロ定義の総数 C に対し平均 O(D log(C + 1) + B + H)
	 * @return 先頭の項目
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 置換列の位置が本文の範囲外の場合
	 */
	std::vector<LineItem> CollectLineItems() {
		std::vector<LineItem> Found;
		std::unordered_map<uint32_t, bool> BodyParts; // 条件付前処理の枝とラベルの記録番号毎の，ブロックの文の並びに在るかの記録
		for(const uint32_t Relation : Src.Syntax.Relations->DeclCandidates) {
			const ParsedChild &Stmt = Src.GetNodeAt(Relation);
			const bool IsDeclaration = Src.Is(Stmt.Node, Core::Role::PotentialExprDecl);
			if(!IsDeclaration && (Stmt.HasError || !Src.Is(Stmt.Node, Core::Role::ExprStmt))) continue;
			// 返戻の語・空・見出へ展開する事が確定した名前で始まる文は，宣言や式文として読めても見直す（整形仕様 2.1，6.6.1）
			if(!Stmt.HasError) {
				const std::string_view Word = GetFirstWord(Src.GetView(Stmt.Node));
				const ParsedTree::MacroDef Def = Word.empty() ? ParsedTree::MacroDef() : Src.GetMacroDef(Word, Stmt.GetStart());
				const Expansion Kind = GetExpansion(Def);
				if(IsReturn(Def) || Kind == Expansion::Empty || !GetHead(Kind).empty()) KnownStarts.push_back(Stmt.GetStart());
			}
			const ParsedChild *Name = FindHeadItem(Src, Stmt, IsDeclaration);
			const bool IsHead = Name != nullptr;
			if(!IsHead) Name = IsDeclaration ? FindDeclItem(Src, Stmt) : FindExprItem(Src, Stmt);
			if(!Name) continue;
			// 条件付前処理の枝とラベルを越えた文の並びか，既に越えた構文迄の探索
			std::vector<uint32_t> Crossed;
			uint32_t Host = Src.Syntax.Relations->Parents.Records[Relation].Parent;
			std::unordered_map<uint32_t, bool>::const_iterator Known = BodyParts.find(Host);
			while(
				Known == BodyParts.end() && (
					Src.Is(Src.GetNodeAt(Host).Node, Core::Role::PreprocBranch) || Src.Is(Src.GetNodeAt(Host).Node, Core::Role::RequiredStmtSeq) ||
					Src.Is(Src.GetNodeAt(Host).Node, Core::Role::LabeledStmt)
				)
			) {
				Crossed.push_back(Host);
				Host = Src.Syntax.Relations->Parents.Records[Host].Parent;
				Known = BodyParts.find(Host);
			}
			const bool IsInBody = Known == BodyParts.end() ? Src.Is(Src.GetNodeAt(Host).Node, Core::Role::CompoundBody) : Known->second;
			for(const uint32_t Part : Crossed) BodyParts.emplace(Part, IsInBody);
			if(!IsInBody) continue;
			const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Name->Relation);
			const uint32_t NameEnd = Parts.empty() ? Name->End : Parts.front().End;
			const std::string_view Text = Src.GetCodeText().substr(Stmt.GetStart(), NameEnd - Stmt.GetStart());
			const bool IsSplit = !IsHead && Src.GetMacroDef(Text, Stmt.GetStart()).State == ParsedTree::MacroState::Unknown;
			Found.push_back({Stmt.GetStart(), Name->End, NameEnd, Stmt.End, IsSplit, IsHead});
		}
		// 元の文法が宣言の型と読んでも，後の宣言子に其の型を付けれない時は，独立した項目の読みも残す（整形仕様 5.4）
		const size_t StmtCount = Found.size();
		size_t Stmt = 0;
		for(const uint32_t Relation : Src.Syntax.Relations->FunctionDefCandidates) {
			const ParsedChild &Decl = Src.GetNodeAt(Relation);
			if(Decl.HasError) continue;
			const ParsedChild *Head = &Decl;
			while(!Src.GetChildrenAt(Head->Relation).empty() && !Src.Is(Head->Node, Core::Role::MacroTypeSpec)) {
				Head = &Src.GetChildrenAt(Head->Relation).front();
			}
			const bool IsCall = Src.Is(Head->Node, Core::Role::MacroTypeSpec);
			if(!IsCall && !IsName(Src, Head->Node)) continue;
			const ParsedChild &Name = IsCall ? Src.GetChildrenAt(Head->Relation).front() : *Head;
			const ParsedTree::MacroDef Def = Src.GetMacroDef(Src.GetView(Name.Node), Name.GetStart());
			// 空の使用の後の文や節を宣言子や関数の本体と，見出の使用の連なりを関数の見出と読める為，エラーが無くても見直す（整形仕様 6.7）
			const Expansion Kind = GetExpansion(Def);
			if(Kind == Expansion::Empty || IsCall && !GetHead(Kind).empty()) KnownStarts.push_back(Name.GetStart());
			if(Def.State != ParsedTree::MacroState::Unknown) continue;
			const ParsedChild *Next = SyntaxParser::GetNextCodeSibling(Src, Head->Relation);
			if(!Next || !Src.FindLineBreak(Head->End, Next->GetStart())) continue;
			// 宣言子の名前に使えない語と，戻値の型を持たない関数の名前の確認
			TSNode Host = Src.GetParentOf(Decl.Node);
			while(Src.Is(Host, Core::Role::PreprocBranch)) Host = Src.GetParentOf(Host);
			const TSNode Class = Src.GetParentOf(Host);
			const auto GetLastName = [this](TSNode Id) -> std::string_view {
				// 修飾と型引数を除いた末尾の名前への移動
				while(Src.Is(Id, Core::Role::QualifiedIdentifier) || Src.Is(Id, Core::Role::TemplateInstantiationType)) {
					Id = Src.GetFieldChild(Id, Core::ChildRole::Name);
				}
				// 名前の綴りの返戻
				return ts_node_is_null(Id) ? std::string_view() : Src.GetView(Id);
			};
			std::string_view Owner;
			if(Src.Is(Class, Core::Role::ClassLike)) Owner = GetLastName(Src.GetFieldChild(Class, Core::ChildRole::Name));
			bool IsFunction = false;
			while(!Src.GetChildrenAt(Next->Relation).empty()) {
				const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Next->Relation);
				IsFunction = IsFunction || Src.Is(Next->Node, Core::Role::FunctionDeclarator) ||
				Src.Is(Next->Node, Core::Role::InitDeclarator) && Src.Is(Parts.back().Node, Core::Role::ArgSeq);
				if(Src.Is(Next->Node, Core::Role::QualifiedIdentifier)) {
					const TSNode Scope = Src.GetFieldChild(Next->Node, Core::ChildRole::ScopeField);
					if(!ts_node_is_null(Scope)) Owner = GetLastName(Scope);
					const TSNode Id = Src.GetFieldChild(Next->Node, Core::ChildRole::Name);
					if(!ts_node_is_null(Id)) {
						Next = Src.FindRecordedNode(Id);
						continue;
					}
				}
				Next = &Src.GetChildrenAt(Next->Relation).front();
			}
			const std::string_view Text = Src.GetView(Next->Node);
			if(
				!GrammarProfile::IsBuiltinCastType(Text) && !Src.GetProfile().IsSpelling(Text, Core::Word::TypeOperator) &&
				!Src.Is(Next->Node, Core::Role::DeducedTypeKeyword) && Text != "::" && Text != "~" &&
				!(IsFunction && (IsCall || Text == Owner || Src.GetProfile().GetTokenSymbol(Text)))
			) continue;
			// 宣言と式の文の両方に読める使用には，解析用の終端を１度だけ補う
			while(Stmt < StmtCount && Found[Stmt].Start < Name.GetStart()) ++Stmt;
			if(Stmt < StmtCount && Found[Stmt].Start == Name.GetStart()) Found[Stmt].IsSplit = true;
			else Found.push_back({Name.GetStart(), Head->End, Name.End, Decl.End, true, false});
		}
		// 収集した項目の返戻
		return Found;
	}

	/**
	 * 丸括弧の中に，型でなく値と確定した名前が在るかの判定関数
	 * 構文エラーを含む宣言の変数は事実を持たない為，読取の結果で照会する
	 * 括弧の中のトークン数 P，見える変数の本文長 B と，事実の照会の費用 Q に対し O(P (B + Q))，確認済の範囲内は O(1)
	 * @param Open 丸括弧の開きの番号
	 * @return 仮引数の型に為り得ない名前が在るか
	 */
	bool HasValArg(const uint32_t Open) {
		// 括弧の中のトークンの範囲
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		const uint32_t Close = Tokens[Open].Match;
		// 外側で値の名前が無いと確認した範囲の返戻
		if(ValFreeRange.first <= Open && Close <= ValFreeRange.second) return false;
		const bool HasVal = std::ranges::any_of(
			std::span(Tokens).subspan(Open + 1, Close - Open - 1),
			[this](const Token &Part) -> bool {
				// 値と確定した名前かの返戻
				return Part.Kind == TokenKind::Name && (
					std::ranges::find(Vals, GetText(Part)) != Vals.end() ||
					HasFact(Part.Start, Part.End, false) && !HasFact(Part.Start, Part.End, true)
				);
			}
		);
		// 見える変数が減っても，値の名前が無い範囲は有効である
		if(!HasVal) ValFreeRange = {Open, Close};
		// 値の名前の有無の返戻
		return HasVal;
	}

	/**
	 * 残る名前をマクロの呼出として加える関数
	 * 単位の数 N に対し O(N)
	 * @param Units 要る名前を取った後の並び
	 * @param Reading 解析用の綴り
	 * @return 残る名前の全てをマクロと読めたか
	 * @throws std::bad_alloc マクロの列を確保出来ない場合
	 * @throws std::length_error マクロの列の要素数上限を超える場合
	 */
	bool CanAddMacros(const std::span<const Unit> Units, const std::string_view Reading) {
		// 残る名前の確認と追加
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		for(const Unit &Part : Units) {
			if(Part.Kind != TokenKind::Name) continue;
			// マクロに為り得ない名前の返戻
			if(Part.IsQualified) return false;
			Macros.push_back({Tokens[Part.First].Start, Tokens[Part.Last].End, Tokens[Part.First].End, Readings.size(), Reading});
		}
		// 全ての名前を読めた事の返戻
		return true;
	}

	/**
	 * 宣言子の名前を取り，変数の名前を記録する関数
	 * 型の別名と修飾名は記録しない
	 * 単位の数 N に対し O(N)
	 * @param Units 名前を取る範囲（取った名前は語とする）
	 * @return 名前を取れたか
	 * @throws std::bad_alloc 名前の列を確保出来ない場合
	 * @throws std::length_error 名前の列の要素数上限を超える場合
	 */
	bool CanTakeVal(const std::span<Unit> Units) {
		// 変数の名前の取得と記録
		const Declaration &Current = Scopes.back().Current;
		const Unit *const Name = TakeName(Units, false);
		if(Name && !Name->IsQualified && !Current.IsTypedef) {
			Vals.push_back(GetText(Current.Tokens[Name->First]));
			ValFreeRange = {};
		}
		// 名前を取れたかの返戻
		return Name;
	}

	/**
	 * 指定子の並びと宣言子の名前の並びの中のマクロを読む関数
	 * 単位の数 N に対し O(N)
	 * @param Units 宣言子の構文の前迄の並び
	 * @param HasType 型が決まって居るか
	 * @param HasDeclarator 宣言子の名前を並びに含むか
	 * @param IsOptional 宣言子を省ける位置か
	 * @param IsNext ２つ目以降の宣言子か
	 * @return 要る名前が揃い，残る名前をマクロと読めたか
	 * @throws std::bad_alloc マクロの列を確保出来ない場合
	 * @throws std::length_error マクロの列の要素数上限を超える場合
	 */
	bool CanReadSpecifiers(
		const std::span<Unit> Units,
		const bool HasType,
		const bool HasDeclarator,
		const bool IsOptional,
		const bool IsNext
	) {
		// 要る名前の後ろからの取得
		const std::span<Unit>::iterator Pointer = std::ranges::find(Units, TokenKind::Pointer, &Unit::Kind);
		const std::span<Unit> Head(Units.begin(), Pointer), Rest(Pointer, Units.end());
		// 宣言子の名前は，型とポインター等の演算子の後に在る
		const std::span<Unit> Names(std::ranges::find(Head | std::views::reverse, TokenKind::Type, &Unit::Kind).base(), Head.end());
		const bool HasName = HasDeclarator && CanTakeVal(Rest.empty() ? Names : Rest);
		if(!HasType) {
			// 値・型・関数と確定した名前も，マクロの名前に為り得ない（最後の名前は，前の名前の全てがマクロに為り得れば，事実に依らず型の名前に為る）
			const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
			bool HasOther = false;
			Unit *Last = nullptr;
			const auto ReadFact = [&](Unit &Part) -> bool {
				Part.IsQualified = Part.IsQualified || HasFact(Tokens[Part.First].Start, Tokens[Part.First].End, false);
				// マクロに為り得ない名前かの返戻
				return Part.IsQualified;
			};
			for(Unit &Part : Head) if(Part.Kind == TokenKind::Name && !Part.Params) {
				if(Last && ReadFact(*Last)) HasOther = true;
				Last = &Part;
			}
			if(HasOther) ReadFact(*Last);
		}
		const bool IsTyped = HasType || TakeName(Head, true);
		// 要る名前の無い並びの返戻（クラスの外の型の無い関数は，名前の無い指定子の並びを持つ）
		if(
			HasDeclarator ? !IsOptional && !(HasName && IsTyped) : !IsTyped && (!Rest.empty() || Scopes.back().Kind == ScopeKind::Block)
		) return false;
		const std::string_view Reading = IsNext ? Convention : Scopes.back().Current.IsTypedef ? Qualifier : Specifier;
		// 残る名前を読めたかの返戻
		return CanAddMacros(Head, Reading) && CanAddMacros(Rest, Qualifier);
	}

	/**
	 * 括弧で囲む宣言子を含む並びの，仮引数を除く部分の中のマクロを読む関数
	 * 単位の数 N と，囲みの中のトークン数 P に対し O(N + P)
	 * @param Units 指定子（最初の宣言子だけ）と宣言子の並び
	 * @param IsNext ２つ目以降の宣言子か
	 * @return 要る名前が揃い，残る名前をマクロと読めたか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadGroup(const std::span<Unit> Units, const bool IsNext) {
		// 括弧で囲む宣言子の後には要る名前が無い
		const size_t Group = static_cast<size_t>(std::ranges::find(Units, TokenKind::Open, &Unit::Kind) - Units.begin());
		const bool HasType = IsNext || std::ranges::find(Units, TokenKind::Type, &Unit::Kind) != Units.end();
		// 外側の並びを読めない場合の返戻
		if(!CanReadSpecifiers(Units.first(Group), HasType, false, false, IsNext) || !CanAddMacros(Units.subspan(Group + 1), Suffix)) {
			return false;
		}
		// 括弧の中は，`*` の前に要る名前が無く，後に宣言子１つが要る
		uint32_t Idx = Units[Group].First + 1;
		std::vector<Unit> Inner;
		// 宣言子と読めない括弧の中の返戻
		if(!CanReadUnits(Idx, Units[Group].Last, Inner) || Idx < Units[Group].Last) return false;
		const std::vector<Unit>::iterator Pointer = std::ranges::find(Inner, TokenKind::Pointer, &Unit::Kind);
		const std::span<Unit> Names(Pointer, Inner.end());
		const std::reverse_iterator<std::span<Unit>::iterator> Callee = std::ranges::find_if(
			Names.rbegin(),
			Names.rend(),
			[this](const Unit &Part) -> bool {
				// 仮引数を伴う名前かの返戻
				return Part.Params && GetParamsFit(Part.Params) != FunctionFit::None;
			}
		);
		if(Callee == Names.rend()) CanTakeVal(Names);
		else Callee->Kind = TokenKind::Word;
		// 括弧の中の余る名前を読めたかの返戻
		return CanAddMacros(std::span<const Unit>(Inner.begin(), Pointer), Convention) && CanAddMacros(Names, Qualifier);
	}

	/**
	 * 宣言子１つ分の並びの中の，仮引数を除く部分のマクロを読む関数
	 * 単位の数 N，仮引数のトークン数 P と，値の名前の照会の費用 Q に対し O(N + P Q)
	 * @param Units 指定子（最初の宣言子だけ）と宣言子の並び
	 * @param IsParam 仮引数か
	 * @param Outer 宣言子の属する並び（後で読む仮引数と，括弧で囲む宣言子を記録する）
	 * @return 要る名前が揃い，残る名前をマクロと読めたか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadDeclarator(std::vector<Unit> &Units, const bool IsParam, Sequence &Outer) {
		// クラス等の見出は，本体が在れば型の名前を取り，全体を１つの型とする
		const bool IsNext = Outer.IsNext;
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		const size_t HeadIdx = static_cast<size_t>(std::ranges::find(Units, TokenKind::Head, &Unit::Kind) - Units.begin());
		std::erase_if(
			Units,
			[](const Unit &Part) -> bool {
				// 種別の語かの返戻
				return Part.Kind == TokenKind::Head;
			}
		);
		const std::vector<Unit>::iterator Head = Units.begin() + static_cast<ptrdiff_t>(std::min(HeadIdx, Units.size()));
		const std::vector<Unit>::iterator Body = std::ranges::find(Head, Units.end(), TokenKind::Body, &Unit::Kind);
		// 種別の語に型の名前だけが続く見出は，宣言子を持たない
		const bool HasBody = Body != Units.end(), IsBareHead = Head != Units.end() && Units.back().Kind == TokenKind::Type;
		if(HasBody) {
			const std::span<Unit> Names(Head, Body);
			TakeName(Names, true);
			// 見出の余る名前を読めない場合の返戻
			if(!CanAddMacros(Names, Attribute)) return false;
			Body->Kind = TokenKind::Type;
			Units.erase(Head, Body);
		} else if(
			const std::vector<Unit>::iterator Name = std::ranges::find(Head, Units.end(), TokenKind::Type, &Unit::Kind);
			Name != Units.end()
		) {
			// 本体の無い見出の，型の名前の前の名前を読めない場合の返戻
			if(!CanAddMacros(std::span<const Unit>(Head, Name), Attribute)) return false;
			Units.erase(Head, Name);
		}
		uint32_t Init = 0;
		if(!Units.empty() && Units.back().Kind == TokenKind::Assign) {
			Init = Units.back().First;
			Units.pop_back();
		}
		if(
			!IsNext && Scopes.back().Kind == ScopeKind::Block && std::ranges::none_of(
				Units,
				[](const Unit &Part) -> bool {
					// 型の名前に為り得る単位と，型を前に置かない関数の名前かの返戻
					return Part.Kind == TokenKind::Type || Part.Kind == TokenKind::Name && (!Part.Params || Part.IsTypeless);
				}
			)
		) {
			// 文の並びの中のマクロの呼出だけの列では，元の文法が型と読む最初の呼出を型とする（文の外の列は，独立した行のマクロである）
			const std::vector<Unit>::iterator First = std::ranges::find(Units, TokenKind::Name, &Unit::Kind);
			if(First != Units.end()) First->Kind = TokenKind::Type;
		}
		if(
			!IsNext && std::ranges::find(Units, TokenKind::Type, &Unit::Kind) == Units.end() &&
			Src.GetProfile().FindSymbolWithRole(Core::Role::MacroTypeSpec)
		) {
			// 元の文法が型と読む呼出は型の儘とし，後の型の名前を指定子のマクロとして読む（実引数の構造を残し，空白を整える，整形仕様 5.4）
			const std::vector<Unit>::iterator Call = std::ranges::find_if(
				Units,
				[this](const Unit &Part) -> bool {
					// 括弧を伴わない名前・ポインターの演算子（後の呼出は型でない），又は名前の直後に型１つの実引数を持つ呼出かの返戻
					return Part.Kind == TokenKind::Pointer ||
					Part.Kind == TokenKind::Name && (!Part.Params || Part.Params == Part.First + 1 && IsTypeArg(Part.Params));
				}
			);
			if(Call != Units.end() && Call->Kind == TokenKind::Name && Call->Params) Call->Kind = TokenKind::Type;
		}
		// 関数の宣言子の選択（初期値を持つ宣言は，純粋仮想・既定・削除の指定だけを関数とする）
		const bool CanBeFunction =
		!Init || Init + 1 < Tokens.size() && (Tokens[Init + 1].Kind == TokenKind::Word || GetText(Tokens[Init + 1]) == "0") &&
		(Init + 2 == Tokens.size() || Tokens[Init + 2].Kind == TokenKind::End);
		if(!CanBeFunction && Src.GetProfile().FindSymbolWithRole(Core::Role::MacroTypeSpec)) {
			// 元の文法が，仮引数を伴う宣言子に続く名前と読む初期値の前の並びは，マクロへ読み替えない（実引数の構造を残し，空白を整える，整形仕様 5.4）
			const std::vector<Unit>::iterator Call = std::ranges::find_if(
				Units,
				[](const Unit &Part) -> bool {
					// 括弧を伴う名前かの返戻
					return Part.Kind == TokenKind::Name && Part.Params;
				}
			);
			const std::span<Unit> Names(Call, std::ranges::find(Call, Units.end(), TokenKind::Index, &Unit::Kind));
			// 宣言子の前の，型と，型に為り得る名前の数
			const ptrdiff_t Types = std::ranges::count(Units.begin(), Call, TokenKind::Type, &Unit::Kind);
			const ptrdiff_t Others = std::ranges::count(Units.begin(), Call, TokenKind::Name, &Unit::Kind);
			if(
				Names.size() > 1 && !Names.back().Params && Others == (IsNext || Types ? 0 : 1) &&
				GetParamsFit(Names.front().Params) != FunctionFit::None &&
				std::ranges::count(Names, TokenKind::Name, &Unit::Kind) == std::ssize(Names)
			// 最後の名前の記録の返戻
			) return CanTakeVal(Names);
		}
		const bool HasType = IsNext || std::ranges::find(Units, TokenKind::Type, &Unit::Kind) != Units.end();
		size_t LastPointer = 0, LastStar = 0;
		for(size_t Idx = 0; Idx < Units.size(); ++Idx) if(Units[Idx].Kind == TokenKind::Pointer) {
			LastPointer = Idx;
			if(Src.GetCodeText()[Tokens[Units[Idx].First].Start] == '*') LastStar = Idx;
		}
		size_t Function = 0;
		FunctionFit Best = FunctionFit::None;
		bool HasTypeName = IsNext;
		// 本体を持つ並びの唯一の名前は，仮引数が宣言と確定すれば，型を書かない関数の定義である
		const bool IsTypelessDef = !IsParam && Scopes.back().Current.Body && Units.size() == 1 && Units[0].Kind == TokenKind::Name;
		for(size_t Idx = 0; CanBeFunction && Idx < Units.size(); ++Idx) {
			const Unit &Part = Units[Idx];
			if(Part.Params) {
				FunctionFit Fit = GetParamsFit(Part.Params);
				// 後にポインターの演算子が続く呼出は，宣言子の前に在る
				if(Fit != FunctionFit::None) {
					if(Idx < LastStar || Idx < LastPointer && Fit < FunctionFit::Empty) Fit = FunctionFit::None;
					else if(Part.IsQualified) Fit = FunctionFit::Qualified;
					else if(
						!HasTypeName && !(IsTypelessDef && Fit == FunctionFit::Certain) ||
						Fit == FunctionFit::Possible && (Scopes.back().Current.HasFalseHead || HasValArg(Part.Params))
					) Fit = FunctionFit::None;
				}
				if(Fit > Best) {
					Best = Fit;
					Function = Idx;
				}
			}
			HasTypeName = HasTypeName || Part.Kind == TokenKind::Type || Part.Kind == TokenKind::Name && !Part.Params;
		}
		const std::span<Unit> Parts(Units);
		// 定義の仮引数の名前の後の，マクロと決まるか，名前だけの括弧を伴い其の名前を型と確かめれない名前は，関数の宣言子でなく後置のマクロである（整形仕様 8.4）
		// 関数の宣言子と読むには，前の名前がマクロで括弧の中の名前が型である事の２つを仮定する
		if(
			IsParam && Scopes.back().Current.Body && Best != FunctionFit::None && !CollectParamNames(Parts.first(Function)).empty() &&
			(Units[Function].IsMacro || Best == FunctionFit::Possible && !HasTypeEvidence(Units[Function].Params))
		) Best = FunctionFit::None;
		if(Best != FunctionFit::None) {
			// 関数の宣言子の後には要る名前が無い
			const Unit Name = Units[Function];
			const size_t Count = Macros.size();
			// 後に余る名前を読めない場合の返戻
			if(!CanAddMacros(Parts.subspan(Function + 1), Scopes.back().Current.IsTypedef ? Suffix : Attribute)) return false;
			if(Macros.size() > Count) Scopes.back().Suffixed = Readings.size();
			Outer.Params.push_back(Name.Params);
			// 指定子の並びの読取の返戻
			return CanReadSpecifiers(Parts.first(Function), HasType || Name.IsTypeless, false, false, IsNext);
		}
		if(const std::vector<Unit>::iterator Group = std::ranges::find(Units, TokenKind::Open, &Unit::Kind); Group != Units.end()) {
			// 括弧で囲む宣言子の名前は，後の仮引数の中から見えない為，外側の並びと括弧の中を仮引数の後に読む
			for(const Unit &Part : std::span<const Unit>(Group + 1, Units.end()) | std::views::reverse) if(Part.Kind == TokenKind::Open) {
				Outer.Params.push_back(Part.First);
			}
			Outer.Group = std::move(Units);
			// 残りを後で読む事の返戻
			return true;
		}
		// 変数の宣言子の後には要る名前が無い（添字の後の名前と，宣言子の名前の後の呼出）
		size_t Tail = static_cast<size_t>(std::ranges::find(Units, TokenKind::Index, &Unit::Kind) - Units.begin()), FirstName = Tail;
		for(size_t Idx = Tail; Idx--;) {
			if(Units[Idx].Kind == TokenKind::Type) break;
			if(Units[Idx].Kind == TokenKind::Name && !Units[Idx].Params && !Units[Idx].IsMacro) FirstName = Idx;
		}
		// 型の後に括弧を伴う名前だけが在る宣言と，直接の初期化を置ける位置の名前の後に括弧を伴う名前１つが在る宣言は，最後の名前が初期値を伴う宣言子である
		const bool HasInitName =
		!Init && HasType && !HasBody && Tail && Units[Tail - 1].Kind == TokenKind::Name && Units[Tail - 1].Params && (
			FirstName == Tail || !IsParam && FirstName + 2 == Tail && Scopes.back().Kind != ScopeKind::Class &&
			Src.GetProfile().FindSymbolWithRole(Core::Role::RefDeclarator)
		);
		if(HasInitName) {
			Units[Tail - 1].Params = 0;
			CanTakeVal(Parts.subspan(Tail - 1, 1));
		}
		while(!HasInitName && Tail > FirstName && (Units[Tail - 1].Params || Units[Tail - 1].IsMacro)) --Tail;
		// 宣言子の後と指定子の並びの読取の返戻
		return CanAddMacros(Parts.subspan(Tail), Suffix) &&
		CanReadSpecifiers(Parts.first(Tail), HasType, !IsBareHead && !HasInitName, IsParam || HasBody, IsNext);
	}

	/**
	 * 宣言と，其の仮引数の並びの中のマクロを読む関数
	 * 内側の並びは，囲む宣言子を中断して先に終える
	 * 本体を持たない宣言の仮引数の名前は，括弧の中だけで見える
	 * トークン数 N，仮引数の括弧のネストの深さ D と，名前の照会の費用 Q に対し O(N D Q + N log N)
	 * @param First 最初のトークンの番号
	 * @param End 範囲の終わりの番号
	 * @return 全ての宣言子を読めたか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadDeclaration(const uint32_t First, const uint32_t End) {
		// 外側からの並びの，区切毎の宣言子の読取
		ValFreeRange = {};
		Declaration &Current = Scopes.back().Current;
		std::vector<Sequence> Sequences;
		Sequences.push_back({First, End, Vals.size()});
		while(!Sequences.empty()) {
			Sequence &Inner = Sequences.back();
			const bool IsParam = Sequences.size() > 1, IsNamed = IsParam && Current.Body;
			if(!Inner.Params.empty()) {
				const uint32_t Open = Inner.Params.back(), Close = Current.Tokens[Open].Match;
				Inner.Params.pop_back();
				if(Close == Open + 1) continue;
				Sequences.push_back({Open + 1, Close, Vals.size()});
				// 定義の仮引数の名前に為り得ない名前の収集
				if(Current.Body) Sequences.back().Shared = CollectSharedNames(Open + 1, Close);
				continue;
			}
			// 仮引数の外を読めない宣言子の返戻
			if(!Inner.Group.empty() && !CanReadGroup(Inner.Group, Inner.IsNext)) return false;
			Inner.Group.clear();
			if(Inner.Idx > Inner.End) {
				if(IsParam && !Current.Body) Vals.resize(Inner.ValCount);
				Sequences.pop_back();
				continue;
			}
			Inner.IsNext = !IsParam && Inner.Idx > First;
			std::vector<Unit> Units;
			// 単位へ纏めれない並びの返戻
			if(!CanReadUnits(Inner.Idx, Inner.End, Units)) return false;
			if(IsNamed) for(Unit &Part : Units) {
				Part.IsMacro = IsDefinedMacro(Part) || Part.Kind == TokenKind::Name && !Part.Params && !Part.IsQualified &&
				std::ranges::binary_search(Inner.Shared, GetText(Current.Tokens[Part.First]));
			}
			const bool HasSecond = HasSecondDeclaration(Units, IsParam, Inner.IsNext);
			Current.IsUncertain = Current.IsUncertain || HasSecond && Current.HasFalseHead;
			// 読めない宣言子の返戻
			if(HasSecond && !Current.HasFalseHead || IsNamed && HasUncertainName(Units) || !CanReadDeclarator(Units, IsParam, Inner)) {
				return false;
			}
			++Inner.Idx;
		}
		// 全ての宣言子を読めた事の返戻
		return true;
	}

	/**
	 * 列挙子の中のマクロを読む関数
	 * 元の文法は列挙子の名前の後に語を許さない為，値の記号を補って値の位置で読む
	 * トークン数 N に対し O(N)
	 * @return 残る名前をマクロと読めたか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadEnumerator() {
		// 列挙子の名前の後の並びの読取
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		uint32_t Idx = 0;
		std::vector<Unit> Units;
		// 名前の後に実引数を伴う名前の続かない並びの返戻
		if(
			!CanReadUnits(Idx, static_cast<uint32_t>(Tokens.size()), Units) || Units.size() < 2 || Units[1].Kind != TokenKind::Name ||
			Units[0].Kind != TokenKind::Name || Units[0].Params || std::ranges::any_of(
				std::span<const Unit>(Units).subspan(1),
				[](const Unit &Part) -> bool {
					// 区切を忘れた列挙子と区別出来ない名前かの返戻
					return Part.Kind == TokenKind::Name && !Part.Params;
				}
			)
		) return false;
		const uint32_t Start = Tokens[Units[1].First].Start;
		Macros.push_back({Start, Start, Start, Readings.size(), "="});
		// 残る名前を読めたかの返戻
		return CanAddMacros(std::span<const Unit>(Units).subspan(1), Val);
	}

	/**
	 * 使用位置で確定した置換列の構文の取得関数
	 * 置換列の長さ B に対し初回は平均 O(B)，以降は平均 O(1)
	 * @param Def 使用位置のマクロの定義
	 * @return 置換列の構文（定義が確定しないか，条件に依り置換列が分かれれば `Other`）
	 * @throws std::bad_alloc 記録を確保出来ない場合
	 * @throws std::length_error 記録の要素数上限を超える場合
	 * @throws std::out_of_range 本体の位置が本文の範囲外の場合
	 */
	Expansion GetExpansion(const ParsedTree::MacroDef &Def) {
		// 置換列の確定しない使用の返戻
		if(Def.State != ParsedTree::MacroState::Defined || !Def.Body || Def.Body->Branches) return Expansion::Other;
		const auto [Entry, IsNew] = Expansions.try_emplace(Def.Body.get());
		if(IsNew) Entry->second = ReadExpansion(*Def.Body);
		// 記録した構文の返戻
		return Entry->second;
	}

	/**
	 * 文の並びの構文が，見出へ展開するマクロの使用で始まるかの判定関数
	 * 先頭の名前の長さ L，定義数 D と，初めて読む置換列の長さ B に対し O(L + log(D + 2) + B)
	 * @param Text 構文の綴り
	 * @param Start 構文の始まり
	 * @return 見出へ展開する事が確定した名前で始まるか
	 * @throws std::bad_alloc 記録を確保出来ない場合
	 * @throws std::length_error 記録の要素数上限を超える場合
	 */
	bool StartsWithHead(const std::string_view Text, const uint32_t Start) {
		// 先頭の名前の確認
		const std::string_view Word = GetFirstWord(Text);
		// 見出へ展開するかの返戻
		return Scopes.back().Kind == ScopeKind::Block && !Word.empty() && !GetHead(GetExpansion(Src.GetMacroDef(Word, Start))).empty();
	}

	/**
	 * 使用位置で定義の確定したマクロの項目を，並びの始まりから読む関数
	 * 置換列に終端を持つ項目は，後の宣言から分ける（整形仕様 5.2，5.4）
	 * 並びのトークン数 N，定義数 D と初めて読む置換列の長さ B に対し O(N log(D + 2) + B)
	 * @param End 並びの終わりの番号
	 * @return 返戻文，本体を従える見出，終端を持つ項目か，文の先頭又は節の間の空の使用を読んだか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool ReadKnownItems(const uint32_t End) {
		// 項目毎の名前と実引数の確認
		const Scope &Inner = Scopes.back();
		const std::vector<Token> &Tokens = Inner.Current.Tokens;
		uint32_t Idx = Inner.Current.StmtStart;
		const size_t First = Macros.size();
		bool IsBody = Inner.Current.StmtStart;
		// 使用位置で定義の確定した項目の読取
		while(Inner.Kind != ScopeKind::Opaque && Idx < End && Tokens[Idx].Kind == TokenKind::Name) {
			const Token &Name = Tokens[Idx];
			const ParsedTree::MacroDef Def = Src.GetMacroDef(GetText(Name), Name.Start);
			if(Inner.Kind == ScopeKind::Block && IsReturn(Def)) {
				Macros.push_back({Name.Start, Name.End, Name.End, Readings.size(), Return});
				Readings.push_back({{Name.Start, Tokens[End - 1].End}});
				// 返戻文の返戻
				return true;
			}
			const Expansion Kind = GetExpansion(Def);
			if(Kind == Expansion::Other) break;
			if(Def.IsFunctionLike && (Idx + 1 >= End || Tokens[Idx + 1].Kind != TokenKind::Open || !Tokens[Idx + 1].Match)) break;
			const uint32_t After = Def.IsFunctionLike ? Tokens[Idx + 1].Match + 1 : Idx + 1;
			if(Kind == Expansion::Empty && Inner.Kind == ScopeKind::Block && (Macros.size() == First || Macros.back().Reading == Empty)) {
				Macros.push_back({Name.Start, Tokens[After - 1].End, Name.End, Readings.size(), Empty});
				Idx = After;
				// 後続の枝の本体も同じ並びの中で読む
				if(Idx < End && Src.GetProfile().IsSpelling(GetText(Tokens[Idx]), Core::Word::AlternateBranch)) {
					IsBody = true;
					++Idx;
				}
				continue;
			}
			if(Macros.size() > First && Macros.back().Reading == Empty) break;
			if(!GetHead(Kind).empty() && Inner.Kind == ScopeKind::Block && (After < Tokens.size() || Inner.Current.Body)) {
				// 本体は補った制御文の子として読み，マクロの呼出だけを投影する（規約 8.1，8.4）
				Macros.push_back({Name.Start, Tokens[After - 1].End, Name.End, Readings.size(), Item, GetHead(Kind)});
				Readings.push_back({{Name.Start, Tokens[After - 1].End}});
				// 見出の返戻
				return true;
			}
			if(Inner.Current.StmtStart || Kind != Expansion::Terminated) break;
			Idx = After;
			Macros.push_back({Name.Start, Tokens[Idx - 1].End, Name.End, Readings.size(), Item, {}, true});
			Readings.push_back({{Name.Start, Tokens[Idx - 1].End}});
		}
		// 文の先頭と後続節の前では，空の使用の列は文の境界を作らない（整形仕様 5.7.2，6.7）
		if(Macros.size() > First && Macros.back().Reading == Empty) {
			// 文を始める語と見出へ展開する使用は，宣言の指定子に為らない
			const size_t Count = Macros.size(), ValCount = Vals.size();
			const std::optional<size_t> Suffixed = Inner.Suffixed;
			const std::optional<bool> Head = IsBody ? std::nullopt : ReadDeclarationHead(Idx, End);
			const bool IsDeclaration = !IsBody && Idx < End && !Src.GetProfile().IsStmtWord(GetText(Tokens[Idx])) &&
			GetHead(GetExpansion(Src.GetMacroDef(GetText(Tokens[Idx]), Tokens[Idx].Start))).empty() &&
			(Head ? *Head : CanReadDeclaration(Idx, End));
			Macros.resize(Count);
			Vals.resize(ValCount);
			Scopes.back().Suffixed = Suffixed;
			if(IsDeclaration && End < Tokens.size()) {
				// 宣言の先頭は，宣言に付く標準の属性として読む
				for(Macro &Use : std::span<Macro>(Macros).subspan(First)) Use.Reading = Suffix;
				Readings.push_back({{Macros[First].Start, Tokens[End - 1].End}});
				ReadDeclaration(Idx, End);
			// 他の文は，後の改行・記号・本体の形に依らず，独立した項目の次から読む（整形仕様 2.1，2.3）
			} else if(IsBody || !IsDeclaration && (Idx < End || End == Tokens.size())) {
				Readings.push_back({{Macros[First].Start, Macros.back().End}});
			} else Macros.resize(First);
		}
		// 後の宣言は終端を補った木で読む
		return Macros.size() > First;
	}

	/**
	 * マクロの使用の並びを，終端の無い項目又は宣言の指定子と読む関数
	 * 宣言を始める語の前の未確定の列は，独立した項目とも読める行だけを分け，残る宣言の中のマクロも読む
	 * 並びの後に宣言の続きを置けない位置では，各々の使用が文・宣言・メンバーの並びの１つである
	 * 文の並びに型の無い関数の定義は無い為，波括弧の前の最後の使用は，其の波括弧を本体として従える（名前だけの使用は，波括弧が同じ行に在る時に限る）
	 * 名前だけの使用は，文の並びでは文を始める語・メンバー参照・本体の波括弧の前か，次の行から始まる宣言の前の１つに限る（其の他は，終端を忘れた宣言又は式と区別出来ない）
	 * 並びのトークン数 N，トークンの間隔の和 L，コメント数 C，定義数 D，初めて読む置換列の長さ B と宣言の読取費用 Q に対し O(N log(C + D + 2) + L + B + Q)
	 * @param End 並びの終わりの番号
	 * @return 並びの全てか，後の文・宣言の前迄を読めたか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadItems(const uint32_t End) {
		// 項目毎の名前と実引数の確認
		const Scope &Inner = Scopes.back();
		const std::vector<Token> &Tokens = Inner.Current.Tokens;
		std::vector<Macro> Items;
		uint32_t Idx = Inner.Current.StmtStart;
		// 終端を持つ並びか
		const bool IsEnded = End < Tokens.size() && Tokens[End].Kind == TokenKind::End;
		// 宣言を始める語の前の，置換列が空又は未確定の指定子の列（整形仕様 5.4）
		if(!Inner.Current.HasBrokenDirective && (Inner.Kind == ScopeKind::Class || Inner.Kind == ScopeKind::Decl)) {
			while(Idx < End && Tokens[Idx].Kind == TokenKind::Name && GetText(Tokens[Idx]) != Inner.Name) {
				const ParsedTree::MacroDef Def = Src.GetMacroDef(GetText(Tokens[Idx]), Tokens[Idx].Start);
				const bool IsUnknown = Def.State == ParsedTree::MacroState::Unknown;
				if(!IsUnknown && GetExpansion(Def) != Expansion::Empty) break;
				const Token &Name = Tokens[Idx++];
				if(IsUnknown || Def.IsFunctionLike) {
					if(Idx < End && Tokens[Idx].Kind == TokenKind::Open && Tokens[Idx].Match) Idx = Tokens[Idx].Match + 1;
					else if(Def.IsFunctionLike) break;
				}
				// 終端・アクセス指定子の前と本体の前の並びは，宣言に続かない
				if(Idx >= End) break;
				const uint32_t Last = Tokens[Idx - 1].End;
				// 独立した項目とも読める未確定の範囲だけを，終端の確定しない項目として分ける
				const bool IsSeparate = IsUnknown && Src.FindLineBreak(Last, Tokens[Idx].Start);
				if(IsSeparate && !Items.empty() && Items.back().Reading != Item || IsUnknown && !IsSeparate && Last != Name.End) break;
				Items.push_back({Name.Start, Last, Name.End, Readings.size(), IsSeparate ? Item : Specifier, {}, false, IsSeparate});
				// 宣言の語，又は宣言子や修飾を伴う型名が続く位置で列を終える
				const Token &Next = Tokens[Idx];
				const bool IsNextCall = Next.Kind == TokenKind::Name && Idx + 1 < End && Tokens[Idx + 1].Kind == TokenKind::Open;
				const bool IsDestructor = Next.Kind == TokenKind::Tilde && Idx + 1 < End && GetText(Tokens[Idx + 1]) == Inner.Name;
				// 呼出の列は最後の呼出迄を候補に残し，終端を持つ最後の呼出だけを後の文として読む
				if(IsSeparate && Last != Name.End && IsNextCall && Tokens[Idx + 1].Match + 1 < End) continue;
				if(
					Next.Kind == TokenKind::Type || Next.Kind == TokenKind::Head ||
					Next.Kind == TokenKind::Word && !Src.GetProfile().IsStmtWord(GetText(Next)) || IsSeparate &&
					(IsDestructor || Next.Kind == TokenKind::Attribute || Next.Kind == TokenKind::Operator || Next.Kind == TokenKind::Scope) ||
					IsSeparate && Next.Kind == TokenKind::Name && Idx + 1 < End && (
						Tokens[Idx + 1].Kind == TokenKind::Angle ||
						IsNextCall && (GetText(Next) == Inner.Name || Last != Name.End && (IsEnded || Inner.Current.Body)) ||
						Tokens[Idx + 1].Kind == TokenKind::Name || Tokens[Idx + 1].Kind == TokenKind::Pointer ||
						Tokens[Idx + 1].Kind == TokenKind::Scope
					)
				) {
					for(Macro &Part : Items) {
						Part.Owner = Readings.size();
						Macros.push_back(Part);
						if(Part.Reading == Item) Readings.push_back({{Part.Start, Part.End}});
					}
					// 指定子と，後の宣言子・仮引数に属するマクロは，宣言全体で成否を決める
					const size_t Owner = Readings.size();
					ReadDeclaration(Idx, End);
					if(!IsSeparate) {
						if(Owner == Readings.size()) Readings.push_back({{Items.front().Start, Tokens.back().End}});
						else Readings[Owner].front().first = Items.front().Start;
					}
					// 指定子を含む宣言の返戻
					return true;
				}
			}
			Items.clear();
			Idx = Inner.Current.StmtStart;
		}
		bool HasBareName = false;
		// 文の並びで，次の文・宣言を始めるトークンかの判定関数
		const auto StartsNext = [&](const Token &Next) -> bool {
			// 文の並びの外の返戻
			if(Inner.Kind != ScopeKind::Block) return false;
			// 宣言を含む見出の直後の文は本体である（別の行の文は終端の欠落と区別出来ない）
			if(
				!Items.empty() && !Items.back().Declarators.empty() && !Src.FindLineBreak(Items.back().End, Next.Start) &&
				(Next.Kind == TokenKind::Name || Next.Kind == TokenKind::Word && Src.GetProfile().IsStmtWord(GetText(Next)))
			) {
				Items.back().Head = LoopHead;
				// 本体の始まりの返戻
				return true;
			}
			// 文を始める語，又は終端を持つ呼出の前では，直前の使用を見出とも読める
			const bool IsStmt = Next.Kind == TokenKind::Word && Src.GetProfile().IsStmtWord(GetText(Next));
			const bool IsCall =
			Next.Kind == TokenKind::Name && Idx + 1 < End && Tokens[Idx + 1].Kind == TokenKind::Open && Tokens[Idx + 1].Match + 1 == End &&
			IsEnded;
			const auto GetLastDef = [&] -> ParsedTree::MacroDef {
				// 直前の使用の定義の返戻
				return Src.GetMacroDef(
					Src.GetCodeText().substr(Items.back().Start, Items.back().NameEnd - Items.back().Start),
					Items.back().Start
				);
			};
			if(!Items.empty() && (IsStmt || IsCall && Items.back().NameEnd < Items.back().End)) {
				Items.back().IsSplitEnd = GetLastDef().State == ParsedTree::MacroState::Unknown;
				// 文の始まりの返戻
				if(Items.back().IsSplitEnd) return true;
			}
			// 文を始める語の返戻
			if(IsStmt) return true;
			// メンバー参照は宣言子に為らない為，直前の名前を式の前置語として文全体を読み直す
			// `return` 等の文を始める語へ展開する名前の後も，宣言子でなく式である（整形仕様 2.1）
			const auto IsStmtWordUse = [&] -> bool {
				const uint32_t Start = Items.back().Start;
				const std::string_view Name = Src.GetCodeText().substr(Start, Items.back().NameEnd - Start);
				// 文を始める語だけへ展開する名前かの返戻
				return Src.IsStmtPart(Name, Start) &&
				(Src.HasMacroProp(Name, Start, ParsedTree::MacroProp::Stmt) || Src.HasMacroProp(Name, Start, ParsedTree::MacroProp::Else));
			};
			if(
				HasBareName && (
					Next.Kind == TokenKind::Name && Idx + 1 < End &&
					(Tokens[Idx + 1].Kind == TokenKind::Arrow || GetText(Tokens[Idx + 1]) == ".") || IsEnded && IsStmtWordUse()
				)
			) {
				Items.back().Reading = Prefix;
				// 前置語から始まる文の返戻
				return true;
			}
			// 名前だけの使用の次の行で宣言を始めないトークンの返戻
			if(
				!HasBareName ||
				Next.Kind != TokenKind::Name && Next.Kind != TokenKind::Type && Next.Kind != TokenKind::Head && Next.Kind != TokenKind::Word ||
				!Src.FindLineBreak(Items.back().End, Next.Start)
			) return false;
			const ParsedTree::MacroDef Def = GetLastDef();
			Items.back().IsSplitEnd = Def.State == ParsedTree::MacroState::Unknown;
			// 後の宣言の一部と確定しない使用の後かの返戻
			return !Src.IsStmtPart(
				Src.GetCodeText().substr(Items.back().Start, Items.back().NameEnd - Items.back().Start),
				Items.back().Start
			);
		};
		while(Idx < End && !StartsNext(Tokens[Idx])) {
			const Token &Name = Tokens[Idx];
			const bool HasArgs = Idx + 1 < End && Tokens[Idx + 1].Kind == TokenKind::Open && Tokens[Idx + 1].Match;
			// マクロの使用でない並び，クラスのコンストラクター，続く２つの名前だけの使用の返戻
			if(
				Name.Kind != TokenKind::Name || GetText(Name) == Inner.Name ||
				!HasArgs && !Items.empty() && Items.back().End == Items.back().NameEnd
			) return false;
			HasBareName = HasBareName || !HasArgs;
			Idx = HasArgs ? Tokens[Idx + 1].Match + 1 : Idx + 1;
			Items.push_back({Name.Start, Tokens[Idx - 1].End, Name.End, Readings.size() + Items.size(), Item});
			if(HasArgs && Inner.Kind == ScopeKind::Block) {
				// 括弧の直下で型名と宣言子から成る実引数の収集
				const uint32_t Close = Idx - 1;
				for(uint32_t First = Tokens[Close].Match + 1; First < Close;) {
					const uint32_t Last = GetNext(First, Close, TokenKind::Comma);
					if(
						Last == First + 2 && (Tokens[First].Kind == TokenKind::Name || Tokens[First].Kind == TokenKind::Type) &&
						Tokens[First + 1].Kind == TokenKind::Name
					) Items.back().Declarators.push_back(Tokens[First + 1].Start);
					First = Last + 1;
				}
			}
		}
		// 制御の見出の後には，独立した項目と後の文を並べれない
		if(Inner.Current.StmtStart && (Items.size() != 1 || Items.front().Reading != Prefix && Items.front().Head.empty())) {
			return false;
		}
		// 終端又は文の並びの外の本体が続く並びと，文の並びの，本体又は後の文・宣言の前の１つでない名前だけの使用の返戻
		if(
			Idx == End && (Inner.Current.Body && Inner.Kind != ScopeKind::Block || IsEnded) ||
			HasBareName && Inner.Kind != ScopeKind::Class &&
			(Inner.Kind != ScopeKind::Block || Idx == End && !Inner.Current.Body || Items.size() > 1)
		) return false;
		if(Idx == End && Inner.Current.Body && !Items.empty()) {
			// 名前だけの使用の次の行の波括弧は，別の文とも読める為，本体とせずに行を保つ（整形仕様 5.4）
			if(!HasBareName || !Src.FindLineBreak(Items.back().End, *Inner.Current.Body)) Items.back().Head = LoopHead;
		}
		for(const Macro &Name : Items) {
			Macros.push_back(Name);
			Readings.push_back({{Name.Start, Name.Reading == Item ? Name.End : Tokens.back().End}});
		}
		// 項目を読めたかの返戻
		return !Items.empty();
	}

	/**
	 * ラベルのマクロの記録関数
	 * 償却 O(1)
	 * @param First ラベルの最初のトークンの番号
	 * @param Name コロンの前の名前の番号
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void AddLabel(const uint32_t First, const uint32_t Name) {
		// アクセス指定子と名前の全体を，１つのアクセス指定子と読む
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		Macros.push_back({Tokens[First].Start, Tokens[Name].End, Tokens[Name].End, Readings.size(), Label});
		Readings.push_back({{Tokens[First].Start, Tokens[Name].End}});
		// 終了
		return;
	}

	/**
	 * コロンの前のアクセス指定子と，其の前のマクロの項目を読む関数
	 * アクセス指定子は宣言に続かない為，前のマクロの使用は宣言の一部でない
	 * 並びのトークン数 N に対し O(N)
	 * @return 読取中の並びが，アクセス指定子又は其れに続く１つの名前で終わるか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool CanReadAccess() {
		// アクセス指定子の番号の確認
		const Declaration &Current = Scopes.back().Current;
		const std::vector<Token> &Tokens = Current.Tokens;
		uint32_t First = static_cast<uint32_t>(Tokens.size());
		const GrammarProfile &Profile = Src.GetProfile();
		if(First && Profile.IsAccessWord(GetText(Tokens[First - 1]))) --First;
		else if(First > 1 && Tokens[First - 1].Kind == TokenKind::Name && Profile.IsAccessWord(GetText(Tokens[First - 2]))) First -= 2;
		// アクセス指定子で終わらない並びの返戻
		if(First == Tokens.size()) return false;
		if(Current.HasError) {
			if(!ReadKnownItems(First)) CanReadItems(First);
			if(First + 1 < Tokens.size()) AddLabel(First, First + 1);
		}
		// アクセス指定子を読めた事の返戻
		return true;
	}

	/**
	 * メンバーの並びの先頭に在る，名前だけのラベルを読む関数
	 * 型の名前だけを前に置く無名のビット幅（`T : 3`）は，コロンの後が式である
	 * O(1)
	 * @param End 範囲の終わりの番号
	 * @return ラベルの後の番号（ラベルが無ければ０）
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	uint32_t ReadLabel(const uint32_t End) {
		// 名前とコロンの確認
		const std::vector<Token> &Tokens = Scopes.back().Current.Tokens;
		// ラベルの形でない並びの返戻
		if(End < 2 || Tokens[0].Kind != TokenKind::Name || Tokens[1].Kind != TokenKind::Colon) return 0;
		const TokenKind Next = End > 2 ? Tokens[2].Kind : TokenKind::Type, After = End > 3 ? Tokens[3].Kind : TokenKind::End;
		// ビット幅と読める並びの返戻
		if(
			Next != TokenKind::Type && Next != TokenKind::Head && !(Next == TokenKind::Word && After != TokenKind::Open) &&
			!(Next == TokenKind::Name && (After == TokenKind::Name || After == TokenKind::Angle))
		) return 0;
		AddLabel(0, 0);
		// ラベルの後の番号の返戻
		return 2;
	}

	/**
	 * エラーの在る宣言の中のマクロを読む関数
	 * 宣言のトークン数 N に対し O(N log(N + 1))
	 * @param First 最初のトークンの番号
	 * @param End 範囲の終わりの番号（終端が在れば其の番号）
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void ReadDeclaration(const uint32_t First, const uint32_t End) {
		// 読めない宣言の取消と，読めた宣言の範囲の記録
		Scope &Inner = Scopes.back();
		const std::vector<Token> &Tokens = Inner.Current.Tokens;
		const size_t Count = Macros.size(), ValCount = Vals.size();
		const std::optional<size_t> Suffixed = Inner.Suffixed;
		// エラーの無い宣言の終了
		if(!Inner.Current.HasError) return;
		const bool IsEnumerator = Inner.Kind == ScopeKind::Enum;
		bool IsRead = IsEnumerator ? CanReadEnumerator() : CanReadDeclaration(First, End);
		const std::span<Macro> Names = std::span<Macro>(Macros).subspan(Count);
		std::ranges::sort(Names, std::less<std::pair<uint32_t, uint32_t>>(), GetRange);
		// 制御の括弧の中の宣言と列挙子は，前に完結するマクロを置けない
		IsRead = IsRead && (IsEnumerator || First && Tokens[First - 1].Kind == TokenKind::Open || !HasUncertainHead(First, End, Names));
		if(!IsRead) {
			Macros.resize(Count);
			Inner.Suffixed = Suffixed;
		}
		if(Macros.size() == Count) {
			Vals.resize(ValCount);
			// マクロの無い宣言の終了
			return;
		}
		// 実引数を伴うマクロは，旧式の定義の関数の名前に為り得る
		if(
			std::ranges::any_of(
				Names,
				[](const Macro &Name) -> bool {
					// 名前の後に実引数が在るかの返戻
					return Name.NameEnd < Name.End;
				}
			)
		) Inner.Suffixed = Readings.size();
		if(Inner.Current.IsUncertain) Uncertain.push_back(Readings.size());
		std::vector<std::pair<uint32_t, uint32_t>> &Ranges = Readings.emplace_back();
		uint32_t Start = Tokens[First].Start;
		for(const Token &Part : std::span<const Token>(Tokens).subspan(First, End - First)) if(Part.Kind == TokenKind::Body) {
			Ranges.emplace_back(Start, Part.Start);
			Start = Part.End;
		}
		Ranges.emplace_back(Start, Tokens[std::min<size_t>(End, Tokens.size() - 1)].End);
		// 終了
		return;
	}

	/**
	 * 読取中の宣言を終える関数
	 * 宣言のトークン数 N に対し O(N)
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void Finish() {
		// エラーの在る宣言の読取
		Scope &Inner = Scopes.back();
		const std::vector<Token> &Tokens = Inner.Current.Tokens;
		if(Tokens.empty() && Inner.Current.Body && Inner.Kind == ScopeKind::Decl && Inner.Suffixed) {
			// 仮引数の宣言を見出と本体の間に置く関数定義の，見出の後の名前は次の宣言の型であり，マクロでない
			Readings.resize(*Inner.Suffixed);
			while(!Macros.empty() && Macros.back().Owner >= Readings.size()) Macros.pop_back();
		} else if(!Tokens.empty() && Inner.Current.Opens.empty()) {
			const uint32_t End = static_cast<uint32_t>(Tokens.size()) - (Tokens.back().Kind == TokenKind::End ? 1 : 0);
			const bool HasError = Inner.Current.HasError;
			// 定義の確定した項目は，エラーの無い宣言とも読める並びでも読む
			if(Inner.Kind == ScopeKind::Enum || !ReadKnownItems(End) && (!HasError || !CanReadItems(End))) {
				ReadDeclaration(HasError && Inner.Kind == ScopeKind::Class ? ReadLabel(End) : 0, End);
			}
		}
		if(Inner.Current.Body) Inner.Suffixed.reset();
		Inner.Current = {};
		// 終了
		return;
	}

	/**
	 * 波括弧の開きを読む関数
	 * 読取中の宣言のトークン数 N に対し O(N)
	 * @param Start 波括弧の開きの位置
	 * @param IsInit 宣言子の後の初期値の波括弧か
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void EnterBody(const uint32_t Start, const bool IsInit) {
		// 開く宣言からの中の読みの確定
		const Declaration &Current = Scopes.back().Current;
		ScopeKind Kind = Scopes.back().Kind;
		const size_t ValCount = Vals.size();
		// メンバーの初期化子の並びで，名前に続く波括弧は実引数である
		if(
			!Current.Opens.empty() || Current.HasAssign || IsInit ||
			Current.HasMemberInits && (Current.Tokens.back().Kind == TokenKind::Name || Current.Tokens.back().Kind == TokenKind::Angle)
		) Kind = ScopeKind::Opaque;
		else if(Kind != ScopeKind::Opaque) {
			if(Current.HeadBody && *Current.HeadBody != ScopeKind::Decl) Kind = *Current.HeadBody;
			else {
				Kind = Current.HeadBody || Kind == ScopeKind::Decl && !Current.Tokens.empty() && !Current.HasParen ?
				ScopeKind::Decl :
				ScopeKind::Block;
				Scopes.back().Current.Body = Start;
				const size_t Count = Macros.size();
				Finish();
				if(Macros.size() > Count && !Macros.back().Head.empty()) {
					// 繰返の見出と確定した使用の後の `else` は，外の条件分岐に属する
					const Macro &Last = Macros.back();
					const std::string_view Text = Src.GetCodeText().substr(Last.Start, Last.NameEnd - Last.Start);
					if(GetExpansion(Src.GetMacroDef(Text, Last.Start)) != Expansion::Loop) Scopes.back().BodyItem = Macros.size() - 1;
				}
			}
		}
		std::string_view Name;
		if(Kind == ScopeKind::Class) {
			// 型の名前は，基底の並びの前の最後の名前である
			for(
				uint32_t Idx = 0;
				Idx < Current.Tokens.size() && Current.Tokens[Idx].Kind != TokenKind::Colon;
				Idx = std::max(Idx, Current.Tokens[Idx].Match) + 1
			) if(Current.Tokens[Idx].Kind == TokenKind::Name) Name = GetText(Current.Tokens[Idx]);
		}
		Scopes.push_back({Kind, Start, Name, ValCount, IsInit});
		// 終了
		return;
	}

	/**
	 * 波括弧の閉じを読む関数
	 * 宣言を終える場合に，其のトークン数 N に対し O(N)
	 * @param End 波括弧の閉じの後の位置
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void LeaveBody(const uint32_t End) {
		// 中の宣言の終了と，外の宣言への本体の追加
		Finish();
		// 対の無い閉じの終了
		if(Scopes.size() < 2) return;
		const ScopeKind Kind = Scopes.back().Kind;
		const uint32_t Start = Scopes.back().Start;
		const bool IsInit = Scopes.back().IsInit;
		Vals.resize(Scopes.back().ValCount);
		Scopes.pop_back();
		if(Kind != ScopeKind::Decl && Kind != ScopeKind::Block && Scopes.back().Kind != ScopeKind::Opaque) {
			Push(IsInit ? TokenKind::Assign : TokenKind::Body, Start, End);
		}
		// 終了
		return;
	}

	/**
	 * 読取中の宣言へトークンを加える関数
	 * 償却 O(1)，見出を持つ宣言の丸括弧の閉じは，中のトークン数 N に対し O(N)
	 * @param Kind トークンの種別
	 * @param Start 本文の始まり
	 * @param End 本文の終わり
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void Push(const TokenKind Kind, const uint32_t Start, const uint32_t End) {
		// 括弧の対の記録
		Declaration &Current = Scopes.back().Current;
		std::vector<Token> &Tokens = Current.Tokens;
		if(Kind == TokenKind::Close || Kind == TokenKind::End) {
			// 対の無い `<` は比較の演算子である
			for(; !Current.Opens.empty() && Tokens[Current.Opens.back()].Kind == TokenKind::Less; Current.Opens.pop_back()) {
				Tokens[Current.Opens.back()].Kind = TokenKind::Other;
			}
		}
		const uint32_t Idx = static_cast<uint32_t>(Tokens.size());
		Tokens.push_back({Kind, Start, End});
		Current.HasError = Current.HasError || End <= ErrorEnd;
		if(
			(Kind == TokenKind::End || Kind == TokenKind::Close) && Scopes.back().Kind == ScopeKind::Block && Current.Opens.size() == 1 &&
			Current.Opens.back() && Tokens[Current.Opens.back() - 1].Kind == TokenKind::Word &&
			Tokens[Current.Opens.back()].Kind == TokenKind::Open
		) {
			// 制御の語に続く括弧は，初期化の文又は条件の宣言から始まる（終端を含む括弧は，宣言の括弧でない）
			ReadDeclaration(Current.Opens.back() + 1, Idx);
			if(Kind == TokenKind::End) Tokens[Current.Opens.back()].Kind = TokenKind::Other;
		}
		if(Kind == TokenKind::Close) {
			// 対の無い閉じの終了
			if(Current.Opens.empty()) return;
			const uint32_t Open = Current.Opens.back();
			Current.Opens.pop_back();
			Tokens[Open].Match = Idx;
			Tokens[Idx].Match = Open;
			// 種別の語で型を書く関数の宣言子は，後の波括弧を関数の本体とする
			if(
				Current.HeadBody && Current.Opens.empty() && Tokens[Open].Kind == TokenKind::Open &&
				Current.NameCount > (Tokens[Open - 1].Kind == TokenKind::Name ? 1U : 0U) && GetParamsFit(Open) > FunctionFit::Possible
			) Current.HeadBody.reset();
		}
		// 括弧の中のトークンの終了
		if(!Current.Opens.empty()) {
			if(Kind == TokenKind::Open || Kind == TokenKind::Index || Kind == TokenKind::Attribute || Kind == TokenKind::Less) {
				Current.Opens.push_back(Idx);
			}
			// 終了
			return;
		}
		Current.HasOnlyWords = Current.HasOnlyWords && Kind == TokenKind::Word;
		switch(Kind) {
		case TokenKind::Name:
		case TokenKind::Type:
			++Current.NameCount;
			break;
		case TokenKind::Head:
			if(!Current.HeadBody) {
				const std::string_view Text = Src.GetCodeText().substr(Start, End - Start);
				Current.HeadBody = Text == "enum" ? ScopeKind::Enum : Text == "namespace" ? ScopeKind::Decl : ScopeKind::Class;
			}
			break;
		case TokenKind::Pointer:
			Current.HeadBody.reset();
			break;
		case TokenKind::Assign:
			Current.HasAssign = true;
			break;
		case TokenKind::Colon:
			Current.HasMemberInits = Current.HasParen && !Current.HeadBody;
			break;
		case TokenKind::Open:
			Current.HasParen = true;
			Current.Opens.push_back(Idx);
			break;
		case TokenKind::Index:
		case TokenKind::Attribute:
		case TokenKind::Less:
			Current.Opens.push_back(Idx);
			break;
		default:
			break;
		}
		// 終了
		return;
	}

	/**
	 * 葉を読む関数
	 * 平均 O(1)，宣言を終える葉は，其のトークン数 N に対し O(N)
	 * @param Node 空でない葉
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	void ReadLeaf(const TSNode Node) {
		// 波括弧と，宣言の終わりの確定
		const std::string_view Text = Src.GetView(Node);
		uint32_t Start = Src.GetStart(Node);
		const uint32_t End = Src.GetEnd(Node);
		if(Text == "{" || Text == "}") {
			if(Text == "{") EnterBody(Start, false);
			else LeaveBody(End);
			// 波括弧を読んだ事の終了
			return;
		}
		// 宣言を読まない範囲の終了
		if(Scopes.back().Kind == ScopeKind::Opaque) return;
		// 本体に `else` が続く項目は，条件分岐の見出である
		if(
			const std::optional<size_t> Idx = std::exchange(Scopes.back().BodyItem, {});
			Idx && Src.GetProfile().IsSpelling(Text, Core::Word::AlternateBranch)
		) Macros[*Idx].Head = CondHead;
		Declaration &Current = Scopes.back().Current;
		TokenKind Kind = GetKind(Node);
		// 演算子の関数の名前の記号は，宣言の構文の記号として働かない
		if(
			!Current.Tokens.empty() && Current.Tokens.back().Kind == TokenKind::Operator &&
			!IsIdentifierChar(static_cast<unsigned char>(Text.front())) && Kind != TokenKind::Open && Kind != TokenKind::Index &&
			Kind != TokenKind::Scope
		) Kind = TokenKind::Other;
		// パーサーが２つに分けた有効範囲の区切の，前の葉の終了（後の葉で１つと読む）
		if(Kind == TokenKind::Colon && Src.GetCodeText().substr(Start).starts_with("::")) return;
		if(Kind == TokenKind::Colon && Start && Src.GetCodeText()[Start - 1] == ':') {
			--Start;
			Kind = TokenKind::Scope;
		}
		// 有効範囲の区切には名前だけが続く
		if(Kind == TokenKind::Type && !Current.Tokens.empty() && Current.Tokens.back().Kind == TokenKind::Scope) Kind = TokenKind::Name;
		if(Kind == TokenKind::Less) {
			// 型引数・型仮引数の並びは，名前又は語に続く
			const TokenKind Previous = Current.Tokens.empty() ? TokenKind::Other : Current.Tokens.back().Kind;
			if(Previous != TokenKind::Name && Previous != TokenKind::Word || Current.HasAssign) Kind = TokenKind::Other;
		} else if(Text == ">" || Text == ">>") {
			// 開きの数の揃う閉じは，囲む範囲を１つのトークンに纏める
			const std::span<const uint32_t> Opens(Current.Opens);
			if(
				Opens.size() >= Text.size() && std::ranges::all_of(
					Opens.last(Text.size()),
					[&Current](const uint32_t Open) -> bool {
						// 山括弧の開きかの返戻
						return Current.Tokens[Open].Kind == TokenKind::Less;
					}
				)
			) {
				const uint32_t First = Opens[Opens.size() - Text.size()];
				Start = Current.Tokens[First].Start;
				Kind = TokenKind::Angle;
				Current.Tokens.resize(First);
				Current.Opens.resize(Opens.size() - Text.size());
			}
		}
		if(Current.Opens.empty()) {
			// 条件演算子のコロンはラベルの終端でない
			if(Text == "?") ++Current.Questions;
			else if(Kind == TokenKind::Colon && Current.Questions) {
				--Current.Questions;
				Kind = TokenKind::Other;
			}
			if(
				Kind == TokenKind::Colon && !Current.HeadBody && !Current.HasAssign &&
				(Scopes.back().Kind == ScopeKind::Block || Scopes.back().Kind == ScopeKind::Class && CanReadAccess() || Current.HasOnlyWords)
			) {
				// ラベルとアクセス指定子は宣言の外に在る
				Scopes.back().Current = {};
				// 終了
				return;
			}
			if(Kind == TokenKind::Comma && Scopes.back().Kind == ScopeKind::Enum) {
				Finish();
				// 列挙子を終えた事の終了
				return;
			}
		}
		Push(Kind, Start, End);
		// 前の文に属さない `else` の後は，独立した文として読む
		if(
			Scopes.back().Kind == ScopeKind::Block && Scopes.back().Current.Tokens.size() == 1 &&
			Src.GetProfile().IsSpelling(Text, Core::Word::AlternateBranch)
		) {
			Scopes.back().Current.HasError = true;
			Scopes.back().Current.StmtStart = 1;
		}
		if(Kind == TokenKind::End && Scopes.back().Current.Opens.empty()) Finish();
		else if(Kind == TokenKind::Word && Text == "typedef") Scopes.back().Current.IsTypedef = true;
		// 終了
		return;
	}

	/**
	 * ディレクティブの論理行の終わりの記録関数
	 * 読む論理行の長さ B に対し O(B)
	 * @param Start 論理行の中の，コメントの外の位置
	 */
	void EndDirective(const uint32_t Start) {
		// 行継続でない最初の改行の探索
		const std::string_view Code = Src.GetCodeText();
		const Core::NotationRules &Notation = Src.GetRules().Notation;
		size_t End = Code.find('\n', Start);
		while(
			End != std::string_view::npos &&
			!EndsLogicalLine(Code.substr(Start, End + 1 - Start), Notation.LineSplices, Notation.CanSpliceAfterSpaces)
		) End = Code.find('\n', End + 1);
		DirectiveEnd = static_cast<uint32_t>(std::min(End, Code.size() - 1) + 1);
		// 終了
		return;
	}

	/**
	 * ノードを読み，子へ降りるかを決める関数
	 * エラーの無い宣言・関数の定義・本体は，子へ降りずに１つの範囲として読む
	 * 平均 O(1)，宣言を終えるノードは，其のトークン数 N に対し O(N)，ディレクティブは更に論理行の長さ B に対し O(B)
	 * @param Child 先行順のノード
	 * @param Parent 親のノード
	 * @return 子の葉を読むか
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 */
	bool ShouldDescend(const ParsedChild &Child, const TSNode Parent) {
		// 宣言のトークンでないノードの除外
		const uint32_t Start = Child.GetStart();
		while(NextKnown < KnownStarts.size() && KnownStarts[NextKnown] < Start) ++NextKnown;
		const bool HasKnown = NextKnown < KnownStarts.size() && KnownStarts[NextKnown] < Child.End;
		// 見出の閉括弧又は本体を導く語の後は，パーサーが本体のフィールドを失っても独立した文として読む
		if(
			(Child.HasError || HasKnown && KnownStarts[NextKnown] == Start) && Scopes.back().Kind == ScopeKind::Block &&
			Scopes.back().Current.Opens.empty() && !Scopes.back().Current.Tokens.empty()
		) {
			Declaration &Current = Scopes.back().Current;
			const Token &Prev = Current.Tokens.back();
			const bool IsControl = Src.Is(Parent, Core::Role::IfStmtNode) || Src.Is(Parent, Core::Role::Loop);
			const Core::SyntaxRules &Rules = Src.GetRules();
			// 本体の途中に割当てられたフィールドで，既に読んだ修飾語を飛ばさない
			const bool IsHeaderEnd = Prev.Kind == TokenKind::Close && Prev.Match &&
			Rules.HasTokenRole(GetText(Current.Tokens[Prev.Match - 1]), Core::Role::ControlKeyword);
			if(
				IsControl && (
					IsHeaderEnd || !Current.StmtStart && (
						Child.Fields &
						(Src.GetProfile().GetFieldBits(Core::ChildRole::Body) | Src.GetProfile().GetFieldBits(Core::ChildRole::Consequence)) ||
						Src.IsError(Child.Node) && Prev.Kind == TokenKind::Close
					)
				) || Src.Is(Parent, Core::Role::AlternativeClause) && Rules.HasTokenRole(GetText(Prev), Core::Role::ElseKeyword) ||
				Rules.HasTokenRole(GetText(Prev), Core::Role::IterationBodyDelimiterToken) && Current.StmtStart + 1 == Current.Tokens.size()
			) Current.StmtStart = static_cast<uint32_t>(Current.Tokens.size());
		}
		if(Src.IsError(Child.Node)) ErrorEnd = std::max(ErrorEnd, Child.End);
		if(Start == Child.End || Src.IsError(Child.Node)) {
			// 必須トークンの欠落と，途中のエラー領域は，読取中の宣言のエラーとする
			Declaration &Current = Scopes.back().Current;
			Current.HasError = Current.HasError || !Current.Tokens.empty();
			// 本文の無いノードの返戻
			if(Start == Child.End) return false;
		}
		if(Start < DirectiveEnd) {
			// 行を跨ぐコメントの後のトークンも，同じディレクティブの論理行に在る
			if(Src.Is(Child.Node, Core::Role::Comment) && Child.End > DirectiveEnd) EndDirective(Child.End);
			// ディレクティブの論理行の中の返戻
			return Child.End > DirectiveEnd;
		}
		// コメントの返戻
		if(Src.Is(Child.Node, Core::Role::Comment)) return false;
		if(
			const bool IsInDef = Src.Is(Parent, Core::Role::FunctionDef);
			Src.Is(Child.Node, Core::Role::Decl) && (IsInDef || Src.IsError(Parent))
		) if(const std::optional<bool> IsOldStyle = IsOldStyleParam(Src.GetView(Child.Node))) {
			Declaration &Current = Scopes.back().Current;
			const uint32_t Open = Current.Tokens.back().Match;
			// 空へ展開する呼出の実引数は，後の宣言と同名でも旧式の仮引数ではない
			const Token &Name = Current.Tokens[Open ? Open - 1 : Open];
			const ParsedTree::MacroDef Def = Src.GetMacroDef(GetText(Name), Name.Start);
			if(Def.IsFunctionLike && GetExpansion(Def) == Expansion::Empty) Current.HasError = true;
			else if(*IsOldStyle) {
				// 関数の見出と本体の間に置く仮引数の宣言は，見出と別の宣言である
				if(IsInDef) Finish();
			// 型を前に置く名前の並びが，仮引数でない名前の宣言を従える構文は，見出の誤読である
			} else if(Src.HasError(Parent) && Open > 1) Current.HasError = Current.HasFalseHead = true;
		}
		const std::string_view Text = Src.GetView(Child.Node);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Child.Relation);
		const bool HasChildren = !Children.empty();
		// 外の本体の閉じを終端の前に取り込んだ構文も，閉じの前で終端を欠く
		const bool HasStrayClose = Children.size() > 2 && Src.IsError(Children[Children.size() - 2].Node) &&
		Src.GetView(Children[Children.size() - 2].Node).starts_with('}');
		// 終端の欠落で終わる構文は，始まりから宣言のエラーとする
		if(HasStrayClose || HasChildren && Children.back().IsMissing) {
			Scopes.back().Current.HasError = true;
			// 終端は後のコメントの後へ補われる為，終わりはコメントを除いた最後の子から求める
			for(const ParsedChild &Part : Children.first(Children.size() - (HasStrayClose ? 2 : 1)) | std::views::reverse) {
				if(Src.Is(Part.Node, Core::Role::Comment)) continue;
				Scopes.back().Current.MissingEnd = Part.End;
				break;
			}
		}
		// 実引数の記号と前処理の見出を，入力の走査で確定したディレクティブに従って区別する
		if(
			!HasChildren && Text.starts_with('#') &&
			std::ranges::binary_search(Src.DirectiveLines, Src.OffsetInInput(Start), {}, &std::pair<uint32_t, uint32_t>::first)
		) {
			// 条件付前処理は宣言の終わりを選ぶ為，宣言は其の前迄の並びで，終端の欠落で終わる宣言と同じく読む
			Scopes.back().Current.HasError = true;
			EndDirective(Start);
			Finish();
			// 境界を確定出来ないディレクティブの続きは独立したマクロと読まない（整形仕様 5.4）
			Scopes.back().Current.HasBrokenDirective = Src.Is(Parent, Core::Role::PreprocLine) && Src.HasError(Parent);
			Scopes.back().Suffixed.reset();
			// ディレクティブの返戻
			return false;
		}
		while(NextDef < Defs.size() && Defs[NextDef].first < Start) ++NextDef;
		const bool HasDef = NextDef < Defs.size() && Defs[NextDef].first < Child.End;
		// クラス等の見出を関数の定義と読んだ範囲は，エラーの在る宣言と同じく読む
		if(HasDef && Defs[NextDef] == std::pair(Start, Child.End)) ErrorEnd = std::max(ErrorEnd, Child.End);
		if(HasChildren && !Child.HasError && !HasDef && !HasKnown) {
			if(
				Scopes.back().Current.Tokens.empty() && Child.End > ErrorEnd && Text.ends_with('}') &&
				Src.Is(Child.Node, Core::Role::FunctionDef) && !StartsWithHead(Text, Start)
			) {
				// 関数の本体の後の宣言は，前の見出に続かない
				Scopes.back().Suffixed.reset();
				// 見出と本体を読めた関数の定義の返戻
				return false;
			}
			// 式の中と，文の終端迄を持つ宣言の返戻（見出を読めて居ない本体のメンバーは，文の並びとして読まれた為に除く）
			// 見出へ展開するマクロの後は，後の `else` 迄を１つの文として読む
			if(
				Scopes.back().Kind == ScopeKind::Opaque || Scopes.back().Current.Tokens.empty() && Text.ends_with(';') &&
				(Scopes.back().Kind != ScopeKind::Class || Child.End > ErrorEnd) && !StartsWithHead(Text, Start)
			) {
				Scopes.back().BodyItem.reset();
				// 読まずに済む構文の返戻
				return false;
			}
			if(
				Text.starts_with('{') && Text.ends_with('}') && (Scopes.back().Current.HeadBody != ScopeKind::Class || Child.End > ErrorEnd)
			) {
				// 本体と初期値の区別
				const bool IsInit = !Scopes.back().Current.HasMemberInits && HasInitVal(Src, Child.Node);
				if(IsInit && Scopes.back().Current.MissingEnd == Child.End && EndsWithParams()) {
					// 初期値の後には終端が要る為，終端の無い関数の宣言子に続く波括弧は，終端の無いマクロの項目を含む関数の本体である
					ErrorEnd = std::max(ErrorEnd, Child.End);
					// 本体の葉を読む事の返戻
					return true;
				}
				EnterBody(Start, IsInit);
				LeaveBody(Child.End);
				// 本体の返戻
				return false;
			}
			if(Src.Is(Child.Node, Core::Role::StrLikeAll)) {
				Push(TokenKind::Literal, Start, Child.End);
				// 文字列のリテラルの返戻
				return false;
			}
			if(Src.Is(Child.Node, Core::Role::DeclaratorConstraint)) {
				// 制約の節の中の名前は，宣言の指定子でない
				Push(TokenKind::Word, Start, Child.End);
				// 制約の節の返戻
				return false;
			}
		}
		if(!HasChildren) ReadLeaf(Child.Node);
		// 子の葉を読む事の返戻
		return HasChildren;
	}

	/**
	 * 解析済のソースの全ての宣言を読むコンストラクター
	 * ノード数 V と，宣言を確認出来ない定義の収集費用 D，非マクロの事実の照会の費用 Q，読んだ名前の数 M，初めて読む置換列の長さ B に対し平均 O(V Q + D + M log(M + 1) + B)
	 * @param Tree 解析済のソース
	 * @param HasFact 範囲の名前が非マクロの事実を持つかの照会
	 * @param HasCandidates 項目以外に読直す宣言が在るか
	 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
	 * @throws std::bad_alloc 作業列を確保出来ない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノード又は記号が表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求された場合
	 */
	DeclarationReader(const ParsedTree &Tree, std::function<bool(uint32_t, uint32_t, bool)> HasFact, const bool HasCandidates) :
	Src(Tree), HasFact(std::move(HasFact)), Defs(Tree.Syntax.Relations->MalformedFunctionDefs) {
		// 定義の確定したマクロで始まる文も，エラーの在る宣言と同じく葉から読む
		const std::vector<LineItem> LineItems = CollectLineItems();
		std::ranges::sort(KnownStarts);
		// 読み直す宣言の無い木の終了
		if(!HasCandidates && LineItems.empty() && KnownStarts.empty() && !ts_node_has_error(Src.GetRoot())) return;
		// 根からの葉の読取
		const TSNode Root = Src.GetRoot();
		if(Src.IsError(Root)) ErrorEnd = Src.GetEnd(Root);
		WalkRecordedChildren(
			Src,
			Root,
			[this](const ParsedChild &Child, const std::span<const TSNode> Ancestors) -> bool {
				// 子へ降りるかの返戻
				return ShouldDescend(Child, Ancestors.back());
			}
		);
		for(; !Scopes.empty(); Scopes.pop_back()) Finish();
		std::ranges::sort(Macros, std::less<std::pair<uint32_t, uint32_t>>(), GetRange);
		// エラーの無い宣言・式の文の先頭の項目の追加（エラーの在る外側の宣言で読んだ名前を除く）
		SoundBegin = Readings.size();
		const size_t Count = Macros.size();
		for(const LineItem &Lead : LineItems) {
			const std::span<const Macro> Known = std::span<const Macro>(Macros).first(Count);
			const std::span<const Macro>::iterator Next = std::ranges::lower_bound(Known, std::pair(Lead.Start, 0U), {}, GetRange);
			if(Next != Known.end() && Next->Start < Lead.StmtEnd) continue;
			// 置換列は，名前だけの使用ではオブジェクト形式の，呼出では関数形式の定義だけから読む
			const std::string_view Name = Src.GetCodeText().substr(Lead.Start, Lead.NameEnd - Lead.Start);
			if(Lead.NameEnd == Lead.End && Src.IsStmtPart(Name, Lead.Start)) continue;
			const ParsedTree::MacroDef Def = Src.GetMacroDef(Name, Lead.Start);
			const Expansion Kind = Def.IsFunctionLike == Lead.NameEnd < Lead.End ? GetExpansion(Def) : Expansion::Other;
			Macros.push_back(
				{
					Lead.Start,
					Lead.End,
					Lead.NameEnd,
					Readings.size(),
					Item,
					Lead.IsHead ? CondHead : GetHead(Kind),
					Kind == Expansion::Terminated,
					Lead.IsSplit || Def.State == ParsedTree::MacroState::Defined && (Kind == Expansion::Empty || Kind == Expansion::Other)
				}
			);
			Readings.push_back({{Lead.Start, Lead.StmtEnd}});
		}
		if(Macros.size() > Count) std::ranges::sort(Macros, std::less<std::pair<uint32_t, uint32_t>>(), GetRange);
		// 終了
		return;
	}
};

/**
 * 型の無い関数の定義と読まれたマクロの使用を，本体を従える呼出として読む関数
 * 語と括弧を解析の間だけ補い，投影で除く
 * 使用の数 K，使用から定義迄の深さ H，本文長 B，コメントの総数 C，復元データ数 R に対し O(K(H + log(C + 1)) + B + R)
 * @param Src 解析済のソース
 * @param Heads マクロの使用の始まりと終わり（原文順）
 * @throws std::bad_alloc 編集又は復元データを確保出来ない場合
 * @throws std::length_error 編集後の本文又は作業列が上限を超える場合
 */
void ParseAdapter::ReadMacroBodies(ParsedTree &Src, const std::vector<std::pair<uint32_t, uint32_t>> &Heads) {
	// 使用毎の語と括弧の追加
	std::vector<TextEdit> Edits;
	for(const auto &[Start, End] : Heads) {
		// 本体に `else` が続く使用は，条件分岐の見出である
		uint32_t Def = Src.GetInnermostAt(Start).Relation;
		while(!Src.Is(Src.GetNodeAt(Def).Node, Core::Role::FunctionDef)) Def = Src.Syntax.Relations->Parents.Records[Def].Parent;
		TextEdit::Push(
			Start,
			Start,
			std::string(DeclarationReader::IsBeforeElse(Src, Def) ? DeclarationReader::CondHead : DeclarationReader::LoopHead),
			Edits
		);
		TextEdit::Push(Start, Start, "(", Edits);
		TextEdit::Push(End, End, ")", Edits);
	}
	TextEdit::Apply(Src, Edits, false, &Heads);
	// 補った語の，投影で除く記録（括弧は囲みの組として除く）
	std::vector<LexemeRestoration> Added;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) if(Edit.NewEnd - Edit.NewStart > 1) {
		Added.push_back({Edit.NewStart, Edit.NewEnd, {}, true, false, true});
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

// マクロの候補の照会で共有する，木の世代毎の控え
struct ParseAdapter::MacroFacts {
	ParsedTree::BindingMemo Bindings; // 照会位置と名前毎の束縛
	std::vector<uint32_t> Declarations; // 前順の記録番号毎の最寄の宣言又はエラーの記録番号
};

/**
 * 束縛を作った宣言の始まりと，構文エラーを含むかの取得関数
 * 関数の定義は，本体を除く宣言子のエラーで決める
 * ノード数 N，新たに記録するノード数 K と，宣言子を確認出来ない定義の数 M に対し償却 O(K + log(N + M + 1))
 * @param Src 宣言の関係を記録した解析済のソース
 * @param Pos 束縛の位置
 * @param Declarations 同じ木の最寄の宣言の控え
 * @return 最寄の宣言（無ければ束縛自身）の開始位置と，構文エラーを含むか
 * @throws std::bad_alloc 控えを確保出来ない場合
 * @throws std::length_error 控えの要素数上限を超える場合
 * @throws std::out_of_range 参照するノード又は記号が表に無い場合
 */
std::pair<uint32_t, bool> ParseAdapter::GetBindingDeclaration(
	const ParsedTree &Src,
	const uint32_t Pos,
	std::vector<uint32_t> &Declarations
) {
	// 前順では親の記録が先に確定する為，宣言とエラー以外は親の結果を引き継ぐ
	const uint32_t Target = Src.GetInnermostAt(Pos).Relation;
	constexpr uint32_t None = std::numeric_limits<uint32_t>::max();
	const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	while(Declarations.size() <= Target) {
		const uint32_t Idx = static_cast<uint32_t>(Declarations.size());
		const ParsedChild &Child = Src.GetNodeAt(Idx);
		const Core::RoleSet &Roles = Src.GetProfile().GetKindOf(Child.Symbol).Roles;
		const bool IsBoundary = Src.IsError(Child.Node) || Roles.test(static_cast<size_t>(Core::Role::FunctionDef)) ||
		Roles.test(static_cast<size_t>(Core::Role::TypedDecl)) || Roles.test(static_cast<size_t>(Core::Role::EnumSpecifier)) ||
		Roles.test(static_cast<size_t>(Core::Role::FieldDef)) || Roles.test(static_cast<size_t>(Core::Role::TypeDef));
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		Declarations.push_back(IsBoundary ? Idx : Parent == None ? None : Declarations[Parent]);
	}
	// 宣言の構文に属さない位置の返戻
	if(Declarations[Target] == None) return {Pos, false};
	const TSNode Node = Src.GetNodeAt(Declarations[Target]).Node;
	// 宣言を包む回復の構文の返戻
	if(Src.IsError(Node)) return {Src.GetStart(Node), true};
	// 通常の宣言の返戻
	if(!Src.Is(Node, Core::Role::FunctionDef)) return {Src.GetStart(Node), Src.HasError(Node)};
	// 本体を除く関数の宣言子の返戻
	return {
		Src.GetStart(Node),
		Src.HasError(Src.GetFieldChild(Node, Core::ChildRole::Declarator)) ||
		std::ranges::binary_search(Relations.MalformedFunctionDefs, std::pair(Src.GetStart(Node), Src.GetEnd(Node)))
	};
}

/**
 * マクロの候補の名前が，通常の値・型・関数へ解決するかの判定関数
 * 候補自身と構文エラーを含む宣言の束縛を飛ばし，其の宣言の前で見える束縛を辿る
 * 名前の解決と宣言の照会の費用 Q と，控えの数 K に対し O(Q + log(K + 1))
 * @param Src 宣言の関係を記録した解析済のソース
 * @param Start 名前の始まり
 * @param End 名前の終わり
 * @param Facts 名前と照会位置毎の束縛の控え
 * @param IsTypeOnly 型と確定した名前だけを数えるか
 * @return セミコロン忘れの読みが成り立つ，非マクロの事実を持つ名前か
 * @throws std::bad_alloc 前処理の状態，束縛又は控えを確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws std::out_of_range 参照するノード又は記号が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParseAdapter::HasNonMacroFact(
	const ParsedTree &Src,
	const uint32_t Start,
	const uint32_t End,
	MacroFacts &Facts,
	const bool IsTypeOnly
) {
	// 構文エラーを含まない宣言の束縛は其の儘使い，其の他は宣言の前の位置を辿る
	const auto SkipTo = [&Src, Start, &Facts](const ParsedTree::NameBinding &Binding) -> std::optional<uint32_t> {
		const std::pair<uint32_t, bool> Declaration = GetBindingDeclaration(Src, Binding.Origin, Facts.Declarations);
		// 使える束縛の無と，宣言の始まりの返戻
		return Binding.Origin != Start && !Declaration.second ? std::nullopt : std::optional<uint32_t>(Declaration.first);
	};
	const std::string_view Name = Src.GetCodeText().substr(Start, End - Start);
	// 値と関数を含む事実の照会の返戻
	if(!IsTypeOnly) return Src.IsNonMacroName(Name, Start, SkipTo, &Facts.Bindings);
	// 此の入力の宣言が型として導入した名前は，マクロの状態に依らず型の名前である
	const ParsedTree::NameBinding *const Binding = Src.GetUsableBinding(Name, Start, SkipTo, &Facts.Bindings);
	// 型の束縛が確定したかの返戻
	return Binding && Binding->IsType;
}

/**
 * 宣言の中の，位置から宣言の一部と決まる未展開のマクロを，可逆な属性として読む関数
 * 宣言の構文が要る名前を後ろから取り，残る名前を未展開のマクロの呼出と読む（整形仕様 5.4）
 * 宣言の先頭のマクロは，其れだけで完結する呼出とも読める為，其の宣言を読み替えない
 * 文の並びの中で，単独の行に在る先頭の名前又は呼出の後が其れだけで文と読める宣言・式の文は，先頭を終端の無いマクロの項目と読む
 * 読み替えた後にエラーの残る宣言と，綴りを１つの構文と読めない宣言は，其の宣言の読み替えを全て戻す（終端の無いマクロの項目は，全体を１つの語と読み直す）
 * ノード数 N，本文長 B，復元データ数 R，解析費用 P，前処理の状態の収集の費用 M，宣言の収集の費用 D，非マクロの事実を照会する名前と位置の組の数 K，組毎の名前の解決と宣言の照会の費用 Q に対し O(N + B + R + P + M + D + K(Q + log(K + R + 1)))
 * @param Src 宣言の構造と束縛を照会する解析済のソース
 * @param UnreadableOffsets 構造だけを確定して保護する宣言の，原文の位置の格納先
 * @return マクロの項目を読み替え，後の波括弧の対応が変わり得るか
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::runtime_error マクロの宣言子を確かめるパーサーを初期化出来ない場合
 * @throws std::bad_alloc 編集，復元データ又は事実の控えを確保出来ない場合
 * @throws std::length_error 編集後の本文又は作業列が上限を超える場合
 * @throws std::out_of_range 参照するノード又は記号が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParseAdapter::RepairInnerMacros(ParsedTree &Src, std::vector<uint32_t> &UnreadableOffsets) {
	// 関数の宣言子の無い定義と，マクロの項目と読める名前の収集
	const uint32_t DefCount = SyntaxParser::CountMalformedCDefs(Src);
	// 文法がラベルと読んだアクセス指定子は型の本体だけに置ける為，見出の呼出を解析の間だけ型の属性に置く
	std::vector<TSNode> TypeHeads;
	if(!Src.Syntax.Relations->MacroHeaders.empty()) for(const uint32_t Idx : Src.Syntax.Relations->FunctionDefCandidates) {
		const ParsedChild &Def = Src.GetNodeAt(Idx);
		if(!std::ranges::binary_search(Src.Syntax.Relations->MacroHeaders, Def.GetStart())) continue;
		std::vector<TSNode> Lists{Src.GetFieldChild(Def.Node, Core::ChildRole::Body)};
		while(!Lists.empty()) {
			const TSNode List = Lists.back();
			Lists.pop_back();
			for(const ParsedChild &Part : Src.GetChildrenOf(List)) {
				if(Src.Is(Part.Node, Core::Role::PreprocBranch)) Lists.push_back(Part.Node);
				if(!Src.Is(Part.Node, Core::Role::LabeledStmt)) continue;
				if(Src.GetProfile().IsAccessWord(Src.GetView(ts_node_child(Part.Node, 0)))) {
					TypeHeads.push_back(Src.GetFieldChild(Def.Node, Core::ChildRole::Declarator));
					Lists.clear();
					break;
				}
			}
		}
	}
	Src.CollectMacroStates();
	MacroFacts Facts;
	const auto HasFact = [&](const uint32_t Use, const uint32_t End, const bool IsTypeOnly) -> bool {
		// 同じ控えを使う事実の照会の返戻
		return HasNonMacroFact(Src, Use, End, Facts, IsTypeOnly);
	};
	DeclarationReader Reader(Src, HasFact, DefCount || !TypeHeads.empty());
	// 読み替える項目も見出も無い木の返戻
	if(Reader.Macros.empty() && TypeHeads.empty()) return false;
	// 名前の何れかが非マクロの事実を持つ宣言と，既存の可逆な準備と重なる宣言は，読み替えない
	std::vector<bool> IsReadable(Reader.Readings.size(), true);
	for(const DeclarationReader::Macro &Name : Reader.Macros) if(IsReadable[Name.Owner] && Name.Start < Name.End) {
		const std::vector<LexemeRestoration>::const_iterator Next =
		std::ranges::upper_bound(std::as_const(Src.LexemeRestorations), Name.Start, std::less<uint32_t>(), &LexemeRestoration::End);
		IsReadable[Name.Owner] =
		(Next == Src.LexemeRestorations.end() || Next->Start >= Name.End) && !HasFact(Name.Start, Name.NameEnd, false);
	}
	// 終端の無いマクロの項目と，綴りの儘読めず，全体を１つの語と読む項目
	std::vector<bool> IsItem(Reader.Readings.size()), IsOpaque(Reader.Readings.size());
	for(const DeclarationReader::Macro &Name : Reader.Macros) if(Name.Reading == DeclarationReader::Item) IsItem[Name.Owner] = true;
	const auto ApplyReadings = [&] -> void {
		// 解析用の綴りへの編集と，其の範囲を元の綴りへ戻す記録の組（補う括弧は，囲みの組として除く為に記録を持たない）
		std::vector<std::pair<TextEdit, std::optional<LexemeRestoration>>> Parts;
		std::vector<std::pair<uint32_t, uint32_t>> Heads;
		const auto Push =
		[&](const uint32_t Start, const uint32_t End, const std::string_view Reading, std::optional<LexemeRestoration> Record) -> void {
			// 既に解析用の綴りである範囲を除く追加（適用されない編集は，位置の対応を持たない）
			if(Src.GetCodeText().substr(Start, End - Start) != Reading) {
				Parts.emplace_back(TextEdit{.StartPos = Start, .EndPos = End, .NewText = std::string(Reading)}, std::move(Record));
			}
			// 終了
			return;
		};
		// 型の語と属性の囲みだけを補い，呼出と其の実引数を元の構文の儘投影する
		for(const TSNode Head : TypeHeads) {
			const uint32_t Start = Src.GetStart(Head), End = Src.GetEnd(Head);
			for(const std::string_view Token : {"struct", " ", "__attribute__", "(", "("}) {
				Push(Start, Start, Token, LexemeRestoration{0, 0, {}});
			}
			for(unsigned Idx = 0; Idx < 2; ++Idx) Push(End, End, ")", LexemeRestoration{0, 0, {}});
		}
		uint32_t ReplacedEnd = 0; // 解析用の綴りへ全体を換えたマクロの終わり
		bool WasEmpty = false;
		for(const DeclarationReader::Macro &Name : Reader.Macros) {
			// 換えるマクロの実引数の中の項目は，外側の綴りの一部として読む
			if(Name.Start < ReplacedEnd) IsReadable[Name.Owner] = false;
			if(!IsReadable[Name.Owner]) continue;
			// 空白だけを挟む空の使用は１つのコメントで読み，使用毎の範囲を投影へ渡す（整形仕様 2.1，10.2）
			const bool IsEmpty = Name.Reading == DeclarationReader::Empty;
			if(
				std::exchange(WasEmpty, IsEmpty) && IsEmpty &&
				Src.GetCodeText().substr(ReplacedEnd, Name.Start - ReplacedEnd).find_first_not_of(" \t\n\r\v\f") == std::string_view::npos
			) {
				auto &[Edit, Record] = Parts.back();
				if(Record->MacroUses.empty()) Record->MacroUses.emplace_back(0, ReplacedEnd - Edit.StartPos);
				Record->MacroUses.emplace_back(Name.Start - Edit.StartPos, Name.End - Edit.StartPos);
				Record->Original.append(Src.GetCodeText().substr(ReplacedEnd, Name.End - ReplacedEnd));
				Edit.EndPos = ReplacedEnd = Name.End;
				continue;
			}
			if(!Name.Head.empty()) {
				// 補う語と括弧は，投影で除いて本体を従えるマクロの項目を示す
				Push(Name.Start, Name.Start, Name.Head, LexemeRestoration{0, 0, {}, true, false, true});
				Push(Name.Start, Name.Start, "(", std::nullopt);
				Heads.emplace_back(Name.Start, Name.End);
				// 型名と宣言子を別々の語として読み，解析用の区切は投影で除く
				if(!IsOpaque[Name.Owner]) for(const uint32_t Start : Name.Declarators) {
					Push(Start, Start, ",", LexemeRestoration{0, 0, {}, true, false, true});
				}
			}
			if(!IsItem[Name.Owner] || IsOpaque[Name.Owner]) {
				// 挿入した値の記号は元のトークンを持たず，ラベルは語の綴りだけを戻す
				const bool IsMacro = Name.Start < Name.End && Name.Reading != DeclarationReader::Label;
				const std::string_view Original = Src.GetCodeText().substr(Name.Start, Name.End - Name.Start);
				// 返戻の語は解析した文の役割を保ち，綴りだけを戻す
				const bool IsAttribute = IsMacro && Name.Reading != DeclarationReader::Return;
				LexemeRestoration Record{0, 0, std::string(Original), Name.Start == Name.End, IsMacro, IsMacro, IsAttribute};
				// 空の呼出は宣言の修飾語でも，普通の式の位置と同じく実引数を投影する（整形仕様 2.1）
				if(IsMacro && Name.NameEnd < Name.End) {
					const ParsedTree::MacroDef Def = Src.GetMacroDef(Original.substr(0, Name.NameEnd - Name.Start), Name.Start);
					if(Def.IsFunctionLike && Reader.GetExpansion(Def) == DeclarationReader::Expansion::Empty) {
						Record.MacroUses.emplace_back(0, Name.End - Name.Start);
					}
				}
				Push(Name.Start, Name.End, Name.Reading, std::move(Record));
				ReplacedEnd = Name.End;
			}
			if(!Name.Head.empty()) Push(Name.End, Name.End, ")", std::nullopt);
			// 補う終端は，投影で除いてマクロの項目を示す
			else if(IsItem[Name.Owner]) {
				LexemeRestoration Record{0, 0, {}, true, false, true};
				Record.IsSettledEnd = Name.IsSettledEnd;
				Record.IsSplitStmtEnd = Name.IsSplitEnd;
				Push(Name.End, Name.End, ";", std::move(Record));
			}
		}
		// 読み替える名前の無い場合の終了
		if(Parts.empty()) return;
		// 項目の実引数の中の項目は外側の項目より先に終わる為，編集と記録を共に適用の順へ並べる
		std::ranges::stable_sort(Parts, TextEdit::IsBefore, &std::pair<TextEdit, std::optional<LexemeRestoration>>::first);
		std::vector<TextEdit> Edits;
		Edits.reserve(Parts.size());
		for(auto &[Edit, Record] : Parts) Edits.push_back(std::move(Edit));
		TextEdit::Apply(Src, Edits, false, &Heads);
		std::vector<LexemeRestoration> Added;
		for(size_t Idx = 0; Idx < Parts.size(); ++Idx) if(std::optional<LexemeRestoration> &Record = Parts[Idx].second) {
			const AppliedEdit &Edit = Src.EditBatches.back()[Idx];
			Record->Start = Edit.NewStart;
			Record->End = Edit.NewEnd;
			Added.push_back(std::move(*Record));
		}
		MergeLexemeRestorations(Src, Added);
		// 終了
		return;
	};
	// 読み替える前の本文と控えの保存
	const EditSnapshot Before(Src);
	ApplyReadings();
	// 読み替える宣言の無い入力の返戻
	if(Src.EditBatches.size() == Before.BatchCount) return false;
	// 読み替えた後に残るエラーのトークン（欠落は直前の字）の，原文順の収集
	std::vector<std::pair<uint32_t, uint32_t>> Errors, Regions;
	if(SyntaxParser::CountMalformedCDefs(Src)) for(const auto &[Start, End] : Src.Syntax.Relations->MalformedFunctionDefs) {
		Errors.emplace_back(Start, Start + 1);
	}
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const ParsedChild &Child, const std::span<const TSNode> Ancestors) -> bool {
			if(Child.IsMissing && DeclarationReader::IsName(Src, Child.Node)) {
				// 元の文法は，宣言子の無い宣言の前に指定子を受理しない為，名前の欠落は誤読を示さない（型の本体を含む宣言は，欠落に依り本体の全体が保護される為に読み替えない）
				if(!ts_node_is_null(Src.GetFieldChild(Src.GetFieldChild(Ancestors.back(), Core::ChildRole::Type), Core::ChildRole::Body))) {
					Errors.emplace_back(Child.GetStart(), Child.GetStart() + 1);
				}
				// 欠落した名前の中へ降りない事の返戻
				return false;
			}
			if(
				Src.GetChildrenAt(Child.Relation).empty() && (Child.IsMissing || Src.IsError(Child.Node) || Src.IsError(Ancestors.back())) &&
				!Src.Is(Child.Node, Core::Role::Comment)
			) Errors.emplace_back(Child.GetStart() - (Child.IsMissing && Child.GetStart() ? 1 : 0), Child.End);
			// 読めた構文を囲むエラー領域は，全体が１つの宣言の中に在る時だけ，其の宣言の誤読を示す
			if(Src.IsError(Child.Node)) Regions.emplace_back(Child.GetStart(), Child.End);
			// エラーの中へ降りる事の返戻
			return Child.HasError;
		}
	);
	// エラー無く別々の構文に分れた綴りも，其の宣言の誤読を示す
	for(const LexemeRestoration &Restoration : Src.LexemeRestorations) {
		if(Restoration.IsMacroAttribute && !DeclarationReader::IsReadAsOne(Src, Restoration.Start, Restoration.End)) {
			Errors.emplace_back(Restoration.Start, Restoration.End);
		}
	}
	std::ranges::sort(Errors);
	const std::vector<AppliedEdit> &Batch = Src.EditBatches.back();
	const auto MoveOffset = [&Batch](const uint32_t Pos) -> uint32_t {
		const std::vector<AppliedEdit>::const_iterator Next =
		std::ranges::upper_bound(Batch, Pos, std::less<uint32_t>(), &AppliedEdit::End);
		// 前の編集の長さの差を加えた位置の返戻
		return Next == Batch.begin() ? Pos : Pos - std::prev(Next)->End + std::prev(Next)->NewEnd;
	};
	bool HasFailure = false;
	// 見出の囲みを１つの式として投影出来ない項目は，項目全体を１語に換えても囲みが残る為，読み替えない
	if(!Src.GetSyntheticGroups().empty()) {
		const std::vector<std::pair<uint32_t, uint32_t>> Ranges = CollectErrorRanges(Src);
		const std::unordered_map<uint64_t, TSNode> Nodes = CollectParenNodes(Src, Src.GetSyntheticGroups());
		for(const DeclarationReader::Macro &Name : Reader.Macros) if(!Name.Head.empty() && IsReadable[Name.Owner]) {
			const std::vector<AppliedEdit>::const_iterator First =
			std::ranges::lower_bound(Batch, Name.Start, std::less<uint32_t>(), &AppliedEdit::Start);
			const uint32_t Open = First->NewStart + static_cast<uint32_t>(Name.Head.size());
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Group =
			std::ranges::lower_bound(Src.GetSyntheticGroups(), Open, {}, &std::pair<uint32_t, uint32_t>::first);
			if(
				Group == Src.GetSyntheticGroups().end() || Group->first != Open || !IsSyntheticWrapper(Src, Ranges, Nodes, Open, Group->second)
			) {
				IsReadable[Name.Owner] = false;
				HasFailure = true;
			}
		}
	}
	for(size_t Idx = 0; Idx < IsReadable.size(); ++Idx) if(IsReadable[Idx]) {
		const bool IsRead = std::ranges::none_of(
			Reader.Readings[Idx],
			[&](const std::pair<uint32_t, uint32_t> &Range) -> bool {
				const uint32_t Start = MoveOffset(Range.first), End = MoveOffset(Range.second);
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Next =
				std::ranges::upper_bound(Errors, Start, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::second);
				const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Region =
				std::ranges::lower_bound(Regions, Start, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::first);
				// 範囲と重なるエラーのトークン又は範囲の中のエラー領域が在るかの返戻
				return Next != Errors.end() && Next->first < End || Region != Regions.end() && Region->second <= End;
			}
		);
		// エラーの無い宣言・式の文から読んだ項目は，後の文を読めなければ元の文へ戻す
		IsOpaque[Idx] = !IsRead && IsItem[Idx] && Idx < Reader.SoundBegin;
		IsReadable[Idx] = IsRead || IsOpaque[Idx];
		HasFailure = HasFailure || !IsRead;
	}
	for(const size_t Idx : Reader.Uncertain) if(IsReadable[Idx]) {
		UnreadableOffsets.push_back(Src.OffsetInInput(MoveOffset(Reader.Readings[Idx].front().first)));
	}
	// 空の使用も，初期値と読まれた波括弧を本体へ戻し，後の文の所属を変え得る
	const bool HasReadItem = std::ranges::any_of(
		Reader.Macros,
		[&IsItem, &IsReadable](const DeclarationReader::Macro &Name) -> bool {
			// 波括弧の対応を変え得る読替かの返戻
			return IsReadable[Name.Owner] && (IsItem[Name.Owner] || Name.Reading == DeclarationReader::Empty);
		}
	);
	// 全ての宣言を読めた場合の返戻
	if(!HasFailure) return HasReadItem;
	// 読み替える前の本文と控えへ戻し，読めた宣言だけの読替
	Before.Restore(Src);
	ApplyReadings();
	// 読み替えた宣言に，マクロの項目が在るかの返戻
	return HasReadItem;
}

/**
 * 宣言の修飾語を可逆な属性として読み，非マクロの事実と食い違う結合を保護する関数
 * 型の前・型名の中・関数の後・括弧付ポインターの前だけを対象にする
 * ノード数 N，本文長 B，復元データ数 R，解析費用 P，前処理の状態の収集の費用 M，宣言の収集の費用 D，非マクロの事実を照会する名前と位置の組の数 K，組毎の名前の解決と宣言の照会の費用 Q，１つの構文と読めない語を除いて読み替え直す回数 G，木の深さ H に対し O(N + M + D + K(Q + log(K + 1)) + (G + 1)(B + R + P + KH))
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
	const auto IsModifier = [&](const TSNode Node) -> bool {
		// 修飾語の名前又は，識別子を呼出先とする完全なマクロの呼出かの返戻
		return !ts_node_is_null(Node) && !Src.HasError(Node) && (
			Src.Is(Node, Core::Role::Identifier) || Src.Is(Node, Core::Role::TypeName) ||
			Src.Is(Node, Core::Role::CallExpr) && Src.Is(Src.GetFieldChild(Node, Core::ChildRole::FunctionField), Core::Role::Identifier)
		);
	};
	MacroFacts FactsBefore;
	const auto HasFact = [&](const TSNode Node) -> bool {
		// 呼出・初期化の形の候補は呼出先・宣言子の名前で，使用位置の非マクロの事実を照会する
		TSNode Name = Node;
		if(Src.Is(Node, Core::Role::CallExpr)) Name = Src.GetFieldChild(Node, Core::ChildRole::FunctionField);
		else if(Src.Is(Node, Core::Role::InitDeclarator)) Name = Src.GetFieldChild(Node, Core::ChildRole::Declarator);
		// 名前の無い候補の返戻
		if(ts_node_is_null(Name)) return false;
		// 名前の範囲の照会の返戻
		return HasNonMacroFact(Src, Src.GetStart(Name), Src.GetEnd(Name), FactsBefore);
	};
	const auto Push = [&](const TSNode Node, const std::string_view Reading = {}) -> void {
		// 非マクロの事実を照会済の候補の内，予約語と既存の復元範囲を，未知のマクロへ読み替えない
		const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
		const std::string_view Text = Src.GetView(Node);
		// 重複する候補又は解析用の既存トークンを除く場合の返戻
		if(Text.empty() || Src.GetProfile().GetTokenSymbol(Text) || !Edits.empty() && Start < Edits.back().EndPos) return;
		while(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].End <= Start) ++RestorationIdx;
		// 既存の可逆な準備と重なる名前を変更しない事の返戻
		if(RestorationIdx < Src.LexemeRestorations.size() && Src.LexemeRestorations[RestorationIdx].Start < End) return;
		Originals.emplace_back(Text);
		TextEdit::Push(Start, End, Reading.empty() ? "__attribute__((" + std::string(Text) + "))" : std::string(Reading), Edits);
		// 終了
		return;
	};
	const auto Add = [&](const TSNode Node, const std::string_view Reading = {}) -> void {
		// 非マクロの事実を持つ名前は，セミコロン忘れの読みが成り立つので読み替えない
		if(!HasFact(Node)) Push(Node, Reading);
		// 終了
		return;
	};
	const auto AddType = [&](const TSNode Macro, const TSNode Node, const TSNode Declarator) -> void {
		// 値を返さない型を後に置く関数の定義では，前の呼出を修飾語とし，戻値の型を変えない
		if(
			Src.GetProfile().IsSpelling(Src.GetView(Node), Core::Word::VoidType) && Src.Is(Declarator, Core::Role::FunctionDeclarator) &&
			Src.Is(Src.GetParentOf(Declarator), Core::Role::FunctionDef)
		) Push(Macro);
		// 実引数を伴うマクロの後の，値と確定しない名前は，宣言の型である
		else if(!HasFact(Node) || HasNonMacroFact(Src, Src.GetStart(Node), Src.GetEnd(Node), FactsBefore, true)) Push(Node);
		// 終了
		return;
	};
	const auto FlushSuffixes = [&](const uint32_t Before) -> void {
		// 外側の後置語は，内側の宣言子の修復候補を訪問した後に原文順で取り込む
		while(!PendingSuffixes.empty() && Src.GetStart(PendingSuffixes.back()) <= Before) {
			Add(PendingSuffixes.back());
			PendingSuffixes.pop_back();
		}
		// 終了
		return;
	};
	const auto OnlyNamedChild = [&](const TSNode Node) -> TSNode {
		// コメントを除く名前付の直接子が１個の場合だけ取得する
		TSNode Found{};
		for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
			if(!Child.IsNamed || Src.Is(Child.Node, Core::Role::Comment)) continue;
			// 複数の構文を単独の名前へ読み替えない事の返戻
			if(!ts_node_is_null(Found)) return {};
			Found = Child.Node;
		}
		// 唯一の子又は空の返戻
		return Found;
	};
	const auto PreviousOf = [&](const TSNode Parent, const ParsedChild *const Record) -> TSNode {
		// 同じ世代の並びで，コメントを除く直前の子を取得する
		const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Parent);
		// 直前の子の返戻
		for(size_t Idx = static_cast<size_t>(Record - Siblings.data()); Idx--;) if(!Src.Is(Siblings[Idx].Node, Core::Role::Comment)) {
			return Siblings[Idx].Node;
		}
		// 前の子を持たない事の返戻
		return {};
	};
	const auto InnerDeclaratorOf = [&](TSNode Declarator) -> TSNode {
		// ポインター・参照と，前置語の後の型名を有効範囲と読んだ修飾名が包む宣言子を辿る
		while(
			Src.Is(Declarator, Core::Role::PtrOrRefDeclarator) || Src.Is(Declarator, Core::Role::PtrTypeDeclarator) ||
			Src.Is(Declarator, Core::Role::QualifiedIdentifier) && Src.HasError(Declarator)
		) {
			TSNode Inner{};
			for(const ParsedChild &Child : Src.GetChildrenOf(Declarator)) if(
				Child.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Declarator) ||
				Src.Is(Declarator, Core::Role::RefDeclarator) && Child.IsNamed && !Src.Is(Child.Node, Core::Role::Comment) ||
				Src.Is(Declarator, Core::Role::QualifiedIdentifier) && Child.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Name)
			) {
				Inner = Child.Node;
				break;
			}
			Declarator = Inner;
		}
		// 包みを除いた宣言子の返戻
		return Declarator;
	};
	const auto CallingConventionOf = [&](const TSNode Node) -> TSNode {
		// 基本型への変換結果は呼出不能なので，ネストした呼出へ回復したポインター宣言を調べる
		const TSNode Call = OnlyNamedChild(Node);
		// ネストした呼出以外の空の返戻
		if(!Src.Is(Call, Core::Role::CallExpr)) return {};
		const TSNode Inner = Src.GetFieldChild(Call, Core::ChildRole::FunctionField);
		// 内側が正常な呼出でない場合の空の返戻
		if(!Src.Is(Inner, Core::Role::CallExpr) || Src.HasError(Inner)) return {};
		const TSNode Type = Src.GetFieldChild(Inner, Core::ChildRole::FunctionField);
		const TSNode Args = Src.GetFieldChild(Inner, Core::ChildRole::Args);
		const TSNode Product = OnlyNamedChild(Args);
		// 未知の型の呼出や通常の式を宣言へ読み替えない事の返戻
		if(!Src.Is(Type, Core::Role::PrimitiveType) || !Src.Is(Product, Core::Role::BinaryOperation)) return {};
		const TSNode Word = Src.GetFieldChild(Product, Core::ChildRole::Left);
		const TSNode Operator = Src.GetFieldChild(Product, Core::ChildRole::OperatorField);
		TSNode Name = Src.GetFieldChild(Product, Core::ChildRole::Right);
		while(Src.Is(Name, Core::Role::AddressOperation)) {
			const TSNode Pointer = Src.GetFieldChild(Name, Core::ChildRole::OperatorField);
			if(Src.GetView(Pointer) != "*") break;
			Name = Src.GetFieldChild(Name, Core::ChildRole::ArgField);
		}
		// 呼出規約・ポインター・名前の並びでない構文の空の返戻
		if(!Src.Is(Word, Core::Role::Identifier) || Src.GetView(Operator) != "*" || !Src.Is(Name, Core::Role::Identifier)) return {};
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
				if(!Src.Is(Part, Core::Role::Identifier)) return {};
				NeedsName = false;
				HasParameter = true;
			} else {
				// 型以外の構文を含む仮引数の空の返戻
				if(!Src.Is(Part, Core::Role::Identifier) && !Src.Is(Part, Core::Role::PrimitiveType)) return {};
				NeedsName = true;
			}
		}
		// 仮引数の型・名前が揃う宣言の呼出規約の返戻
		return HasParameter && !NeedsName ? Word : TSNode{};
	};
	// 未確定の本体で，宣言子を作るマクロと仮引数の並びを呼出の連鎖と読んだ候補の取得
	const auto GetCallDeclarator = [&Src, &HasFact](const TSNode Stmt) -> TSNode {
		// 宣言の本体と読めない文の返戻
		if(!Src.Is(Stmt, Core::Role::ExprStmt)) return {};
		TSNode Body = Src.GetParentOf(Stmt);
		while(Src.Is(Body, Core::Role::PreprocBranch)) Body = Src.GetParentOf(Body);
		const TSNode Owner = Src.GetParentOf(Body);
		// 通常の式文と，見出が確定した本体の返戻
		if(
			!Src.Is(Owner, Core::Role::FunctionDef) || !std::ranges::binary_search(Src.Syntax.Relations->MacroHeaders, Src.GetStart(Owner))
		) return {};
		const TSNode Call = ts_node_named_child(Stmt, 0), Head = Src.GetFieldChild(Call, Core::ChildRole::FunctionField);
		// 仮引数の前をマクロと読める宣言子の返戻
		return Src.Is(Call, Core::Role::CallExpr) && Src.Is(Head, Core::Role::CallExpr) &&
		Src.Is(Src.GetFieldChild(Head, Core::ChildRole::FunctionField), Core::Role::Identifier) && !HasFact(Head) ? Call : TSNode{};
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
			if(!Part.Fields && Part.IsNamed && IsModifier(Part.Node) && IsOutsideError(Declarator.Node) && HasFact(Part.Node)) {
				// セミコロン忘れの読みが成り立つ結合の保護
				UnreadableOffsets.push_back(Src.OffsetInInput(Declarator.GetStart()));
				Src.Issue = ParseIssue::InputSyntax;
				break;
			}
		}
	}
	// 元の文法でエラーを含まない木は，回復の対応付の候補を持たない事の終了
	if(!ts_node_has_error(Src.GetRoot())) return;
	// 宣言の境界を読み直した後の木で，見出が未確定の本体を確定する
	SyntaxParser::CountMalformedCDefs(Src);
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// エラーの無い部分木は候補を持たない
			FlushSuffixes(Src.GetStart(Node));
			// 正常な部分木の探索を終える事の返戻
			if(!Src.HasError(Node)) return false;
			// マクロの呼出が宣言子を作り，後置修飾語を式文のエラーと読んだ場合も，宣言子の後置語と同じく読む
			if(!ts_node_is_null(GetCallDeclarator(Node))) {
				const TSNode Suffix = ts_node_named_child(Node, 1);
				if(!ts_node_is_null(Suffix) && Src.IsError(Suffix) && IsModifier(OnlyNamedChild(Suffix))) {
					PendingSuffixes.push_back(OnlyNamedChild(Suffix));
				}
			}
			// 型の見出を始める語への置換を，修飾語の推定より先に適用する（整形仕様 5.2，5.7.2）
			if(const TSNode Type = Src.GetFieldChild(Node, Core::ChildRole::Type); Src.Is(Type, Core::Role::TypeName)) {
				const ParsedTree::MacroDef Def = Src.GetMacroDef(Src.GetView(Type), Src.GetStart(Type));
				if(
					Def.State == ParsedTree::MacroState::Defined && !Def.Alias.empty() && Src.GetProfile().GetTokenSymbol(Def.Alias) &&
					DeclarationReader::GetSymbolKind(Def.Alias) == DeclarationReader::TokenKind::Head
				) Push(Type, Def.Alias);
			}
			if(Src.IsMissing(Node) && Src.Is(Node, Core::Role::DoubleColonToken)) {
				// 前置語の後の型名を，区切の欠落した修飾名の有効範囲と読んだ回復の対応付
				TSNode Inner = Src.GetParentOf(Node);
				// 名前空間の名前を有効範囲とする修飾名以外の欠落から降下しない事の返戻
				if(
					!Src.Is(Inner, Core::Role::QualifiedIdentifier) ||
					!Src.Is(Src.GetFieldChild(Inner, Core::ChildRole::ScopeField), Core::Role::NamespaceName)
				) return false;
				TSNode Outer = Src.GetParentOf(Inner);
				while(
					!ts_node_is_null(Outer) && !Src.Is(Outer, Core::Role::TypedDecl) && !Src.Is(Outer, Core::Role::FunctionDef) &&
					ts_node_eq(Src.GetFieldChild(Outer, Core::ChildRole::Declarator), Inner)
				) {
					Inner = Outer;
					Outer = Src.GetParentOf(Outer);
				}
				const TSNode Type = Src.GetFieldChild(Outer, Core::ChildRole::Type);
				if(
					(Src.Is(Outer, Core::Role::TypedDecl) || Src.Is(Outer, Core::Role::FunctionDef)) &&
					ts_node_eq(Src.GetFieldChild(Outer, Core::ChildRole::Declarator), Inner) && Src.Is(Type, Core::Role::TypeName) &&
					!Src.HasError(Type) && !DeclarationReader::IsBeforeLine(Src, Outer, Type)
				) Add(Type);
				// 幅０の欠落には子が無い事の返戻
				return false;
			}
			if(Src.IsMissing(Node) && Src.Is(Node, Core::Role::StmtTerminatorToken)) {
				// 後置語の直前へセミコロンを補い，宣言と式文へ分けた回復の対応付
				const TSNode Declaration = Src.GetParentOf(Node);
				const TSNode Call = GetCallDeclarator(Declaration);
				// 宣言以外のセミコロン欠落から降下しない事の返戻
				if(!Src.Is(Declaration, Core::Role::TypedDecl) && ts_node_is_null(Call)) return false;
				const TSNode Declarator = Src.GetFieldChild(Declaration, Core::ChildRole::Declarator);
				const TSNode Function = ts_node_is_null(Call) ? InnerDeclaratorOf(Declarator) : Call;
				const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Src.GetParentOf(Declaration));
				const ParsedChild *const Record = Src.FindRecordedNode(Declaration);
				// 同じ世代の兄弟に対応しない欠落から降下しない事の返戻
				if(!Record) return false;
				Words.clear();
				for(size_t Idx = static_cast<size_t>(Record - Siblings.data()) + 1; Idx < Siblings.size(); ++Idx) {
					const TSNode Next = Siblings[Idx].Node;
					if(Src.Is(Next, Core::Role::Comment)) continue;
					if(
						(!ts_node_is_null(Call) || Src.Is(Function, Core::Role::FunctionDeclarator)) && !Src.HasError(Function) &&
						Src.Is(Next, Core::Role::ExprStmt)
					) {
						const TSNode Word = OnlyNamedChild(Next);
						if(!IsModifier(Word)) break;
						Words.push_back(Word);
						if(Src.HasError(Next)) continue;
						PendingSuffixes.insert(PendingSuffixes.end(), Words.rbegin(), Words.rend());
					} else if(
						Src.Is(Declarator, Core::Role::Identifier) && !Src.HasError(Declarator) &&
						SyntaxParser::GetNextCodeSibling(Src, Src.FindRecordedNode(Declarator)->Relation)->IsMissing
					) {
						// 前置語２個だけを別の未完の宣言へ分けた回復では，後続の宣言の型が元の型に為る（後続が型の無い関数の定義なら，２個目が元の型である）
						// 名前の後に区切の続く宣言は，名前が前置語でなく宣言子と定まる為に含めない
						// 欠落した終端は同じ宣言の宣言子より後の子である為，名前の次の兄弟は必ず在る
						const TSNode Type = Src.GetFieldChild(Declaration, Core::ChildRole::Type);
						bool HasNextType = false;
						for(const ParsedChild &Part : Src.GetChildrenOf(Next)) {
							HasNextType = HasNextType || Part.Fields & Src.GetProfile().GetFieldBits(Core::ChildRole::Type);
						}
						// 何方かの語が非マクロの事実を持てば，セミコロン忘れの読みが成り立つので両方とも読み替えない
						const bool IsDefinition = Src.Is(Next, Core::Role::FunctionDef);
						if(Src.Is(Type, Core::Role::MacroTypeSpec) && IsDefinition && !HasNextType) {
							AddType(Type, Declarator, Src.GetFieldChild(Next, Core::ChildRole::Declarator));
						} else if(Src.Is(Type, Core::Role::TypeName) && IsDefinition && !HasNextType) Add(Type);
						else if(
							Src.Is(Type, Core::Role::TypeName) && HasNextType &&
							(IsDefinition || Src.Is(Next, Core::Role::TypedDecl) || Src.IsError(Next)) && !HasFact(Type) && !HasFact(Declarator)
						) {
							Push(Type);
							Push(Declarator);
						}
					}
					break;
				}
				// 幅０の欠落には子が無い事の返戻
				return false;
			}
			if(Src.Is(Node, Core::Role::ExprStmt)) if(const TSNode Word = CallingConventionOf(Node); !ts_node_is_null(Word)) {
				Add(Word, DeclarationReader::Convention);
			}
			// エラーを持つ外側の構文から探索を続ける事の返戻
			if(!Src.IsError(Node)) return true;
			// 型名は１つの型だけを持つ為，型名の前と中と後に余る語を，型の修飾子として読む
			const TSNode Parent = Src.GetParentOf(Node);
			const bool IsInTypeName = Src.Is(Parent, Core::Role::TypeDescriptor);
			const ParsedChild *const Record = Src.FindRecordedNode(Node);
			const ParsedChild *const Following = Record ? SyntaxParser::GetNextCodeSibling(Src, Record->Relation) : nullptr;
			// 名前に続く括弧の中は，型名か呼出の実引数かを確定出来ない為，型名だけを取る構文の中を対象とする
			TSNode TypeName = IsInTypeName ? Parent : Following ? Following->Node : TSNode{};
			if(Record && !Src.Is(TypeName, Core::Role::TypeDescriptor)) {
				// 宣言子を持つ型名の後の語は，宣言子に付く為に含めない
				TypeName = PreviousOf(Parent, Record);
				if(!ts_node_is_null(Src.GetFieldChild(TypeName, Core::ChildRole::Declarator))) TypeName = {};
			}
			if(Src.Is(TypeName, Core::Role::TypeDescriptor) && Src.Is(Src.GetParentOf(TypeName), Core::Role::TypeNameHost)) {
				// 予約語（関数型の後の `noexcept` 等）を型と読んだ回復では，前の語が型の一部である為，修飾子と読まない事の返戻
				if(
					const TSNode Named = Src.GetFieldChild(TypeName, Core::ChildRole::Type);
					Src.Is(Named, Core::Role::TypeName) && Src.GetProfile().GetTokenSymbol(Src.GetView(Named))
				) return true;
				Words.clear();
				for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
					if(Src.Is(Child.Node, Core::Role::Comment)) continue;
					// 語以外を含むエラーの子へ探索を続ける事の返戻
					if(!IsModifier(Child.Node)) return true;
					Words.push_back(Child.Node);
				}
				TSNode Type = Src.GetFieldChild(TypeName, Core::ChildRole::Type);
				if(Src.Is(Type, Core::Role::SizedTypeSpecifier)) Type = Src.GetFieldChild(Type, Core::ChildRole::Type);
				if(!Words.empty() && Src.Is(Type, Core::Role::TypeName) && Src.GetStart(Type) < Src.GetStart(Node) && !HasFact(Type)) {
					// 先頭の未知の型の後に型の語が余る型名は，先頭を修飾子とし，最後の語を型とする
					Push(Type, DeclarationReader::Qualifier);
					Words.pop_back();
				}
				for(const TSNode Word : Words) Add(Word, DeclarationReader::Qualifier);
				// 対象のエラーの子を再探索しない事の返戻
				return false;
			}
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
				if(!HasType || !Src.Is(Child.Node, Core::Role::FunctionDeclarator)) continue;
				const size_t Begin = Words.size();
				bool HasParameters = false, IsSuffix = true;
				for(const ParsedChild &Part : Src.GetChildrenOf(Child.Node)) {
					if(Src.Is(Part.Node, Core::Role::Comment)) continue;
					if(!HasParameters) {
						HasParameters = Src.Is(Part.Node, Core::Role::DeclaratorParams) && !Src.HasError(Part.Node);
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
			// 宣言の直接子以外のエラーを修飾語と見做さない
			// 丸括弧で始まり，次の宣言子を直接の子に持つ宣言子は，括弧の囲みである
			const bool IsPointer = Src.Is(Parent, Core::Role::CompoundDeclarator) && Src.Is(Parent, Core::Role::UnfieldedDeclarator);
			const bool IsDeclarator = Src.Is(Parent, Core::Role::PtrOrRefDeclarator);
			const bool IsVariable = Src.Is(Parent, Core::Role::InitDeclarator) || Src.Is(Parent, Core::Role::ArrayDeclarator);
			if(
				!IsPointer && !IsDeclarator && !IsVariable && !Src.Is(Parent, Core::Role::TypedDecl) && !Src.Is(Parent, Core::Role::FieldDef) &&
				!Src.Is(Parent, Core::Role::FunctionDef)
			// 式・仮引数の型・前処理本文を変更しない事の返戻
			) return true;
			Words.clear();
			TSNode Function{};
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) {
				if(Src.Is(Child.Node, Core::Role::Comment)) continue;
				// 関数宣言子（前置語と型の語を伴う物を含む）がエラーへ移り，後置語が兄弟の宣言子に為る回復も同じ候補へ戻す
				if(ts_node_is_null(Function) && Src.Is(Child.Node, Core::Role::FunctionDeclarator)) {
					const TSNode Params = Src.GetFieldChild(Child.Node, Core::ChildRole::ParamsField);
					// 仮引数が壊れた構文を宣言マクロで修復しない事の返戻
					if(ts_node_is_null(Params) || Src.HasError(Params)) return true;
					Function = Child.Node;
					continue;
				}
				// 関数宣言子に別の構文が混じるエラー，又は名前以外のエラーを対象外とする
				if(
					!ts_node_is_null(Function) ||
					!Src.Is(Child.Node, Core::Role::Identifier) && !(IsPointer && Src.Is(Child.Node, Core::Role::FieldName)) ||
					Src.HasError(Child.Node)
				// 名前以外を含むエラーの子へ探索を続ける事の返戻
				) return true;
				Words.push_back(Child.Node);
			}
			// トークンの無いエラーを対象外とする事の返戻
			if(Words.empty() && ts_node_is_null(Function)) return false;
			// 同じ世代の直接子に対応しないノードを対象外とする事の返戻
			if(!Record) return true;
			const std::span<const ParsedChild> Siblings = Src.GetChildrenOf(Parent);
			size_t Right = static_cast<size_t>(Record - Siblings.data()) + 1;
			const TSNode Previous = PreviousOf(Parent, Record);
			TSNode Next{};
			while(Right < Siblings.size()) {
				const TSNode Child = Siblings[Right++].Node;
				if(!Src.Is(Child, Core::Role::Comment)) {
					Next = Child;
					break;
				}
			}
			const bool IsAfterTypeName = Src.Is(Previous, Core::Role::TypeName); // 前の構文が型の名前か
			// 先頭の未知の型の後に余る語の型は，組込型の語が在れば其の語，無ければ最後の語である為，型の語を最後に置く
			if(!IsPointer && IsAfterTypeName) {
				const std::vector<TSNode>::iterator Type = std::ranges::find_if(
					Words,
					[&Src](const TSNode Word) -> bool {
						// 組込型の語かの返戻
						return GrammarProfile::IsBuiltinCastType(Src.GetView(Word));
					}
				);
				if(Type != Words.end()) std::rotate(Type, Type + 1, Words.end());
			}
			if(!ts_node_is_null(Function)) {
				// 初期値と添字を持つ宣言子の中の，関数の宣言子を対象外とする事の返戻
				if(IsVariable) return true;
				if(!Words.empty()) {
					// 先頭の未知の型に続く前置語でない語と，非マクロの事実を持つ前置語を修飾語と見做さない事の返戻
					if(
						IsPointer || !IsAfterTypeName || !ts_node_eq(Src.GetFieldChild(Parent, Core::ChildRole::Type), Previous) || HasFact(Previous) ||
						std::ranges::any_of(Words.begin(), Words.end() - 1, HasFact)
					) return true;
					// 先頭の未知の型と，型の語の前の前置語を前置属性として読む
					Push(Previous);
					for(size_t Idx = 0; Idx + 1 < Words.size(); ++Idx) Push(Words[Idx]);
				}
				// 内側の修復を先に集め，直後の名前又はマクロの呼出の形の宣言子だけを原文順の後置候補へ加える
				if(
					!IsPointer && !Src.HasError(Next) && (
						Src.Is(Next, Core::Role::FieldName) || Src.Is(Next, Core::Role::Identifier) || Src.Is(Next, Core::Role::InitDeclarator) &&
						Src.Is(Src.GetFieldChild(Next, Core::ChildRole::Declarator), Core::Role::Identifier) &&
						Src.Is(Src.GetFieldChild(Next, Core::ChildRole::Val), Core::Role::ArgSeq)
					)
				) PendingSuffixes.push_back(Next);
				// 関数宣言子の内側も同じ走査で修復する事の返戻
				return true;
			}
			if(Src.Is(Previous, Core::Role::Identifier)) {
				// 型の名前を最初の宣言子と読み，宣言子の名前を余る語とした回復では，最後の語が宣言子で，其の前が型である
				TSNode Inner = Previous, Outer = Parent;
				while(Src.Is(Outer, Core::Role::InitDeclarator) || Src.Is(Outer, Core::Role::ArrayDeclarator)) {
					Inner = Outer;
					Outer = Src.GetParentOf(Outer);
				}
				const TSNode Type = Src.GetFieldChild(Outer, Core::ChildRole::Type);
				// 前置語の何れかが非マクロの事実を持つか，宣言の先頭の名前が単独の行に在れば，読み替えない
				if(
					!DeclarationReader::IsBeforeLine(Src, Outer, Type) && Src.Is(Outer, Core::Role::TypedDecl) &&
					ts_node_eq(Src.GetFieldChild(Outer, Core::ChildRole::Declarator), Inner) && Src.Is(Type, Core::Role::TypeName) &&
					!HasFact(Type) && (Words.size() < 2 || !HasFact(Previous) && std::ranges::none_of(Words.begin(), Words.end() - 2, HasFact))
				) {
					Push(Type);
					if(Words.size() > 1) Push(Previous);
					for(size_t Idx = 0; Idx + 2 < Words.size(); ++Idx) Push(Words[Idx]);
				}
			}
			// 宣言子の内側では，関数宣言子と後置語の回復だけを扱う事の返戻
			if(IsDeclarator || IsVariable) return true;
			if(IsPointer) {
				// ポインター宣言子が直後に在る場合だけ，括弧内の呼出規約を読む
				if(Src.Is(Next, Core::Role::AbstractPtr) || Src.Is(Next, Core::Role::PtrDeclarator)) for(const TSNode Word : Words) {
					Add(Word, DeclarationReader::Convention);
				}
			} else if(Src.Is(InnerDeclaratorOf(Previous), Core::Role::FunctionDeclarator)) {
				// ポインター・参照が包む関数の後置語も，同じ宣言の修飾語として読む
				// 値を持つ波括弧と，仮引数と読めない括弧の後の波括弧は，関数の本体でなく変数の初期値であり，其の前の名前は宣言子である
				if(!Src.Is(Next, Core::Role::InitializerExpr) || !DeclarationReader::HasInitVal(Src, Next) && !Src.HasError(Previous)) {
					for(const TSNode Word : Words) Add(Word);
				}
			} else if(IsAfterTypeName && !ts_node_is_null(Next)) {
				// 先頭の未知の型の直後に型の語が余る宣言だけ，先頭を前置属性として読む
				const TSNode Type = Src.GetFieldChild(Parent, Core::ChildRole::Type);
				// 何れかの語が非マクロの事実を持てばセミコロン忘れの読みが，変数の宣言の先頭の名前が単独の行に在れば其れだけで完結する読みが成り立つので，読み替えない
				if(
					ts_node_eq(Type, Previous) && !HasFact(Previous) &&
					(Src.Is(InnerDeclaratorOf(Next), Core::Role::FunctionDeclarator) || !DeclarationReader::IsBeforeLine(Src, Parent, Type)) &&
					std::ranges::none_of(Words.begin(), Words.end() - (Words.empty() ? 0 : 1), HasFact)
				) {
					Push(Previous);
					for(size_t Idx = 0; Idx + 1 < Words.size(); ++Idx) Push(Words[Idx]);
				}
			} else if(!ts_node_is_null(Previous) && !ts_node_is_null(Next)) {
				// 確定した型と宣言子の間に余る語も，同じ宣言の属性位置で読む
				const TSNode Type = Src.GetFieldChild(Parent, Core::ChildRole::Type);
				const TSNode Declarator = Src.GetFieldChild(Parent, Core::ChildRole::Declarator);
				if(ts_node_eq(Type, Previous) && ts_node_eq(Declarator, Next)) for(const TSNode Word : Words) {
					if(Src.Is(Previous, Core::Role::MacroTypeSpec)) AddType(Previous, Word, Next);
					else Add(Word);
				}
			}
			// 対象のエラーの子を再探索しない事の返戻
			return false;
		}
	);
	FlushSuffixes(static_cast<uint32_t>(Src.size()));
	// 修飾語の候補の無い入力の終了
	if(Edits.empty()) return;
	// 解析用の語と元の識別子を同じ編集の位置対応へ記録し，１つの構文と読めない語が在れば，其の語を除いて読み替え直す
	const EditSnapshot Before(Src);
	while(true) {
		TextEdit::Apply(Src, Edits);
		const std::vector<AppliedEdit> &Batch = Src.EditBatches.back();
		size_t Kept = 0;
		for(size_t Idx = 0; Idx < Batch.size(); ++Idx) if(DeclarationReader::IsReadAsOne(Src, Batch[Idx].NewStart, Batch[Idx].NewEnd)) {
			if(Kept < Idx) {
				Edits[Kept] = std::move(Edits[Idx]);
				Originals[Kept] = std::move(Originals[Idx]);
			}
			++Kept;
		}
		if(Kept == Batch.size()) break;
		Before.Restore(Src);
		Edits.resize(Kept);
		Originals.resize(Kept);
		// 読み替えれる語の無い入力の終了
		if(Edits.empty()) return;
	}
	std::vector<LexemeRestoration> Added;
	size_t Idx = 0;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({Edit.NewStart, Edit.NewEnd, std::move(Originals[Idx++]), false, true, true, true});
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
	if(Rules.HasArrowChainMisreads) {
		// 読み直した木が無く為る迄の，世代毎の修復
		std::optional<FailureReason> Reason;
		for(bool CanSplitArrowChains = true; !Reason;) Reason = RepairJavaScriptJoints(Src, CanSplitArrowChains);
		// 禁止された文境界を修復せず見送る理由の返戻
		if(Reason->Val != FailureReason::None) return *Reason;
	}
	if(!Rules.CommentLineBreaks.empty()) RepairCommentLineBreaks(Src);
	if(Rules.CanMisreadCasts) {
		// 非同期の関数の直接の本体と最上位の文だけで待機の語を演算子と読む
		if(Src.GetCodeText().find("await") != std::string_view::npos) {
			Src.RecordNodeRelations();
			std::vector<bool> Scopes{false};
			const std::string_view Async = Src.GetRules().GetSpelling(Core::Word::AsyncModifier);
			uint32_t StartOfHead = 0;
			std::vector<TextEdit> Names;
			std::vector<LexemeRestoration> Originals;
			WalkRecordedChildren(
				Src,
				Src.GetRoot(),
				[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
					Scopes.resize(Ancestors.size());
					bool CanAwait = Scopes.back() || Src.Is(Node, Core::Role::GlobalStmt);
					const std::string_view Text = Src.GetView(Node);
					if(Text == ";" || Text == "{" || Text == "}") StartOfHead = Src.GetEnd(Node);
					if(Src.Is(Node, Core::Role::FunctionScope)) {
						// 枝の修飾子は関数の外へ分かれる事も有る為，前の宣言の後から仮引数の前迄を１度だけ読む
						TSNode Limit = Src.GetFieldChild(Node, Core::ChildRole::ParamsField);
						// 仮引数を省いた匿名メソッドと，枝の中で仮引数を選ぶ関数は最後の子が本体である
						const std::span<const ParsedChild> Parts = Src.GetChildrenOf(Node);
						if(ts_node_is_null(Limit) && !Parts.empty()) Limit = Parts.back().Node;
						const uint32_t End = ts_node_is_null(Limit) ? StartOfHead : std::max(StartOfHead, Src.GetStart(Limit));
						CanAwait = false;
						const std::string_view Head = Src.GetCodeText().substr(StartOfHead, End - StartOfHead);
						for(size_t Pos = Head.find(Async); Pos != std::string_view::npos; Pos = Head.find(Async, Pos + Async.size())) {
							TSNode Word = Src.GetInnermostAt(StartOfHead + static_cast<uint32_t>(Pos)).Node;
							if(Src.GetView(Word) != Async) continue;
							// 同じ語だけを包む構文を辿り，修飾子と，枝に単独で残る語を拾う
							TSNode Parent = Src.GetParentOf(Word);
							while(!ts_node_is_null(Parent) && Src.GetView(Parent) == Async) {
								Word = Parent;
								Parent = Src.GetParentOf(Word);
							}
							CanAwait = Src.Is(Word, Core::Role::Modifier) || Src.IsError(Word) || Src.IsError(Parent) ||
							Src.Is(Parent, Core::Role::PreprocBranch) && !Src.IsHeaderField(Parent, Word);
							// 前の構文の末尾と読まれた語も，枝の末尾に在れば後の関数の修飾子である
							const uint32_t Last = Src.GetEnd(Word);
							while(!CanAwait && !ts_node_is_null(Parent) && Src.GetEnd(Parent) == Last) {
								Word = Parent;
								Parent = Src.GetParentOf(Word);
								if(!Src.Is(Parent, Core::Role::PreprocBranch) || Src.IsHeaderField(Parent, Word)) continue;
								const TSNode Next = ts_node_next_sibling(Word);
								CanAwait = ts_node_is_null(Next) || Src.Is(Next, Core::Role::PreprocBranch) || Src.GetView(Next).starts_with('#');
								break;
							}
							if(CanAwait) break;
						}
						StartOfHead = End;
					}
					Scopes.push_back(CanAwait);
					// 名前と読んだ語も，周囲を読めない形にして居る事が有る為，待機の語と同じく読み替える
					if(
						!CanAwait && Text == "await" && !Src.Is(Ancestors.back(), Core::Role::Identifier) &&
						(Src.Is(Node, Core::Role::AwaitVal) || Src.Is(Node, Core::Role::Identifier))
					) {
						const uint32_t Start = Src.GetStart(Node), End = Src.GetEnd(Node);
						TextEdit::Push(Start, End, "Await", Names);
						Originals.push_back({Start, End, "await", true, true});
					}
					// 入れ子の関数の走査の継続の返戻
					return true;
				}
			);
			if(!Names.empty()) {
				TextEdit::Apply(Src, Names);
				MergeLexemeRestorations(Src, Originals);
			}
		}
		RepairCSharpMisreadCasts(Src);
		RepairCSharpMisreadTypeArgs(Src);
	}
	RepairTypeNameCasts(Src);
	if(Rules.CanMisassociateOperators) {
		RepairSwiftMisreads(Src);
		RepairOperatorBindings(Src);
	}
	if(Rules.CanMisbindConstructionCallee) RepairConstructionBindings(Src);
	if(Rules.CanMisreadSoftKeywordCalls) RepairSoftKeywordCalls(Src);
	// 修復を完了した事の返戻
	return {};
}
