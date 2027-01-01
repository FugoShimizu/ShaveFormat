#include "ParseAdapter.hpp"
#include "CharClass.hpp"
#include "HtmlTag.hpp"
#include "LineSplice.hpp"
#include "ParserAllocator.hpp"
#include "SyntaxParser.hpp"
#include "TextEdit.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Profile/GrammarProfile.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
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

/**
 * プリプロセッサーディレクティブの開始の字の後の名前の読取関数
 * 読む長さ L に対し O(L)
 * @param Directive 開始の字で始まるディレクティブのテキスト
 * @return 開始の字と其の後の水平空白に続く名前（無ければ空）
 */
std::string_view ParseAdapter::ReadDirectiveName(const std::string_view Directive) {
	// ディレクティブ名候補の開始位置設定
	size_t Start = std::min<size_t>(Directive.size(), 1);
	// ディレクティブマーカー後の水平空白読飛し
	while(Start < Directive.size() && std::isspace(static_cast<unsigned char>(Directive[Start]))) ++Start;
	// ディレクティブ名の終端探索
	size_t End = Start;
	while(End < Directive.size() && IsIdentifierChar(Directive[End])) ++End;
	// ディレクティブ名の返戻
	return Directive.substr(Start, End - Start);
}

/**
 * テキストの準備の長さの変更の記録関数
 * O(1), 編集の列の拡張は償却 O(1)
 * @param Start 適用前の始まり
 * @param End 適用前の終わり
 * @param NewSize 置換後の長さ
 * @param Batches 適用順の編集の列
 * @throws std::bad_alloc 対応位置の領域を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParseAdapter::RecordPreparationEdit(
	const size_t Start,
	const size_t End,
	const size_t NewSize,
	std::vector<AppliedEdit> &Batches
) {
	// 長さを変えないマーカーの置換の終了
	if(End - Start == NewSize) return;
	Batches.push_back(
		{static_cast<uint32_t>(Start), static_cast<uint32_t>(End), static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + NewSize)}
	);
	// 終了
	return;
}

/**
 * 前処理の条件を跨ぐリンケージ指定の波括弧のマーカーへの置換関数
 * 対を成す物だけをマーカーのディレクティブ (`#pragma <マーカー>O<エンコードしたリテラル><マーカー>` / `#pragma <マーカー>C`) へ置き換えて解析させ，`RestoreLinkageGuards` で戻す
 * ソース長 L，保護領域数 G，退避コメント数 C，復元位置数 R，マーカー選択の費用 Q に対し O(L + C log(G + 1) + R + Q)
 * @param Rules 入力の読取規則（条件を開くディレクティブの名前）
 * @param Src 原文（マーカーに使う制御文字を選ぶ）
 * @param Text 整理中の原文（行継続を繋いだ後，置換は此処へ行う）
 * @param SourceComments 同じ論理トークン走査で記録したコメントの準備前後の位置（開始順）
 * @param Marker マーカーの格納先（既に選んで有れば其れを使う）
 * @param Escaped 退避したコメント（置換の後の位置へ動かす）
 * @param Batches 準備前へ戻す位置の対応（適用順）
 * @param Restorations 空のディレクティブを解析用のトークンから戻す位置とテキストの対応
 * @return 置き換えた場合 `true`（置き換える対が在っても原文が候補の制御文字を全て含みマーカーを選べない場合は無い）
 * @throws std::bad_alloc 保護する位置又は置換本文を確保出来ない場合
 * @throws std::length_error 置換本文が文字列の最大長を超える場合
 */
std::optional<bool> ParseAdapter::MaskLinkageGuards(
	const ReadingRules &Rules,
	const std::string &Src,
	std::string &Text,
	const std::span<const PreparedCommentRange> SourceComments,
	unsigned char &Marker,
	std::vector<EscapedComment> &Escaped,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations
) {
	// テキストに無ければ走査を省く事の返戻
	if(Text.find(Rules.LinkageHead) == std::string::npos) return false;
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// リテラルの区切とエスケープを読み，リンケージの値の綴りへ意味を仮定しない
	const auto LiteralEnd = [&Rules](const std::string_view Code, const size_t Start, char &Quote) -> size_t {
		// リテラルの区切とエスケープの走査
		for(const std::string_view Prefix : Rules.RawStrPrefixes) {
			if(
				(!Start || !IsIdentifierChar(Code[Start - 1])) && Code.substr(Start).starts_with(Prefix) &&
				Start + Prefix.size() < Code.size() && Code[Start + Prefix.size()] == '"'
			) {
				Quote = '"';
				const size_t DelimStart = Start + Prefix.size() + 1, Open = Code.find('(', DelimStart);
				// 読み終えないリテラルの後をコードとして扱わない事の返戻
				if(
					Open == std::string_view::npos || Open - DelimStart > 16 || // C++ の生文字列の区切は最大１６文字
					Code.substr(DelimStart, Open - DelimStart).find_first_of(" \t\r\n\\)") != std::string_view::npos
				) return Code.size();
				const std::string Close = ")" + std::string(Code.substr(DelimStart, Open - DelimStart)) + '"';
				const size_t End = Code.find(Close, Open + 1);
				// 生文字列の終端の返戻
				return End == std::string_view::npos ? Code.size() : End + Close.size();
			}
		}
		size_t Opening = Start;
		if(Start < Code.size() && Code[Start] != '"' && Code[Start] != '\'') for(const std::string_view Prefix : Rules.StrPrefixes) if(
			Code.substr(Start).starts_with(Prefix) && Start + Prefix.size() < Code.size() &&
			(Code[Start + Prefix.size()] == '"' || Code[Start + Prefix.size()] == '\'')
		) {
			Opening = Start + Prefix.size();
			break;
		}
		// リテラルでない開始位置の返戻
		if(Opening >= Code.size() || Code[Opening] != '"' && Code[Opening] != '\'') return std::string_view::npos;
		Quote = Code[Opening];
		for(size_t Pos = Opening + 1; Pos < Code.size(); ++Pos) {
			if(Code[Pos] == '\\') ++Pos;
			// 閉じたリテラルの終端の返戻
			else if(Code[Pos] == Quote) return Pos + 1;
			// 不正な改行で終わるリテラルの返戻
			else if(Code[Pos] == '\n') return Pos;
		}
		// 読み終えないリテラルの返戻
		return Code.size();
	};
	// コメントを空白へ置き換えたコピーと，内部をコードとして読まないリテラルの範囲
	std::string Blank(Text);
	std::vector<std::pair<size_t, size_t>> Literals;
	// 退避するコメントの範囲と本文
	struct GuardComment {
		size_t Start; // コメントの開始位置
		size_t End; // コメントの終了位置
		CommentKind Kind; // ソースのトークンと改行で決まる配置の種別
	};
	std::vector<GuardComment> Comments;
	bool IsAtLineHead = true;
	for(size_t Pos = 0; Pos < Blank.size(); ++Pos) {
		if(Blank[Pos] == '\n') {
			IsAtLineHead = true;
			continue;
		}
		if(std::isspace(static_cast<unsigned char>(Blank[Pos]))) continue;
		char Quote = '\0';
		if(const size_t End = LiteralEnd(Blank, Pos, Quote); End != std::string_view::npos) {
			Literals.emplace_back(Pos, End);
			IsAtLineHead = false;
			Pos = End - 1;
			continue;
		}
		const bool IsLine = !Blank.compare(Pos, LineOpen.size(), LineOpen);
		if(!IsLine && Blank.compare(Pos, BlockOpen.size(), BlockOpen)) {
			IsAtLineHead = false;
			continue;
		}
		const size_t Close = IsLine ? Blank.find('\n', Pos) : Blank.find(BlockClose, Pos + BlockOpen.size());
		const size_t End = Close == std::string::npos ? Blank.size() : Close + (IsLine ? 0 : BlockClose.size());
		Comments.push_back({Pos, End, IsAtLineHead ? CommentKind::OwnLine : IsLine ? CommentKind::Trailing : CommentKind::Inline});
		for(; Pos < End; ++Pos) {
			if(Blank[Pos] == '\n') IsAtLineHead = true;
			else Blank[Pos] = ' ';
		}
		--Pos;
	}
	// 空行を除いた各行のインデントを除いた中身（整形でディレクティブの前後に置く空行は並びを変えない）
	std::vector<std::string_view> Lines;
	for(size_t Start = 0; Start < Blank.size();) {
		// 各行の非空白本文抽出
		const size_t End = std::min(Blank.find('\n', Start), Blank.size());
		if(const size_t Head = Blank.find_first_not_of(" \t\f\v\r", Start); Head < End) {
			Lines.emplace_back(Blank.data() + Head, End - Head);
		}
		Start = End + 1;
	}
	// プリプロセッサーディレクティブの見出の取得
	const auto Directive = [](const std::string_view Content) -> std::string_view {
		// ディレクティブでない場合の返戻
		if(!Content.starts_with('#')) return {};
		// ディレクティブ名の返戻
		return ReadDirectiveName(Content);
	};
	// 条件のトークンを１度正規化し，同じ外側の条件と枝に同じ識別番号を与える
	std::unordered_set<std::string_view> RedefinedNames;
	const auto ConditionText =
	[&Rules, &LiteralEnd, &RedefinedNames](const std::string_view Code, const std::string_view Head, const size_t Epoch) ->
	std::string {
		// 条件のトークンの正規化
		std::string Result(Head);
		Result += '\0';
		bool IsInvariant = true;
		for(size_t Pos = static_cast<size_t>(Head.data() - Code.data()) + Head.size(); Pos < Code.size();) {
			if(std::isspace(static_cast<unsigned char>(Code[Pos]))) {
				++Pos;
				continue;
			}
			const size_t Start = Pos;
			char Quote = '\0';
			if(const size_t End = LiteralEnd(Code, Pos, Quote); End != std::string_view::npos) Pos = End;
			else if(
				std::isdigit(static_cast<unsigned char>(Code[Pos])) ||
				Code[Pos] == '.' && Pos + 1 < Code.size() && std::isdigit(static_cast<unsigned char>(Code[Pos + 1]))
			) {
				// 前処理の数値のトークンを分断せず，指数の符号と桁の区切も保持する
				for(++Pos; Pos < Code.size(); ++Pos) {
					if(
						IsIdentifierChar(Code[Pos]) || Code[Pos] == '.' || Code[Pos] == '\'' || (Code[Pos] == '+' || Code[Pos] == '-') &&
						(Code[Pos - 1] == 'e' || Code[Pos - 1] == 'E' || Code[Pos - 1] == 'p' || Code[Pos - 1] == 'P')
					) continue;
					break;
				}
			} else if(IsIdentifierChar(Code[Pos])) {
				while(Pos < Code.size() && IsIdentifierChar(Code[Pos])) ++Pos;
				const std::string_view Name = Code.substr(Start, Pos - Start);
				IsInvariant = IsInvariant && Rules.InvariantCondNames.contains(Name) && !RedefinedNames.contains(Name);
			} else {
				const std::vector<std::string_view>::const_iterator Found = std::ranges::find_if(
					Rules.CondPunctuators,
					[&](const std::string_view Token) -> bool {
						// 現在位置の最長の複合トークンかの返戻
						return Code.substr(Pos).starts_with(Token);
					}
				);
				Pos += Found == Rules.CondPunctuators.end() ? 1 : Found->size();
			}
			Result.append(Code.substr(Start, Pos - Start));
			Result += '\0';
		}
		// 未確定の名前を使う条件だけ，ディレクティブに依る状態の変更を識別する
		if(!IsInvariant) Result += std::to_string(Epoch);
		// 空白に依らない条件のトークンと意味を持つ境界の返戻
		return Result;
	};
	// リンケージ指定の位置と条件
	struct Guard {
		size_t Start; // 置き換えるトークンの開始位置
		size_t Len; // 後続のコメントを除いたトークンの長さ
		bool IsOpen; // リンケージ指定の開きか
		std::string Value; // 開きの文字列リテラルのトークン列（閉じでは空）
		std::string Placeholder; // 解析用のディレクティブと可逆にエンコードしたリテラル
		size_t Condition; // 外側の条件と枝を含めた対応
		int64_t Shift = 0; // 自身の長さの差，置換後は此処迄の累積差
		size_t End = 0; // 後続の末尾コメントも含めた置換の終端
	};
	std::vector<Guard> Guards;
	std::unordered_map<size_t, std::unordered_map<std::string, size_t>> ConditionIds;
	std::vector<size_t> Conditions;
	size_t Literal = 0, Epoch = 0, NextCondition = 0;
	for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
		const std::string_view Body = Lines[Idx];
		const size_t Start = static_cast<size_t>(Body.data() - Blank.data());
		while(Literal < Literals.size() && Literals[Literal].second <= Start) ++Literal;
		if(Literal < Literals.size() && Literals[Literal].first <= Start) continue;
		const std::string_view Head = Directive(Body);
		const bool IsCondOpen = std::ranges::find(Rules.CondDirectives, Head) != Rules.CondDirectives.end();
		if(
			const bool IsAlternative = std::ranges::find(Rules.CondAlternativeDirectives, Head) != Rules.CondAlternativeDirectives.end();
			IsCondOpen || IsAlternative
		) {
			// 開いて居ない条件の別枝を読んだ場合の返戻
			if(IsAlternative && Conditions.empty()) return false;
			const auto [Entry, IsInserted] =
			ConditionIds[Conditions.empty() ? 0 : Conditions.back()].try_emplace(ConditionText(Body, Head, Epoch), NextCondition + 1);
			NextCondition += IsInserted;
			const size_t Condition = Entry->second;
			if(IsAlternative) Conditions.back() = Condition;
			else Conditions.push_back(Condition);
			continue;
		}
		if(Head == Rules.CondEndDirective) {
			// 開いて居ない条件の閉じを読んだ場合の返戻
			if(Conditions.empty()) return false;
			Conditions.pop_back();
			continue;
		}
		if(!Head.empty()) {
			// 入力が標準の名前を再定義した場合も，後の条件を不変と見做さない
			if(Head == Rules.DefDirective || Head == Rules.UndefinitionDirective) {
				size_t Begin = static_cast<size_t>(Head.data() - Body.data()) + Head.size();
				while(Begin < Body.size() && std::isspace(static_cast<unsigned char>(Body[Begin]))) ++Begin;
				size_t End = Begin;
				while(End < Body.size() && IsIdentifierChar(Body[End])) ++End;
				const std::string_view Name = Body.substr(Begin, End - Begin);
				if(Rules.InvariantCondNames.contains(Name)) RedefinedNames.insert(Name);
			}
			// 未追跡のディレクティブが条件名の意味を変える可能性を残す
			++Epoch;
			continue;
		}
		// 意味を持たない改行に依らず，条件の直後のリンケージ指定だけを読む
		if(!Idx || Conditions.empty() || !Body.starts_with(Rules.LinkageHead) && !Body.starts_with(Rules.LinkageClose)) continue;
		if(
			const std::string_view Previous = Directive(Lines[Idx - 1]);
			std::ranges::find(Rules.CondDirectives, Previous) == Rules.CondDirectives.end() &&
			std::ranges::find(Rules.CondAlternativeDirectives, Previous) == Rules.CondAlternativeDirectives.end()
		) continue;
		size_t Last = Idx + 1;
		while(Last < Lines.size() && Directive(Lines[Last]).empty()) ++Last;
		if(Last >= Lines.size() || Directive(Lines[Last]) != Rules.CondEndDirective) continue;
		std::string_view Code(Blank.data() + Start, static_cast<size_t>(Lines[Last].data() - Blank.data()) - Start);
		while(!Code.empty() && std::isspace(static_cast<unsigned char>(Code.back()))) Code.remove_suffix(1);
		const bool IsOpen = Code != Rules.LinkageClose;
		std::string Value;
		if(IsOpen) {
			// キーワード・文字列リテラル・開波括弧の構造だけを照合する
			if(!Code.starts_with(Rules.LinkageHead)) continue;
			const size_t HeadEnd = Rules.LinkageHead.size();
			if(HeadEnd < Code.size() && IsIdentifierChar(Code[HeadEnd])) continue;
			size_t Pos = HeadEnd;
			while(Pos < Code.size()) {
				while(Pos < Code.size() && std::isspace(static_cast<unsigned char>(Code[Pos]))) ++Pos;
				char Quote = '\0';
				const size_t End = LiteralEnd(Code, Pos, Quote);
				if(End == std::string_view::npos || End == Code.size() || Quote != '"') break;
				if(!Value.empty()) Value += ' ';
				Value.append(Code.substr(Pos, End - Pos));
				Pos = End;
			}
			if(Value.empty() || Code.substr(Pos) != "{") continue;
		}
		Guards.push_back({Start, Code.size(), IsOpen, std::move(Value), {}, Conditions.back()});
	}
	// 条件の対応と，ネストした波括弧が対を成す事の確認
	std::vector<size_t> OpenGuards;
	for(size_t Idx = 0; Idx < Guards.size(); ++Idx) {
		if(const Guard &Entry = Guards[Idx]; Entry.IsOpen) OpenGuards.push_back(Idx);
		else {
			// 対を成す同じ条件と状態の開きが無い場合の返戻
			if(OpenGuards.empty() || Guards[OpenGuards.back()].Condition != Entry.Condition) return false;
			OpenGuards.pop_back();
		}
	}
	// 対を成さない場合の返戻
	if(Guards.empty() || !OpenGuards.empty() || !Conditions.empty()) return false;
	// マーカーを選べず誤読を修復出来ない事の返戻
	if(!Marker && !(Marker = TextEdit::AbsentControlChar(Src))) return std::nullopt;
	// 前方位置保持の為の後方トークンからマーカーへの置換
	// 置換先は行を占めるプリプロセッサーディレクティブに為り，ディレクティブは１論理行を保つ為に折返の候補へ入らない（整形仕様 3.1，5.2 の幅の計数へマーカーを残さない）
	const size_t GuardBatchStart = Batches.size(), EscapedBeforeGuards = Escaped.size();
	size_t SourceComment = SourceComments.size(), CommentIdx = Comments.size();
	for(size_t Idx = Guards.size(); Idx--;) {
		Guard &Entry = Guards[Idx];
		Entry.Placeholder = std::string(Rules.LinkageMarkerDirective) + static_cast<char>(Marker) + (Entry.IsOpen ? 'O' : 'C');
		if(Entry.IsOpen) {
			// 生文字列内の改行も，解析用の１論理行の中へ可逆に保持する
			static constexpr char Hex[] = "0123456789ABCDEF";
			for(const unsigned char Byte : Entry.Value) {
				Entry.Placeholder += Hex[Byte >> 4]; // 上位４ビットの１６進表現
				Entry.Placeholder += Hex[Byte & 0XF]; // 下位４ビットの１６進表現
			}
			Entry.Placeholder += static_cast<char>(Marker);
		}
		// トークンの後の同じ行のコメント（連結指定はコードの為，ディレクティブの中へ残さずパーサーへ渡さずに退避する，配置はコメント経路が決める）
		size_t LineEnd = std::min(Text.find('\n', Entry.Start + Entry.Len), Text.size());
		// 本体の中と末尾のコメントを１度ずつ退避し，コードの候補化にコメントを使わない
		while(CommentIdx && Comments[CommentIdx - 1].Start >= Entry.Start) {
			const auto [Begin, End, Kind] = Comments[--CommentIdx];
			if(Begin >= LineEnd) continue;
			LineEnd = std::max(LineEnd, End);
			while(SourceComment && SourceComments[SourceComment - 1].Start > Begin) --SourceComment;
			std::optional<std::pair<uint32_t, uint32_t>> InputRange;
			if(SourceComment && SourceComments[SourceComment - 1].Start == Begin) {
				const PreparedCommentRange &Comment = SourceComments[--SourceComment];
				InputRange.emplace(Comment.InputStart, Comment.InputEnd);
			}
			const CommentKind Placement = Kind == CommentKind::Inline && Begin >= Entry.Start + Entry.Len ? CommentKind::Trailing : Kind;
			Escaped.push_back({static_cast<uint32_t>(Entry.Start), Text.substr(Begin, End - Begin), Placement, InputRange});
		}
		// 退避したコメントの終端も含めた置換の長さの控え
		Entry.Shift =
		static_cast<int64_t>(Entry.Placeholder.size()) - static_cast<int64_t>(Entry.Len + (LineEnd - (Entry.Start + Entry.Len)));
		RecordPreparationEdit(Entry.Start, LineEnd, Entry.Placeholder.size(), Batches);
		Entry.End = LineEnd;
	}
	std::reverse(Escaped.begin() + static_cast<std::ptrdiff_t>(EscapedBeforeGuards), Escaped.end()); // 同じマーカーへ結び付けたコメントも原文の順を保つ
	// 保持する断片とマーカーを原文順に１度組み立てる
	std::string Prepared;
	Prepared.reserve(Text.size());
	size_t Read = 0;
	for(const Guard &Entry : Guards) {
		Prepared.append(Text, Read, Entry.Start - Read);
		Prepared += Entry.Placeholder;
		Read = Entry.End;
	}
	Prepared.append(Text, Read, Text.size() - Read);
	Text = std::move(Prepared);
	// 始まりの順の累積差から，各退避位置を１度だけ動かす
	int64_t GuardShift = 0;
	for(Guard &Entry : Guards) {
		GuardShift += Entry.Shift;
		Entry.Shift = GuardShift;
	}
	for(size_t Idx = 0; Idx < Escaped.size(); ++Idx) {
		EscapedComment &Comment = Escaped[Idx];
		const std::vector<Guard>::const_iterator After = std::lower_bound(
			Guards.begin(),
			Guards.end(),
			Comment.Pos,
			[](const Guard &Entry, const uint32_t Pos) -> bool {
				// 退避位置より厳密に前の置換かの返戻
				return Entry.Start < Pos;
			}
		);
		if(After != Guards.begin()) Comment.Pos = static_cast<uint32_t>(Comment.Pos + std::prev(After)->Shift);
		// 此の段で退避した末尾コメントは，自身の置換の累積差を含めずマーカーの直後へ置く
		if(Idx >= EscapedBeforeGuards && Comment.Kind == CommentKind::Trailing) {
			Comment.Pos += static_cast<uint32_t>(After->Placeholder.size());
		}
	}
	// 後方から記録した置換を前方から１度消費し，別の論理行に在る空のディレクティブのデコード範囲の移動
	size_t EditIdx = Batches.size();
	int64_t Offset = 0;
	for(LexemeRestoration &Restoration : Restorations) {
		while(EditIdx > GuardBatchStart && Batches[EditIdx - 1].End < Restoration.Start) {
			const AppliedEdit &Edit = Batches[--EditIdx];
			Offset += static_cast<int64_t>(Edit.NewEnd) - Edit.End;
		}
		Restoration.Start = static_cast<uint32_t>(Restoration.Start + Offset);
		Restoration.End = static_cast<uint32_t>(Restoration.End + Offset);
	}
	// 置き換えた事の返戻
	return true;
}

/**
 * マーカーへ置き換えたリンケージ指定の波括弧の復元関数
 * ソースの長さ L に対し O(L)
 * @param Rules 入力の読取規則
 * @param Text 整形後の原文
 * @param Marker 置換に使ったマーカー
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParseAdapter::RestoreLinkageGuards(const ReadingRules &Rules, std::string &Text, const unsigned char Marker) {
	// 置換マーカーの検索トークン作成
	const std::string Placeholder = std::string(Rules.LinkageMarkerDirective) + static_cast<char>(Marker);
	// マーカーの無い本文は其の儘保持
	const size_t First = Text.find(Placeholder);
	// 復元するマーカーが無い場合の終了
	if(First == std::string::npos) return;
	// 元の本文を前進して，復元した断片を１度だけ組み立てる
	std::string Decoded;
	Decoded.reserve(Text.size());
	size_t Read = 0;
	for(size_t Found = First; Found != std::string::npos; Found = Text.find(Placeholder, Found + 1)) {
		const size_t Kind = Found + Placeholder.size();
		if(Kind >= Text.size() || Text[Kind] != 'O' && Text[Kind] != 'C') continue;
		const size_t End = Text[Kind] == 'O' ? Text.find(static_cast<char>(Marker), Kind + 1) : Kind;
		if(End == std::string::npos) continue;
		Decoded.append(Text, Read, Found - Read);
		if(Text[Kind] == 'O') {
			Decoded += Rules.LinkageHead;
			Decoded += ' ';
			static constexpr std::string_view Hex = "0123456789ABCDEF";
			for(size_t Pos = Kind + 1; Pos + 1 < End; Pos += 2) {
				Decoded += static_cast<char>(Hex.find(Text[Pos]) << 4 | Hex.find(Text[Pos + 1])); // １６進２桁から１バイトへの復元
			}
			Decoded += " {";
		} else Decoded += Rules.LinkageClose;
		Read = End + 1;
	}
	// 未登録のマーカーは変更せず，元の残余も保持
	if(Read) {
		Decoded.append(Text, Read, Text.size() - Read);
		Text = std::move(Decoded);
	}
	// 終了
	return;
}

/**
 * PHP の実行を止める `__halt_compiler()` の文かの判定関数
 * 文の直接の子数 C と引数のテキスト長 B に対し O(C + B)
 * @param Src ソースコード
 * @param Stmt 判定対象の文
 * @return `__halt_compiler()` の呼出の式文なら `true`
 */
bool ParseAdapter::IsHaltCall(const ParsedTree &Src, const TSNode Stmt) {
	// 入力の読取規則
	const ReadingRules &Reading = Src.GetReading();
	// 実行停止後のデータを持たない記法の返戻
	if(!Reading.HasHaltedData) return false;
	// 式文の先頭呼出候補
	const TSNode Call = ts_node_named_child(Stmt, 0);
	// 関数呼出式文でない事の返戻
	if(!Src.Is(Stmt, Core::Role::ExprStmt) || ts_node_is_null(Call) || !Src.Is(Call, Core::Role::FunctionCallExpr)) return false;
	const std::string_view Callee = Src.GetView(Src.GetFieldChild(Call, Core::ChildRole::FunctionField));
	const std::string_view HaltName = Reading.HaltCallName;
	// 名前の一致の返戻
	return std::equal(
		Callee.begin(),
		Callee.end(),
		HaltName.begin(),
		HaltName.end(),
		[](const unsigned char Left, const unsigned char Right) -> bool {
			// 小文字へ揃えた一致の返戻
			return std::tolower(Left) == Right;
		}
	);
}

/**
 * 試行解析の未完了理由の取得関数
 * 構文エラーを含む木を得た解析は完了とし，木を得れなかった解析だけ期限と初期化を区別する
 * O(1)
 * @param Src 試行解析の結果
 * @return 完了なら理由無，期限切なら見送理由，其の他の未完了なら初期化失敗
 */
FailureReason ParseAdapter::GetTrialFailure(const ParsedTree &Src) {
	// 木を得た解析の返戻
	if(Src.IsParsed()) return FailureReason::None;
	// 木を得れなかった解析の未完了理由の返戻
	return Src.HasExpiredParse() ? FailureReason::ParseTimeExceeded : FailureReason::ParserInitFailed;
}

/**
 * データのマーカーの綴りを同じ長さの仮の名前へ換える関数
 * 仮の名前の試行解析は，パーサーが通常の名前をデータの始まりと誤読して後のコードを隠す事が無く，位置が原文と一致する
 * テキスト長 B に対し O(B)
 * @param Reading 入力の読取規則
 * @param Text 試行解析のテキスト
 */
void ParseAdapter::MaskTrailingDataMarkers(const ReadingRules &Reading, std::string &Text) {
	// データ開始マーカーの取得
	const std::string_view Marker = Reading.TrailingDataMarker;
	// マーカーを持たない文法の終了
	if(Marker.empty()) return;
	for(size_t Pos = Text.find(Marker); Pos != std::string::npos; Pos = Text.find(Marker, Pos + Marker.size())) {
		Text[Pos] = Text[Pos] == 'a' ? 'b' : 'a';
	}
	// 終了
	return;
}

/**
 * データのマーカーと，マーカーと誤読される通常の式の取得関数
 * 同じ長さの仮の名前を使う試行解析だけで，リテラルとヒアドキュメントの対応を保った範囲を取得する
 * 入力長 B，ノード数 N，式の端迄の祖先の総数 A，解析の総費用 Q に対し O(B + N + A + Q)
 * @param Profile 対象の文法
 * @param Src 原文
 * @param CanStopAtMarker データ境界の判定又は確定済の境界をコードの終端とする準備か
 * @param Trial 同じ長さのテキストで得た範囲照合用の構文木（製品の解析には再利用しない）
 * @param Parens 通常の式をデータと誤読させない解析用の括弧の範囲
 * @param Reason 試行解析の期限切又は初期化失敗の格納先
 * @return データ開始位置（無ければ `std::string::npos`）
 * @throws std::bad_alloc 解析又は範囲のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 */
size_t ParseAdapter::ReadTrailingDataMarker(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool CanStopAtMarker,
	std::optional<ParsedTree> &Trial,
	std::vector<std::pair<uint32_t, uint32_t>> &Parens,
	FailureReason &Reason
) {
	// データ開始マーカーの取得
	const std::string_view Marker = Profile.GetReading().TrailingDataMarker;
	// マーカーを持たない原文の返戻
	if(Marker.empty() || Src.find(Marker) == std::string::npos) return std::string::npos;
	// 処理系の境界条件は，通常の木と範囲照合の木で共有する
	const auto IsBoundary = [&Src, Marker](const size_t Begin, const size_t End) -> bool {
		// 行頭単独のマーカーと LF, CRLF, EOF の一致の返戻
		return End - Begin == Marker.size() && std::string_view(Src).substr(Begin, End - Begin) == Marker &&
		(!Begin || Src[Begin - 1] == '\n') &&
		(End == Src.size() || Src[End] == '\n' || Src[End] == '\r' && End + 1 < Src.size() && Src[End + 1] == '\n');
	};
	// 正しく読めたデータは試行のコードにも渡さず，境界で解析を止める
	if(!Trial || static_cast<const std::string &>(*Trial) != Src) Trial.emplace(Profile, Src);
	// 構文の範囲を得れない場合の返戻
	if((Reason = GetTrialFailure(*Trial)) != FailureReason::None) return std::string::npos;
	size_t Confirmed = std::string::npos, Misread = std::string::npos; // 正しく読めた境界と，パーサーがマーカーと誤読した名前の位置
	WalkChildrenCursor(
		Trial->GetRoot(),
		[&](const TSNode Node) -> bool {
			if(const size_t End = Trial->GetStart(Node); Trial->Is(Node, Core::Role::TrailingDataSection) && End >= Marker.size()) {
				(CanStopAtMarker && IsBoundary(End - Marker.size(), End) ? Confirmed : Misread) = End - Marker.size();
			}
			// 境界を包んだエラーノードだけを開く事の返戻
			return ts_node_is_error(Node);
		}
	);
	// 正しく読めた境界の返戻
	if(Confirmed != std::string::npos) return Confirmed + Marker.size();
	// 仮の名前は範囲照合だけに使い，誤読したデータ領域に後続のコードを隠させない
	std::string Probe = Src;
	MaskTrailingDataMarkers(Profile.GetReading(), Probe);
	Trial.emplace(Profile, std::move(Probe));
	const ParsedTree &Raw = *Trial;
	// 範囲照合用の解析を得れない場合の返戻
	if((Reason = GetTrialFailure(Raw)) != FailureReason::None) return std::string::npos;
	const TSNode Root = Raw.GetRoot();
	size_t DataStart = std::string::npos;
	WalkChildrenCursor(
		Root,
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 最初のデータ境界の後へ降りない事の返戻
			if(DataStart != std::string::npos) return false;
			// 名前以外の内側へ降りる事の返戻
			if(!Raw.Is(Node, Core::Role::Identifier)) return true;
			const uint32_t Begin = Raw.GetStart(Node), End = Raw.GetEnd(Node);
			// 原文のマーカーと同じトークンでない場合の返戻
			if(End - Begin != Marker.size() || std::string_view(Src).substr(Begin, End - Begin) != Marker) return false;
			// Ruby の処理系は行頭単独の `__END__` と LF, CRLF, EOF の組だけを認める
			if(CanStopAtMarker && IsBoundary(Begin, End)) {
				DataStart = End;
				// 処理系がデータ開始とするトークンの後へ降りない事の返戻
				return false;
			}
			// 名前で始まる式と，其の式を直に置く親（対のキーは，キーの式だけを囲む）
			TSNode Expr = Node, Host = Root, Owner{};
			bool IsKey = false;
			for(size_t Idx = Ancestors.size(); Idx--;) {
				const TSNode Parent = Ancestors[Idx];
				if(
					Raw.Is(Parent, Core::Role::StmtHost) || Raw.Is(Parent, Core::Role::DelimitedStmtSeq) || Raw.Is(Parent, Core::Role::ArgSeq) ||
					Raw.GetStart(Parent) != Begin
				) {
					Host = Parent;
					if(Idx) Owner = Ancestors[Idx - 1];
					break;
				}
				IsKey = IsKey || Raw.Is(Parent, Core::Role::TypeColonParent);
				if(!IsKey) Expr = Parent;
			}
			// パーサーがマーカーを読むのは，前の文が終わり得る位置である
			// 式を省ける位置（最上位の文頭，括弧の無い実引数の先頭，対の値，展開の値，範囲の終端と，末尾のカンマで終われるパターン）と，実際に誤読した位置だけを囲む
			const std::vector<RubyLocalBindings::Kind> &Kinds = Raw.GetReading().LocalBindingKinds;
			const TSSymbol HostSymbol = ts_node_symbol(Host);
			const bool IsOptionalOperand =
			ts_node_eq(Host, Root) && !ts_node_is_error(Root) || Raw.Is(Host, Core::Role::ArgSeq) && Raw.GetStart(Host) == Begin ||
			Raw.Is(Host, Core::Role::TypeColonParent) || HostSymbol < Kinds.size() && (
				Kinds[HostSymbol] == RubyLocalBindings::Kind::Pair ||
				Kinds[HostSymbol] == RubyLocalBindings::Kind::Sequence && !ts_node_is_null(Owner) &&
				Raw.Is(Owner, Core::Role::LowPrecPatternTest)
			) || Raw.Is(Host, Core::Role::TightAnonymousForward) || Raw.Is(Host, Core::Role::Range);
			// マーカーと誤読されない名前を其の儘にする事の返戻
			if(!IsOptionalOperand && Begin != Misread) return false;
			Parens.emplace_back(Begin, Raw.GetEnd(Expr));
			// 通常の名前の内側へ降りない事の返戻
			return false;
		}
	);
	// 処理系の条件を満たした境界の返戻
	return DataStart;
}

/**
 * 末尾のデータ領域を開くマーカーを含む開始位置の取得関数
 * パーサーはマーカーをノードに含めない為，行の全体を占めるマーカーの行の始まりを領域の始まりとする
 * マーカーの行の長さ L に対し O(L)
 * @param Src 解析結果
 * @param Data 末尾のデータ領域のノード
 * @return マーカーの行の始まり（行の全体を占めるマーカーが無ければノードの始まり）
 */
uint32_t ParseAdapter::GetTrailingDataStart(const ParsedTree &Src, const TSNode Data) {
	const std::string_view Code = Src.GetCodeText();
	const uint32_t Start = Src.GetStart(Data);
	const size_t Break = Start ? Code.rfind('\n', Start - 1) : std::string_view::npos;
	const uint32_t LineStart = Break == std::string_view::npos ? 0 : static_cast<uint32_t>(Break + 1);
	// マーカーの行の始まり又はノードの始まりの返戻
	return Code.substr(LineStart, Start - LineStart) == Src.GetReading().TrailingDataMarker ? LineStart : Start;
}

/**
 * コードの後に続く逐語データの開始位置の取得関数
 * PHP の `__halt_compiler()` と Ruby の `__END__` の直後から，データを正規化・コードの解析から外す
 * テンプレートは，処理系が変換したプログラムで `__END__` の境界を読む
 * 原文長 B と試行解析・照会の総費用 Q に対し O(B + Q)
 * @param Profile 対象の文法
 * @param Src 整形対象のソース（正規化前又は改行の正規化済）
 * @param Trial 同じテキストを解析済なら再利用する試行解析の結果
 * @param Reason 試行解析の期限切又は初期化失敗の格納先
 * @return 逐語データの開始位置（文法の境界を確定出来なければ `std::string::npos`）
 * @throws FormatLimitExceeded テンプレートの試行解析が上限を超える場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
size_t ParseAdapter::GetHaltedDataStart(
	const GrammarProfile &Profile,
	const std::string &Src,
	std::optional<ParsedTree> &Trial,
	FailureReason &Reason
) {
	// 対象文法の記法
	const ReadingRules &Rules = Profile.GetReading();
	// コードの後のデータを持たない記法又はマーカーの無い原文の返戻
	if(!Rules.HasHaltedData && Rules.TrailingDataMarker.empty()) return std::string::npos;
	if(Rules.HasTemplateTags) {
		// マーカーの無いテンプレートの返戻
		if(Src.find(Rules.TrailingDataMarker) == std::string::npos) return std::string::npos;
		size_t DataStart = std::string::npos;
		ParsePreparation Unused; // 境界を求める準備が格納しない結果
		PrepareTemplateSrc(
			Profile,
			Src,
			false,
			Unused.Escaped,
			Unused.Edits,
			Unused.Restorations,
			Unused.UnreadableOffsets,
			&DataStart
		);
		// 変換したプログラムで読んだ境界の返戻
		return DataStart;
	}
	if(!Rules.TrailingDataMarker.empty()) {
		std::vector<std::pair<uint32_t, uint32_t>> Parens;
		// マーカーの有無と処理系の境界を同じ読取で判定した結果の返戻
		return ReadTrailingDataMarker(Profile, Src, true, Trial, Parens, Reason);
	}
	const std::string_view HaltName = Rules.HaltCallName;
	// 実行停止の語の次の位置の取得関数
	const auto FindHaltName = [&Src, HaltName](const size_t Start) -> size_t {
		// 大文字小文字を区別しない位置（無ければ原文の終わり）の返戻
		return static_cast<size_t>(
			std::search(
				Src.begin() + static_cast<ptrdiff_t>(Start),
				Src.end(),
				HaltName.begin(),
				HaltName.end(),
				[](const unsigned char Left, const unsigned char Right) -> bool {
					// 小文字へ揃えた一致の返戻
					return std::tolower(Left) == Right;
				}
			) - Src.begin()
		);
	};
	size_t Found = FindHaltName(0);
	// 実行停止の語が無い事の返戻
	if(Found == Src.size()) return std::string::npos;
	if(!Trial) Trial.emplace(Profile, Src);
	const ParsedTree &Raw = *Trial;
	// 構文木を得れない場合の返戻
	if((Reason = GetTrialFailure(Raw)) != FailureReason::None) return std::string::npos;
	// 各深さの直前の兄弟がメンバー参照の矢印か（名前の前のコメントは読みを変えない）
	std::vector<bool> AfterArrow(1);
	HeldCursor Cursor(Raw.GetRoot());
	bool HasName = false, HasOpen = false, HasClose = false;
	while(true) {
		ParserAllocator::CheckInterruption();
		const TSNode Token = ts_tree_cursor_current_node(&Cursor);
		const bool IsMember = AfterArrow.back(), IsComment = Raw.Is(Token, Core::Role::Comment);
		if(!IsComment) AfterArrow.back() = Raw.Is(Token, Core::Role::MemberAccessArrow);
		if(ts_tree_cursor_goto_first_child(&Cursor)) {
			AfterArrow.push_back(false);
			continue;
		}
		const uint32_t Start = Raw.GetStart(Token), End = Raw.GetEnd(Token);
		// エラーに取り込まれた呼出も，幅の在るトークンの並びで決まる
		if(!IsComment && Start < End) {
			// 文を閉じるトークンの直後の返戻
			if(HasClose && (Raw.Is(Token, Core::Role::StmtTerminatorToken) || Raw.Is(Token, Core::Role::PhpEndTag))) return End;
			HasClose = HasOpen && Raw.Is(Token, Core::Role::ClosingParenToken);
			HasOpen = HasName && Raw.Is(Token, Core::Role::OpeningParenToken);
			while(Found < Start) Found = FindHaltName(Found + HaltName.size());
			HasName =
			!IsMember && Found == Start && End == Found + HaltName.size() && (!Found || Src[Found - 1] != '$' && Src[Found - 1] != '\\') &&
			Raw.Is(Token, Core::Role::FunctionNameIdentifier);
		}
		while(!ts_tree_cursor_goto_next_sibling(&Cursor)) {
			// 根の走査を終えた場合の返戻
			if(!ts_tree_cursor_goto_parent(&Cursor)) return std::string::npos;
			AfterArrow.pop_back();
		}
	}
}

/**
 * 文の途中で分かれる条件コンパイルの読取の状態
 * 文法の条件コンパイルは完結した文・宣言だけを包む為，式の途中の物を其の儘読ませると，パーサーの回復の範囲が離れた構文の分量で変わる
 * 処理系が読む枝は１つの為，最初の枝だけを読ませ，見出をコメント，他の枝を空白で覆い，条件コンパイルの全体を読取不能な範囲とする（整形仕様 5.2，5.4）
 */
struct ParseAdapter::SplitCondReader {
	enum class Bracket : uint8_t {CodeBody, DeclBody, Paren}; // 閉じを待つ括弧（文を置く本体，其の他の波括弧，丸括弧・角括弧）
	enum class Edge : uint8_t {None, Open, Alternative, Close}; // ディレクティブが成す条件の境界

	// 開きの括弧
	struct OpenBracket {
		size_t Parent = std::string::npos; // 直ぐ外側の括弧の番号（無ければ `npos`）
		size_t Body = std::string::npos; // 自身を含む最も内側の波括弧の番号（無ければ `npos`）
		Bracket Kind = Bracket::Paren; // 括弧の種類
		bool IsClosed = false; // 丸括弧・角括弧が対の閉じを持つか
	};

	// 開いた条件コンパイル
	struct Group {
		size_t Start = 0; // 準備後の本文に於ける見出の始まり
		size_t HeadEnd = 0; // 準備後の本文に於ける見出の終わり
		size_t RestStart = std::string::npos; // 最初の枝の後のディレクティブの始まり
		size_t End = 0; // 閉じのディレクティブの終わり
		size_t InputStart = 0; // 準備前の始まり
		size_t InputRestStart = 0; // 準備前の，最初の枝の後のディレクティブの始まり
		size_t InputEnd = 0; // 準備前の終わり
		size_t OpenTop = std::string::npos; // 開いた時点の最も内側の括弧の番号（無ければ `npos`）
		size_t KeptTop = std::string::npos; // 最初の枝の終わりの最も内側の括弧の番号（無ければ `npos`）
		std::vector<size_t> Parens; // 境界を囲む丸括弧・角括弧の番号
		bool IsSplit = false; // 演算子の前後で分かれるか
		size_t EdgeToken = 0; // 最後の境界の前のトークンの終わり
		size_t CommaLine = std::string::npos; // 後の枝のトークンの前に解析用のカンマが要る境界の始まり（無ければ `npos`）
		bool HasToken = false; // 何れかの枝がトークンを持つか
		bool StartsWithComma = false; // トークンを持つ最初の枝の先頭がカンマか
		bool IsAfterComma = false; // 最後の境界の前に解析用のカンマが在るか
		bool IsFresh = false; // 後のトークンを未だ読まない境界を持つか
	};

	std::vector<OpenBracket> Brackets; // 開きの括弧（原文順）
	size_t Top = std::string::npos; // 閉じを待つ最も内側の括弧の番号（無ければ `npos`）
	std::vector<Group> Opened; // 閉じを待つ条件コンパイル
	std::vector<Group> Closed; // 閉じた条件コンパイル
	size_t TokenStart = std::string::npos; // ディレクティブの外の最後のトークンの始まり（無ければ `npos`）
	size_t TokenEnd = 0; // ディレクティブの外の最後のトークンの終わり
	size_t FreshStart = 0; // 後のトークンを未だ読まない閉じた条件コンパイルの始まりの番号
	std::vector<size_t> CommaLines; // 解析用のカンマを補うディレクティブの始まり
	bool HasParens = false; // 今の文・宣言が丸括弧を閉じたか

	/**
	 * 被演算子の後のトークンが同じ式を続けるかの判定関数
	 * O(1)
	 * @param Rest トークンから始まる原文
	 * @return 文を始めれない二項・三項の演算子なら `true`（宣言を続ける `=` を除く）
	 */
	static bool IsContinuation(const std::string_view Rest) {
		const char Next = Rest.size() > 1 ? Rest[1] : '\0';
		switch(Rest.front()) {
		case '&':
			// 論理積の返戻
			return Next == '&';
		case '-':
			// メンバーアクセスの返戻
			return Next == '>';
		case '<':
			// シフトと比較の返戻
			return Next == '<' || Next == '=';
		case '!':
		case '=':
		case '>':
			// 等値と比較の返戻
			return Next == '=';
		case '%':
			// 代替トークンを除く剰余の返戻
			return Next != ':' && Next != '>';
		case '?':
			// 三連字を除く条件演算子の返戻
			return Next != '?';
		default:
			// 他の用法の無い演算子の返戻
			return std::string_view("|^/.").find(Rest.front()) != std::string_view::npos;
		}
	}

	/**
	 * 最後のトークンが被演算子で終わるかの判定関数
	 * O(1)
	 * @param Text 準備後の本文
	 * @return 名前・リテラル・閉じの丸括弧・閉じの角括弧で終われば `true`
	 */
	bool HasOperand(const std::string_view Text) const {
		// トークンの無い位置の返戻
		if(TokenStart == std::string::npos) return false;
		// 最後の字の判定の返戻
		return IsWordChar(static_cast<unsigned char>(Text[TokenEnd - 1])) ||
		std::string_view(")]\"'").find(Text[TokenEnd - 1]) != std::string_view::npos;
	}

	/**
	 * 最後のトークンが後に被演算子を要するかの判定関数
	 * O(1)
	 * @param Text 準備後の本文
	 * @return 文を終えれない演算子で終われば `true`（宣言子の記号とも読める `*`，`&`，`<` と，数値の末尾とも読める `.` と，開きの無いコメントの閉じを除く）
	 */
	bool HasPendingOperator(const std::string_view Text) const {
		// トークンの無い位置と被演算子の返戻
		if(TokenStart == std::string::npos || HasOperand(Text)) return false;
		const char Last = Text[TokenEnd - 1], Before = TokenEnd > 1 ? Text[TokenEnd - 2] : '\0';
		// 後置の更新を除く加減の返戻
		if(Last == '+' || Last == '-') return Before != Last;
		// メンバーアクセスと代替トークンの判定の返戻
		if(Last == '>') return Before == '-';
		// 代替トークンの開波括弧を除く剰余の返戻
		if(Last == '%') return Before != '<';
		// 論理積とシフトの返戻
		if(Last == '&' || Last == '<') return Before == Last;
		// コメントの閉じを除く除算の返戻
		if(Last == '/') return Before != '*';
		// 其の他の演算子の返戻
		return std::string_view("|^=?!~").find(Last) != std::string_view::npos;
	}

	/**
	 * 最も内側の括弧が丸括弧・角括弧かの判定関数
	 * O(1)
	 * @return 丸括弧・角括弧なら `true`
	 */
	bool IsInParen() const {
		// 最も内側の括弧の種類の判定の返戻
		return Top != std::string::npos && Brackets[Top].Kind == Bracket::Paren;
	}

	/**
	 * 文を置く本体の中かの判定関数
	 * 文を置く本体の内側の波括弧は全て文を置く本体の為，最も内側の波括弧だけを見る
	 * O(1)
	 * @return 文を置く本体の中なら `true`
	 */
	bool IsInCode() const {
		const size_t Body = Top == std::string::npos ? Top : Brackets[Top].Body;
		// 最も内側の波括弧が文を置く本体かの返戻
		return Body != std::string::npos && Brackets[Body].Kind == Bracket::CodeBody;
	}

	/**
	 * 最後のトークンと解析用のカンマが，要素の区切で終わるかの判定関数
	 * O(1)
	 * @param Text ディレクティブ迄の準備後の本文
	 * @return カンマで終われば `true`
	 */
	bool IsAtComma(const std::string_view Text) const {
		// 原文のカンマと補うカンマの判定の返戻
		return TokenEnd && Text[TokenEnd - 1] == ',' || !Opened.empty() && Opened.back().IsFresh && Opened.back().IsAfterComma;
	}

	/**
	 * 開きの括弧の記録関数
	 * O(1)
	 * @param Kind 括弧の種類
	 * @throws std::bad_alloc 括弧のメモリーを確保出来ない場合
	 */
	void Open(const Bracket Kind) {
		const size_t Idx = Brackets.size();
		Brackets.push_back({Top, Kind != Bracket::Paren ? Idx : Top == std::string::npos ? Top : Brackets[Top].Body, Kind});
		Top = Idx;
		// 終了
		return;
	}

	/**
	 * ディレクティブの外のトークンの読取関数
	 * 対の閉じを待つ間に外側の波括弧が閉じた丸括弧・角括弧は，閉じ忘れとして除く
	 * 後のトークンを待つ条件コンパイルの数 G に対し O(G)
	 * @param Text トークン迄の準備後の本文
	 * @param Start 準備後の本文に於けるトークンの始まり
	 * @param Rest トークンから始まる原文
	 * @throws std::bad_alloc 括弧のメモリーを確保出来ない場合
	 */
	void ReadToken(const std::string_view Text, const size_t Start, const std::string_view Rest) {
		if(HasOperand(Text) && IsContinuation(Rest)) {
			for(size_t Idx = Opened.size(); Idx && Opened[Idx - 1].IsFresh; --Idx) Opened[Idx - 1].IsSplit = true;
			for(size_t Idx = FreshStart; Idx < Closed.size(); ++Idx) Closed[Idx].IsSplit = true;
		}
		// 境界を持つと最も内側に為る為，後のトークンを待つ物は並びの末尾に続く
		for(size_t Idx = Opened.size(); Idx && Opened[Idx - 1].IsFresh; --Idx) {
			Group &Entry = Opened[Idx - 1];
			if(!Entry.HasToken) Entry.StartsWithComma = Rest.front() == ',';
			else if(Entry.CommaLine != std::string::npos && Rest.front() != ',') CommaLines.push_back(Entry.CommaLine);
			Entry.CommaLine = std::string::npos;
			Entry.HasToken = true;
			Entry.IsAfterComma = Entry.IsFresh = false;
		}
		FreshStart = Closed.size();
		TokenStart = Start;
		TokenEnd = Text.size();
		// 括弧と終端でないトークンの終了
		if(TokenEnd - TokenStart > 1) return;
		switch(Text[TokenStart]) {
		case '(':
		case '[':
			Open(Bracket::Paren);
			break;
		case '{':
			// 丸括弧の後の本体と，文を置く本体の内側の波括弧
			Open(HasParens || IsInCode() ? Bracket::CodeBody : Bracket::DeclBody);
			HasParens = false;
			break;
		case ')':
		case ']':
			if(IsInParen()) {
				Brackets[Top].IsClosed = true;
				Top = Brackets[Top].Parent;
			}
			HasParens = Text[TokenStart] == ')';
			break;
		case '}':
			if(Top != std::string::npos) Top = Brackets[Top].Body;
			if(Top != std::string::npos) Top = Brackets[Top].Parent;
			HasParens = false;
			break;
		case ';':
			HasParens = false;
			break;
		default:
			break;
		}
		// 終了
		return;
	}

	/**
	 * 条件コンパイルの境界の読取関数
	 * O(1)
	 * @param Text ディレクティブ迄の準備後の本文
	 * @param Kind ディレクティブが成す境界
	 * @param Start 準備後の本文に於けるディレクティブの始まり
	 * @param InputStart 準備前のディレクティブの始まり
	 * @param InputEnd 準備前のディレクティブの終わり
	 * @throws std::bad_alloc 条件コンパイルの記録のメモリーを確保出来ない場合
	 */
	void ReadEdge(
		const std::string_view Text,
		const Edge Kind,
		const size_t Start,
		const size_t InputStart,
		const size_t InputEnd
	) {
		// 条件の境界でない物と，開きの無い境界の終了
		if(Kind == Edge::None || Kind != Edge::Open && Opened.empty()) return;
		if(Kind == Edge::Open) {
			const bool IsAfterComma = IsAtComma(Text);
			Opened.emplace_back();
			Opened.back().IsAfterComma = IsAfterComma;
			Opened.back().Start = Start;
			Opened.back().HeadEnd = Text.size();
			Opened.back().InputStart = InputStart;
			Opened.back().OpenTop = Top;
		}
		Group &Entry = Opened.back();
		// 文法が条件コンパイルを読める，宣言の仮引数の並びの物を除く記録
		if(IsInParen() && IsInCode()) Entry.Parens.push_back(Top);
		Entry.IsSplit = Entry.IsSplit || HasPendingOperator(Text);
		Entry.IsFresh = true;
		// 枝の要素の後に別の枝の要素が続く時だけ，其の間に解析用のカンマが要る
		if(Kind == Edge::Alternative && Entry.EdgeToken != TokenEnd && !Entry.StartsWithComma && Text[TokenEnd - 1] != ',') {
			Entry.CommaLine = Start;
			Entry.IsAfterComma = true;
		}
		Entry.EdgeToken = TokenEnd;
		// 枝の終わりでない境界の終了
		if(Kind == Edge::Open) return;
		if(Entry.RestStart == std::string::npos) {
			Entry.RestStart = Start;
			Entry.InputRestStart = InputStart;
			Entry.KeptTop = Top;
		}
		if(Kind == Edge::Alternative) {
			Top = Entry.OpenTop;
			// 次の枝を開いた時の括弧から読む事の終了
			return;
		}
		Top = Entry.KeptTop;
		Entry.End = Text.size();
		Entry.InputEnd = InputEnd;
		Closed.push_back(std::move(Entry));
		Opened.pop_back();
		// 終了
		return;
	}

	/**
	 * 文の途中で分かれる条件コンパイルの選択関数
	 * 境界を囲む丸括弧・角括弧は，対の閉じを持つ物だけが式を成す
	 * 閉じた条件コンパイルの数 G と其の境界の数 E に対し O(E + G log(G + 1))
	 * @return 見出をコメントで覆える物の，内側の覆う範囲に在る物を除いた原文順の並び
	 * @throws std::bad_alloc 並びのメモリーを確保出来ない場合
	 */
	std::vector<Group> TakeSplit() {
		// コメントの開きと閉じを置けない見出の除外
		std::erase_if(
			Closed,
			[this](const Group &Entry) -> bool {
				const bool IsInExpr = std::ranges::any_of(
					Entry.Parens,
					[this](const size_t Paren) -> bool {
						// 対の閉じを持つかの返戻
						return Brackets[Paren].IsClosed;
					}
				);
				// 覆わない条件コンパイルかの返戻
				return !Entry.IsSplit && !IsInExpr || Entry.HeadEnd - Entry.Start < 4; // `/*` と `*/` の４字
			}
		);
		// 閉じた順は内側が先の為，空白で覆う範囲に在る物は，選んだ並びの末尾に続く
		std::vector<Group> Result;
		for(Group &Entry : Closed) {
			while(!Result.empty() && Result.back().Start >= Entry.RestStart) Result.pop_back();
			Result.push_back(std::move(Entry));
		}
		std::ranges::sort(Result, {}, &Group::Start);
		// 選んだ条件コンパイルの返戻
		return Result;
	}
};

// 条件の開きの原文位置で，全ての枝の見出を一緒に選ぶ為の記録
struct ParseAdapter::ListPlan {
	struct Line {
		size_t Group; // 条件の開きの原文位置
		SplitCondReader::Edge Edge; // 条件の開閉
		bool NeedsComma; // 前の枝との間に解析用のカンマが要るか
	};

	std::unordered_set<size_t> Independent; // 最初の木で独立して読めた条件の開き
	std::unordered_set<size_t> Selected; // 並びの中で完結する候補
	std::unordered_map<size_t, Line> Lines; // 準備後の論理行の先頭から引く見出
	bool IsRetry = false; // 読めた並びだけを残して読み直すか
};

/**
 * C / C++ の行継続とプリプロセッサーディレクティブの整理関数（構文解析より前に原文のテキストで行う）
 * 生文字列外の行継続を翻訳段階と同様に除去する関数
 * ブロックコメントの中はコメントの外の意味に関わらない為，テキストを保つ
 * パーサーが行末迄を１つのトークンに読むディレクティブの生の本文のコメントは，翻訳段階３の空白１つに置き換えて退避する
 * 文の途中で分かれる条件コンパイルは，最初の枝だけを読ませて全体を保護する
 * ソース長 L，連結数 S，コメント数 C，連結指定数 G，復元位置数 R，行継続の綴りの総長 P，マーカー選択の費用 Q，覆う条件コンパイルの数 K に対し O(L + S + C(log(C + G + 1) + P) + (R + K) log(K + 1) + R + Q)
 * @param Rules 入力の読取規則（プリプロセッサーディレクティブの名前）
 * @param Src 原文（改行の正規化前も含む）
 * @param LineSplices 出力側と共有する行継続の綴り
 * @param CanSpliceAfterSpaces 継続記法と改行の間に水平空白を挟む形を行継続と読むか
 * @param Prepared 準備の結果の格納先（本文を除くメンバーへ書く）
 * @param Plan 並びの子として読む条件と其の見出（通常の準備では空のポインター）
 * @return 整理後の原文（変更が無ければ空，マーカーが要るのに原文が候補の制御文字を全て含み選べない場合は無い）
 * @throws std::bad_alloc 本文又は位置の対応を確保出来ない場合
 * @throws std::length_error 本文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::PrepareCSrc(
	const ReadingRules &Rules,
	const std::string &Src,
	const std::span<const std::string_view> LineSplices,
	const bool CanSpliceAfterSpaces,
	ParsePreparation &Prepared,
	ListPlan *const Plan
) {
	// 出力状態の初期化
	Prepared.Marker = '\0';
	const size_t Size = Src.size();
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// 保護が必要な入力だけ，コメントを消す前の位置を同じ走査で控える
	bool HasLinkage = false;
	std::vector<PreparedCommentRange> SourceComments;
	// 正規化前の入力も同じ論理行の規則で読む
	const auto IsLineBreak = [](const char Char) -> bool {
		return Char == '\n' || Char == '\r';
	};
	// 水平空白を飛ばした位置
	const auto SkipHorizontal = [&Src, Size](size_t At) -> size_t {
		// 水平空白の読飛し
		while(At < Size && (Src[At] == ' ' || Src[At] == '\t' || Src[At] == '\f' || Src[At] == '\v')) ++At;
		// 水平空白の後の位置の返戻
		return At;
	};
	// 行コメントの中を読む間か（行コメントの三連字の継続は対象のバージョンで読みが分かれる為，継続と読まずに保護する）
	bool IsInLineComment = false;
	// 読みの分かれる継続記法（三連字）を此の読取規則が行継続と読むか（行コメントの中は別に除く）
	const bool CanReadSplitMarks = Rules.CanSpliceTrigraphs;
	// 此の読取規則が読む行継続の長さ（共有の行継続の規則で読み，読みの分かれる三連字の継続記法は読取規則が読み行コメントの外に在る時だけ）
	const auto ReadSpliceLen =
	[&Src, Size, LineSplices, CanSpliceAfterSpaces, CanReadSplitMarks, &IsInLineComment](const size_t At) -> size_t {
		// 入力の終わりの返戻
		if(At >= Size) return 0;
		bool IsSplit = false;
		const size_t End = FindLineSpliceBreak(Src, At, LineSplices, CanSpliceAfterSpaces, IsSplit);
		// 行継続でないか，此の読取規則が読まない三連字の継続記法（行コメントの中の物を含む）の返戻
		if(End == std::string::npos || IsSplit && (!CanReadSplitMarks || IsInLineComment)) return 0;
		// 改行を含む候補の長さの返戻
		return End - At + static_cast<size_t>(Src[End] == '\r' && End + 1 < Size && Src[End + 1] == '\n') + 1;
	};
	// 次の論理行の始まりの取得
	const auto NextLogical = [&ReadSpliceLen, Size](size_t At) -> size_t {
		// 連続する行継続の読飛し
		for(size_t Len; At < Size && (Len = ReadSpliceLen(At));) At += Len;
		// 次の字の位置の返戻
		return At;
	};
	// 位置から後が水平空白・行継続とコメントだけで論理行が終わるか（改行を含むブロックコメントも行を終える物とする，翻訳段階２，整形仕様 5.2）
	const auto HasLineEndAfter =
	[&Src, Size, &SkipHorizontal, &NextLogical, &IsLineBreak, BlockOpen, BlockClose, LineOpen](size_t At) -> bool {
		// 対象範囲の走査
		while(true) {
			// 水平空白と，次の物理行を同じ論理行へ繋ぐ行継続の読飛し
			for(size_t Next; (Next = NextLogical(SkipHorizontal(At))) != At;) At = Next;
			// 行の終わりか行コメントに達した事の返戻
			if(At >= Size || IsLineBreak(Src[At]) || !Src.compare(At, LineOpen.size(), LineOpen)) return true;
			// トークンが続く事の返戻
			if(Src.compare(At, BlockOpen.size(), BlockOpen)) return false;
			const size_t Close = Src.find(BlockClose, At + BlockOpen.size());
			// 閉じないブロックコメントか改行を含むブロックコメントの返戻
			if(Close == std::string::npos || std::string_view(Src).substr(At, Close - At).find_first_of("\r\n") != std::string_view::npos) {
				return true;
			}
			At = Close + BlockClose.size();
		}
	};
	// 位置の継続記法の後の改行の位置（読取規則に依らず，登録した継続記法の何れかを何れかの読みが行継続と読む物，無ければ `npos`）
	const auto FindAnySplice = [&Src, LineSplices, CanSpliceAfterSpaces](const size_t At, bool &IsSplit) -> size_t {
		// 共有の行継続の規則で求めた改行の位置の返戻
		return FindLineSpliceBreak(Src, At, LineSplices, CanSpliceAfterSpaces, IsSplit);
	};
	// 読取規則に依らず，登録した継続記法の何れかで次の行を繋ぐ物の長さ（対象のバージョンで読みが分かれる記号の検出に使う）
	const auto ReadAnySpliceLen = [&Src, Size, &FindAnySplice](const size_t At) -> size_t {
		bool IsSplit = false;
		const size_t End = FindAnySplice(At, IsSplit);
		// 改行を含む候補の長さの返戻
		return End == std::string::npos ?
		0 :
		End - At + 1 + static_cast<size_t>(Src[End] == '\r' && End + 1 < Size && Src[End + 1] == '\n');
	};
	// 行継続だけの範囲の中で，最初の読みが分かれる行継続の後の改行の位置（無ければ `npos`）
	const auto FindSplitSplice = [&Src, Size, &FindAnySplice](size_t At, const size_t To) -> size_t {
		while(At < To) {
			bool IsSplit = false;
			const size_t End = FindAnySplice(At, IsSplit);
			// 行継続の続かない事の返戻
			if(End == std::string::npos) return std::string::npos;
			// 読みが分かれる行継続の改行の位置の返戻
			if(IsSplit) return End;
			At = End + 1 + static_cast<size_t>(Src[End] == '\r' && End + 1 < Size && Src[End + 1] == '\n');
		}
		// 読みが分かれる行継続の無い事の返戻
		return std::string::npos;
	};
	size_t PendingCommentBytes = 0, ContinuedEnd = 0, LineHead = std::string::npos; // 走査中の行コメントの字数 // 三連字の継続記法から辿った行の連続の終わり // 現在の論理行の最初のコメント以外のトークンの原文の位置（未だ無ければ `npos`）
	// 行（改行を除く）の末尾の継続記法が何れかの読みで次の行を繋ぐかの判定（`IsSplitOnly` なら読みが分かれる物だけ）
	const auto EndsWithSplice =
	[&Src, LineSplices, CanSpliceAfterSpaces](const std::string_view Line, const bool IsSplitOnly) -> bool {
		const size_t LineStart = static_cast<size_t>(Line.data() - Src.data());
		// 共有の行継続の規則での判定の返戻
		return EndsWithLineSplice(Src, LineStart, LineStart + Line.size(), LineSplices, CanSpliceAfterSpaces, IsSplitOnly);
	};
	std::string Output;
	Output.reserve(Size);
	Prepared.UnreadableOffsets.clear();
	Prepared.UnreadableSpans.clear();
	bool IsChanged = false, IsLineHead = true, IsInDirective = false, IsHeaderName = false, IsDefine = false, IsInParams = false;
	bool IsUnmarkable = false;
	// ディレクティブの生の本文（マクロの本体・`#pragma` の引数等，パーサーが中のコメントで本文を切る所）の始まり（`Output` 上，無ければ `npos`）
	size_t Pos = 0, LastToken = 0, DirectiveStart = 0, DirectiveTokens = 0, ParamDepth = 0, RawFrom = std::string::npos;
	size_t DirectiveInputStart = 0, DirectiveNameEnd = 0, CondDepth = 0; // 最後の物は，開いて居る条件のディレクティブのネストの深さ
	std::string_view DirectiveMark; // 現在のディレクティブの開始の字の原文の綴り
	SplitCondReader Conds;
	SplitCondReader::Edge DirectiveEdge = SplitCondReader::Edge::None; // 現在のディレクティブが成す条件の境界
	// 原文の行末に残る読みが分かれる行継続（三連字）は，次の行を繋ぐかが対象のバージョン・処理系で分かれる為，其の行と続き得る行を保護する（整形仕様 5.4）
	// 続き得る行の終わりは其の行から行継続で続く行を含む改行の後とし，前の保護が辿った連続の中の行は同じ終わりを使う
	const auto ProtectContinuedLines = [&](const size_t Protected, const size_t LineBreak) -> void {
		size_t SpanEnd = LineBreak < ContinuedEnd ? ContinuedEnd : LineBreak;
		for(bool IsContinued = LineBreak >= ContinuedEnd; IsContinued && SpanEnd < Size;) {
			SpanEnd += Src[SpanEnd] == '\r' && SpanEnd + 1 < Size && Src[SpanEnd + 1] == '\n' ? 2 : 1;
			const size_t LineEnd = std::min(Src.find_first_of("\r\n", SpanEnd), Size);
			IsContinued = EndsWithSplice(std::string_view(Src).substr(SpanEnd, LineEnd - SpanEnd), false);
			SpanEnd = LineEnd;
		}
		ContinuedEnd = SpanEnd;
		const uint32_t Start = static_cast<uint32_t>(IsInDirective ? DirectiveInputStart : Protected);
		Prepared.UnreadableOffsets.push_back(Start);
		Prepared.UnreadableSpans.push_back({Start, static_cast<uint32_t>(SpanEnd + 1), true});
		// 終了
		return;
	};
	// 読みが分かれる行継続で記号が分かれたコメントは，其の記号を読むかが対象のバージョンで分かれる為，コメントの始まりから終わりの行迄と続き得る行を保護する
	const auto ProtectCommentThrough = [&](const size_t Protected, const size_t SpliceBreak, const size_t End) -> void {
		const size_t LastBreak = End ? Src.find_last_of("\r\n", End - 1) : std::string::npos;
		ProtectContinuedLines(Protected, LastBreak != std::string::npos && LastBreak > SpliceBreak ? LastBreak : SpliceBreak);
		// 終了
		return;
	};
	size_t PlainCloseFrom = 0, PlainCloseStar = 0, PlainCloseEnd = 0; // 読みが分かれる継続を読まない閉じの最後の探索の始まり // 其の閉じの星の位置 // 其の閉じの終わり（無ければ０）
	// 位置から後で読みが分かれる継続（三連字）を読まない読みのブロックコメントの閉じの終わり（無ければ原文の終わり，同じ閉じを再び探さない）
	const auto FindPlainClose = [&](const size_t From) -> size_t {
		// 前の探索で求めた閉じの返戻
		if(PlainCloseEnd && PlainCloseFrom <= From && From <= PlainCloseStar) return PlainCloseEnd;
		PlainCloseFrom = From;
		for(size_t Star = Src.find('*', From); Star != std::string::npos; Star = Src.find('*', Star + 1)) {
			size_t Slash = Star + 1;
			// 読みが分かれない行継続の読飛し
			for(bool IsSplit = false; Slash < Size;) {
				const size_t After = FindLineSpliceBreak(Src, Slash, LineSplices, CanSpliceAfterSpaces, IsSplit);
				if(After == std::string::npos || IsSplit) break;
				Slash = After + 1 + static_cast<size_t>(Src[After] == '\r' && After + 1 < Size && Src[After + 1] == '\n');
			}
			if(Slash < Size && Src[Slash] == '/') {
				PlainCloseStar = Star;
				PlainCloseEnd = Slash + 1;
				// 閉じの終わりの返戻
				return PlainCloseEnd;
			}
		}
		PlainCloseStar = Size;
		PlainCloseEnd = Size;
		// 閉じの無い事の返戻
		return Size;
	};
	size_t AnyCloseFrom = 0, AnyCloseStar = 0, AnyCloseEnd = 0, SplicedOpenerEnd = 0; // 何れかの継続記法を読む閉じの最後の探索の始まり // 其の閉じの星の位置 // 其の閉じの終わり（無ければ０） // 此の読取規則が継続と読まない継続記法で繋いだ最後のブロックコメントの開始記号の星の位置（無ければ０）
	// 位置から後で登録した継続記法の何れかを読む読みのブロックコメントの閉じの終わり（無ければ原文の終わり，同じ閉じを再び探さない）
	const auto FindAnyClose = [&](const size_t From) -> size_t {
		// 前の探索で求めた閉じの返戻
		if(AnyCloseEnd && AnyCloseFrom <= From && From <= AnyCloseStar) return AnyCloseEnd;
		AnyCloseFrom = From;
		for(size_t Star = Src.find('*', From); Star != std::string::npos; Star = Src.find('*', Star + 1)) {
			size_t Slash = Star + 1;
			for(size_t Len = ReadAnySpliceLen(Slash); Len; Len = ReadAnySpliceLen(Slash)) Slash += Len;
			if(Slash < Size && Src[Slash] == '/') {
				AnyCloseStar = Star;
				AnyCloseEnd = Slash + 1;
				// 閉じの終わりの返戻
				return AnyCloseEnd;
			}
		}
		AnyCloseStar = Size;
		AnyCloseEnd = Size;
		// 閉じの無い事の返戻
		return Size;
	};
	// ディレクティブの中のブロックコメントの範囲（`Output` 上），原文で独立コメントだったか，改行を含むか，準備前の範囲
	std::vector<std::tuple<size_t, size_t, bool, bool, size_t, size_t>> Comments;
	// 原文でのブロックコメントの範囲と行頭の該当（左から右への走査で順に積む為，始まりも終わりも昇順）
	std::vector<std::tuple<size_t, size_t, bool>> SrcComments;
	// 位置の前が行頭か（同じ行の前にブロックコメントだけが並ぶ物も行頭とする）
	const auto IsCommentLineHead = [&Src, &SrcComments, &IsLineBreak](size_t At) -> bool {
		// 行頭前の空白の走査
		while(At && (Src[At - 1] == ' ' || Src[At - 1] == '\t')) --At;
		// 行頭に達した事の返戻
		if(!At || IsLineBreak(Src[At - 1])) return true;
		// 終わりが此の位置に当たるブロックコメント（チェーンを毎回遡ると２乗に為る為，積む時に継いだ該当を引く）
		const std::vector<std::tuple<size_t, size_t, bool>>::const_iterator Prev = std::lower_bound(
			SrcComments.begin(),
			SrcComments.end(),
			At,
			[](const std::tuple<size_t, size_t, bool> &Range, const size_t Pos) -> bool {
				// コメントの終わりとの比較の返戻
				return std::get<1>(Range) < Pos;
			}
		);
		// 前のブロックコメントの行頭の該当の返戻
		return Prev != SrcComments.end() && std::get<1>(*Prev) == At && std::get<2>(*Prev);
	};
	// 行の末尾の該当を求めた位置（チェーンの全ての位置が同じ答に為る為，１度辿ったら控えて２乗を防ぐ）
	std::unordered_map<size_t, bool> LineEndOf;
	// 位置の後が原文の行の末尾か（同じ行の後に空白・コメント・行継続の `\` だけが続く物も行の末尾とする）
	const auto IsCommentLineEnd =
	[&Src, Size, &ReadSpliceLen, &LineEndOf, &IsLineBreak, BlockOpen, BlockClose, LineOpen](size_t At) -> bool {
		// 答の定まらない儘に辿った位置
		std::vector<size_t> Path;
		bool IsAtLineEnd = false;
		while(true) {
			// 控済の位置での打切
			if(const std::unordered_map<size_t, bool>::const_iterator Found = LineEndOf.find(At); Found != LineEndOf.end()) {
				IsAtLineEnd = Found->second;
				break;
			}
			Path.push_back(At);
			while(At < Size && (Src[At] == ' ' || Src[At] == '\t')) ++At;
			// 行の末尾（行継続を含む）と，行の末尾迄続く後の行コメントへ達した事の記録
			if(At >= Size || IsLineBreak(Src[At]) || ReadSpliceLen(At) || !Src.compare(At, LineOpen.size(), LineOpen)) {
				IsAtLineEnd = true;
				break;
			}
			// 後がブロックコメントで始まらない事の記録
			if(Src.compare(At, BlockOpen.size(), BlockOpen)) break;
			// 後のブロックコメントの終わり
			const size_t Close = Src.find(BlockClose, At + BlockOpen.size());
			// 閉じの無い事の記録
			if(Close == std::string::npos) break;
			At = Close + BlockClose.size();
		}
		// 辿った位置への答の記入
		for(const size_t Visited : Path) LineEndOf.emplace(Visited, IsAtLineEnd);
		// 行の末尾の該当の返戻
		return IsAtLineEnd;
	};
	// 行継続の読飛し
	const auto SkipSplices = [&](std::string &Target) -> void {
		// 現在位置から次の論理トークンの位置
		size_t Next = NextLogical(Pos);
		// 行継続の無い位置での終了
		if(Next == Pos) return;
		// 読んだ行継続の２字以上の継続記法（三連字）は，次の行を繋がない読みでも意味を変えない様に，其れを含む論理行を保護する
		// 同じ論理行に前のトークンが無い物は繋がずに残し，読まない継続記法と同じく其の位置から保護する（直後のトークンから保護すると継続記法が保護本文の外に落ちる）
		if(const size_t Break = IsInLineComment ? std::string::npos : FindSplitSplice(Pos, Next); Break != std::string::npos) {
			if(LineHead == std::string::npos) Next = Break - GetEndingSpliceWidth(std::string_view(Src).substr(0, Break), LineSplices);
			else ProtectContinuedLines(LineHead, Break);
		}
		// 残す継続記法の前に読む行継続が無い事での終了
		if(Next == Pos) return;
		// エスケープしたバックスラッシュの後の行継続は，後が空行かソースの末尾の時だけ畳んだ跡のバックスラッシュが行末に立ち，原文に無い行継続が次の行をマクロの本体へ消す
		// 同じ論理行を保護する位置を控える（後にトークンが続けばバックスラッシュは行の途中に立つ）
		const size_t Ending = GetEndingSpliceWidth(Target, LineSplices), Width = Ending > 1 && !Rules.CanSpliceTrigraphs ? 0 : Ending;
		// 行コメントの本文の物は，本文を読み終えた時に保護する
		if(const size_t After = SkipHorizontal(Next); Width && !IsInLineComment && (After >= Size || IsLineBreak(Src[After]))) {
			Prepared.UnreadableOffsets.push_back(static_cast<uint32_t>(IsInDirective ? DirectiveInputStart : Pos - Width));
			if(!Prepared.Marker && !IsUnmarkable && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
			if(Prepared.Marker) {
				// 連結後に残る継続記法を，新しい行継続として再解釈させない
				const uint32_t Start = static_cast<uint32_t>(Target.size() - Width);
				if(!IsInDirective) Prepared.Restorations.push_back({Start, Start + static_cast<uint32_t>(Width), Target.substr(Start), false});
				Target.replace(Start, Width, Width, static_cast<char>(Prepared.Marker));
			}
		}
		RecordPreparationEdit(Output.size() + PendingCommentBytes, Output.size() + PendingCommentBytes + Next - Pos, 0, Prepared.Edits);
		Pos = Next;
		IsChanged = true;
		// 終了
		return;
	};
	std::optional<LexemeRestoration> DirectiveLineComment; // 本文の末尾がバックスラッシュの，ディレクティブの行コメントの確定した範囲
	// パーサーが行末迄を１つのトークンに読む本体の中の，リテラルの解析用のマーカー付
	const auto MaskOpeners = [&](const size_t From) -> void {
		// リテラルの中に現れるブロックコメント開始記号の探索
		for(size_t Found = Output.find(BlockOpen, From); Found != std::string::npos; Found = Output.find(BlockOpen, Found + 1)) {
			if(!Prepared.Marker && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) {
				IsUnmarkable = true;
				// マーカーを選べない事の終了
				return;
			}
			// 開始記号を解析不能なマーカーへ置換
			Output[Found + 1] = Prepared.Marker;
			IsChanged = true;
		}
		// 終了
		return;
	};
	// ディレクティブのコメントの本文の取得（物理行を繋いだ行継続の記法と其の前の水平空白を残さず，除いた `Output` 上の範囲を後ろから前へ格納する）
	const auto JoinedBodyOf =
	[&](const size_t Begin, const size_t End, std::vector<std::pair<size_t, size_t>> &Splices) -> std::string {
		// 行継続の記法の無い断片の後ろからの収集
		Splices.clear();
		const std::string_view Body = std::string_view(Output).substr(Begin, End - Begin);
		for(size_t Break = Body.find_last_of("\r\n"); Break != std::string_view::npos;) {
			size_t From = Break;
			if(const size_t Width = GetEndingSpliceWidth(Body.substr(0, Break), LineSplices); Width && (Width == 1 || CanReadSplitMarks)) {
				From -= Width;
				while(From && (Body[From - 1] == ' ' || Body[From - 1] == '\t')) --From;
				Splices.emplace_back(Begin + From, Begin + Break);
			}
			Break = From ? Body.find_last_of("\r\n", From - 1) : std::string_view::npos;
		}
		std::string Text;
		size_t Read = Begin;
		for(size_t Idx = Splices.size(); Idx--;) {
			Text.append(Output, Read, Splices[Idx].first - Read);
			Read = Splices[Idx].second;
		}
		Text.append(Output, Read, End - Read);
		// 行継続の記法を除いた本文の返戻
		return Text;
	};
	// 生の本文を持たず，裸のバックスラッシュを読めない為に論理行の全体を保護するディレクティブの中か（中のコメントは保護する原文の一部とし，次の行へ分けない，整形仕様 5.4）
	const auto IsUnreadableDirective = [&] -> bool {
		// 論理行の始まりを保護する位置として控えた事の返戻
		return IsInDirective && RawFrom == std::string::npos && !Prepared.UnreadableOffsets.empty() &&
		Prepared.UnreadableOffsets.back() == DirectiveInputStart;
	};
	// ディレクティブの中のコメントの，パーサーが読める形への調整（解析する引数の中と後の物はコメントのノードとして読ませる）
	const auto EndDirective = [&] -> void {
		// ディレクティブ状態の解除
		IsInDirective = false;
		// 代替トークンの綴りは，パーサーへ `#` で渡して原文へ戻す（整形仕様 2.1，5.2）
		if(DirectiveTokens > 1 && DirectiveMark.size() > 1) {
			Prepared.Restorations.push_back(
				{static_cast<uint32_t>(DirectiveStart), static_cast<uint32_t>(DirectiveStart + 1), std::string(DirectiveMark), false}
			);
		}
		// 最後のトークンの後の独立コメントは，ディレクティブの論理行を終えた後の独立した行へ分けてパーサーへ渡す（整形仕様 8.1.1，編集は後ろから前へ記録）
		struct FollowingComment {
			std::string Text; // 行継続の記法を除いた本文
			size_t InputStart;
			size_t InputEnd; // 準備前の範囲
		};
		std::vector<FollowingComment> Following;
		std::vector<std::pair<size_t, size_t>> Splices;
		while(!Comments.empty() && std::get<2>(Comments.back()) && std::get<0>(Comments.back()) >= LastToken) {
			const size_t Begin = std::get<0>(Comments.back()), End = std::get<1>(Comments.back());
			RecordPreparationEdit(End, Output.size(), 0, Prepared.Edits);
			Following.push_back({JoinedBodyOf(Begin, End, Splices), std::get<4>(Comments.back()), std::get<5>(Comments.back())});
			for(const std::pair<size_t, size_t> &Splice : Splices) RecordPreparationEdit(Splice.first, Splice.second, 0, Prepared.Edits);
			RecordPreparationEdit(Begin, Begin, 1, Prepared.Edits);
			Output.resize(Begin);
			Comments.pop_back();
			IsChanged = true;
		}
		// 原文順の退避範囲と，既存の退避コメント・復元の範囲の境界
		std::vector<std::pair<size_t, size_t>> Removed;
		const size_t EscapedEnd = Prepared.Escaped.size(), RestoredEnd = Prepared.Restorations.size();
		size_t Delta = 0, LastEnd = LastToken, TailStart = std::string::npos; // 除いた幅の和 // 除いた後の最後のトークンの終わり // 除いた後の最初の行末のコメントの始まり
		for(const std::tuple<size_t, size_t, bool, bool, size_t, size_t> &Comment : Comments) {
			const size_t Begin = std::get<0>(Comment), End = std::get<1>(Comment);
			const bool IsStandalone = std::get<2>(Comment), IsTrailing = End > LastToken && !IsStandalone;
			if(!IsStandalone && Begin >= DirectiveNameEnd && Begin < RawFrom) {
				if(std::get<3>(Comment)) { // 第４要素は復元対象の行境界の有無
					// 翻訳段階３の空白として解析し，本文はコメントの経路へ戻す
					Prepared.Restorations.push_back(
						{static_cast<uint32_t>(Begin - Delta), static_cast<uint32_t>(End - Delta), JoinedBodyOf(Begin, End, Splices), false}
					);
					for(size_t At = Begin; At < End; ++At) if(IsLineBreak(Output[At])) Output[At] = ' ';
					IsChanged = true;
				}
			} else {
				// １空白に置き換えるか行末から除くコメントのテキストと，累積差を引いた位置の記録
				Prepared.Escaped.push_back(
					{
						static_cast<uint32_t>(IsTrailing ? LastEnd : Begin - Delta), // 行末の物は，最後のトークンの後に属する
						JoinedBodyOf(Begin, End, Splices),
						IsStandalone ? CommentKind::OwnLine : IsTrailing ? CommentKind::Trailing : CommentKind::Inline,
						std::pair<uint32_t, uint32_t>{static_cast<uint32_t>(std::get<4>(Comment)), static_cast<uint32_t>(std::get<5>(Comment))} // 第５・第６要素は行境界の始端と終端
					}
				);
				if(IsTrailing) {
					Prepared.Escaped.back().LeadingTabCount = TextEdit::SeparatorBefore(Output, Rules, static_cast<uint32_t>(Begin)).second;
					TailStart = std::min(TailStart, Begin - Delta);
				} else {
					Removed.emplace_back(Begin, End);
					LastEnd -= End - Begin - 1;
					Delta += End - Begin - 1;
				}
				IsChanged = true;
			}
		}
		// 退避順は後ろから前へ
		std::reverse(Prepared.Escaped.begin() + EscapedEnd, Prepared.Escaped.end());
		// 残す断片を前へ詰め，末尾を１度だけ移動（前後のディレクティブの編集と同じ組に纏まる様に，対応位置も前から後ろへ記録する）
		if(!Removed.empty()) {
			size_t Read = Removed.front().first, Write = Read;
			for(const std::pair<size_t, size_t> &Range : Removed) {
				const size_t Len = Range.first - Read;
				std::memmove(Output.data() + Write, Output.data() + Read, Len);
				Write += Len;
				RecordPreparationEdit(Write, Write + Range.second - Range.first, 1, Prepared.Edits);
				Output[Write++] = ' ';
				Read = Range.second;
			}
			const size_t Len = Output.size() - Read;
			std::memmove(Output.data() + Write, Output.data() + Read, Len);
			Output.resize(Write + Len);
		}
		Comments.clear();
		// 行末のコメントと水平空白の，１つの編集での除去（本体が空白で終わるディレクティブは tree-sitter-c が次の行を本体へ取り込む為，畳んだ跡とコメントの跡を詰める）
		// 水平空白しか無い時の `npos` の折返で出力の全体を捨てない様に，見付かった時だけ詰める
		if(const size_t Last = Output.find_last_not_of(" \t", TailStart - 1); Last != std::string::npos && Last + 1 < Output.size()) {
			RecordPreparationEdit(Last + 1, Output.size(), 0, Prepared.Edits);
			Output.resize(Last + 1);
			IsChanged = true;
			// 詰めて行末に立つバックスラッシュは，原文に無い行継続としてパーサーが次の行を本体へ取り込む為，解析用のマーカーへ置き換える（ディレクティブは裸のバックスラッシュとして原文の儘保護する）
			if(Output.back() == '\\' && !Prepared.Marker && !IsUnmarkable && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) {
				IsUnmarkable = true;
			}
			if(Output.back() == '\\' && Prepared.Marker) Output.back() = static_cast<char>(Prepared.Marker);
		}
		// 生の本文と条件の終端の語に続く列では，次の字と対に為らない末尾の斜線を解析用のマーカーへ置き換える
		const size_t BodyEnd = DirectiveEdge == SplitCondReader::Edge::Close ? LastEnd : Output.size();
		if((LastToken > RawFrom || DirectiveEdge == SplitCondReader::Edge::Close) && BodyEnd && Output[BodyEnd - 1] == '/') {
			if(!Prepared.Marker && !IsUnmarkable && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
			if(Prepared.Marker) {
				const uint32_t End = static_cast<uint32_t>(BodyEnd);
				Prepared.Restorations.push_back({End - 1, End, "/", false});
				Output[End - 1] = static_cast<char>(Prepared.Marker);
				IsChanged = true;
			}
		}
		// コメントを退避する前の論理トークンから，ディレクティブ名・本文の無いディレクティブを確定する
		if(DirectiveTokens == 1) {
			// パーサーが `ERROR` へ纏める裸の `#` を，１つのディレクティブとして読めるトークンへ可逆に置き換える
			const size_t Start = LastToken - 1;
			const std::string_view Placeholder = Rules.NullDirectivePlaceholder;
			RecordPreparationEdit(Start, Start + 1, Placeholder.size(), Prepared.Edits);
			Output.replace(Start, 1, Placeholder);
			// 後ろに残すコメントの復元の範囲の，置換で伸びた幅の移動
			for(size_t Idx = RestoredEnd; Idx < Prepared.Restorations.size(); ++Idx) {
				Prepared.Restorations[Idx].Start += static_cast<uint32_t>(Placeholder.size() - 1);
				Prepared.Restorations[Idx].End += static_cast<uint32_t>(Placeholder.size() - 1);
			}
			// 復元の範囲は位置の順に並べる
			Prepared.Restorations.insert(
				Prepared.Restorations.begin() + static_cast<std::ptrdiff_t>(RestoredEnd),
				{static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Placeholder.size()), std::string(DirectiveMark), false}
			);
			IsChanged = true;
		}
		// 最後の行コメントは本文の終わり迄を占める為，長さを変える編集を全て終えた終わりから復元の範囲を定める
		if(DirectiveLineComment) {
			const uint32_t End = static_cast<uint32_t>(Output.size());
			DirectiveLineComment->Start = End - (DirectiveLineComment->End - DirectiveLineComment->Start);
			DirectiveLineComment->End = End;
			Prepared.Restorations.push_back(std::move(*DirectiveLineComment));
			DirectiveLineComment.reset();
		}
		if(DirectiveTokens == 1 && Pos == Size && Following.empty()) {
			// ソース末尾でも空のディレクティブの論理行終端をパーサーへ伝える
			RecordPreparationEdit(Output.size(), Output.size(), 1, Prepared.Edits);
			Output += '\n';
		}
		if(Plan) {
			using Edge = SplitCondReader::Edge;
			const bool IsStart = DirectiveEdge == Edge::Open || DirectiveEdge == Edge::None;
			const size_t Group = IsStart || Conds.Opened.empty() ? DirectiveInputStart : Conds.Opened.back().InputStart;
			const char Before = Conds.TokenEnd ? Output[Conds.TokenEnd - 1] : '\0';
			// 並びの開き又は区切に接する境界だけを試し，所属は本文の木で確定する
			const bool IsNested = !Conds.Opened.empty() && Plan->Selected.contains(Conds.Opened.back().InputStart);
			if(
				!Plan->IsRetry && IsStart && (std::string_view("(<{:").contains(Before) || Conds.IsAtComma(Output)) &&
				(IsNested || DirectiveEdge == Edge::Open && !Plan->Independent.contains(Group))
			) Plan->Selected.insert(Group);
			Plan->Lines.emplace(DirectiveStart, ListPlan::Line{Group, DirectiveEdge, false});
		}
		Conds.ReadEdge(Output, DirectiveEdge, DirectiveStart, DirectiveInputStart, Pos);
		// コメント・リテラル内の改行では終えなかった見出の範囲の共有
		Prepared.DirectiveLines.emplace_back(static_cast<uint32_t>(DirectiveStart), static_cast<uint32_t>(Output.size()));
		// 論理行の後へ分けた独立コメントの追加（始まりの改行は上で記録済）
		for(size_t Idx = Following.size(); Idx--;) {
			const FollowingComment &Comment = Following[Idx];
			Output += '\n';
			if(HasLinkage) {
				SourceComments.push_back(
					{static_cast<uint32_t>(Output.size()), static_cast<uint32_t>(Comment.InputStart), static_cast<uint32_t>(Comment.InputEnd)}
				);
			}
			Output += Comment.Text;
		}
		// 終了
		return;
	};
	// 論理トークン単位の原文走査
	while(true) {
		SkipSplices(Output);
		if(Pos >= Size) break;
		// 現在の論理字の取得
		const unsigned char Char = Src[Pos];
		// 行継続を飛ばした後に残る裸のバックスラッシュは，後のトークンが次の行へ移ると行末に立ち，原文に無い行継続に為る
		// 位置を控え，外側の構文単位を保護する工程へ渡す
		// 識別子やリテラルへ書けるユニバーサル文字名 (`\u00E9` / `\U0001F600`) は字が続く為に行末へ立たず，除く
		// ディレクティブは１論理行の儘折らない為，後に同じ行のトークンが続く物は行末に立たない（後が空白とコメントだけの物はコメントを分離すると行末に立つ）
		// 何れかの読みが行継続と読む物は裸のバックスラッシュでなく，読みが分かれる行継続として下で其の行と続き得る行を保護する
		// 此の読取規則が読む継続記法の綴り（三連字は翻訳段階１でバックスラッシュに為る）は，何れもバックスラッシュとして扱う
		const std::span<const std::string_view>::iterator Mark = std::ranges::find_if(
			LineSplices,
			[&Src, Pos, CanReadSplitMarks](const std::string_view Splice) -> bool {
				// 位置に在り，此の読取規則が読む綴りかの返戻
				return (Splice.size() == 1 || CanReadSplitMarks) && !Src.compare(Pos, Splice.size(), Splice);
			}
		);
		const size_t MarkEnd = Mark == LineSplices.end() ? Pos : Pos + Mark->size();
		bool IsSplit = false;
		if(
			MarkEnd > Pos && (MarkEnd >= Size || Src[MarkEnd] != 'u' && Src[MarkEnd] != 'U') &&
			(!IsInDirective || HasLineEndAfter(MarkEnd)) && FindAnySplice(Pos, IsSplit) == std::string::npos
		) Prepared.UnreadableOffsets.push_back(static_cast<uint32_t>(IsInDirective ? DirectiveInputStart : Pos));
		if(IsLineBreak(Char)) {
			// 論理行終端の確定
			if(IsInDirective) EndDirective();
			const size_t End = Pos + 1 + static_cast<size_t>(Char == '\r' && Pos + 1 < Size && Src[Pos + 1] == '\n');
			RecordPreparationEdit(Output.size(), Output.size() + End - Pos, 1, Prepared.Edits);
			Output += '\n';
			IsChanged = IsChanged || Char != '\n';
			Pos = End;
			IsLineHead = true;
			LineHead = std::string::npos;
			continue;
		}
		if(Char == ' ' || Char == '\t' || Char == '\f' || Char == '\v' || Char == '\r') {
			// 同じ論理行の水平空白を１つの連続領域として複写
			const size_t End = SkipHorizontal(Pos + 1);
			Output.append(Src, Pos, End - Pos);
			Pos = End;
			continue;
		}
		// トークン種別判定の準備
		const bool IsAtLineHead = IsLineHead;
		IsLineHead = false;
		// 此の読取規則が継続と読まない行末の読みが分かれる行継続も，次の行を繋ぐ読みで意味を変えない様に，論理行（同じ論理行にトークンが無ければ継続記法）から保護する
		// ブロックコメントの開始記号を繋ぐ物は，其の記号から保護した為に除く
		IsSplit = false;
		if(const size_t After = Pos < SplicedOpenerEnd ? std::string::npos : FindAnySplice(Pos, IsSplit); IsSplit) {
			ProtectContinuedLines(LineHead == std::string::npos ? Pos : LineHead, After);
		}
		// コメント・数値・代替トークンの開始候補の次の論理字位置取得
		const size_t Second = Char == '/' || Char == '.' || Char == '%' ? NextLogical(Pos + 1) : Size;
		// 此の読取規則が継続と読まない２字以上の継続記法（三連字）で繋いだ開始記号は，其れを継続と読む読みでだけブロックコメントを始める為，此の記号から其の読みの閉じの行迄と続き得る行を保護する（整形仕様 5.4）
		// 此の読取規則の読みの範囲は，パーサーのエラーとして同じ保護へ加わる
		if(Char == '/' && (Second >= Size || Src[Second] != '*')) {
			size_t Opener = Second;
			for(size_t Len = ReadAnySpliceLen(Opener); Len; Len = ReadAnySpliceLen(Opener)) Opener += Len;
			if(Opener < Size && Src[Opener] == '*') {
				ProtectCommentThrough(Pos, FindSplitSplice(Pos + 1, Opener), FindAnyClose(Opener + 1));
				SplicedOpenerEnd = Opener;
			}
		}
		// ブロックコメントの抽出
		if(Second < Size && Src[Second] == '*' && Char == '/') {
			// ブロックコメントの出力開始位置と原文の開始位置，開始記号を三連字の行継続で繋いだ位置（無ければ `npos`）の記録
			const size_t CommentStart = Output.size(), Start = Pos, OpenerBreak = FindSplitSplice(Pos + 1, Second);
			size_t CloserBreak = std::string::npos; // 閉じの記号を三連字の行継続で繋ぐ候補の最初の位置（無ければ `npos`）
			bool IsClosedBySplice = false; // 此の読取規則が三連字の行継続を読んで閉じたか
			if(Second != Pos + 1) {
				RecordPreparationEdit(Output.size() + 1, Output.size() + Second - Pos, 0, Prepared.Edits);
				IsChanged = true;
			}
			Output += Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
			Pos = Second + 1;
			// コメント閉鎖状態の初期化
			bool IsClosed = false, HasLineBreak = false;
			// ブロックコメント終端迄の逐語複写
			while(Pos < Size && !IsClosed) {
				// 本文は逐語コピーし，閉記号の間だけ行継続を読む
				if(Src[Pos] == '*') {
					// 何れかの読みで閉じの記号を成す三連字の行継続の位置
					if(CloserBreak == std::string::npos) {
						size_t Probe = Pos + 1;
						for(size_t Len = ReadAnySpliceLen(Probe); Len; Len = ReadAnySpliceLen(Probe)) Probe += Len;
						if(Probe < Size && Src[Probe] == '/') CloserBreak = FindSplitSplice(Pos + 1, Probe);
					}
					size_t Slash = Pos + 1;
					for(size_t Len = ReadSpliceLen(Slash); Len; Len = ReadSpliceLen(Slash)) Slash += Len;
					if(Slash < Size && Src[Slash] == '/') {
						IsClosedBySplice = FindSplitSplice(Pos + 1, Slash) != std::string::npos;
						if(Slash != Pos + 1) {
							RecordPreparationEdit(Output.size() + 1, Output.size() + Slash - Pos, 0, Prepared.Edits);
							IsChanged = true;
						}
						Output += Core::CommentRepository::GetCloserOf(CommentNotation::Block);
						Pos = Slash + 1;
						IsClosed = true;
						continue;
					}
				}
				HasLineBreak = HasLineBreak || IsLineBreak(Src[Pos]);
				Output += Src[Pos++];
			}
			// 開始又は閉じの記号を三連字の行継続で繋いだコメントは，三連字を読まない読みの閉じ迄を保護する（整形仕様 5.4）
			if(const size_t Break = std::min(OpenerBreak, CloserBreak); Break != std::string::npos) {
				ProtectCommentThrough(Start, Break, IsClosedBySplice ? std::max(Pos, FindPlainClose(Pos)) : Pos);
			}
			// 原文でのブロックコメントの範囲と行頭の該当の記録（行頭の判定が直前のコメントから継いだ該当を引く）
			if(IsClosed) {
				SrcComments.emplace_back(Start, Pos, IsCommentLineHead(Start));
				if(HasLinkage && !IsInDirective) {
					SourceComments.push_back({static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos)});
				}
			}
			// ディレクティブ内で閉じたコメント範囲の記録
			if(IsInDirective && IsClosed) {
				Comments.emplace_back(
					CommentStart,
					Output.size(),
					IsCommentLineHead(Start) && IsCommentLineEnd(Pos) && !IsUnreadableDirective(),
					HasLineBreak,
					Start,
					Pos
				);
			}
			// 行頭コメント後の # のディレクティブ開始扱と，改行を含むコメントの後の論理行の頭の解除
			IsLineHead = (IsAtLineHead || HasLineBreak) && !IsInDirective;
			if(HasLineBreak && !IsInDirective) LineHead = std::string::npos;
			continue;
		}
		// 行コメント開始の検出
		if(Second < Size && Src[Second] == '/' && Char == '/') {
			// ディレクティブの継続行の行頭の行コメントは論理行の最後の独立コメントの為，ディレクティブを終えて次の行へ分ける（整形仕様 8.1.1）
			if(IsInDirective && IsCommentLineHead(Pos) && !IsUnreadableDirective()) {
				// 補う改行は，論理行の終わりで除くコメントと空白の後に在る
				RecordPreparationEdit(Output.size(), Output.size(), 1, Prepared.Edits);
				EndDirective();
				Output += '\n';
				IsChanged = true;
			}
			const size_t CommentStart = Output.size(), Start = Pos;
			// 行コメント：行継続の除去と次の行の本文への結合
			if(Second != Pos + 1) IsChanged = true;
			RecordPreparationEdit(Output.size() + 1, Output.size() + Second - Pos, 0, Prepared.Edits);
			std::string Comment(LineOpen);
			Pos = Second + 1;
			PendingCommentBytes = Comment.size();
			IsInLineComment = true;
			for(SkipSplices(Comment); Pos < Size && Src[Pos] != '\n' && Src[Pos] != '\r'; SkipSplices(Comment)) {
				if(const size_t End = std::min(Src.find_first_of("\\\r\n", Pos), Size); End == Pos) Comment += Src[Pos++];
				else {
					Comment.append(Src, Pos, End - Pos);
					Pos = End;
				}
				PendingCommentBytes = Comment.size();
			}
			IsInLineComment = false;
			PendingCommentBytes = 0;
			if(HasLinkage && !IsInDirective) {
				SourceComments.push_back({static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos)});
			}
			// 此の読取規則の行継続は上の走査で読み，原文の行末に残る読みが分かれる継続記法は，次の行をコメントへ繋ぐかが対象のバージョン・処理系で分かれる為，コメントと其れに続き得る行を保護する（整形仕様 5.4）
			const bool IsSplitLine = EndsWithSplice(std::string_view(Src).substr(Second + 1, Pos - Second - 1), true);
			if(IsSplitLine) ProtectContinuedLines(Start, Pos);
			// 開始記号を三連字の行継続で繋いだ行コメントも，三連字を読まない読みではコメントでない為，其の終わりの行迄を保護する（整形仕様 5.4）
			else if(const size_t Break = FindSplitSplice(Start + 1, Second); Break != std::string::npos) {
				ProtectCommentThrough(Start, Break, Pos);
			}
			// ディレクティブの終端で除く水平空白は，コメントの復元にも含めない
			const size_t CommentEnd = Comment.find_last_not_of(" \t") + 1;
			// 論理行の本文の末尾の継続記法は改行を継がない本文の字だが，行コメントの儘で改行を置くと次の行を繋ぐ（上で保護した物を除く）
			const size_t Splice = IsSplitLine ? 0 : GetEndingSpliceWidth(std::string_view(Comment).substr(0, CommentEnd), LineSplices);
			// ディレクティブの生の本文の後の行コメントも，本文の中のブロックコメントと同じく退避する
			if(IsInDirective && CommentStart >= RawFrom) {
				Output += Comment;
				Comments.emplace_back(CommentStart, CommentStart + CommentEnd, false, false, Start, Pos);
				continue;
			}
			if(Splice && IsInDirective && Comment.find(BlockClose, LineOpen.size()) == std::string::npos) {
				// ディレクティブの行末の物は，同じ種別の囲形式でパーサーへ渡し，後はブロックコメントとして扱う（整形仕様 8.5.2）
				// 開きは，ドキュメント（`///`, `//!`）では対応する記号（`/**`, `/*!`），其の他では記号と半角スペース
				const char Mark = Comment[LineOpen.size()];
				const bool IsDoc = Mark == '!' || Mark == '/' && Comment[LineOpen.size() + 1] != '/';
				const std::string Opener = std::string(BlockOpen) + (!IsDoc ? ' ' : Mark == '!' ? '!' : '*');
				const size_t Body = IsDoc ? Opener.size() : Comment.find_first_not_of(" \t", LineOpen.size());
				const std::string Closer = ' ' + std::string(BlockClose);
				RecordPreparationEdit(CommentStart + CommentEnd, CommentStart + Comment.size(), Closer.size(), Prepared.Edits);
				RecordPreparationEdit(CommentStart, CommentStart + Body, Opener.size(), Prepared.Edits);
				Output.append(Opener).append(Comment, Body, CommentEnd - Body).append(Closer);
				Comments.emplace_back(CommentStart, Output.size(), false, false, Start, Pos);
				IsChanged = true;
				continue;
			}
			if(IsInDirective && Splice) {
				// 囲形式の閉じを本文に含む物は，本文の後に置いた行継続で論理行を閉じる
				DirectiveLineComment = LexemeRestoration{
					static_cast<uint32_t>(Output.size()),
					static_cast<uint32_t>(Output.size() + CommentEnd),
					Comment.substr(0, CommentEnd) + "\\\n",
					false
				};
			}
			// パーサーは本文の最後のバックスラッシュを行継続の始まりと読む
			if(Splice == 1) {
				if(!Prepared.Marker && !IsUnmarkable && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
				if(Prepared.Marker) {
					// コメント全体の復元は既存の経路へ渡し，後続のコードを再びコメントへ取り込ませない
					if(!IsInDirective) {
						Prepared.Restorations.push_back(
							{static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(CommentStart + Comment.size()), Comment, false}
						);
					}
					Comment[CommentEnd - 1] = static_cast<char>(Prepared.Marker);
					IsChanged = true;
				}
			}
			Output += Comment;
			continue;
		}
		// 通常トークンの出力開始位置記録
		const size_t TokenStart = Output.size(), TokenInputStart = Pos;
		if(LineHead == std::string::npos) LineHead = Pos;
		// 論理行の先頭の `#` と，其の代替トークン `%:` で，プリプロセッサーディレクティブの状態を初期化
		if(const bool IsDigraph = Second < Size && Char == '%' && Src[Second] == ':'; IsAtLineHead && (Char == '#' || IsDigraph)) {
			IsInDirective = true;
			DirectiveMark = IsDigraph ? "%:" : "#";
			DirectiveStart = TokenStart;
			DirectiveInputStart = Pos;
			DirectiveNameEnd = ParamDepth = 0;
			IsHeaderName = IsDefine = IsInParams = false;
			RawFrom = std::string::npos;
			DirectiveEdge = SplitCondReader::Edge::None;
			const size_t End = IsDigraph ? Second + 1 : Pos + 1;
			RecordPreparationEdit(TokenStart, TokenStart + End - Pos, 1, Prepared.Edits);
			Output += '#';
			Pos = End;
			IsChanged = IsChanged || IsDigraph;
			DirectiveTokens = 1;
			LastToken = Output.size();
			continue;
		}
		// 引用形式に応じたリテラル又はヘッダー名の処理
		if(Char == '"' || Char == '\'' || IsHeaderName && Char == '<') {
			// リテラルとヘッダー名からの行継続除去と未終端時の行末打切
			const unsigned char Close = Char == '<' ? '>' : Char;
			const size_t Start = Pos;
			Output += Char;
			++Pos;
			// 通常の引用とヘッダー名も，同じ物理行の境界で終える
			for(SkipSplices(Output); Pos < Size && !IsLineBreak(Src[Pos]); SkipSplices(Output)) {
				const unsigned char Inner = Src[Pos++];
				Output += Inner;
				if(Inner == Close) break;
				if(Inner != '\\' || Close == '>') continue;
				SkipSplices(Output);
				if(Pos < Size && !IsLineBreak(Src[Pos])) Output += Src[Pos++];
			}
			// 行末で閉じずに読みが分かれる継続記法で終わる引用も，次の行を繋ぐ読みで意味を変えない様に引用から保護する
			if(Pos < Size && IsLineBreak(Src[Pos]) && EndsWithSplice(std::string_view(Src).substr(Start, Pos - Start), true)) {
				ProtectContinuedLines(Start, Pos);
			}
			// ディレクティブ内リテラルに含まれるコメントマーカーの無効化
			if(IsInDirective) MaskOpeners(TokenStart);
		} else if(IsWordChar(Char)) {
			const size_t InputStart = Pos;
			// 識別子トークンの収集
			for(SkipSplices(Output); Pos < Size && IsWordChar(Src[Pos]); SkipSplices(Output)) {
				const size_t Begin = Pos++;
				while(Pos < Size && IsWordChar(Src[Pos])) ++Pos;
				Output.append(Src, Begin, Pos - Begin);
			}
			const std::string_view Identifier(Output.data() + TokenStart, Output.size() - TokenStart);
			// 行継続を読んだトークンで，後の連結指定のコメント範囲の収集を始める
			HasLinkage = HasLinkage || !IsInDirective && Identifier == Rules.LinkageHead;
			// 生文字列 (`R"delim(…)delim"`)：翻訳段階２が取り消される為，中身の逐語複写
			if(
				const bool IsRawPrefix = std::ranges::find(Rules.RawStrPrefixes, Identifier) != Rules.RawStrPrefixes.end();
				IsRawPrefix && Pos < Size && Src[Pos] == '"'
			) if(
				const size_t DelimiterLen = std::string_view(Src).substr(Pos + 1, 17).find_first_of("( )\\\t\v\f\r\n");
				DelimiterLen != std::string_view::npos && Src[Pos + 1 + DelimiterLen] == '('
			) {
				const size_t Open = Pos + 1 + DelimiterLen, End = Src.find(")" + Src.substr(Pos + 1, Open - Pos - 1) + "\"", Open);
				// 生文字列全体の逐語複写
				const size_t Stop = End == std::string::npos ? Size : End + Open - Pos + 1;
				// パーサーの読取形に依らず，入力の正規化へリテラル全体の境界を共有（閉じの区切の無い物は値を成さない入力のエラーの内容で，其の改行も其の言語の行境界とする）
				if(End != std::string::npos) {
					Prepared.VerbatimRanges.emplace_back(static_cast<uint32_t>(InputStart), static_cast<uint32_t>(Stop));
				}
				if(!IsInDirective && !Rules.UncertainRawStrPrefixes.empty()) {
					Prepared.UncertainLiterals.emplace_back(static_cast<uint32_t>(TokenStart), static_cast<uint32_t>(Output.size() + Stop - Pos));
				}
				Output.append(Src, Pos, Stop - Pos);
				// 改行を含む生文字列の後のトークンは，ブロックコメントの後と同じく論理行の頭とする
				if(!IsInDirective && Src.find_first_of("\r\n", Pos) < Stop) LineHead = std::string::npos;
				Pos = Stop;
				if(IsInDirective) {
					// 生文字列の終端迄を同じ論理行として読ませ，ディレクティブの開始から原文の儘保護
					const size_t Break = Output.find_first_of("\r\n", TokenStart);
					if(Break != std::string::npos) {
						Prepared.UnreadableOffsets.push_back(static_cast<uint32_t>(DirectiveInputStart));
						if(!Prepared.Marker && !(Prepared.Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
						if(Prepared.Marker) for(size_t At = Break; At < Output.size(); ++At) if(IsLineBreak(Output[At])) Output[At] = Prepared.Marker;
						IsChanged = true;
					}
					MaskOpeners(TokenStart);
				}
			}
			// ディレクティブ名から次の山括弧をヘッダー名として読むかと，引数を解析しないディレクティブの名前の後の生の本文の始まりの決定
			if(IsInDirective && DirectiveTokens == 1) {
				DirectiveNameEnd = Output.size();
				IsHeaderName = std::ranges::find(Rules.HeaderNameDirectives, Identifier) != Rules.HeaderNameDirectives.end();
				IsDefine = Identifier == Rules.DefDirective;
				// 開いた条件の無い枝の切替は，パーサーが引数を解析しないディレクティブと読む
				const bool IsAlternative =
				std::ranges::find(Rules.CondAlternativeDirectives, Identifier) != Rules.CondAlternativeDirectives.end();
				const bool IsStrayAlternative = !CondDepth && IsAlternative;
				if(IsAlternative) DirectiveEdge = SplitCondReader::Edge::Alternative;
				if(!IsDefine && (IsStrayAlternative || std::ranges::find(Rules.ParsedDirectives, Identifier) == Rules.ParsedDirectives.end())) {
					RawFrom = Output.size();
				}
				if(std::ranges::find(Rules.CondDirectives, Identifier) != Rules.CondDirectives.end()) {
					++CondDepth;
					DirectiveEdge = SplitCondReader::Edge::Open;
				} else if(CondDepth && Identifier == Rules.CondEndDirective) {
					--CondDepth;
					DirectiveEdge = SplitCondReader::Edge::Close;
				}
			} else if(IsInDirective && IsDefine && DirectiveTokens == 2) {
				// マクロ名の直後の `(` は仮引数（閉じの後が生の本体），其れ以外はマクロ名の後が生の本体
				IsInParams = Pos < Size && Src[Pos] == '(';
				if(!IsInParams) RawFrom = Output.size();
			}
		} else if(std::isdigit(Char) || Char == '.' && Second < Size && std::isdigit(static_cast<unsigned char>(Src[Second]))) {
			// 数値（前処理数）：桁区切の `'` と指数の符号の包含
			Output += Char;
			++Pos;
			// 前処理数の構成字走査
			for(SkipSplices(Output); Pos < Size; SkipSplices(Output)) {
				const unsigned char Digit = Src[Pos];
				if(Digit == '\'') {
					// 桁区切後の論理字確認
					const size_t After = NextLogical(Pos + 1);
					if(After == Size || !IsWordChar(Src[After])) break;
					RecordPreparationEdit(Output.size() + 1, Output.size() + After - Pos, 0, Prepared.Edits);
					Output += Digit;
					IsChanged = IsChanged || After != Pos + 1;
					Pos = After;
					continue;
				}
				if(!IsWordChar(Digit) && Digit != '.') break;
				Output += Digit;
				++Pos;
				if(Digit != 'e' && Digit != 'E' && Digit != 'p' && Digit != 'P') continue;
				// 指数部の符号収集
				SkipSplices(Output);
				if(Pos < Size && (Src[Pos] == '+' || Src[Pos] == '-')) Output += Src[Pos++];
			}
		} else {
			// 単一記号トークンの複写
			Output += Char;
			++Pos;
			// マクロの仮引数の括弧の対の追跡（閉じの後が生の本体）
			if(IsInParams && Char == '(') ++ParamDepth;
			else if(IsInParams && Char == ')' && !--ParamDepth) {
				IsInParams = false;
				RawFrom = Output.size();
			}
		}
		if(!IsInDirective) {
			Conds.ReadToken(Output, TokenStart, std::string_view(Src).substr(TokenInputStart));
			continue;
		}
		// `#` 後のディレクティブ名と次トークン迄のヘッダー名候補
		if(DirectiveTokens++ > 1) IsHeaderName = false;
		LastToken = Output.size();
	}
	// 末尾の改行が無いディレクティブも確定
	if(IsInDirective) EndDirective();
	if(Plan) {
		for(const size_t Start : Conds.CommaLines) Plan->Lines.at(Start).NeedsComma = true;
		if(!Plan->IsRetry) for(const SplitCondReader::Group &Cond : Conds.Closed) if(Cond.StartsWithComma) {
			Plan->Selected.insert(Cond.InputStart);
		}
	}
	// 文の途中で分かれる条件コンパイルの見出をコメント，最初の枝の後を空白で覆い，全体を保護する（整形仕様 5.2，5.4）
	LiteralRangeList Covered; // 覆った範囲（互いに重ならない）
	for(const SplitCondReader::Group &Cond : Conds.TakeSplit()) {
		if(Plan && Plan->Selected.contains(Cond.InputStart)) continue;
		const auto Cover = [&Output, &IsLineBreak](const size_t Start, const size_t End) -> void {
			// 行の数を変えない空白への置換
			for(size_t At = Start; At < End; ++At) if(!IsLineBreak(Output[At])) Output[At] = ' ';
			// 終了
			return;
		};
		Cover(Cond.Start, Cond.HeadEnd);
		Cover(Cond.RestStart, Cond.End);
		Output.replace(Cond.Start, BlockOpen.size(), BlockOpen);
		Output.replace(Cond.HeadEnd - BlockClose.size(), BlockClose.size(), BlockClose);
		Covered.emplace_back(static_cast<uint32_t>(Cond.Start), static_cast<uint32_t>(Cond.HeadEnd));
		Covered.emplace_back(static_cast<uint32_t>(Cond.RestStart), static_cast<uint32_t>(Cond.End));
		const uint32_t Start = static_cast<uint32_t>(Cond.InputStart);
		Prepared.UnreadableOffsets.push_back(Start);
		Prepared.UnreadableSpans.push_back(
			{Start, static_cast<uint32_t>(Cond.InputEnd), false, false, static_cast<uint32_t>(Cond.InputRestStart)}
		);
		IsChanged = true;
	}
	// 覆った範囲を指す，解析用の本文の記録の除外
	std::ranges::sort(Covered);
	const auto IsCovered = [&Covered](const size_t At) -> bool {
		const LiteralRangeList::const_iterator After = std::ranges::upper_bound(Covered, At, {}, &LiteralRange::first);
		// 直前に始まる範囲に在るかの返戻
		return After != Covered.begin() && At < std::prev(After)->second;
	};
	std::erase_if(
		Prepared.Restorations,
		[&IsCovered](const LexemeRestoration &Entry) -> bool {
			// 覆った範囲の復元かの返戻
			return IsCovered(Entry.Start);
		}
	);
	for(LiteralRangeList *const Ranges : {&Prepared.DirectiveLines, &Prepared.UncertainLiterals}) {
		std::erase_if(
			*Ranges,
			[&IsCovered](const LiteralRange &Range) -> bool {
				// 覆った範囲の行・リテラルかの返戻
				return IsCovered(Range.first);
			}
		);
	}
	// 連結指定保護の適用
	const size_t GuardBatchStart = Prepared.Edits.size();
	const std::optional<bool> IsGuarded =
	MaskLinkageGuards(Rules, Src, Output, SourceComments, Prepared.Marker, Prepared.Escaped, Prepared.Edits, Prepared.Restorations);
	// マーカーを選べず誤読を修復出来ない事の返戻
	if(!IsGuarded || IsUnmarkable) return std::nullopt;
	// 連結指定の置換に含まれる範囲を除き，其の後の範囲を準備後の位置へ移す
	std::unordered_map<size_t, ListPlan::Line> OriginalLines;
	if(Plan && GuardBatchStart < Prepared.Edits.size()) OriginalLines.swap(Plan->Lines);
	for(LiteralRangeList *const Ranges : {&Prepared.DirectiveLines, &Prepared.UncertainLiterals}) {
		size_t EditIdx = Prepared.Edits.size(), Kept = 0;
		int64_t Offset = 0;
		for(LiteralRange Range : *Ranges) {
			while(EditIdx > GuardBatchStart && Prepared.Edits[EditIdx - 1].End < Range.first + 1) {
				const AppliedEdit &Edit = Prepared.Edits[--EditIdx];
				Offset += static_cast<int64_t>(Edit.NewEnd) - Edit.End;
			}
			if(EditIdx > GuardBatchStart && Prepared.Edits[EditIdx - 1].Start < Range.second) continue;
			if(!OriginalLines.empty() && Ranges == &Prepared.DirectiveLines) {
				const std::unordered_map<size_t, ListPlan::Line>::const_iterator Found = OriginalLines.find(Range.first);
				if(Found != OriginalLines.end()) Plan->Lines.emplace(Range.first + Offset, Found->second);
			}
			Range.first = static_cast<uint32_t>(Range.first + Offset);
			Range.second = static_cast<uint32_t>(Range.second + Offset);
			(*Ranges)[Kept++] = Range;
		}
		Ranges->resize(Kept);
	}
	// 整理後の原文（変更が無ければ空）の返戻
	return *IsGuarded || IsChanged ? std::move(Output) : std::string();
}

/**
 * 値の補間又は，補間を持ち得る引用文字列の終端を読む関数
 * パーサーのスキャナーと同じく，補間の中の引用符は外側の文字列を閉じず，補間の中の文字列は行を跨がない
 * コメントの本文を読み飛ばし，`url` の本文の斜線をコメントと読まない
 * 補間は文の区切を持たない為，文字列の中の補間が其れに達すれば閉じを欠くと読む
 * 読む長さ B と `url` の開始記号長 H に対し平均 O(BH)
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 補間の開始位置又は開きの引用符の位置
 * @param Unclosed 同じテキストの，閉じを欠くと分かった波括弧の後の位置の集合（此の読みで分かった物を加える，`nullptr` なら控えない）
 * @return 閉じの直後の位置（引用文字列又は補間が閉じを欠けば `npos`）
 * @throws std::bad_alloc 閉じ又は波括弧の列のメモリーを確保出来ない場合
 * @throws std::length_error 閉じ又は波括弧の列の要素数上限を超える場合
 */
size_t ParseAdapter::FindValueInterpolationEnd(
	const ReadingRules &Reading,
	const std::string_view Text,
	size_t Pos,
	std::unordered_set<size_t> *const Unclosed
) {
	// 補間とコメントの区切の準備
	const std::string_view Open = Reading.ValueInterpolationOpen;
	const char Close = Reading.ValueInterpolationClose.front();
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	std::string Closers; // 開いて居る文字列・補間・波括弧・`url` の本文の閉じの文字の列（外側から順）
	std::vector<size_t> Braces; // 其の内の補間と波括弧の，開きの後の位置（外側から順）
	do {
		const char Char = Text[Pos], Closer = Closers.empty() ? '\0' : Closers.back();
		const bool IsQuoted = Closer == '"' || Closer == '\'', IsUrl = Closer == ')';
		// 行の中で閉じない文字列と，文字列の中の補間が達した文の区切
		if(IsQuoted && Char == '\n' || Char == ';' && Closer == Close && Closers.front() != Close) break;
		if(Char == Closer) {
			Closers.pop_back();
			if(Closer == Close) Braces.pop_back();
			++Pos;
		} else if(IsUrl && Char == Close) Closers.pop_back(); // 閉じない `url` は外側の補間の閉じの前で終わる
		else if(const bool IsOpen = Text.substr(Pos).starts_with(Open); IsOpen || !IsQuoted && Char == Open.back()) {
			Pos += IsOpen ? Open.size() : 1;
			Closers.push_back(Close);
			Braces.push_back(Pos);
			// 閉じを欠くと分かった波括弧
			if(Unclosed && Unclosed->contains(Pos)) break;
		} else if(IsQuoted || Char == '\\') Pos = std::min(Pos + static_cast<size_t>(Char == '\\') + 1, Text.size());
		else if(!IsUrl && Text.substr(Pos).starts_with(BlockOpen)) {
			const size_t End = Text.find(BlockClose, Pos + BlockOpen.size());
			Pos = End == std::string_view::npos ? Text.size() : End + BlockClose.size();
		} else if(!IsUrl && Text.substr(Pos).starts_with(LineOpen)) Pos = std::min(Text.find('\n', Pos + LineOpen.size()), Text.size());
		else if(!IsUrl && IsUrlFunction(Reading, Text, Pos)) {
			Closers.push_back(')');
			Pos += Reading.UrlFunctionHead.size();
		} else {
			if(Char == '"' || Char == '\'') Closers.push_back(Char);
			++Pos;
		}
	} while(!Closers.empty() && Pos < Text.size());
	// 閉じの後の位置の返戻
	if(Closers.empty()) return Pos;
	if(Unclosed) Unclosed->insert(Braces.begin(), Braces.end());
	// 閉じを欠く事の返戻
	return std::string_view::npos;
}

/**
 * 引用符の無い値を取り得る関数の名前と開括弧の判定関数
 * 開始記号長 H に対し O(H)
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 開始記号の候補の位置
 * @return 名前の途中でない位置から始まる，大小文字を問わない開始記号なら `true`
 */
bool ParseAdapter::IsUrlFunction(const ReadingRules &Reading, const std::string_view Text, const size_t Pos) {
	const std::string_view Head = Reading.UrlFunctionHead;
	// 開始記号の有無の返戻
	return !Head.empty() && Pos < Text.size() && (static_cast<unsigned char>(Text[Pos]) | 0X20) == Head.front() && // ASCII の大小を区別しない照合
	Pos + Head.size() <= Text.size() && !(Pos && (IsIdentifierChar(Text[Pos - 1]) || Text[Pos - 1] == '-')) && std::equal(
		Text.begin() + Pos + 1,
		Text.begin() + Pos + Head.size(),
		Head.begin() + 1,
		[](const unsigned char Byte, const char Expected) -> bool {
			// 名前の大小文字を問わない一致の返戻
			return std::tolower(Byte) == Expected;
		}
	);
}

/**
 * 引用符の無い値の関数の本文の終端の取得関数
 * エスケープ・補間の内部の閉括弧と，本文の斜線を外側の境界と読まない
 * 本文長 B と固定の開始記号長 H に対し O(B + H)
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 開始記号の候補の位置
 * @return 閉じの後の位置又は文字列の始まり（関数の開始記号が無い場合と本文の無い入力末尾では無い）
 */
std::optional<size_t> ParseAdapter::FindUnquotedUrlEnd(
	const ReadingRules &Reading,
	const std::string_view Text,
	const size_t Pos
) {
	// 引用符の無い値の開始記号でない位置の返戻
	if(!IsUrlFunction(Reading, Text, Pos)) return std::nullopt;
	size_t End = Text.find_first_not_of(AsciiWhitespace, Pos + Reading.UrlFunctionHead.size());
	// 引用符の無い本文を持たない関数の返戻
	if(End == std::string_view::npos) return std::nullopt;
	while(End < Text.size() && Text[End] != ')') {
		// エスケープして居ない引用符から文字列の読取へ戻す
		if(Text[End] == '"' || Text[End] == '\'') return End;
		if(!Reading.ValueInterpolationOpen.empty() && Text.substr(End).starts_with(Reading.ValueInterpolationOpen)) {
			const size_t Next = FindValueInterpolationEnd(Reading, Text, End);
			End = std::min(Next, Text.size());
		} else End = std::min(End + static_cast<size_t>(Text[End] == '\\') + 1, Text.size());
	}
	// 保護する本文の終端の返戻
	return End + (End < Text.size());
}

/**
 * テンプレートのタグを其の処理系が変換したプログラムの文境界へ対応付ける関数（整形仕様 3.1，5.2）
 * 地の文と其の両側の区切を１つの解析用の語へ，タグの終わりを文の区切へ置き換え，投影が本来の本文と境界の種別へ戻す
 * 標準ライブラリーの読みの何れかで読める入力は其の読みで，何れでも読めず Action View の読みで読める入力は其の読みで，何れでも読めない入力は標準ライブラリーの全ての読みで区切を決める
 * 出力の文の無い地の文の境界は，置く語で構文が分かれる場合（`case` と `when` の間等）だけ前のタグの文の区切で表し，構文のエラーの始まりを内容に持つタグは逐語として保護する
 * コメントタグは地の文の境界を其の前後へ分け，コメントの記録へ退避する（整形仕様 4.2.3，8.6）
 * 互いに独立したエラーの領域は１回の組立で扱い，組立の回数は，前の領域の保護が次の領域を変える連なりの長さで決まる
 * 入力長 L，タグの数 T，１回の試行解析の費用 Q，空のコメントタグを残す判定の繰返の回数 I と組立の回数 R に対し O(I(L + T) + R(L + T log L + Q))
 * @param Profile 対象の文法
 * @param Src 原文
 * @param HasDataBoundary 入力で確定したデータ境界を末尾に持つ原文か（境界を含むタグは終了の区切を持たない）
 * @param Escaped 退避したコメントタグの格納先（位置は準備した本文の位置）
 * @param Batches 準備前へ戻す位置の対応の格納先
 * @param Restorations 本来の本文と種類の格納先
 * @param UnreadableOffsets 何れの読みでも読めない入力で，構文のエラーの始まりを内容に持ち，逐語として保護したタグの原文の位置の格納先
 * @param DataStart 変換したプログラムの行の全体を占めるデータのマーカーの直後の，原文の位置の格納先（在れば位置だけを求め，本文を準備しない）
 * @return 準備した本文（逐語としたタグを除いても構文の分かれる入力は無く，素の Ruby として読まずに見送る）
 * @throws FormatLimitExceeded 試行解析が上限を超える場合
 * @throws std::bad_alloc 本文又は作業列を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<std::string> ParseAdapter::PrepareTemplateSrc(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary,
	std::vector<EscapedComment> &Escaped,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations,
	std::vector<uint32_t> &UnreadableOffsets,
	size_t *const DataStart
) {
	enum class TagKind : uint8_t {Code, Output, Comment, LineCode}; // タグの種類
	enum class LineTrim : uint8_t {None, TagEnd, TagLine}; // 地の文の改行を除く `trim_mode` の規則
	// １つのタグの区切と内容の範囲
	struct Tag {
		TagKind Kind; // タグの種類
		uint32_t Open; // 開始の区切の始まり
		uint32_t Body; // 内容の始まり
		uint32_t BodyEnd; // 内容の終わり
		uint32_t Close; // 終了の区切の終わり
	};
	// １つの読方
	struct Scanning {
		bool IsTrim = false; // `<%-`，`-%>` を区切とし，其の前の行頭の空白と後の改行を除くか
		bool IsPercent = false; // 行頭の `%` の行をコードとするか
		LineTrim Trim = LineTrim::None; // 終了の区切の後の改行を除く規則（`>` と `<>`）
		bool IsActionView = false; // Action View の変換か
		bool IsTrimmedLine = false; // Action View の変換で，行に独りで置いたコードのタグの前の行頭の空白と後の改行を除くか
	};
	// 読める読みの区切と，各タグの前の地の文が出力の文に為るか
	struct Reading {
		std::vector<Tag> Tags; // コメントタグを含むタグの列
		std::vector<bool> DoesEmit; // コメントタグでないタグの前と最後のタグの後の地の文の各々が出力の文に為るか
		std::vector<bool> IsTrimmedAfter; // 各タグの終了の区切の直後の改行を除くか（変換は除いた改行の位置でプログラムの行を改める）
		std::vector<bool> IsAfterText; // 各コメントタグの前（前のコードのタグの後）の地の文が出力の文に為るか
		std::vector<bool> IsSeparatingComment; // 各コメントタグの変換が置く空の文が，構文木の文の並びの空の文でなく構文木を変えるか（読めない読みではエラーの領域の中の物を含む）
		size_t DataStart = std::string::npos; // 処理系がプログラムを読み終えるデータのマーカーの直後の位置（無ければ `npos`）
		bool IsTagLineTrim = false; // タグで始まる行の終了の区切の後の改行を除く読みか（`<>` と `%<>`）
		Scanning Mode; // 読方
	};
	// 原文
	const std::string_view Text = Src;
	// データ開始マーカー
	const std::string_view Marker = Profile.GetReading().TrailingDataMarker;
	// マーカーの綴りの通常の名前に後のコードを隠させない試行解析
	const auto Parse = [&Profile](std::string Program) -> ParsedTree {
		MaskTrailingDataMarkers(Profile.GetReading(), Program);
		ParsedTree Probe(Profile, std::move(Program));
		// 完了しない試行解析の中止
		if(!Probe.IsParsed()) throw FormatLimitExceeded("template reading probe did not complete", GetTrialFailure(Probe).Val);
		// タグの範囲を変えずに本解析と同じ埋込ドキュメントの終端で読む（整形仕様 5.2）
		unsigned char DocMarker;
		if(std::optional<std::string> Protected = EscapeRubyEmbeddedDoc(Probe, DocMarker); Protected && !Protected->empty()) {
			Probe = ParsedTree(Profile, std::move(*Protected));
			if(!Probe.IsParsed()) throw FormatLimitExceeded("template reading probe did not complete", GetTrialFailure(Probe).Val);
		}
		// 完了した試行解析の返戻
		return Probe;
	};
	// 読方に従うタグの列の取得
	const auto Scan = [HasDataBoundary](const std::string_view Text, const Scanning Mode) -> std::vector<Tag> {
		// 読んだタグの列と行頭の状態
		std::vector<Tag> Tags;
		bool IsLineHead = true;
		for(size_t Pos = 0; Pos < Text.size();) {
			if(Mode.IsPercent && IsLineHead && Text[Pos] == '%') {
				const size_t LineEnd = std::min(Text.find('\n', Pos), Text.size());
				// `%%` で始まる行は地の文の `%` で始まる行
				if(Pos + 1 < Text.size() && Text[Pos + 1] == '%') {
					IsLineHead = false;
					Pos += 2;
					continue;
				}
				Tags.push_back(
					{
						TagKind::LineCode,
						static_cast<uint32_t>(Pos),
						static_cast<uint32_t>(Pos + 1),
						static_cast<uint32_t>(LineEnd),
						static_cast<uint32_t>(LineEnd)
					}
				);
				Pos = LineEnd;
				continue;
			}
			IsLineHead = false;
			if(Text[Pos] == '\n') {
				IsLineHead = true;
				++Pos;
				continue;
			}
			if(!Text.substr(Pos).starts_with("<%")) {
				++Pos;
				continue;
			}
			// 地の文の `<%%` は区切でない
			if(Text.substr(Pos).starts_with("<%%")) {
				Pos += 3;
				continue;
			}
			// 開始の区切の種類の判定
			Tag Found{TagKind::Code, static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 2), 0, 0};
			const char Indicator = Pos + 2 < Text.size() ? Text[Pos + 2] : '\0';
			if(Indicator == '=') {
				Found.Kind = TagKind::Output;
				Found.Body += Mode.IsActionView && Text.substr(Pos).starts_with("<%==") ? 2 : 1;
			} else if(Indicator == '#') {
				Found.Kind = TagKind::Comment;
				++Found.Body;
			} else if(Indicator == '-' && (Mode.IsTrim || Mode.IsActionView)) ++Found.Body;
			// 終了の区切の探索（標準ライブラリーはタグの中の `%%>` を `%>` と読み，Action View は最初の `%>` で閉じる）
			size_t At = Found.Body;
			Found.BodyEnd = Found.Close = 0;
			while(At < Text.size()) {
				if(!Mode.IsActionView && Text.substr(At).starts_with("%%>")) {
					At += 3;
					continue;
				}
				if(Text.substr(At).starts_with("%>")) {
					const bool HasTail =
					At > Found.Body && (Text[At - 1] == '-' && (Mode.IsTrim || Mode.IsActionView) || Text[At - 1] == '=' && Mode.IsActionView);
					Found.BodyEnd = static_cast<uint32_t>(At - HasTail);
					Found.Close = static_cast<uint32_t>(At + 2);
					break;
				}
				++At;
			}
			// 終了の区切の無いタグは，処理系が其の内容を地の文として出す為，タグとしない（データの境界で切った原文では，境界を含むタグを其処で終える）
			if(!Found.Close) {
				if(!HasDataBoundary) break;
				Found.BodyEnd = Found.Close = static_cast<uint32_t>(Text.size());
			}
			Tags.push_back(Found);
			Pos = Found.Close;
		}
		// タグの列の返戻
		return Tags;
	};
	// 行の始まりの位置
	const auto LineStartOf = [](const std::string_view Text, const size_t Pos) -> size_t {
		const size_t Newline = Pos ? Text.rfind('\n', Pos - 1) : std::string_view::npos;
		// 行の始まりの返戻
		return Newline == std::string_view::npos ? 0 : Newline + 1;
	};
	// 空白とタブだけの範囲か
	const auto IsBlank = [](const std::string_view Text, const size_t Begin, const size_t End) -> bool {
		// 空白とタブだけかの返戻
		return Text.substr(Begin, End - Begin).find_first_not_of(" \t") == std::string_view::npos;
	};
	// 処理系の変換が除く地の文の字（標準ライブラリーの `trim_mode` と Action View の `trim` の規則で除く空白・改行）
	const auto CollectRemoved =
	[&](const std::string_view Text, const std::vector<Tag> &Tags, const Scanning Mode) -> std::vector<bool> {
		// 除く字の表と行末の状態
		std::vector<bool> IsRemoved(Text.size());
		bool IsLineTail = true;
		// 前から順に増える位置の行の始まり（走査済の位置迄の最後の行の始まりを引き継ぐ）
		size_t Scanned = 0, ScannedLineStart = 0;
		const auto LineStartAt = [&](const size_t Pos) -> size_t {
			for(; Scanned < Pos; ++Scanned) if(Text[Scanned] == '\n') ScannedLineStart = Scanned + 1;
			// 行の始まりの返戻
			return ScannedLineStart;
		};
		// タグの前後の空白・改行の除去
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			const Tag &Found = Tags[Idx];
			// 終了の区切の直後の改行（CR LF は２字で１つ）の終わり
			const size_t NewlineEnd = Text.substr(Found.Close).starts_with("\r\n") ? Found.Close + 2 : Found.Close + 1;
			const bool HasNewlineAfter = Found.Close < Text.size() && Text[NewlineEnd - 1] == '\n';
			if(Found.Kind == TagKind::LineCode) {
				if(HasNewlineAfter) std::fill(IsRemoved.begin() + Found.Close, IsRemoved.begin() + NewlineEnd, true);
				continue;
			}
			if(Mode.IsActionView) {
				// 行に独りで置いたコード・コメントのタグは，前の行頭の空白と後の空白・改行を地の文としない
				const size_t Prev = Idx ? Tags[Idx - 1].Close : 0, Head = std::max(LineStartAt(Found.Open), Prev);
				const bool HasHead = IsBlank(Text, Head, Found.Open) && (Head > Prev || IsLineTail);
				size_t Tail = Found.Close;
				while(Tail < Text.size() && (Text[Tail] == ' ' || Text[Tail] == '\t')) ++Tail;
				if(Text.substr(Tail).starts_with("\r\n")) ++Tail;
				const bool HasTail = Tail < Text.size() && Text[Tail] == '\n';
				IsLineTail = HasTail;
				if(Mode.IsTrimmedLine && HasHead && HasTail && Found.Kind != TagKind::Output) {
					std::fill(IsRemoved.begin() + Head, IsRemoved.begin() + Found.Open, true);
					std::fill(IsRemoved.begin() + Found.Close, IsRemoved.begin() + Tail + 1, true);
				}
				continue;
			}
			const bool IsTrimClose = Mode.IsTrim && Found.BodyEnd + 2 < Found.Close;
			if(Mode.IsTrim && Found.Body - Found.Open == 3 && Text[Found.Open + 2] == '-') {
				// `%` の無い読みは入力の全体を走査し，行頭に加え前のタグの直後も行の始まりと読む（標準ライブラリーの `ExplicitScanner`）
				const size_t Head =
				Mode.IsPercent || !Idx ? LineStartAt(Found.Open) : std::max(LineStartAt(Found.Open), size_t{Tags[Idx - 1].Close});
				if(IsBlank(Text, Head, Found.Open)) std::fill(IsRemoved.begin() + Head, IsRemoved.begin() + Found.Open, true);
			}
			if(!HasNewlineAfter) continue;
			const size_t Head = LineStartAt(Found.Close - 1);
			const bool IsTagLine = Text.substr(Head).starts_with("<%") && !Text.substr(Head).starts_with("<%%");
			if(IsTrimClose || Mode.Trim == LineTrim::TagEnd || Mode.Trim == LineTrim::TagLine && IsTagLine) {
				std::fill(IsRemoved.begin() + Found.Close, IsRemoved.begin() + NewlineEnd, true);
			}
		}
		// `>`，`<>` の読みは，地の文の `%>` の直後の改行も除く（`<>` は行の最初の語が開始の区切の行だけで，地の文の `<%%`，`%%>` は１つの語）
		if(Mode.Trim != LineTrim::None) {
			for(size_t Idx = 0; Idx <= Tags.size(); ++Idx) {
				const size_t To = Idx < Tags.size() ? Tags[Idx].Open : Text.size();
				for(size_t At = Idx ? Tags[Idx - 1].Close : 0; At + 2 < To;) {
					if(Text.substr(At).starts_with("<%%") || Text.substr(At).starts_with("%%>")) {
						At += 3;
						continue;
					}
					if(!Text.substr(At).starts_with("%>")) {
						++At;
						continue;
					}
					const size_t NewlineEnd = Text.substr(At + 2).starts_with("\r\n") ? At + 4 : At + 3, Head = LineStartOf(Text, At);
					if(
						NewlineEnd <= To && Text[NewlineEnd - 1] == '\n' &&
						(Mode.Trim == LineTrim::TagEnd || Text.substr(Head).starts_with("<%") && !Text.substr(Head).starts_with("<%%"))
					) std::fill(IsRemoved.begin() + At + 2, IsRemoved.begin() + NewlineEnd, true);
					At += 2;
				}
			}
		}
		// `%` の読みは，タグの外の `%%` で始まる行の最初の `%` を除く
		if(Mode.IsPercent) for(size_t LineStart = 0, Next = 0; LineStart < Text.size();) {
			while(Next < Tags.size() && Tags[Next].Close <= LineStart) ++Next;
			if((Next == Tags.size() || Tags[Next].Open >= LineStart) && Text.substr(LineStart).starts_with("%%")) {
				IsRemoved[LineStart] = true;
			}
			const size_t Newline = Text.find('\n', LineStart);
			LineStart = Newline == std::string_view::npos ? Text.size() : Newline + 1;
		}
		// 除く字の返戻
		return IsRemoved;
	};
	// タグの後の次の改行迄の字が全て除かれ，変換が其処でプログラムの行を改めるか
	// `%` の無い `-` の読み（標準ライブラリーの `ExplicitScanner`）は，入力の終わりで閉じる `-%>` の後でも行を改める
	const auto IsLineRemoved =
	[](const std::string_view Text, const std::vector<bool> &IsRemoved, const Tag &Found, const Scanning Mode) -> bool {
		if(Mode.IsTrim && !Mode.IsPercent && !Mode.IsActionView && Found.BodyEnd + 2 < Found.Close && Found.Close == Text.size()) {
			// 入力の終わりの `-%>` の返戻
			return true;
		}
		size_t At = Found.Close;
		while(At < Text.size() && IsRemoved[At] && Text[At] != '\n') ++At;
		// 除いた改行で終わるかの返戻
		return At < Text.size() && IsRemoved[At] && Text[At] == '\n';
	};
	// 各タグの前の地の文が処理系の変換で出力の文に為るか（除く字を除いた字の有無）
	const auto CollectEmits =
	[&](const std::vector<Tag> &Tags, const Scanning Mode, std::vector<bool> &IsTrimmedAfter, std::vector<bool> &IsAfterText) ->
	std::vector<bool> {
		const std::vector<bool> IsRemoved = CollectRemoved(Text, Tags, Mode);
		// 各タグの直後の改行の除去の有無
		IsTrimmedAfter.assign(Tags.size(), false);
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) IsTrimmedAfter[Idx] = IsLineRemoved(Text, IsRemoved, Tags[Idx], Mode);
		// 地の文の範囲毎の出力の有無
		std::vector<bool> DoesEmit;
		size_t From = 0;
		bool HasText = false;
		const auto AddText = [&](const size_t End) -> void {
			// 除かない字の有無の追加
			for(size_t At = From; At < End && !HasText; ++At) HasText = !IsRemoved[At];
			// 終了
			return;
		};
		IsAfterText.assign(Tags.size(), false);
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			AddText(Tags[Idx].Open);
			From = Tags[Idx].Close;
			IsAfterText[Idx] = HasText;
			if(Tags[Idx].Kind == TagKind::Comment) continue;
			DoesEmit.push_back(HasText);
			HasText = false;
		}
		AddText(Text.size());
		DoesEmit.push_back(HasText);
		// 出力の有無の返戻
		return DoesEmit;
	};
	// タグの中の `%%>` を `%>` と読む内容
	const auto ReadBody = [Text](const Tag &Found, const bool IsActionView) -> std::string {
		std::string Body(Text.substr(Found.Body, Found.BodyEnd - Found.Body));
		// Action View の変換は `%%>` を読み替えない為，原文の内容の返戻
		if(IsActionView) return Body;
		for(size_t At = Body.find("%%>"); At != std::string::npos; At = Body.find("%%>", At + 2)) Body.erase(At, 1);
		// 内容の返戻
		return Body;
	};
	// データのマーカーを持つタグの，マーカーの前のコード（持たないタグは無）
	const auto ReadHaltedBody =
	[&](const Reading &Candidate, const Tag &Found, const bool IsActionView) -> std::optional<std::string> {
		// マーカーを持たないタグの返戻
		if(Candidate.DataStart <= Found.Body || Found.BodyEnd < Candidate.DataStart) return std::nullopt;
		Tag Code = Found;
		Code.BodyEnd = static_cast<uint32_t>(Candidate.DataStart - Marker.size());
		// マーカーの前のコードの返戻
		return ReadBody(Code, IsActionView);
	};
	// 標準ライブラリーの変換と同じプログラムと，各タグの内容の其の始まりと終わり（コメントタグは其の改行の始まりと終わり）
	// 変換は文を行毎に区切 `; ` で繋ぎ，除いた改行と改行で終わるコードのタグの内容の位置で行を改め，出力する地の文の改行は文字列の文の後に置く
	const auto Convert = [&](const Reading &Candidate) -> std::pair<std::string, std::vector<std::pair<uint32_t, uint32_t>>> {
		// 除く字の表・変換したプログラム・内容の範囲
		const std::vector<bool> IsRemoved = CollectRemoved(Text, Candidate.Tags, Candidate.Mode);
		std::string Program;
		std::vector<std::pair<uint32_t, uint32_t>> Spans(Candidate.Tags.size());
		bool IsPending = false; // 行に文が在り，次の文の前に区切を置くか
		std::string Kept; // 次の文字列の文に入る地の文の字（文字列の中の表記）
		size_t KeptLines = 0; // 其の改行の数
		// 文の追加と其の始まりの返戻
		const auto Push = [&](const std::string_view Command) -> size_t {
			if(IsPending) Program += "; ";
			const size_t Start = Program.size();
			Program += Command;
			IsPending = true;
			// 始まりの返戻
			return Start;
		};
		// 行の終わり
		const auto Break = [&] -> void {
			Program += '\n';
			IsPending = false;
			// 終了
			return;
		};
		// 読んだ地の文の文字列の文の追加
		const auto AddString = [&] -> void {
			if(!Kept.empty()) Push("_erbout.<< \"" + Kept + "\".freeze" + std::string(KeptLines, '\n'));
			Kept.clear();
			KeptLines = 0;
			// 終了
			return;
		};
		// 地の文の字の読取（除いた改行で行を改め，出力する字は文字列の中の表記で控え，出力する改行毎に文字列の文とする）
		// エラーからの回復は文字列の中の字にも依る為，変換と同じ字を置く
		const auto AddText = [&](const size_t Begin, const size_t End) -> void {
			for(size_t At = Begin; At < End; ++At) {
				if(IsRemoved[At]) {
					if(Text[At] == '\n') Break();
					continue;
				}
				const unsigned char Char = static_cast<unsigned char>(Text[At]);
				// 地の文の `<%%` は `<%` を出力する
				if(Text.substr(At).starts_with("<%%")) {
					Kept += "<%";
					At += 2;
				} else if(Candidate.Mode.IsPercent && (!At || Text[At - 1] == '\n') && Text.substr(At).starts_with("%%")) {
					// `%` の読みの行頭の `%%` は `%` を出力する
					Kept += '%';
					++At;
				} else if(Char == '\n') {
					Kept += "\\n";
					++KeptLines;
					AddString();
				} else if(
					Char == '"' || Char == '\\' ||
					Char == '#' && At + 1 < End && std::string_view("{$@").find(Text[At + 1]) != std::string_view::npos
				) {
					Kept += '\\';
					Kept += static_cast<char>(Char);
				} else if(Char < 0X20 || Char == 0X7F) {
					static constexpr std::string_view Digits = "0123456789ABCDEF";
					Kept += "\\x";
					Kept += Digits[Char >> 4];
					Kept += Digits[Char & 0XF];
				} else Kept += static_cast<char>(Char);
			}
			// 終了
			return;
		};
		// 原文の順のタグと地の文の変換
		Push("_erbout = +''");
		size_t Prev = 0;
		for(size_t Idx = 0; Idx < Candidate.Tags.size(); ++Idx) {
			const Tag &Found = Candidate.Tags[Idx];
			AddText(Prev, Found.Open);
			AddString();
			Prev = Found.Close;
			std::string Body = ReadBody(Found, false);
			if(Found.Kind == TagKind::Comment) {
				const size_t Lines = static_cast<size_t>(std::ranges::count(Body, '\n')), Start = Push(std::string(Lines, '\n'));
				Spans[Idx] = {static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Lines)};
				continue;
			}
			// 処理系はデータのマーカーでプログラムを読み終える
			if(const std::optional<std::string> Code = ReadHaltedBody(Candidate, Found, false)) {
				const std::string_view Head = Found.Kind == TagKind::Output ? "_erbout.<<((" : "";
				const size_t Start = Push(std::string(Head) + *Code) + Head.size();
				Spans[Idx] = {static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Code->size())};
				// 読み終える迄のプログラムと内容の位置の返戻
				return std::pair{std::move(Program), std::move(Spans)};
			}
			if(Found.Kind == TagKind::Output) {
				const size_t Start = Push("_erbout.<<((" + Body + ").to_s)") + 12;
				Spans[Idx] = {static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Body.size())};
				continue;
			}
			// 改行で終わるコードのタグの内容は，其の改行を除いて行を改める
			const bool IsBroken = Found.Kind == TagKind::Code && Body.ends_with('\n');
			if(IsBroken) Body.resize(Body.size() - (Body.ends_with("\r\n") ? 2 : 1));
			const size_t Start = Push(Body);
			Spans[Idx] = {static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Body.size())};
			if(IsBroken) Break();
		}
		AddText(Prev, Text.size());
		AddString();
		// 入力の終わりで閉じる `-%>` の後も行を改める
		if(!Candidate.Tags.empty() && Candidate.Tags.back().Close == Text.size() && Candidate.IsTrimmedAfter.back()) Break();
		Push("_erbout");
		// プログラムと内容の位置の返戻
		return std::pair{std::move(Program), std::move(Spans)};
	};
	// 変換したプログラムの行の全体を占めるデータのマーカーの直後の，原文の位置（無ければ `npos`）
	const auto FindDataStart = [&](const Reading &Candidate) -> size_t {
		// 変換したプログラムに於ける境界
		const auto [Program, Spans] = Convert(Candidate);
		std::optional<ParsedTree> Trial;
		std::vector<std::pair<uint32_t, uint32_t>> Parens;
		FailureReason Reason = FailureReason::None;
		const size_t End = ReadTrailingDataMarker(Profile, Program, true, Trial, Parens, Reason);
		// 完了しない試行解析の中止
		if(Reason != FailureReason::None) throw FormatLimitExceeded("template reading probe did not complete", Reason.Val);
		// 境界の無いプログラムの返戻
		if(End == std::string::npos) return End;
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Owner =
		std::ranges::lower_bound(Spans, static_cast<uint32_t>(End), std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::second);
		// タグの内容の外の境界の返戻
		if(Owner == Spans.end() || Owner->first >= End) return std::string::npos;
		// 内容の `%>` は原文の `%%>`
		size_t Pos = Candidate.Tags[static_cast<size_t>(Owner - Spans.begin())].Body;
		for(size_t At = Owner->first; At < End; ++At) Pos += Text.substr(Pos).starts_with("%%>") ? 2 : 1;
		// 原文の位置の返戻
		return Pos;
	};
	// 変換したプログラムを本体とする試行のメソッドの始まり
	constexpr std::string_view MethodHead = "def t\n";
	std::unordered_map<std::string, ParsedTree> Probes; // 試行用のプログラム毎の構文木（異なる読みも同じプログラムに為り得る）
	// 処理系の変換と同じ文境界を持つ試行用のプログラムが読めるか
	const auto IsReadable = [&](Reading &Candidate, const bool IsActionView) -> bool {
		// 変換したプログラムはメソッドの本体とする
		std::string Program(MethodHead);
		size_t Prev = 0, Boundary = 0;
		bool HasEmptyStatement = false, IsHalted = false; // 出力の文に為る地の文の後にコメントタグが在るか，データのマーカーでプログラムを読み終えたか
		// コメントタグの空の文
		struct CommentStmt {
			size_t Pos; // プログラムの位置
			size_t Comment; // 文を置くコメントタグ
			size_t TextStart = std::string::npos; // 其の文で後の地の文と分かれる，前の地の文の出力の文の範囲（分ける文が無ければ `npos`）
			size_t TextEnd = 0;
		};
		std::vector<CommentStmt> EmptyStatements;
		const std::vector<bool> IsRemoved = CollectRemoved(Text, Candidate.Tags, Candidate.Mode);
		// コメントタグ毎の，其の後から次のコードのタグの前迄の地の文が字を出力するか（後のタグから順に，続くコメントタグの結果を引き継ぐ）
		std::vector<bool> HasTextAfter(Candidate.Tags.size());
		for(size_t Idx = Candidate.Tags.size(), End = Text.size(); Idx--; End = Candidate.Tags[Idx].Open) {
			const Tag &Found = Candidate.Tags[Idx];
			if(Found.Kind != TagKind::Comment) continue;
			HasTextAfter[Idx] = Idx + 1 < Candidate.Tags.size() && HasTextAfter[Idx + 1] || std::ranges::any_of(
				IsRemoved.begin() + Found.Close,
				IsRemoved.begin() + End,
				[](const bool IsSkipped) -> bool {
					// 除かない字かの返戻
					return !IsSkipped;
				}
			);
		}
		std::vector<size_t> Waiting;
		const auto AddText = [&](const size_t Begin, const size_t End) -> void {
			// 地の文の出力の文と改行の追加（標準ライブラリーの変換の出力の文は引数を括弧で囲まないメソッドの呼出で，式の被演算子に為らない）
			const size_t Lines = static_cast<size_t>(std::ranges::count(Text.substr(Begin, End - Begin), '\n'));
			const bool IsEmitted = Candidate.DoesEmit[Boundary++];
			const size_t Start = Program.size();
			if(IsEmitted) Program += IsActionView ? "t" : "t.<< 0";
			const size_t StmtEnd = Program.size();
			if(IsEmitted && !Lines) Program += ';';
			Program.append(Lines, '\n');
			// 標準ライブラリーの変換は，出力する改行を持つ文字列の文の後の文も同じ文の並びとして区切 `; ` で繋ぐ
			if(!IsActionView && IsEmitted && Lines) Program += ';';
			if(HasEmptyStatement) {
				for(const size_t Comment : Waiting) {
					EmptyStatements.push_back({Program.size(), Comment});
					if(IsEmitted && HasTextAfter[Comment]) {
						EmptyStatements.back().TextStart = Start;
						EmptyStatements.back().TextEnd = StmtEnd;
					}
				}
				Program += ';';
			}
			HasEmptyStatement = false;
			Waiting.clear();
			// 終了
			return;
		};
		// 原文の順のタグと地の文の追加
		for(size_t Idx = 0; Idx < Candidate.Tags.size(); ++Idx) {
			const Tag &Found = Candidate.Tags[Idx];
			// コメントタグの改行は前後の地の文の改行と共に数え，変換がコメントタグの位置に置き同じ行の前後の文と区切で繋ぐ空の文は，前の地の文が出力の文に為れば其の文の後，為らなければ其の位置の文の区切で表す（`x = 1 +` ⏎ `;` は読めない）
			// 直後の改行を除くコメントタグは変換の行を終える為，前に出力の文が無ければ繋ぐ文が無い
			if(Found.Kind == TagKind::Comment) {
				if(Candidate.IsAfterText[Idx]) {
					HasEmptyStatement = true;
					Waiting.push_back(Idx);
				} else if(!Candidate.IsTrimmedAfter[Idx]) {
					EmptyStatements.push_back({Program.size(), Idx});
					Program += ';';
				}
				continue;
			}
			AddText(Prev, Found.Open);
			// 処理系はデータのマーカーでプログラムを読み終える（Action View はプログラムをメソッドの本体とする為，メソッドが閉じず読めない）
			if(const std::optional<std::string> Code = ReadHaltedBody(Candidate, Found, IsActionView)) {
				Program += Found.Kind == TagKind::Output ? "((" + *Code : *Code;
				if(!IsActionView) Program += "end\n";
				IsHalted = true;
				break;
			}
			const std::string Body = ReadBody(Found, IsActionView);
			// 直後の改行を除くコードのタグと改行で終わる内容のコードのタグは，処理系の変換と同じく文の区切を置かずに行を改める
			const bool IsTrimmed = Found.Kind == TagKind::Code && Candidate.IsTrimmedAfter[Idx];
			if(Found.Kind == TagKind::LineCode) Program += Body + '\n';
			else if(Found.Kind == TagKind::Code) Program += Body + (IsTrimmed ? "\n" : Body.ends_with('\n') ? "" : ";");
			else if(!IsActionView) Program += "((" + Body + ").to_s);";
			else {
				// ブロックを開く出力は括弧で囲まない（Action View の変換）
				std::string_view Trimmed = Body;
				while(!Trimmed.empty() && std::isspace(static_cast<unsigned char>(Trimmed.back()))) Trimmed.remove_suffix(1);
				if(!Trimmed.empty() && Trimmed.back() == '|') {
					if(const size_t Bar = Trimmed.substr(0, Trimmed.size() - 1).rfind('|'); Bar != std::string_view::npos) {
						Trimmed = Trimmed.substr(0, Bar);
					}
					while(!Trimmed.empty() && std::isspace(static_cast<unsigned char>(Trimmed.back()))) Trimmed.remove_suffix(1);
				}
				const bool IsBlock = Trimmed.ends_with("{") || Trimmed.ends_with("do") && Trimmed.size() > 2 &&
				(std::isspace(static_cast<unsigned char>(Trimmed[Trimmed.size() - 3])) || Trimmed[Trimmed.size() - 3] == ')');
				Program += IsBlock ? "o.a= " + Body + ';' : "o.a=(" + Body + ");";
			}
			Prev = IsTrimmed ? Text.find('\n', Found.Close) + 1 : Found.Close;
		}
		// 標準ライブラリーの変換は出力の値を最後の文と同じ行に区切で繋ぎ（最後の行の行コメントは其の値も取り込む），Action View の変換は次の行に置く
		if(!IsHalted) {
			AddText(Prev, Text.size());
			Program += IsActionView ? "\nt\nend\n" : "t\nend\n";
		}
		// 試行用のプログラムの解析
		std::unordered_map<std::string, ParsedTree>::const_iterator Known = Probes.find(Program);
		if(Known == Probes.end()) Known = Probes.emplace(Program, Parse(Program)).first;
		const ParsedTree &Probe = Known->second;
		// エラーの無い構文木で文の並びの空の文と為るコメントタグの空の文は，除いても文の並びの空の文が減るだけで構文木は変わらない（整形仕様 1.1，8.3）
		// 其の他（式の続きを断つ `;`，ブロックの引数・文字列の中の `;`）は構文木を変え，エラーを持つ構文木はエラーからの回復が後の字に依り除いても変わらない事を定めれない為，何れも変えるとする
		const bool HasError = ts_node_has_error(Probe.GetRoot());
		Candidate.IsSeparatingComment.assign(Candidate.Tags.size(), false);
		for(const auto &[Pos, Comment, TextStart, TextEnd] : EmptyStatements) {
			TSNode Node = ts_node_descendant_for_byte_range(Probe.GetRoot(), static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 1));
			if(!ts_node_is_named(Node)) Node = Probe.GetParentOf(Node);
			Candidate.IsSeparatingComment[Comment] = HasError || ts_node_is_null(Node) ||
			!Profile.GetKindOf(ts_node_symbol(Node)).Roles.test(static_cast<size_t>(Core::Role::EmptyStmt));
			// 前後の地の文は，出力の文が同じ文の並びに在る時だけ１つの文に纏めれる（前の文が条件・代入の値等なら，除くと後の地の文も其の中へ移る）
			if(TextStart == std::string::npos || Candidate.IsSeparatingComment[Comment]) continue;
			TSNode Stmt =
			ts_node_named_descendant_for_byte_range(Probe.GetRoot(), static_cast<uint32_t>(TextStart), static_cast<uint32_t>(TextEnd));
			for(TSNode Up = Probe.GetParentOf(Stmt); !ts_node_is_null(Up); Up = Probe.GetParentOf(Stmt)) {
				if(ts_node_start_byte(Up) != TextStart || ts_node_end_byte(Up) != TextEnd) break;
				Stmt = Up;
			}
			Candidate.IsSeparatingComment[Comment] = !ts_node_eq(Probe.GetParentOf(Stmt), Probe.GetParentOf(Node));
		}
		// 構文として読め，途中でメソッドを閉じない（最上位の文がメソッドの定義だけで，其の最初の語が `def` の物）かの返戻
		return !HasError && ts_node_named_child_count(Probe.GetRoot()) == 1 &&
		!ts_node_is_named(ts_node_child(ts_node_named_child(Probe.GetRoot(), 0), 0));
	};
	// 標準ライブラリーの `trim_mode` の各値の読み (`nil`, `-`, `%`, `<>`, `>`, `%-`, `%<>`, `%>`)
	static constexpr std::array<Scanning, 8> TrimModes{
		Scanning{},
		Scanning{.IsTrim = true},
		Scanning{.IsPercent = true},
		Scanning{.Trim = LineTrim::TagLine},
		Scanning{.Trim = LineTrim::TagEnd},
		Scanning{.IsTrim = true, .IsPercent = true},
		Scanning{.IsPercent = true, .Trim = LineTrim::TagLine},
		Scanning{.IsPercent = true, .Trim = LineTrim::TagEnd}
	};
	// 読みの候補の作成
	const auto MakeReading = [&](const Scanning Mode) -> Reading {
		Reading Candidate;
		Candidate.Tags = Scan(Text, Mode);
		Candidate.DoesEmit = CollectEmits(Candidate.Tags, Mode, Candidate.IsTrimmedAfter, Candidate.IsAfterText);
		Candidate.IsTagLineTrim = Mode.Trim == LineTrim::TagLine;
		Candidate.Mode = Mode;
		// 境界で切った原文でも，より前に境界を持つ読みは其処で読み終える
		if(DataStart || HasDataBoundary) Candidate.DataStart = FindDataStart(Candidate);
		// 境界で切った原文は，其の末尾で終わるタグがマーカーを持つ
		if(
			HasDataBoundary && Candidate.DataStart == std::string::npos && !Candidate.Tags.empty() &&
			Candidate.Tags.back().Close == Text.size()
		) Candidate.DataStart = Text.size();
		// 候補の返戻
		return Candidate;
	};
	// 読める読みと，試した全ての読み（何れも読めなければ其の全てで読む）
	std::vector<Reading> Readings, Tried;
	for(const Scanning Mode : TrimModes) {
		Tried.push_back(MakeReading(Mode));
		if(IsReadable(Tried.back(), false)) Readings.push_back(Tried.back());
	}
	// 何れの値でも読めない入力は Action View の `erb_trim_mode` の各値の読みで読む
	bool IsActionView = false;
	if(Readings.empty()) {
		IsActionView = true;
		for(const bool IsTrimmedLine : {true, false}) {
			if(
				Reading Candidate = MakeReading(Scanning{.IsActionView = true, .IsTrimmedLine = IsTrimmedLine});
				IsReadable(Candidate, true)
			) Readings.push_back(std::move(Candidate));
		}
	}
	// 何れの読みでも読めない入力は標準ライブラリーの `trim_mode` の各値の読みの全てで読む（整形仕様 3.1）
	const bool IsUnreadable = Readings.empty();
	if(IsUnreadable) {
		IsActionView = false;
		Readings = std::move(Tried);
	}
	// 何れかの読みで処理系が読み終える最も前の境界から後を，全ての読みで一致しない範囲として逐語とする（整形仕様 3.1，5.6）
	if(DataStart) {
		*DataStart = std::ranges::min_element(Readings, std::less<size_t>(), &Reading::DataStart)->DataStart;
		// 境界だけを求めた事の返戻
		return std::nullopt;
	}
	// 最初の読みのタグ
	std::vector<Tag> Tags = Readings.front().Tags;
	// 同じ開始の位置のタグの取得
	const auto FindTag = [](const std::vector<Tag> &Candidates, const uint32_t Open) -> std::vector<Tag>::const_iterator {
		const std::vector<Tag>::const_iterator Found = std::ranges::lower_bound(Candidates, Open, std::less<uint32_t>(), &Tag::Open);
		// 同じ位置のタグ（無ければ終端）の返戻
		return Found != Candidates.end() && Found->Open == Open ? Found : Candidates.end();
	};
	// 其の読みが同じ開始の位置のタグの直後の改行を除くか
	const auto IsTrimmedIn = [&FindTag](const Reading &Each, const uint32_t Open) -> bool {
		const std::vector<Tag>::const_iterator Same = FindTag(Each.Tags, Open);
		// 同じタグの直後の改行を除くかの返戻
		return Same != Each.Tags.end() && Each.IsTrimmedAfter[static_cast<size_t>(Same - Each.Tags.begin())];
	};
	// 地の文と共に逐語とするタグ（読める読みの間で区切の分かれるタグと，其の範囲に始まる最初の読みのタグ，整形仕様 3.1，5.6）
	// タグの中の改行の有無を原文の儘とするタグ（改行の有無が出力本文か，何れかの読みの文の区切を変える物）
	std::vector<bool> IsVerbatimTag(Tags.size()), IsLineFixed(Tags.size());
	// 原文の範囲に始まる最初の読みのタグの逐語への指定
	const auto MarkVerbatim = [&Tags, &IsVerbatimTag](const uint32_t Begin, const uint32_t End) -> void {
		const size_t First =
		static_cast<size_t>(std::ranges::lower_bound(Tags, Begin, std::less<uint32_t>(), &Tag::Open) - Tags.begin());
		for(size_t Idx = First; Idx < Tags.size() && Tags[Idx].Open < End; ++Idx) IsVerbatimTag[Idx] = true;
		// 終了
		return;
	};
	// 位置の後の行の終わり迄に始まるタグと，其の後に続くコメントタグの逐語への指定
	const auto MarkVerbatimLine = [&Tags, &MarkVerbatim, Text](const uint32_t Begin, const uint32_t From) -> void {
		// 行の終わりの後の最初のコメントタグでないタグ
		size_t Last = static_cast<size_t>(
			std::ranges::lower_bound(
				Tags,
				static_cast<uint32_t>(std::min(Text.find('\n', From), Text.size())),
				std::less<uint32_t>(),
				&Tag::Open
			) - Tags.begin()
		);
		while(Last < Tags.size() && Tags[Last].Kind == TagKind::Comment) ++Last;
		MarkVerbatim(Begin, Last < Tags.size() ? Tags[Last].Open : static_cast<uint32_t>(Text.size()));
		// 終了
		return;
	};
	// 何れかの読みの内容の最後の行に `#` を持つタグは，其の行コメントが終了の区切を越えて行の終わり迄を取り込む為，行の終わり迄に始まるタグと共に逐語とする（整形仕様 5.6，8.6）
	const auto MarkVerbatimTag =
	[&MarkVerbatim, &MarkVerbatimLine, Text](const Tag &Found, const uint32_t Body, const uint32_t BodyEnd) -> void {
		const std::string_view Content = Text.substr(Body, BodyEnd - Body);
		if(
			const size_t LastLine = Content.rfind('\n');
			Content.find('#', LastLine == std::string_view::npos ? 0 : LastLine + 1) == std::string_view::npos
		) {
			MarkVerbatim(Found.Open, Found.Close);
			// 区切を越えるコメントの無いタグの終了
			return;
		}
		MarkVerbatimLine(Found.Open, Found.Close);
		// 終了
		return;
	};
	// コメントと空白だけの内容か
	const auto IsCommentOnlyText = [](const std::string_view Content) -> bool {
		// 行毎の最初の字の確認
		for(size_t LineAt = 0; LineAt < Content.size();) {
			const size_t LineEnd = std::min(Content.find('\n', LineAt), Content.size()), Head = Content.find_first_not_of(" \t\r", LineAt);
			// コードを持つ行の在る事の返戻
			if(Head < LineEnd && Content[Head] != '#') return false;
			LineAt = LineEnd + 1;
		}
		// コードを持つ行の無い事の返戻
		return true;
	};
	// 読める読みの在る入力で，全ての読みで同じ範囲・種類のタグの `<%-`，`-%>` の `-` だけが区切か内容かで分かれるタグは，`-` を区切とする読みの内容で構文を保ち，区切を原文の儘とする
	// 但し内容の始まりの字が数字なら，区切の後に置く空白が `-` を内容とする読みの負の数値リテラルを分ける為，逐語とする
	// 何れの読みでも読めない入力は `-` を内容とする読みも整形の対象の為，其の読みのトークンを保つ様にタグを逐語とする（整形仕様 3.1）
	for(const Reading &Candidate : Readings) for(const Tag &Found : Candidate.Tags) {
		uint32_t Body = Found.Body, BodyEnd = Found.BodyEnd, LeastBody = Found.Body, MostBodyEnd = Found.BodyEnd;
		bool IsSplit = false, IsMarkerOnly = true;
		for(const Reading &Other : Readings) {
			const std::vector<Tag>::const_iterator Same = FindTag(Other.Tags, Found.Open);
			if(Same == Other.Tags.end() || Same->Kind != Found.Kind || Same->Close != Found.Close) {
				IsSplit = true;
				IsMarkerOnly = false;
				break;
			}
			IsSplit = IsSplit || Same->Body != Found.Body || Same->BodyEnd != Found.BodyEnd;
			Body = std::max(Body, Same->Body);
			LeastBody = std::min(LeastBody, Same->Body);
			BodyEnd = std::min(BodyEnd, Same->BodyEnd);
			MostBodyEnd = std::max(MostBodyEnd, Same->BodyEnd);
		}
		if(!IsSplit) continue;
		// `-%>` の `-` を内容とする読みは `-` の被演算子を後の文に取り，`-` の前と被演算子迄の改行の有無で文の区切が変わる為，内容の最後のコードの後に改行を持たず中に改行を持つタグ（改行を開始の区切の後と終了の区切の前に置く配置で `-` の前に改行を足す）は逐語とする
		const std::string_view OwnContent = Body < BodyEnd ? Text.substr(Body, BodyEnd - Body) : std::string_view();
		const size_t LastCode = OwnContent.find_last_not_of(" \t\r\n");
		const bool IsBreakAdded =
		BodyEnd < MostBodyEnd && LastCode != std::string_view::npos && OwnContent.find('\n', LastCode) == std::string_view::npos &&
		OwnContent.find('\n') != std::string_view::npos;
		if(
			IsMarkerOnly && !IsUnreadable && !(LeastBody < Body && Body < BodyEnd && std::isdigit(static_cast<unsigned char>(Text[Body])))
		) {
			const std::vector<Tag>::iterator Own = Tags.begin() + (FindTag(Tags, Found.Open) - Tags.cbegin());
			if(IsBreakAdded) MarkVerbatimTag(Found, LeastBody, MostBodyEnd);
			else {
				Own->Body = Body;
				Own->BodyEnd = BodyEnd;
			}
			// `-%>` の `-` を内容とする読みの在る其の他のタグは，中の改行の有無を原文の儘とする
			// 空白・改行だけの地の文を挟んで続く，内容がコメントと空白だけのコードのタグ（コメントは式を終えず，内容の終わりの改行の有無で文の区切が変わる）も逐語とする
			if(BodyEnd < MostBodyEnd) {
				IsLineFixed[static_cast<size_t>(Own - Tags.begin())] = true;
				for(
					std::vector<Tag>::iterator Next = Own + 1;
					Next != Tags.end() &&
					Text.substr(std::prev(Next)->Close, Next->Open - std::prev(Next)->Close).find_first_not_of(" \t\r\n") == std::string_view::npos;
					++Next
				) {
					if(Next->Kind == TagKind::Comment) continue;
					if(Next->Kind != TagKind::Code || !IsCommentOnlyText(Text.substr(Next->Body, Next->BodyEnd - Next->Body))) break;
					MarkVerbatim(Next->Open, Next->Close);
				}
			}
			continue;
		}
		MarkVerbatimTag(Found, LeastBody, MostBodyEnd);
	}
	// 各タグの前の地の文が何れかの読みで出力の文に為るか
	std::vector<bool> DoesEmit = Readings.front().DoesEmit;
	for(const Reading &Other : Readings) {
		// 他の読みのタグ毎の境界の番号
		std::vector<size_t> OtherBoundaries(Other.Tags.size());
		for(size_t Idx = 0, Count = 0; Idx < Other.Tags.size(); ++Idx) {
			OtherBoundaries[Idx] = Count;
			Count += Other.Tags[Idx].Kind != TagKind::Comment;
		}
		size_t Boundary = 0;
		for(const Tag &Found : Tags) {
			if(Found.Kind == TagKind::Comment) continue;
			const std::vector<Tag>::const_iterator Same = FindTag(Other.Tags, Found.Open);
			DoesEmit[Boundary] = DoesEmit[Boundary] || Same == Other.Tags.end() ||
			Other.DoesEmit[OtherBoundaries[static_cast<size_t>(Same - Other.Tags.begin())]];
			++Boundary;
		}
	}
	// 正規化で本文が空に為るコメントタグ（終了の区切が `-%>` の物を除く，整形仕様 8.3.2）
	std::vector<bool> IsBlankComment(Tags.size());
	for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
		const Tag &Found = Tags[Idx];
		if(Found.Kind != TagKind::Comment || Found.BodyEnd + 2 != Found.Close) continue;
		CommentRecord Record{std::string(Text.substr(Found.Open, Found.Close - Found.Open)), {}};
		Record.Notation = CommentNotation::ErbCommentTag;
		Core::CommentRepository::AttachRules(Profile.GetRules().Notation, Record);
		Core::CommentRepository::Decompose(Record, std::string_view());
		IsBlankComment[Idx] = Core::CommentRepository::IsVanishing(Record);
	}
	// 除くと何れかの読みの構文木が変わる空のコメントタグ（変換が置く空の文が構文木を変える物で，同じ位置の何れかの読みのコメントタグで判定する，整形仕様 1.1，8.3）
	std::vector<bool> IsPinned(Tags.size());
	for(const Reading &Candidate : Readings) {
		for(size_t Idx = 0; Idx < Candidate.Tags.size(); ++Idx) {
			if(Candidate.IsSeparatingComment[Idx]) {
				if(
					const std::vector<Tag>::const_iterator Same = FindTag(Tags, Candidate.Tags[Idx].Open);
					Same != Tags.end() && IsBlankComment[static_cast<size_t>(Same - Tags.begin())]
				) IsPinned[static_cast<size_t>(Same - Tags.begin())] = true;
			}
		}
	}
	// 除く空のコメントタグ（除いても何れの読みでも構文木と処理系の変換の其の他の要素が変わらない物，整形仕様 1.1，5.2，8.3）
	std::vector<bool> IsDropped(Tags.size());
	for(size_t Idx = 0; Idx < Tags.size(); ++Idx) IsDropped[Idx] = IsBlankComment[Idx] && !IsPinned[Idx];
	// 除くコメントタグを除いた原文
	const auto ShortenAll = [&] -> std::string {
		// 除いた原文と次にコピーする字の位置
		std::string Result;
		Result.reserve(Text.size());
		size_t Prev = 0;
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) if(IsDropped[Idx]) {
			Result.append(Text, Prev, Tags[Idx].Open - Prev);
			Prev = Tags[Idx].Close;
		}
		Result.append(Text, Prev);
		// 除いた原文の返戻
		return Result;
	};
	// 処理系の変換の要素の列（コメントタグでないタグ毎の前の地の文の出力する字と，タグの種類・内容・直後の改行の除去の有無，最後の地の文の出力する字）
	const auto Render = [&](const std::string_view Source, const Scanning Mode) -> std::vector<std::string> {
		// 読方に従うタグと除く字
		const std::vector<Tag> Found = Scan(Source, Mode);
		const std::vector<bool> IsRemoved = CollectRemoved(Source, Found, Mode);
		std::vector<std::string> Pieces(1);
		size_t Prev = 0;
		const auto AddText = [&](const size_t End) -> void {
			// 除かない字の追加
			for(size_t At = Prev; At < End; ++At) if(!IsRemoved[At]) Pieces.back() += Source[At];
			// 終了
			return;
		};
		for(const Tag &Each : Found) {
			AddText(Each.Open);
			Prev = Each.Close;
			// コメントタグの空の文が構文木を変えるかは，読み毎の構文木で別に判定する
			if(Each.Kind == TagKind::Comment) continue;
			Pieces.push_back(
				std::to_string(static_cast<int>(Each.Kind)) + std::string(Source.substr(Each.Body, Each.BodyEnd - Each.Body)) +
				(IsLineRemoved(Source, IsRemoved, Each, Mode) ? '\n' : ';')
			);
			Pieces.emplace_back();
		}
		AddText(Source.size());
		// 要素の列の返戻
		return Pieces;
	};
	// 除くと変換の変わる区間のコメントタグを残し，変わらなく為る迄繰り返す
	for(bool IsChanged = std::ranges::any_of(IsDropped, std::identity()); IsChanged;) {
		IsChanged = false;
		const std::string Shortened = ShortenAll();
		bool IsDifferent = false;
		for(const Reading &Candidate : Readings) {
			const std::vector<std::string> Before = Render(Text, Candidate.Mode), After = Render(Shortened, Candidate.Mode);
			if(Before == After) continue;
			IsDifferent = true;
			// 変わる要素の前後の地の文の区間（タグの要素は其の前後の区間）
			std::vector<bool> IsAffected((Before.size() >> 1) + 1, Before.size() != After.size());
			if(Before.size() == After.size()) for(size_t Piece = 0; Piece < Before.size(); ++Piece) if(Before[Piece] != After[Piece]) {
				IsAffected[Piece >> 1] = true;
				IsAffected[Piece + 1 >> 1] = true;
			}
			// 変わる区間のコメントタグを残す
			size_t Segment = 0;
			for(const Tag &Found : Candidate.Tags) {
				if(Found.Kind != TagKind::Comment) {
					++Segment;
					continue;
				}
				const size_t Own = static_cast<size_t>(FindTag(Tags, Found.Open) - Tags.cbegin());
				if(Own == Tags.size() || !IsDropped[Own] || !IsAffected[Segment]) continue;
				IsDropped[Own] = false;
				IsChanged = true;
			}
		}
		// 変わる区間に除くコメントタグが無ければ全てを残す
		if(IsDifferent && !IsChanged) std::fill(IsDropped.begin(), IsDropped.end(), false);
	}
	// 残した空のコメントタグは，其の行（跨ぐタグの行を含む）の範囲の変換で前から順に除けるかを判定し，除いても何れの読みの変換も変わらない物を除く（整形仕様 1.2，8.3）
	// 行の始まりから行の終わり迄の範囲は，コメントタグの除去が変え得る行の始まりの判定・改行の除去・区切の結合を全て含む
	if(std::ranges::any_of(IsBlankComment, std::identity())) {
		const std::vector<bool> WasDropped = IsDropped;
		// 原文の位置の後の最初の改行の後（無ければ入力の終わり）
		const auto LineEndAfter = [Text](const size_t Pos) -> size_t {
			const size_t Newline = Text.find('\n', Pos);
			// 行の終わりの返戻
			return Newline == std::string_view::npos ? Text.size() : Newline + 1;
		};
		// 範囲の境界を跨ぐタグ
		const auto Straddling = [&Tags](const size_t Pos) -> const Tag * {
			const std::vector<Tag>::const_iterator Found =
			std::ranges::lower_bound(Tags, static_cast<uint32_t>(Pos), std::less<uint32_t>(), &Tag::Open);
			// 位置の前に始まり後に終わるタグ（無ければ `nullptr`）の返戻
			return Found != Tags.begin() && std::prev(Found)->Close > Pos ? &*std::prev(Found) : nullptr;
		};
		// 除くコメントタグを除いた範囲のテキスト
		const auto Shorten = [&](const size_t Begin, const size_t End, const size_t Trial, const size_t TrialEnd) -> std::string {
			std::string Result;
			size_t Prev = Begin;
			for(
				size_t Idx = static_cast<size_t>(
					std::ranges::lower_bound(Tags, static_cast<uint32_t>(Begin), std::less<uint32_t>(), &Tag::Open) - Tags.begin()
				);
				Idx < Tags.size() && Tags[Idx].Close <= End;
				++Idx
			) {
				if(!IsDropped[Idx] && (Idx < Trial || TrialEnd <= Idx || !IsBlankComment[Idx] || IsPinned[Idx])) continue;
				Result.append(Text, Prev, Tags[Idx].Open - Prev);
				Prev = Tags[Idx].Close;
			}
			Result.append(Text, Prev, End - Prev);
			// テキストの返戻
			return Result;
		};
		for(size_t Idx = 0; Idx < Tags.size();) {
			if(!IsBlankComment[Idx] || IsDropped[Idx] || IsPinned[Idx]) {
				++Idx;
				continue;
			}
			// 行の範囲を跨ぐタグの行迄広げた範囲
			size_t Begin = LineStartOf(Text, Tags[Idx].Open), End = LineEndAfter(Tags[Idx].Close - 1);
			for(bool IsGrown = true; IsGrown;) {
				IsGrown = false;
				if(const Tag *const Over = Straddling(Begin)) {
					Begin = LineStartOf(Text, Over->Open);
					IsGrown = true;
				}
				if(const Tag *const Over = Straddling(End)) {
					End = LineEndAfter(Over->Close - 1);
					IsGrown = true;
				}
			}
			// 範囲の中の，空のコメントタグ以外のタグを挟まない残した空のコメントタグの並び毎の判定
			// 除去が変え得るのは並びの前後のタグ（直後の改行の除去・行の始まりの判定・区切の結合）と其の間の地の文だけの為，並びの前後のタグ（無ければ行の端）迄の範囲で判定する
			while(Idx < Tags.size() && Tags[Idx].Open < End) {
				if(!IsBlankComment[Idx] || IsDropped[Idx] || IsPinned[Idx]) {
					++Idx;
					continue;
				}
				size_t Lead = Idx;
				while(Lead && Tags[Lead - 1].Open >= Begin && IsBlankComment[Lead - 1]) --Lead;
				const size_t RunBegin = Lead && Tags[Lead - 1].Open >= Begin ? Tags[Lead - 1].Open : Begin;
				std::vector<size_t> Group;
				for(; Idx < Tags.size() && Tags[Idx].Open < End && IsBlankComment[Idx]; ++Idx) if(!IsDropped[Idx] && !IsPinned[Idx]) {
					Group.push_back(Idx);
				}
				const size_t RunEnd = Idx < Tags.size() && Tags[Idx].Close <= End ? Tags[Idx].Close : End;
				std::vector<std::vector<std::string>> Before;
				const std::string Original(Text.substr(RunBegin, RunEnd - RunBegin));
				for(const Reading &Candidate : Readings) Before.push_back(Render(Original, Candidate.Mode));
				// 前から `Count` 個を加えて除いても何れの読みの変換も変わらないか
				const auto IsSafe = [&](const size_t First, const size_t Count) -> bool {
					const std::string Shortened = Shorten(RunBegin, RunEnd, Group[First], Group[First + Count - 1] + 1);
					for(size_t Ordinal = 0; Ordinal < Readings.size(); ++Ordinal) if(Render(Shortened, Readings[Ordinal].Mode) != Before[Ordinal]) {
						// 変わる事の返戻
						return false;
					}
					// 変わらない事の返戻
					return true;
				};
				// 除ける最長の並びを倍増と二分で求め，其の次のタグを残す
				for(size_t First = 0; First < Group.size();) {
					const size_t Remaining = Group.size() - First;
					size_t Good = 0, Bad = Remaining + 1;
					for(size_t Count = 1; Good < Remaining; Count = std::min(Count << 1, Remaining)) {
						if(!IsSafe(First, Count)) {
							Bad = Count;
							break;
						}
						Good = Count;
					}
					while(Good + 1 < Bad && Bad <= Remaining) {
						const size_t Mid = Good + Bad >> 1;
						if(IsSafe(First, Mid)) Good = Mid;
						else Bad = Mid;
					}
					for(size_t Ordinal = First; Ordinal < First + Good; ++Ordinal) IsDropped[Group[Ordinal]] = true;
					First += Good + 1;
				}
			}
		}
		// 範囲の外へ及ぶ変化が在れば，区間毎に定めた物へ戻す
		if(
			const std::string Shortened = ShortenAll(); std::ranges::any_of(
				Readings,
				[&](const Reading &Candidate) -> bool {
					// 変換が変わる読みかの返戻
					return Render(Text, Candidate.Mode) != Render(Shortened, Candidate.Mode);
				}
			)
		) IsDropped = WasDropped;
	}
	// タグの中の改行の有無が出力本文を変えるタグ（タグで始まる行の `%>` の直後の改行を除く読みで，其の行のタグの何れかの改行の有無が其の行の始まりの語を変える物）
	// 処理系は終了の区切に限らず地の文の `%>` の直後の改行も除き，地の文の `<%%`，`%%>` は１つの語と読む
	if(std::ranges::any_of(Readings, &Reading::IsTagLineTrim)) {
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			const Tag &Found = Tags[Idx];
			if(Found.Kind == TagKind::LineCode) continue;
			// タグの後の地の文の最初の改行（CR LF は CR の位置）
			const size_t TextEnd = Idx + 1 < Tags.size() ? Tags[Idx + 1].Open : Text.size();
			const size_t Newline = Text.substr(Found.Close, TextEnd - Found.Close).find('\n');
			if(Newline == std::string_view::npos) continue;
			const size_t LineEnd = Found.Close + Newline - (Newline && Text[Found.Close + Newline - 1] == '\r');
			bool IsClosed = LineEnd == Found.Close;
			for(size_t At = Found.Close; At < LineEnd && !IsClosed;) {
				if(Text.substr(At).starts_with("<%%") || Text.substr(At).starts_with("%%>")) At += 3;
				else if(At + 2 == LineEnd && Text.substr(At).starts_with("%>")) IsClosed = true;
				else ++At;
			}
			if(!IsClosed) continue;
			// 改行を持つコメントタグかの判定（整形で改行を除かないコメントタグの改行の後の行は，始まりの語がコメントタグの内容で変わらない）
			const auto HasCommentNewline = [&Tags, Text](const size_t At) -> bool {
				// 改行を持つコメントタグかの返戻
				return Tags[At].Kind == TagKind::Comment &&
				Text.substr(Tags[At].Body, Tags[At].BodyEnd - Tags[At].Body).find('\n') != std::string_view::npos;
			};
			// 地の文の改行を挟まずに続くタグの並びの，行の始まりのタグから其のタグ迄の改行の有無を原文の儘とする
			// コメントタグを除いた入力の並び（コメントタグの中の改行も行を分けず，コメントタグの後に地の文を挟まず続くタグを行の始まりとする）でも同じとし，コメントタグの有無で配置を変えない（整形仕様 2.2）
			const auto FixLine = [&](const bool IsCommentless) -> void {
				size_t First = Idx;
				while(
					First && (IsCommentless || !HasCommentNewline(First)) &&
					Text.substr(Tags[First - 1].Close, Tags[First].Open - Tags[First - 1].Close).find('\n') == std::string_view::npos
				) --First;
				// 行の始まりがタグでない並びの終了
				if(!IsCommentless && HasCommentNewline(First) || Tags[First].Open && Text[Tags[First].Open - 1] != '\n') return;
				// 除くコメントタグ（コメントタグを除いた並びでは全てのコメントタグ）の後に続くタグが行の始まりと為り，其の後の地の文は行の始まりの語を地の文とする
				const auto IsRemoved = [&](const size_t At) -> bool {
					// 並びから除くタグかの返戻
					return IsCommentless ? Tags[At].Kind == TagKind::Comment : IsDropped[At];
				};
				while(First < Idx && IsRemoved(First) && Tags[First].Close == Tags[First + 1].Open) ++First;
				// 行の始まりが地の文の並びの終了
				if(IsRemoved(First)) return;
				// 改行を持つコードのタグが在る並びの行の始まりの語は，其のタグの内容か終了の区切で，他のタグの改行の有無で変わらない為，改行を持つタグだけを固定する（整形仕様 5.2）
				const auto HasNewline = [Text](const Tag &Each) -> bool {
					// 改行を持つコードのタグかの返戻
					return Each.Kind != TagKind::Comment && Text.substr(Each.Body, Each.BodyEnd - Each.Body).find('\n') != std::string_view::npos;
				};
				const std::span<const Tag> Line = std::span<const Tag>(Tags).subspan(First, Idx + 1 - First);
				const bool HasBrokenTag = std::ranges::any_of(Line, HasNewline);
				for(size_t At = First; At <= Idx; ++At) if(!HasBrokenTag || HasNewline(Tags[At])) IsLineFixed[At] = true;
				// 終了
				return;
			};
			FixLine(false);
			FixLine(true);
		}
	}
	// 構文木を変える空の文を置く空のコメントタグが直後に続くコードのタグ（変換は其のタグの内容の最後の改行の有無でコメントタグの空の文の前に文の区切を置くかを変え，其の区切が構文木を変える，整形仕様 5.2）
	// 何れの読みでも読めない入力は，構文木を変えると定めたコメントタグでなく全てを残した物の為，此の配置を足さない
	for(size_t Idx = 1; Idx < Tags.size() && !IsUnreadable; ++Idx) {
		const Tag &Prior = Tags[Idx - 1];
		if(IsPinned[Idx] && Prior.Kind != TagKind::Comment && Prior.Kind != TagKind::LineCode && Prior.Close == Tags[Idx].Open) {
			IsLineFixed[Idx - 1] = true;
		}
	}
	// データのマーカーで始まる内容のタグ（マーカーが行頭に在る事は，前の除いた改行か，直前のタグの内容の最後の改行に依る為，区切と共に逐語とし，直前のタグの中の改行の有無を原文の儘とする，整形仕様 5.6）
	if(HasDataBoundary && !Tags.empty() && Tags.back().Body + Marker.size() == Text.size()) {
		MarkVerbatim(Tags.back().Open, Tags.back().Close);
		if(Tags.size() > 1 && std::prev(Tags.end(), 2)->Close == Tags.back().Open) IsLineFixed[Tags.size() - 2] = true;
	}
	// 地の文と両側の区切を語又は文の区切へ，タグの終わりを文の区切へ置き換えた本文の構築（出力の文の無い境界を文の区切で表すか）
	const size_t EscapedBase = Escaped.size();
	// コメントタグでないタグの内容の準備した本文の始まりと終わり
	std::vector<uint32_t> BodyAt(Tags.size()), BodyEndAt(Tags.size());
	// 内容の最後の行のコメントが何れの読みでも終了の区切の直後の改行で終わるコードのタグ（変換と同じく文の区切の前で行を改める）
	// 出力の文の無い境界を文の区切で表す境界と，境界の語の準備した本文の位置
	std::vector<bool> IsLineEnded(Tags.size()), IsSilentBoundary(DoesEmit.size());
	std::vector<uint32_t> WordAt(DoesEmit.size(), std::numeric_limits<uint32_t>::max());
	// 組立が表せない内容を１つの語へ置き換え，区切を通常の境界とするタグ
	std::vector<bool> IsWordTag(Tags.size());
	const auto Build = [&] -> std::string {
		// 組み立てる本文と境界の状態
		std::string Output;
		Output.reserve(Src.size() + 3 * Tags.size() + 2);
		size_t BoundaryStart = 0, Boundary = 0, LastCode = 0;
		bool IsAfterCode = false, IsSplitSilent = false, HasVerbatimCode = false;
		// 境界の範囲に在る除くコメントタグ（除いた入力と同じ準備した本文にする為，境界を分けず其の字を境界の語の原文から除く，整形仕様 2.2）
		std::vector<size_t> Skipped;
		// 境界の範囲の原文から除くコメントタグを除いた字
		const auto KeptText = [&](const size_t End) -> std::string {
			std::string Kept;
			size_t From = BoundaryStart;
			for(const size_t Idx : Skipped) {
				Kept.append(Text, From, Tags[Idx].Open - From);
				From = Tags[Idx].Close;
			}
			Kept.append(Text, From, End - From);
			// 字の返戻
			return Kept;
		};
		// 境界の範囲に除くコメントタグ以外の字が在るか
		const auto HasKeptText = [&](const size_t End) -> bool {
			size_t Len = End - BoundaryStart;
			for(const size_t Idx : Skipped) Len -= Tags[Idx].Close - Tags[Idx].Open;
			// 字が在るかの返戻
			return Len;
		};
		// 前の構築の記録の取消
		Escaped.erase(Escaped.begin() + static_cast<std::ptrdiff_t>(EscapedBase), Escaped.end());
		std::ranges::fill(WordAt, std::numeric_limits<uint32_t>::max());
		// 前のコードのタグの行を改める改行の追加
		const auto AddLineEnd = [&] -> void {
			// 改行の追加
			if(IsAfterCode && IsLineEnded[LastCode]) {
				const uint32_t Start = static_cast<uint32_t>(Output.size());
				Output += '\n';
				RecordPreparationEdit(Start, Start, 1, Batches);
			}
			// 終了
			return;
		};
		// 前のタグの文の区切の追加
		const auto AddTerminator = [&] -> void {
			// 文の区切の追加
			AddLineEnd();
			const uint32_t Start = static_cast<uint32_t>(Output.size());
			Output += ';';
			Restorations.push_back({Start, Start + 1, std::string()});
			RecordPreparationEdit(Start, Start, 1, Batches);
			// 終了
			return;
		};
		// 地の文と区切の範囲の置換（出力の文の無い境界は前のタグの文の区切とする）
		const auto AddBoundary =
		[&](const size_t End, const bool HasBrokenCode, const bool IsFixed, const bool IsSilent, const bool IsOpenless) -> void {
			if(IsSilent) AddLineEnd();
			const uint32_t Start = static_cast<uint32_t>(Output.size());
			std::string Kept = KeptText(End);
			Skipped.clear();
			// 前のタグの中のコメントから始まる境界で，其の前の同じ行にコードが在るか（整形仕様 8.1.1）
			const bool IsLineTail = IsAfterCode && Text[BoundaryStart] == '#' && [&] -> bool {
				const std::string_view Body = Text.substr(Tags[LastCode].Body, BoundaryStart - Tags[LastCode].Body);
				const size_t Last = Body.find_last_not_of(" \t\r");
				// 同じ行のコードの有無の返戻
				return Last != std::string_view::npos && Body[Last] != '\n';
			}();
			const size_t Lines = static_cast<size_t>(std::ranges::count(Kept, '\n'));
			// コードのタグを開く語は地の文の改行の後に置き，タグの開始の区切と同じ行とする（開始の区切の行のコメントは区切に続く行末の物，整形仕様 8.1.1）
			const bool IsOpenerLine = !IsSilent && !IsOpenless && End < Text.size() && Lines;
			if(IsOpenerLine) {
				Output.append(Lines, '\n');
				RecordPreparationEdit(Start, Start, Lines, Batches);
			}
			const uint32_t WordStart = static_cast<uint32_t>(Output.size());
			if(!IsSilent && Boundary < WordAt.size() && WordAt[Boundary] == std::numeric_limits<uint32_t>::max()) {
				WordAt[Boundary] = WordStart;
			}
			Output += IsSilent ? ';' : 'z';
			Restorations.push_back({WordStart, WordStart + 1, std::move(Kept), false});
			Restorations.back().IsTemplateBoundary = true;
			Restorations.back().HasBrokenTemplateCode = HasBrokenCode;
			Restorations.back().IsTemplateLineFixed = IsFixed;
			Restorations.back().IsTemplateOpenless = IsOpenless;
			Restorations.back().IsTemplateLineTail = IsLineTail;
			Restorations.back().IsTemplateSilent = Boundary < DoesEmit.size() && !DoesEmit[Boundary] && !HasVerbatimCode;
			Restorations.back().TemplateSpan = static_cast<uint32_t>(End - BoundaryStart);
			if(!IsOpenerLine) Output.append(Lines, '\n');
			// 改行の続かない語は区切で次の文と分ける
			if(!IsSilent && (IsOpenerLine || !Lines)) {
				Output += ';';
				Restorations.push_back({WordStart + 1, WordStart + 2, std::string()});
			}
			RecordPreparationEdit(WordStart, WordStart + (End - BoundaryStart), Output.size() - WordStart, Batches);
			// 終了
			return;
		};
		// 今の境界を文の区切で表すか
		const auto CanBeSilent = [&] -> bool {
			// 出力の文の無い境界を文の区切で表すかの返戻
			return IsSilentBoundary[Boundary] && (IsAfterCode || IsSplitSilent) && !DoesEmit[Boundary] && !HasVerbatimCode;
		};
		// タグ毎の境界と内容の組立
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			const Tag &Found = Tags[Idx];
			// 逐語とするタグは前後の地の文と共に１つの境界とし，コードのタグを含む境界は出力の文に為り得る物とする
			if(IsVerbatimTag[Idx]) {
				if(Found.Kind == TagKind::Comment) continue;
				HasVerbatimCode = true;
				++Boundary;
				continue;
			}
			// コメントタグは前の地の文をコードのタグを開かない境界とし，タグをコメントの記録へ退避して，後の地の文を次の境界とする（整形仕様 4.2.3，8.6）
			if(Found.Kind == TagKind::Comment) {
				// 終了の区切が直後の改行を除く `-%>` のコメントタグは記法の終端 `%>` で表せない為（整形仕様 4.2.3，5.2），空のコメントタグは除くと処理系の変換が変わる物だけ（整形仕様 1.1, 5.2, 8.3），地の文の儘とする
				if(Found.BodyEnd + 2 < Found.Close || IsBlankComment[Idx] && !IsDropped[Idx]) continue;
				if(IsBlankComment[Idx]) {
					Skipped.push_back(Idx);
					continue;
				}
				if(HasKeptText(Found.Open)) {
					const bool IsSilent = CanBeSilent();
					if(IsAfterCode && !IsSilent) AddTerminator();
					AddBoundary(Found.Open, false, false, IsSilent, true);
					HasVerbatimCode = false;
					IsAfterCode = false;
					IsSplitSilent = IsSilent;
				}
				const uint32_t At = static_cast<uint32_t>(Output.size());
				RecordPreparationEdit(At, At + (Found.Close - Found.Open), 0, Batches);
				Escaped.push_back(
					{
						At,
						std::string(Text.substr(Found.Open, Found.Close - Found.Open)),
						CommentKind::Inline,
						std::pair<uint32_t, uint32_t>{Found.Open, Found.Close},
						true,
						std::nullopt,
						0,
						// 行に独りのタグの直後の改行を除く読みでは，同じ行に並べた囲みの何れも行に独りでなく，其の改行が出力本文に残る
						std::ranges::any_of(
							Readings,
							[&](const Reading &Each) -> bool {
								// 行に独りの為に直後の改行を除くかの返戻
								return Each.Mode.IsTrimmedLine && IsTrimmedIn(Each, Found.Open);
							}
						)
					}
				);
				Skipped.clear();
				BoundaryStart = Found.Close;
				continue;
			}
			const bool IsSilent = CanBeSilent();
			const bool HasBrokenCode = Text.substr(Found.Body, Found.BodyEnd - Found.Body).find('\n') != std::string_view::npos;
			// 前のタグの文の区切
			if(IsAfterCode && !IsSilent) AddTerminator();
			AddBoundary(Found.Body, HasBrokenCode, IsLineFixed[Idx], IsSilent, false);
			BodyAt[Idx] = static_cast<uint32_t>(Output.size());
			HasVerbatimCode = false;
			IsSplitSilent = false;
			++Boundary;
			// 組立が表せない内容は，前後の空白を除いて１つの語に置き，原文の儘戻す
			if(IsWordTag[Idx]) {
				const std::string_view Body = Text.substr(Found.Body, Found.BodyEnd - Found.Body);
				const size_t Head = Body.find_first_not_of(" \t\r\n"), Tail = Body.find_last_not_of(" \t\r\n") + 1;
				Output.append(Body, 0, Head);
				const uint32_t Start = static_cast<uint32_t>(Output.size());
				Output += 'z';
				Restorations.push_back({Start, Start + 1, std::string(Body.substr(Head, Tail - Head)), false});
				RecordPreparationEdit(Start, Start + (Tail - Head), 1, Batches);
				Output.append(Body, Tail);
			} else for(size_t At = Found.Body; At < Found.BodyEnd;) { // タグの内容（`%%>` は `%>` と読む）
				const size_t Escape = IsActionView ? std::string_view::npos : Text.substr(At, Found.BodyEnd - At).find("%%>");
				if(Escape == std::string_view::npos) {
					Output.append(Text, At, Found.BodyEnd - At);
					break;
				}
				Output.append(Text, At, Escape);
				const uint32_t Start = static_cast<uint32_t>(Output.size());
				Output += "%>";
				Restorations.push_back({Start, Start + 2, "%%>", false});
				RecordPreparationEdit(Start, Start + 3, 2, Batches);
				At += Escape + 3;
			}
			BodyEndAt[Idx] = static_cast<uint32_t>(Output.size());
			// データのマーカーの後は文の区切を置かない
			IsAfterCode = Found.Kind != TagKind::LineCode && Found.BodyEnd < Text.size();
			LastCode = Idx;
			BoundaryStart = Found.BodyEnd;
		}
		if(IsAfterCode) AddTerminator();
		// コメントタグで終わる入力は，其の後の空の地の文をコメントを置く境界とする（整形仕様 8.6）
		const std::vector<Tag>::const_reverse_iterator LastKept = std::ranges::find_if(
			Tags.crbegin(),
			Tags.crend(),
			[&](const Tag &Found) -> bool {
				// 除かないタグかの返戻
				return !IsBlankComment[static_cast<size_t>(&Found - Tags.data())] || !IsDropped[static_cast<size_t>(&Found - Tags.data())];
			}
		);
		if(HasKeptText(Text.size()) || LastKept == Tags.crend() || LastKept->Kind == TagKind::Comment) {
			AddBoundary(Text.size(), false, false, false, false);
		}
		// 準備した本文の返戻
		return Output;
	};
	// 構文のエラーの領域に内容が掛かり，逐語として保護したタグ
	std::vector<bool> IsErrorTag(Tags.size());
	// 何れの読みでも読めない入力の，各読みの変換（エラーを持たなければメソッドの本体として読む物）の最外のエラーの領域に掛かり，保護するタグ（整形仕様 3.1，5.4）
	// 何れかの読みで其の領域が全てのタグの内容を覆う入力は，保護領域が入力全体に及ぶ為，変えない
	std::vector<size_t> ReadingErrorTags;
	if(IsUnreadable) for(const Reading &Each : Readings) {
		const auto [Converted, Spans] = Convert(Each);
		std::optional<ParsedTree> Probe(Parse(Converted));
		uint32_t Shift = 0;
		if(!ts_node_has_error(Probe->GetRoot())) {
			Probe.emplace(Parse(std::string(MethodHead) + Converted + "\nend\n"));
			Shift = static_cast<uint32_t>(MethodHead.size());
		}
		// 最外のエラーの領域（欠落した語は其れを要する構文の範囲）の変換の始まりと終わり
		std::vector<std::pair<uint32_t, uint32_t>> Areas;
		// 根がエラーのノードなら其の全体が最外のエラーの領域
		if(ts_node_is_error(Probe->GetRoot())) Areas.push_back({0, static_cast<uint32_t>(Converted.size())});
		else {
			WalkChildrenCursor(
				Probe->GetRoot(),
				[&](const TSNode Node, const TSNode Parent) -> bool {
					// エラーを含まないノードの読飛しと，エラーを含むノードの子への走査の継続の返戻
					if(!ts_node_is_error(Node) && !ts_node_is_missing(Node)) return ts_node_has_error(Node);
					const TSNode Area = ts_node_is_missing(Node) ? Parent : Node;
					Areas.push_back({std::max(ts_node_start_byte(Area), Shift) - Shift, std::max(ts_node_end_byte(Area), Shift) - Shift});
					// エラーの領域の子へ降りない事の返戻
					return false;
				}
			);
		}
		// 内容の空白でない最初の字と最後の字の後の変換の位置
		std::optional<uint32_t> CodeBegin, CodeEnd;
		for(const auto &[BodyBegin, BodyEnd] : Spans) {
			const std::string_view Body = std::string_view(Converted).substr(BodyBegin, BodyEnd - BodyBegin);
			const size_t Head = Body.find_first_not_of(" \t\r\n");
			if(Head == std::string_view::npos) continue;
			if(!CodeBegin) CodeBegin = BodyBegin + static_cast<uint32_t>(Head);
			CodeEnd = BodyBegin + static_cast<uint32_t>(Body.find_last_not_of(" \t\r\n") + 1);
		}
		for(const auto &[Begin, End] : Areas) {
			// 保護領域が入力全体に及び，変えない事の返戻
			if(CodeBegin && Begin <= *CodeBegin && *CodeEnd <= End) return std::nullopt;
			// 内容の範囲は原文の順に並ぶ為，領域に掛かり得る範囲だけの走査
			const size_t First = static_cast<size_t>(
				std::ranges::lower_bound(Spans, Begin, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::second) - Spans.begin()
			);
			for(size_t Idx = First; Idx < Spans.size() && Spans[Idx].first < End; ++Idx) {
				const auto &[BodyBegin, BodyEnd] = Spans[Idx];
				const Tag &Read = Each.Tags[Idx];
				const bool IsComment = Read.Kind == TagKind::Comment;
				// コメントタグは其の位置が領域の内側に在る物を対象とする
				if(IsComment ? BodyBegin <= Begin : BodyBegin >= BodyEnd || BodyEnd <= Begin) continue;
				// 領域に掛かるタグと原文の範囲の重なるタグ（コメントタグは領域の内側のコメントタグと重なる物だけ）
				const std::vector<Tag>::const_iterator Head = std::ranges::upper_bound(Tags, Read.Open, std::less<uint32_t>(), &Tag::Close);
				for(size_t Own = static_cast<size_t>(Head - Tags.begin()); Own < Tags.size() && Tags[Own].Open < Read.Close; ++Own) {
					if(IsComment || Tags[Own].Kind != TagKind::Comment) ReadingErrorTags.push_back(Own);
				}
			}
		}
	}
	// 文を成す字かの判定（空白と文の区切だけの内容は文を持たず，区切は整形で除く）
	const auto IsStmtChar = [](const char Char) -> bool {
		// 文を成す字かの返戻
		return Char != ';' && !std::isspace(static_cast<unsigned char>(Char));
	};
	// 組立が表せない内容だけを語に置き，区切の内側の空白と改行を整形出来るタグかの判定（整形仕様 3.1，7.2.2）
	// 読める読みが在る入力の，行コメントを持ち得ない１行の内容で，改行を持つ物は終了の区切の前で行を改めた物（変換が内容の後に置く文の区切の有無を保つ）に限る
	const auto CanUseWord = [&](const size_t Idx) -> bool {
		// 内容と，其の空白でない範囲
		const std::string_view Body = Text.substr(Tags[Idx].Body, Tags[Idx].BodyEnd - Tags[Idx].Body);
		const size_t Head = Body.find_first_not_of(" \t\r\n");
		// 語に置けない内容の返戻
		if(
			IsUnreadable || IsWordTag[Idx] || Tags[Idx].Kind == TagKind::LineCode || Tags[Idx].BodyEnd == Text.size() ||
			Head == std::string_view::npos
		) return false;
		const std::string_view Code = Body.substr(Head, Body.find_last_not_of(" \t\r\n") + 1 - Head);
		// 語に置けるかの返戻
		return Code.find_first_of("\n#") == std::string_view::npos &&
		(Body.find('\n') == std::string_view::npos || Body.ends_with('\n'));
	};
	// 準備の記録の始まりと最初の組立
	const size_t RestorationBase = Restorations.size(), BatchBase = Batches.size();
	std::string Output = Build();
	// コメントを持ち得るコードのタグが在るか
	const bool HasHash = std::ranges::any_of(
		Tags,
		[Text](const Tag &Found) -> bool {
			// コメントを持ち得るコードのタグかの返戻
			return Found.Kind != TagKind::Comment &&
			Text.substr(Found.Body, Found.BodyEnd - Found.Body).find('#') != std::string_view::npos;
		}
	);
	// エラーの領域の為に文の区切で表した境界（其の後にタグを保護するエラーが残れば，エラーの読みの構造で選んだ物の為に戻す）
	std::vector<size_t> ErrorSilent;
	// 変わらなく為る迄の，エラーの領域とコメントに依る逐語の指定と組立の繰返
	bool HasError = false;
	for(bool IsChanged = true; IsChanged;) {
		const ParsedTree Plain = Parse(Output);
		// 何れの読みでも読めない入力で，準備した本文がエラーを持たない物（メソッドの本体だけで拒む構文を持つ物）は，読みの判定と同じくメソッドの本体として読み，エラーの領域を得る（整形仕様 3.1）
		std::optional<ParsedTree> Wrapped;
		const std::string_view WrapHead = IsUnreadable && !ts_node_has_error(Plain.GetRoot()) ? MethodHead : "";
		if(!WrapHead.empty()) Wrapped.emplace(Parse(std::string(WrapHead) + Output + "\nend\n"));
		const ParsedTree &Probe = Wrapped ? *Wrapped : Plain;
		// 試行の本文の位置の，準備した本文の位置
		const auto OutputAt = [&WrapHead, &Output](const uint32_t Pos) -> uint32_t {
			// 包みを除いた位置の返戻
			return static_cast<uint32_t>(std::clamp<size_t>(Pos, WrapHead.size(), WrapHead.size() + Output.size()) - WrapHead.size());
		};
		const std::span<const LexemeRestoration> Added = std::span<const LexemeRestoration>(Restorations).subspan(RestorationBase);
		IsChanged = false;
		// 終端を持たないヒアドキュメント（処理系は読めない）
		const std::optional<std::pair<uint32_t, uint32_t>> Missing =
		Profile.GetReading().CanAbsorbVerbatimOnError ? SyntaxParser::MissingDeferredEndAt(Probe) : std::nullopt;
		HasError = ts_node_has_error(Probe.GetRoot()) || Missing;
		// 内容を準備した本文へ置いたコードのタグ（内容の始まりの昇順）と，其の内容のコメントの外の文を成す字の数
		std::vector<size_t> Built;
		std::vector<uint32_t> CodeLeft(Tags.size());
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			if(Tags[Idx].Kind == TagKind::Comment || IsVerbatimTag[Idx]) continue;
			Built.push_back(Idx);
			for(uint32_t At = BodyAt[Idx]; At < BodyEndAt[Idx]; ++At) CodeLeft[Idx] += IsStmtChar(Output[At]);
		}
		// 内容が位置の後に始まる最初のコードのタグの取得
		const auto BuiltAfter = [&Built, &BodyAt](const uint32_t Pos) -> std::vector<size_t>::const_iterator {
			// 最初のコードのタグ（無ければ終端）の返戻
			return std::ranges::upper_bound(
				Built,
				Pos,
				std::less<uint32_t>(),
				[&BodyAt](const size_t Idx) -> uint32_t {
					// 内容の始まりの返戻
					return BodyAt[Idx];
				}
			);
		};
		// タグの中の行コメントが終了の区切を越えて地の文と区切を取り込む範囲は，コメントの始まりから行の終わり迄を地の文と共に境界の語とする（整形仕様 5.6，8.6）
		// 取り込まれた地の文と区切は数・順・境界を保ち，コメントは其れ等から分けて置ける位置が無い為，コメントと共に原文の儘とし，コメントの前のコードは整形する
		if(HasHash) {
			WalkAst(
				Probe.GetRoot(),
				[&](const TSNode Node) -> void {
					// コメントでないノードの読飛し
					if(!Probe.Is(Node, Core::Role::Comment)) return;
					const uint32_t Begin = OutputAt(Probe.GetStart(Node)), End = OutputAt(Probe.GetEnd(Node));
					// コメントを持つタグ（内容が始まりの前に在る最後の逐語でないコードのタグ）
					const std::vector<size_t>::const_iterator Next = BuiltAfter(Begin);
					// コードのタグの外のコメントの読飛し
					if(Next == Built.begin()) return;
					const size_t Owner = *std::prev(Next);
					const std::span<const LexemeRestoration>::iterator Found =
					std::ranges::lower_bound(Added, Begin, std::less<uint32_t>(), &LexemeRestoration::Start);
					// 区切を越えないコメントの字は，内容のコードの字に数えない
					if(Found == Added.end() || Found->Start >= End) {
						for(uint32_t At = Begin; At < End && At < BodyEndAt[Owner]; ++At) CodeLeft[Owner] -= IsStmtChar(Output[At]);
						// 終了
						return;
					}
					// コメントの始まりの原文の位置（タグの中の `%%>` は準備した本文で２字）
					uint32_t CommentAt = Tags[Owner].Body;
					for(uint32_t At = BodyAt[Owner]; At < Begin; ++At, ++CommentAt) if(!IsActionView && Text.substr(CommentAt).starts_with("%%>")) {
						++At;
						CommentAt += 2;
					}
					// 何れの読みでも直後の改行を除くコードのタグは，変換が其の改行の位置で行を改めコメントが区切を越えない為，組立も文の区切の前で行を改める
					// 但し其の行末へコメントを置けるのは，改行を持ちコメントと空白だけの内容（改行を開始の区切の後と終了の区切の前に置くタグ）の物だけで，其の他はコメントを原文の儘とする
					if(
						Tags[Owner].Kind == TagKind::Code &&
						Text.substr(Tags[Owner].Body, Tags[Owner].BodyEnd - Tags[Owner].Body).find('\n') != std::string_view::npos &&
						IsCommentOnlyText(std::string_view(Output.data() + BodyAt[Owner], Begin - BodyAt[Owner])) && std::ranges::all_of(
							Readings,
							[&](const Reading &Each) -> bool {
								// 其のタグの直後の改行を除くかの返戻
								return IsTrimmedIn(Each, Tags[Owner].Open);
							}
						)
					) {
						IsLineEnded[Owner] = true;
						IsChanged = true;
						// 終了
						return;
					}
					// コメントの始まりをタグの内容の終わりとし，其の後の行の終わり迄に始まるタグを境界の語に含める
					Tags[Owner].BodyEnd = CommentAt;
					// 変換はコメントの行の地の文を其の次のタグ迄１つの出力の文とする為，其の間のコメントタグも含める
					MarkVerbatimLine(Tags[Owner].Open + 1, CommentAt);
					IsChanged = true;
					// 終了
					return;
				}
			);
		}
		// 内容が文を持たず改行を持つタグは，行の終わりを要するコメントを其の内容の行へ置く為，改行の配置を開始の区切の後と終了の区切の前の改行とする（コメントの有無で配置を変えない，整形仕様 7.2.2，8.1.1）
		if(!IsChanged) for(const size_t Idx : Built) {
			if(CodeLeft[Idx] || IsLineFixed[Idx] || Output.find('\n', BodyAt[Idx]) >= BodyEndAt[Idx]) continue;
			IsLineFixed[Idx] = true;
			IsChanged = true;
		}
		// 構文のエラー（入力のエラーと，出力の文を置くと構文の分かれる `case` と `when` の間等の境界）は，最外のエラーの領域毎に，其の領域に内容が掛かるタグを保護して逐語とし，タグの内容に掛からない領域の出力の文の無い境界は文の区切で表す（整形仕様 3.1，5.4）
		if(!IsChanged && HasError) {
			// 境界の語を準備した本文に持つ境界（位置の昇順）
			std::vector<size_t> Words;
			for(size_t Boundary = 0; Boundary < WordAt.size(); ++Boundary) if(WordAt[Boundary] < std::numeric_limits<uint32_t>::max()) {
				Words.push_back(Boundary);
			}
			// 位置以後の最初の境界の語を持つ境界の取得
			const auto WordFrom = [&Words, &WordAt](const uint32_t Pos) -> std::vector<size_t>::const_iterator {
				// 最初の境界（無ければ終端）の返戻
				return std::ranges::lower_bound(
					Words,
					Pos,
					std::less<uint32_t>(),
					[&WordAt](const size_t Boundary) -> uint32_t {
						// 境界の語の位置の返戻
						return WordAt[Boundary];
					}
				);
			};
			// 扱ったエラーの領域の，前の境界の語の始まりと，保護したタグ（無ければ領域）の終わり
			// 後のエラーの領域は前のエラーからの回復の跡であり得，範囲が回復の仕方と改行の有無で変わる為，前のエラーを扱った後の解析で判定する（整形仕様 2.3）
			// 前後の境界の語が同じ構文の子の始まりに在れば，間のタグで開いた構文は全て閉じて居り，後のエラーは前のエラーの跡でない為，其の領域を除いて同じ解析で判定する（整形仕様 10.2）
			std::vector<std::pair<uint32_t, uint32_t>> Unsettled;
			// エラーの領域（始まりと終わり）を，其の領域に内容が掛かるタグの保護か，出力の文の無い境界の文の区切で表す
			const auto ProtectArea = [&](const uint32_t Begin, const uint32_t End) -> void {
				// 文の区切で表せない領域の為にタグを保護出来るか（準備した本文の外の，試行のメソッドの終わりの領域は，前の何れの領域の跡でもあり得る為，他に変えた物が無い時に限る）
				const bool CanBorrow = !IsChanged || Unsettled.empty() && Begin < End;
				// 領域に内容が掛かるタグ（内容が始まりの前に在る最後のタグと，領域の中で内容が始まるタグ）
				const std::vector<size_t>::const_iterator Next = BuiltAfter(Begin);
				std::vector<size_t> Owners;
				if(Next != Built.begin() && Begin < BodyEndAt[*std::prev(Next)]) Owners.push_back(*std::prev(Next));
				for(std::vector<size_t>::const_iterator At = Next; At != Built.end() && BodyAt[*At] < End; ++At) Owners.push_back(*At);
				if(Owners.empty()) {
					// 内容の掛からない領域の境界の語は，出力の文の無い物を文の区切とする
					bool IsSeparated = false;
					for(std::vector<size_t>::const_iterator Word = WordFrom(Begin); Word != Words.end() && WordAt[*Word] < End; ++Word) {
						if(DoesEmit[*Word] || IsSilentBoundary[*Word]) continue;
						IsSilentBoundary[*Word] = true;
						ErrorSilent.push_back(*Word);
						IsSeparated = true;
						IsChanged = true;
					}
					// 文の区切で表せない領域は，領域が読み飛ばした文の区切で，其の直後に語に置ける内容が始まる時は，構文に続かない其の内容のタグとし，其の他は前の最後のタグ（無ければ最初のタグ）を保護する
					if(CanBorrow && !IsSeparated && !Built.empty()) {
						const bool IsNextUnread =
						Next != Built.end() && End <= BodyAt[*Next] && Output.find_first_not_of(" \t\r\n", End) >= BodyAt[*Next] && CanUseWord(*Next);
						Owners.push_back(IsNextUnread || Next == Built.begin() ? *Next : *std::prev(Next));
					}
				}
				for(const size_t Owner : Owners) {
					IsChanged = true;
					// 改行の有無は変換が内容の後に置く文の区切を変える為，原文の儘とする
					if(CanUseWord(Owner)) {
						IsWordTag[Owner] = true;
						IsLineFixed[Owner] = true;
						continue;
					}
					MarkVerbatimTag(Tags[Owner], Tags[Owner].Body, Tags[Owner].BodyEnd);
					IsErrorTag[Owner] = true;
				}
				if(!Owners.empty()) {
					for(const size_t Boundary : ErrorSilent) IsSilentBoundary[Boundary] = false;
					ErrorSilent.clear();
				}
				const std::vector<size_t>::const_iterator After = WordFrom((Owners.empty() ? Begin : BodyAt[Owners.front()]) + 1);
				Unsettled.push_back({After == Words.begin() ? 0 : WordAt[*std::prev(After)], Owners.empty() ? End : BodyEndAt[Owners.back()]});
				// 終了
				return;
			};
			// 終端を持たないヒアドキュメントは，パーサーが入力の終わりを終端と読み，エラーの領域を持たない為，其の開始から終端の位置迄をエラーの領域とする（整形仕様 5.4）
			if(Missing) ProtectArea(OutputAt(Missing->first), OutputAt(Missing->second));
			// 前のエラーの跡であり得るエラーを読み飛ばす為の，エラーの領域を扱った親
			std::unordered_set<const void *> HandledParents;
			// エラーを持つ構文毎の，フィールドを持つ子の始まり（原文順）
			std::unordered_map<const void *, std::vector<uint32_t>> FieldStarts;
			WalkChildrenCursor(
				Probe.GetRoot(),
				[&](const TSNode Node, const TSNode Parent) -> bool {
					if(!ts_node_is_error(Node) && !ts_node_is_missing(Node)) {
						// 境界の語の前で，開いた構文が全て閉じて居る領域の除去
						if(!Unsettled.empty() && Probe.GetEnd(Node) - Probe.GetStart(Node) == 1) {
							const uint32_t Start = OutputAt(Probe.GetStart(Node));
							const std::vector<size_t>::const_iterator Word = WordFrom(Start);
							const bool IsWord = Word != Words.end() && WordAt[*Word] == Start;
							while(IsWord && !Unsettled.empty() && Unsettled.back().second <= Start) {
								const uint32_t Prior = static_cast<uint32_t>(WrapHead.size()) + Unsettled.back().first;
								if(Probe.GetStart(ts_node_first_child_for_byte(Parent, Prior)) != Prior) break;
								Unsettled.pop_back();
							}
							if(Unsettled.empty()) HandledParents = std::unordered_set<const void *>();
						}
						// エラーを含まないノードの読飛しと，エラーを含むノードの子への走査の継続の返戻
						return ts_node_has_error(Node);
					}
					// 前のエラーの跡であり得る，同じ親のエラーの読飛し
					if(!HandledParents.insert(Parent.id).second) return false;
					// 欠落した語は其れを要する構文の範囲をエラーの領域とする
					TSNode Area = ts_node_is_missing(Node) ? Parent : Node;
					// エラーの領域が畳めなかった前の語の後に読み飛ばした語のエラーの領域を持つ時は，読飛しの始まり（解析の止まった所）からをエラーの領域とする
					// 畳めなかった前の語の範囲は回復の跡で，タグの中の改行の数で変わる為（整形仕様 2.3）
					for(bool IsNested = !ts_node_is_missing(Node); IsNested;) {
						IsNested = false;
						ForEachChild(
							Area,
							[&](const TSNode Inner) -> bool {
								IsNested = ts_node_is_error(Inner);
								if(IsNested) Area = Inner;
								// エラーを含む最初の子迄の走査の継続の返戻
								return !ts_node_has_error(Inner);
							}
						);
					}
					// 何れの読みでも読めない入力（エラーが入力のエラー）で，エラーの後の語を回復がエラーの前の構文のフィールドへ取り込んだ時は，其の構文をエラーの領域とする（エラーを越える束縛を証明に使わない，整形仕様 5.4）
					// 取り込んだ語が出力の文の無い境界の語（変換に無い語）なら，変換で其の位置に来る次のタグの最初の語迄をエラーの領域とする
					uint32_t AreaEnd = OutputAt(Probe.GetEnd(Area));
					const TSNode Outer = IsUnreadable && ts_node_is_error(Area) ? ts_node_parent(Area) : TSNode{};
					if(!ts_node_is_null(Outer)) {
						const auto [Fields, IsNew] = FieldStarts.try_emplace(Outer.id);
						if(IsNew) if(HeldCursor Cursor(Outer); ts_tree_cursor_goto_first_child(&Cursor)) {
							do if(ts_tree_cursor_current_field_name(&Cursor)) {
								Fields->second.push_back(ts_node_start_byte(ts_tree_cursor_current_node(&Cursor)));
							} while(ts_tree_cursor_goto_next_sibling(&Cursor));
						}
						if(
							const std::vector<uint32_t>::const_iterator Bound = std::ranges::lower_bound(Fields->second, Probe.GetEnd(Area));
							Bound != Fields->second.end()
						) {
							const uint32_t BoundAt = OutputAt(*Bound);
							Area = Outer;
							AreaEnd = OutputAt(Probe.GetEnd(Area));
							const std::vector<size_t>::const_iterator Word = WordFrom(BoundAt), After = BuiltAfter(BoundAt);
							if(Word != Words.end() && WordAt[*Word] == BoundAt && !DoesEmit[*Word] && After != Built.end()) {
								AreaEnd = std::max(AreaEnd, BodyAt[*After] + 1);
							}
						}
					}
					ProtectArea(OutputAt(Probe.GetStart(Area)), AreaEnd);
					// エラーの領域の子へ降りない事の返戻
					return false;
				}
			);
		}
		// 準備した本文のエラーを扱い終えた後，各読みの最外のエラーの領域に掛かるタグを保護する
		if(!IsChanged) for(const size_t Own : ReadingErrorTags) {
			if(Tags[Own].Kind != TagKind::Comment) IsErrorTag[Own] = true;
			if(IsVerbatimTag[Own]) continue;
			if(Tags[Own].Kind == TagKind::Comment) MarkVerbatim(Tags[Own].Open, Tags[Own].Close);
			else MarkVerbatimTag(Tags[Own], Tags[Own].Body, Tags[Own].BodyEnd);
			IsChanged = true;
		}
		// 改行を持つ内容の語は，最上位の外では終了の区切の前のインデントで内容が改行で終わらなく為り，変換が文の区切を足す為，区切と共に逐語とする
		if(!IsChanged) {
			for(const size_t Idx : Built) {
				if(!IsWordTag[Idx] || Output.find('\n', BodyAt[Idx]) >= BodyEndAt[Idx]) continue;
				const uint32_t At = static_cast<uint32_t>(Output.find_first_not_of(" \t\r\n", BodyAt[Idx]));
				if(
					const TSNode Word = ts_node_named_descendant_for_byte_range(Probe.GetRoot(), At, At + 1);
					ts_node_eq(ts_node_parent(Word), Probe.GetRoot())
				) continue;
				MarkVerbatimTag(Tags[Idx], Tags[Idx].Body, Tags[Idx].BodyEnd);
				IsChanged = true;
			}
		}
		if(!IsChanged) break;
		// 準備の記録の取消と再度の組立
		Restorations.resize(RestorationBase);
		Batches.resize(BatchBase);
		Output = Build();
	}
	// 逐語としたタグを除いて構文の分かれる入力は，逐語の範囲の外のトークンの境界を保つ配置を表せない為，準備の記録を取り消す
	if(HasError && std::ranges::any_of(IsVerbatimTag, std::identity())) {
		Restorations.resize(RestorationBase);
		Batches.resize(BatchBase);
		Escaped.erase(Escaped.begin() + static_cast<std::ptrdiff_t>(EscapedBase), Escaped.end());
		// 変えない事の返戻
		return std::nullopt;
	}
	// 何れの読みでも読めない入力は，エラーで保護したタグの位置を部分整形の保護の位置とする（整形仕様 5.4）
	// 読める読みが在る入力は其の読みで構文が定まり入力のエラーを持たない為，組立が表せない内容を原文の儘とし，完全整形とする（整形仕様 3.1）
	if(IsUnreadable) for(size_t Idx = 0; Idx < Tags.size(); ++Idx) if(IsErrorTag[Idx]) UnreadableOffsets.push_back(Tags[Idx].Open);
	// 組立のプログラムがエラーを持たない読めない入力は，エラーが逐語としたタグの中に在る為，逐語としたコードのタグを保護の位置とする（整形仕様 5.4）
	if(IsUnreadable && UnreadableOffsets.empty()) for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
		if(IsVerbatimTag[Idx] && Tags[Idx].Kind != TagKind::Comment) UnreadableOffsets.push_back(Tags[Idx].Open);
	}
	// 準備した本文の返戻
	return Output;
}

/**
 * サーバー側のタグを区別しない通常の読みの，文と文字列の収集関数（整形仕様 5.2）
 * エラーを持つ文と，文字列とコメントの外の引用符を含む最も内側の文と，読み直してブロックコメントへ置き換えた文を，読めない物とする
 * 木のノード数 N，本文の長さ L と入力の位置を求める費用 Q に対し O(N + L + Q)
 * @param Src 解析結果
 * @param Input 読み直す前の本文
 * @return 文と，文に属する引用符の位置（エラーが囲みを失わせた，文に属さない物を除く）
 * @throws std::bad_alloc 文又は引用符の位置の列を確保出来ない場合
 * @throws std::length_error 文又は引用符の位置の列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
ParseAdapter::QuoteReading ParseAdapter::ReadQuotes(const ParsedTree &Src, const std::string_view Input) {
	QuoteReading Reading;
	const TSNode Root = Src.GetRoot();
	std::vector<uint32_t> Open; // 走査中のノードを含む文の番号（内側の物が後）
	WalkChildrenCursor(
		Root,
		[&Src, &Reading, &Open, Input, Root](const TSNode Node, const TSNode Parent) -> bool {
			const uint32_t Start = Src.OffsetInInput(Src.GetStart(Node)), End = Src.OffsetInInput(Src.GetEnd(Node), true);
			while(!Open.empty() && Reading.Stmts[Open.back()].first <= Start) Open.pop_back();
			if(Start < End && (Src.Is(Parent, Core::Role::StmtHost) || ts_node_eq(Parent, Root) && !ts_node_is_error(Root))) {
				Open.push_back(static_cast<uint32_t>(Reading.Stmts.size()));
				Reading.Stmts.emplace_back(End, !ts_node_has_error(Node));
			}
			if(Src.Is(Node, Core::Role::Comment)) {
				const std::string_view Text = Input.substr(Start, End - Start);
				if(Text != Src.GetView(Node)) {
					for(size_t Pos = Text.find_first_of("\"'"); Pos != std::string_view::npos; Pos = Text.find_first_of("\"'", Pos + 1)) {
						for(std::vector<std::pair<uint32_t, uint32_t>> *const Quotes : {&Reading.Openings, &Reading.Closings}) {
							Quotes->emplace_back(Start + static_cast<uint32_t>(Pos), static_cast<uint32_t>(Reading.Stmts.size()));
						}
					}
					Reading.Stmts.emplace_back(End, false);
				}
				// コメントの内側へ降りない事の返戻
				return false;
			}
			if(Src.Is(Node, Core::Role::StrLikeAll) && !ts_node_has_error(Node)) {
				if(!Open.empty()) {
					Reading.Openings.emplace_back(Start, Open.back());
					Reading.Closings.emplace_back(End - 1, Open.back());
				}
				// 読めた文字列の内側へ降りない事の返戻
				return false;
			}
			const bool IsLeaf = !ts_node_child_count(Node);
			// 語の中又は語に密着する引用符は，タグの本文を通常の文字列の区切と読み違え得る（整形仕様 5.2）
			if(
				!Open.empty() && IsLeaf && (
					Src.GetView(Node).find_first_of("\"'") != std::string_view::npos ||
					Src.Is(Node, Core::Role::UnitText) && End < Input.size() && (Input[End] == '"' || Input[End] == '\'')
				)
			) {
				Reading.Openings.emplace_back(Start, Open.back());
				Reading.Stmts[Open.back()].second = false;
			}
			// 子を持つノードの内側へ降りる事の返戻
			return !IsLeaf;
		}
	);
	// 収集した読みの返戻
	return Reading;
}

/**
 * 文字列の区切と同じ引用符を中に持つサーバー側のタグの終端の取得関数（整形仕様 5.2）
 * タグの終わりが，通常の文字列の外に在る時は，タグと読まない
 * 通常の読みで，タグの途中で閉じた文字列を含む文が読めるか，タグの終わりより前に終わる時は，`"{{a""}}"` の様に別々の文字列とし，タグと読まない
 * 但し，タグの終わりより前の最後の引用符が読めない文に在る時は，`"{{ "a;b" }}"` の様に引用符の中に文の区切を持つタグと読む
 * 其の他の時は，別の処理系がタグを文字列より先に読む入力とし，タグの中の引用符は文字列を閉じない
 * タグの種類の数 T，テキストの長さ L，通常の読みの引用符の数 S と，同じテキストで位置を増やす順の呼出の数 C に対し，全ての呼出の合計で O(T(C + L) + C log(S + 1))
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 文字列の本文の位置（同じ走査の前の呼出の位置より後）
 * @param Quote 文字列の区切の引用符
 * @param Normal 同じ位置の通常の読み（無ければ，通常の読みを調べる前のタグの候補を返す）
 * @param Scan 同じ走査の呼出が共有する次の出現の位置
 * @return タグの閉じの後の位置（其の様なタグの始まりでなければ無い）
 * @throws std::bad_alloc 閉じの位置の列を確保出来ない場合
 */
std::optional<size_t> ParseAdapter::FindQuotedServerTagEnd(
	const ReadingRules &Reading,
	const std::string_view Text,
	const size_t Pos,
	const char Quote,
	const QuoteReading *const Normal,
	ServerTagScan &Scan
) {
	const std::vector<std::pair<std::string_view, std::string_view>>::const_iterator Tag = std::ranges::find_if(
		Reading.ServerTags,
		[Text, Pos](const std::pair<std::string_view, std::string_view> &Entry) -> bool {
			// 位置がタグの開きかの返戻
			return Text.substr(Pos).starts_with(Entry.first);
		}
	);
	// タグの開きでない位置の返戻
	if(Tag == Reading.ServerTags.end()) return std::nullopt;
	const size_t Body = Pos + Tag->first.size();
	// 前の呼出で求めた出現が本文の始まりより前に在る時だけ，次の出現を探す
	const auto FindNext = [Text, Body](const std::string_view Word, size_t &Next) -> size_t {
		if(Next < Body) Next = Text.find(Word, Body);
		// 本文の始まり以後の最初の出現の返戻
		return Next;
	};
	Scan.Closers.resize(Reading.ServerTags.size());
	const size_t Close = FindNext(Tag->second, Scan.Closers[static_cast<size_t>(Tag - Reading.ServerTags.begin())]);
	const size_t Inner = FindNext(std::string_view(&Quote, 1), Scan.Quotes[Quote == '"']);
	// 行の中に閉じの無いタグと，区切と同じ引用符を持たないタグの返戻（文字列は行を跨がない）
	if(Close == std::string_view::npos || Close > FindNext("\n", Scan.LineEnd) || Inner >= Close) return std::nullopt;
	const size_t End = Close + Tag->second.size();
	if(Normal) {
		// タグの終わりより前に始まる最後の通常の文字列（タグの始まりを含む文字列が在る為，必ず在る）
		const uint32_t LastEnd =
		std::prev(std::ranges::lower_bound(Normal->Strings, End, std::less<size_t>(), &std::pair<uint32_t, uint32_t>::first))->second;
		// 文字列の外の，タグの閉じと同じ綴りの返戻
		if(LastEnd < End) return std::nullopt;
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Str =
		std::ranges::lower_bound(Normal->Closings, Inner, std::less<size_t>(), &std::pair<uint32_t, uint32_t>::first);
		if(Str != Normal->Closings.end() && Str->first == Inner) {
			const auto &[StmtEnd, IsReadable] = Normal->Stmts[Str->second];
			// タグの終わりより前の最後の引用符を含む文（途中で閉じた文字列が在る為，必ず在る）
			const uint32_t LastStmt =
			std::prev(std::ranges::lower_bound(Normal->Openings, End, std::less<size_t>(), &std::pair<uint32_t, uint32_t>::first))->second;
			// 通常の読みで成立する別々の文字列の返戻
			if((IsReadable || StmtEnd < End) && Normal->Stmts[LastStmt].second) return std::nullopt;
		}
	}
	// タグの閉じの後の位置の返戻
	return End;
}

/**
 * CSS 系の行コメントの行境界と文字列のバックスラッシュ・サーバー側のタグを解析前に準備する関数
 * 行境界は LF に揃え，エスケープしたバックスラッシュの２字目は原文に無い制御文字へ置き換えて出力時に戻す
 * 通常の読みで成立しないサーバー側のタグの中の，文字列の区切と同じ引用符は，文字列を閉じない字へ置き換えて投影時に戻す
 * 引用文字列・ブロックコメント・引用符の無い `url` の本文の行境界は変えない
 * ソースの長さ L，サーバー側のタグの種類の数 T，通常の読みの引用符の数 S と制御文字の選択の費用 Q に対し O((T + log(S + 1))L + Q)
 * @param Profile 対象の文法
 * @param Src 原文（改行は LF へ正規化済）
 * @param Normal タグを置き換えずに準備した本文の通常の読み（無ければタグを置き換えない）
 * @param HasCutTag 通常の読みを調べるタグが在れば `true` にする値（`Normal` が無い時だけ）
 * @param Strings 其の様なタグを持つ最初の文字列から後の，通常の文字列の範囲の格納先（`Normal` が無い時だけ）
 * @param Marker 置き換えた制御文字の格納先（置き換えなければ '\0'）
 * @param Restorations 置き換えた引用符の位置と綴りの格納先（原文順）
 * @return 準備した原文（変更が無ければ空，マーカーを選べなければ無い）
 * @throws std::bad_alloc 原文のコピー又は文字列の範囲を確保出来ない場合
 * @throws std::length_error 原文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::PrepareCssSrc(
	const GrammarProfile &Profile,
	const std::string &Src,
	const QuoteReading *const Normal,
	bool &HasCutTag,
	std::vector<std::pair<uint32_t, uint32_t>> &Strings,
	unsigned char &Marker,
	std::vector<LexemeRestoration> &Restorations
) {
	// 保護用のマーカーの準備
	Marker = '\0';
	const ReadingRules &Reading = Profile.GetReading();
	const Core::NotationRules &Notation = Profile.GetRules().Notation;
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// 解析前の準備を要するテキストの無い原文の返戻
	if(
		Src.find("\\\\") == std::string::npos &&
		!(Reading.ShouldNormalizeLineCommentBreaks && Core::CommentRepository::HasLineCommentBreak(Notation, Src)) &&
		std::ranges::none_of(
			Reading.ServerTags,
			[&Src](const std::pair<std::string_view, std::string_view> &Tag) -> bool {
				// タグの開きの有無の返戻
				return Src.find(Tag.first) != std::string::npos;
			}
		)
	) return std::string();
	std::string Output;
	ServerTagScan Scan;
	std::unordered_set<size_t> Unclosed; // 閉じを欠くと分かった波括弧の後の位置
	const size_t Size = Src.size();
	for(size_t Pos = 0; Pos < Size;) {
		const unsigned char Char = Src[Pos];
		// ブロックコメントの本文の読飛し
		if(!Src.compare(Pos, BlockOpen.size(), BlockOpen)) {
			const size_t End = Src.find(BlockClose, Pos + BlockOpen.size());
			Pos = End == std::string::npos ? Size : End + BlockClose.size();
			continue;
		}
		// 行コメントの最初の行境界を揃え，其の後はコードとして読む
		if(Notation.IsAvailable(CommentNotation::SlashLine) && !Src.compare(Pos, LineOpen.size(), LineOpen)) {
			Pos += LineOpen.size();
			while(Pos < Size && Src[Pos] != '\n') {
				const bool IsBreak = Reading.ShouldNormalizeLineCommentBreaks && std::ranges::any_of(
					Notation.LineCommentBreaks,
					[&Src, Pos](const std::string_view Break) -> bool {
						return Break.size() == 1 && Src[Pos] == Break.front();
					}
				);
				if(IsBreak) {
					if(Output.empty()) Output = Src;
					Output[Pos++] = '\n';
					break;
				}
				++Pos;
			}
			continue;
		}
		// 引用符の無い値の本文の斜線をコメントと読まない
		if(const std::optional<size_t> End = FindUnquotedUrlEnd(Reading, Src, Pos)) {
			Pos = *End;
			continue;
		}
		if(Char != '"' && Char != '\'') {
			Pos = std::min(Pos + static_cast<size_t>(Char == '\\') + 1, Size);
			continue;
		}
		// 引用文字列の補間・サーバー側のタグとエスケープの読取
		const uint32_t Start = static_cast<uint32_t>(Pos++);
		const char Quote = static_cast<char>(Char);
		bool CanInterpolate = !Reading.ValueInterpolationOpen.empty(); // 補間を読むか（閉じを欠く補間から後は，文字列の普通の字と読む）
		while(Pos < Size && Src[Pos] != Char && Src[Pos] != '\n') {
			if(CanInterpolate && std::string_view(Src).substr(Pos).starts_with(Reading.ValueInterpolationOpen)) {
				const size_t End = FindValueInterpolationEnd(Reading, Src, Pos, &Unclosed);
				CanInterpolate = End != std::string_view::npos;
				if(CanInterpolate) Pos = End;
				continue;
			}
			const std::optional<size_t> End =
			Normal || !HasCutTag ? FindQuotedServerTagEnd(Reading, Src, Pos, Quote, Normal, Scan) : std::nullopt;
			HasCutTag = HasCutTag || End;
			if(Normal && End) {
				if(Output.empty()) Output = Src;
				for(size_t At = Pos; At < *End; ++At) {
					// 文字列を閉じないエスケープした引用符は，引用符を揃える時の判定が読む為，置き換えない
					if(Src[At] == '\\') ++At;
					else if(Src[At] == Quote) {
						Output[At] = 'a';
						Restorations.push_back({static_cast<uint32_t>(At), static_cast<uint32_t>(At + 1), std::string(1, Quote), false});
					}
				}
				Pos = *End;
				continue;
			}
			if(Src[Pos] != '\\' || Pos + 2 > Size) {
				++Pos;
				continue;
			}
			if(Reading.ShouldMaskEscapedBackslashes && Src[Pos + 1] == '\\') {
				// マーカーを選べず誤読を修復出来ない事の返戻
				if(!Marker && !(Marker = TextEdit::AbsentControlChar(Src))) return std::nullopt;
				if(Output.empty()) Output = Src;
				Output[Pos + 1] = Marker;
			}
			Pos += 2;
		}
		if(Pos < Size) ++Pos;
		if(!Normal && HasCutTag) Strings.emplace_back(Start, static_cast<uint32_t>(Pos));
	}
	// 準備した原文の返戻
	return Output;
}

/**
 * トークン化前に展開する Unicode のエスケープの値の読取関数（Java のバックスラッシュと１個以上の `u` に続く１６進４桁）
 * 連続する u の数 U に対し O(U + 1)（１６進桁の走査は最大４回）
 * @param Src テキスト
 * @param Pos バックスラッシュの位置（読んだエスケープの終わりへ進める）
 * @return エスケープの UTF-16 の値（バックスラッシュと `u` で始まらなければ無い，桁不足なら範囲外の値）
 */
std::optional<char32_t> ParseAdapter::ReadUnicodeEscape(const std::string_view Src, size_t &Pos) {
	// エスケープで始まらないテキストの返戻
	if(Pos + 2 > Src.size() || Src[Pos] != '\\' || Src[Pos + 1] != 'u') return std::nullopt;
	// 重ねた u の読飛し
	size_t Digits = Pos + 1;
	while(Digits < Src.size() && Src[Digits] == 'u') ++Digits;
	// 桁不足を範囲外の値で示す事の返戻
	if(Digits + 4 > Src.size()) return 0X110000; // Unicode エスケープは４桁，範囲外の値は不正の番兵
	// １６進４桁の値
	char32_t Val = 0;
	// 各１６進桁の走査
	for(size_t Digit = 0; Digit < 4; ++Digit) { // Unicode エスケープの１６進４桁
		// 現在の桁
		const unsigned char Char = Src[Digits + Digit];
		const int Hex = Char >= '0' && Char <= '9' ?
		Char - '0' :
		Char >= 'a' && Char <= 'f' ? Char + 10 - 'a' : Char >= 'A' && Char <= 'F' ? Char + 10 - 'A' : -1;
		// 桁不足の返戻
		if(Hex < 0) return 0X110000; // Unicode の最大値を超える不正の番兵
		// 次の桁の取込
		Val = Val << 4 | static_cast<char32_t>(Hex); // １６進１桁分の桁送
	}
	// エスケープ終端への移動
	Pos = Digits + 4; // １６進４桁を消費した位置
	// 読んだ値の返戻
	return Val;
}

/**
 * テキストの段の解析用の入力の準備関数（整形仕様 5.2，解析の前に原文のテキストで行う可逆な保護）
 * C / C++ は行継続とディレクティブ，CSS は文字列内のバックスラッシュ，Ruby は誤読する行頭の式を保護する
 * 原文長 B，挿入数 K，準備の呼出の総費用 Q に対し O(B + Q + K log(K + 1))
 * @param Profile 対象の文法
 * @param Src 原文（改行は LF へ正規化済）
 * @param HasDataBoundary 入力で確定したデータ境界を末尾に持つコードか
 * @param Prepared 準備の結果の格納先（本文を除くメンバーへ書く）
 * @return 準備した原文（変更が無ければ空，マーカーを選べないか試行解析を完了出来ない場合は無い）
 * @throws std::bad_alloc 本文又は位置の対応を確保出来ない場合
 * @throws std::length_error 本文が文字列の最大長を超える場合
 * @throws FormatLimitExceeded テンプレートの試行解析が上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<std::string> ParseAdapter::PrepareSrc(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary,
	ParsePreparation &Prepared
) {
	// テキストの段の解析用の入力の準備関数（整形仕様 5.2，解析の前に原文のテキストで行う可逆な保護）
	Prepared.Marker = '\0';
	Prepared.UnreadableOffsets.clear();
	Prepared.UnreadableSpans.clear();
	const Core::SyntaxRules &Rules = Profile.GetRules();
	const ReadingRules &Reading = Profile.GetReading();
	// テンプレートは処理系の変換したプログラムの文境界へ対応付ける
	std::string Template;
	if(Reading.HasTemplateTags) {
		std::optional<std::string> Converted = PrepareTemplateSrc(
			Profile,
			Src,
			HasDataBoundary,
			Prepared.Escaped,
			Prepared.Edits,
			Prepared.Restorations,
			Prepared.UnreadableOffsets,
			nullptr
		);
		// 準備出来ないテンプレートの返戻
		if(!Converted) return std::nullopt;
		Template = std::move(*Converted);
	}
	if(Rules.HasLineDirectives) {
		// C / C++ の準備した原文の返戻
		return PrepareCSrc(Reading, Src, Rules.Notation.LineSplices, Rules.Notation.CanSpliceAfterSpaces, Prepared);
	}
	if(!Reading.TrailingDataMarker.empty()) {
		const std::string &Code = Reading.HasTemplateTags ? Template : Src;
		std::optional<ParsedTree> Trial;
		std::vector<std::pair<uint32_t, uint32_t>> Parens;
		ReadTrailingDataMarker(Profile, Code, HasDataBoundary, Trial, Parens, Prepared.Reason);
		// 試行解析を完了出来なかった場合の返戻
		if(Prepared.Reason != FailureReason::None) return std::nullopt;
		// 括弧はトークンの間にだけ挟み，原文の名前・リテラル・コメントは変更しない
		std::vector<std::pair<uint32_t, char>> Insertions;
		for(const auto &[Begin, End] : Parens) {
			Insertions.emplace_back(Begin, '(');
			Insertions.emplace_back(End, ')');
		}
		std::ranges::sort(Insertions);
		// 誤読される通常の式が無い場合の返戻
		if(Insertions.empty()) return Template;
		// 記録済の置換とコメントタグの位置を，前に挟む括弧の数だけ後へ移す
		const auto CountUntil = [&Insertions](const uint32_t Pos) -> uint32_t {
			// 位置迄に挟む括弧の数の返戻
			return static_cast<uint32_t>(
				std::ranges::upper_bound(Insertions, Pos, std::less<uint32_t>(), &std::pair<uint32_t, char>::first) - Insertions.begin()
			);
		};
		for(LexemeRestoration &Restoration : Prepared.Restorations) {
			Restoration.End += CountUntil(Restoration.End - 1);
			Restoration.Start += CountUntil(Restoration.Start);
		}
		for(EscapedComment &Comment : Prepared.Escaped) Comment.Pos += CountUntil(Comment.Pos);
		std::string Text;
		Text.reserve(Code.size() + Insertions.size());
		size_t Copied = 0;
		for(const auto &[Pos, Token] : Insertions) {
			Text.append(Code, Copied, Pos - Copied);
			const size_t At = Text.size();
			Text += Token;
			RecordPreparationEdit(At, At, 1, Prepared.Edits);
			Copied = Pos;
		}
		Text.append(Code, Copied, std::string::npos);
		// トークンの位置を保護した原文の返戻
		return Text;
	}
	// 準備を要しない原文の返戻
	if(!Reading.ShouldMaskEscapedBackslashes && !Reading.ShouldNormalizeLineCommentBreaks) return std::string();
	bool HasCutTag = false;
	std::vector<std::pair<uint32_t, uint32_t>> Strings;
	std::optional<std::string> Text =
	PrepareCssSrc(Profile, Src, nullptr, HasCutTag, Strings, Prepared.Marker, Prepared.Restorations);
	// 通常の読みを調べるタグを持たない準備の結果の返戻
	if(!Text || !HasCutTag) return Text;
	// 通常の読みで成立しない所だけを，タグとして読み直す
	const std::string &Input = Text->empty() ? Src : *Text;
	ParsedTree Trial(Profile, Input);
	std::vector<uint32_t> Misreads; // 読み直した構文の位置（位置の保護は，タグを読んだ後の本文の修復が行う）
	RepairMisreadCssMarks(Trial, Misreads);
	// 通常の読みを得れない場合の返戻
	if((Prepared.Reason = GetTrialFailure(Trial)) != FailureReason::None) return std::nullopt;
	QuoteReading Normal = ReadQuotes(Trial, Input);
	Normal.Strings = std::move(Strings);
	// タグとして読み直した原文の返戻
	return PrepareCssSrc(Profile, Src, &Normal, HasCutTag, Strings, Prepared.Marker, Prepared.Restorations);
}

/**
 * 途中から後を属性と読んだタグの名前の位置の収集関数（整形仕様 5.2，5.4）
 * タグの名前は空白・`/`・`>` の手前迄の為，名前に密着する属性は名前の続きで，パーサーは別の名前の要素を読んで居る（`<br.>` を `br` の要素と読む等）
 * ノード数 N に対し O(N)
 * @param Src 親子表を記録済の解析結果
 * @param Offsets 名前の続きの入力での位置の格納先
 * @throws std::bad_alloc 位置の格納先を確保出来ない場合
 * @throws std::length_error 位置の格納先の要素数上限を超える場合
 */
void ParseAdapter::CollectSplitTagNames(const ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	const GrammarProfile &Profile = Src.GetProfile();
	// タグの名前か属性を持たない文法の終了
	if(!Profile.FindSymbolWithRole(Core::Role::TagNameNode) || !Profile.FindSymbolWithRole(Core::Role::Attribute)) return;
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx);
		for(size_t Part = 1; Part < Parts.size(); ++Part) {
			if(
				Profile.GetKindOf(Parts[Part].Symbol).Roles.test(static_cast<size_t>(Core::Role::Attribute)) &&
				Profile.GetKindOf(Parts[Part - 1].Symbol).Roles.test(static_cast<size_t>(Core::Role::TagNameNode)) &&
				Parts[Part].GetStart() == Parts[Part - 1].End
			) Offsets.push_back(Src.OffsetInInput(Parts[Part].GetStart()));
		}
	}
	// 終了
	return;
}

/**
 * 開いた要素の名前又は読取状態をパーサーが失い読み違えた位置の取得関数（整形仕様附属書 A.1 の tree-sitter-html の制限）
 * tree-sitter-html のスキャナーは開いた要素の並びを１０２４バイトのシリアライズ領域へ書き，収まらない要素から後の名前を失う
 * 文法の拡張は，名前又は読取状態を失った後の最初の読取の位置へ幅の無いノードを１つ置き，スキャナーが決めた喪失の事実を解析結果に残す
 * 喪失の位置と，エラーの終了タグ又はエラー領域の双方を持つ解析結果を，名前を失い読み違えた物とする
 * ノード数 V に対し O(V)
 * @param Src 解析済のソース (HTML)
 * @return 名前を失った最初の位置（喪失とエラーの何れかが無ければ空）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::optional<uint32_t> ParseAdapter::LostHtmlElementMisreadAt(const ParsedTree &Src) {
	std::optional<uint32_t> LostAt; // 名前を失った最初の位置
	bool IsMisread = ts_node_has_error(Src.GetRoot()); // エラーの終了タグ又はエラー領域を持つか
	// ノードを１つのカーソルで前順に辿り，名前を失った位置のノードとエラーの終了タグを探す
	HeldCursor Cursor(Src.GetRoot());
	while(true) {
		const TSNode Node = ts_tree_cursor_current_node(&Cursor);
		if(!LostAt && Src.Is(Node, Core::Role::LostElementNames)) LostAt = Src.OffsetInInput(Src.GetStart(Node));
		IsMisread = IsMisread || Src.Is(Node, Core::Role::ErroneousEndTag);
		// 名前を失い読み違えた位置の返戻
		if(LostAt && IsMisread) return LostAt;
		if(ts_tree_cursor_goto_first_child(&Cursor)) continue;
		// 子の無いノードの後は，次の兄弟又は祖先の次の兄弟へ進み，根へ戻れば読み違えて居ない事の返戻
		while(!ts_tree_cursor_goto_next_sibling(&Cursor)) if(!ts_tree_cursor_goto_parent(&Cursor)) return std::nullopt;
	}
}

/**
 * ディレクティブで分かれた行と制御文の誤読の収集関数（整形仕様 5.3, 5.4, 6.5.1）
 * 条件付前処理の枝と文・宣言の並びは子を１つずつ別の行に置く為，エラー領域の中で始まり，同じ論理行のコメントでないトークンを，自分を含む最も内側の子の外に持つディレクティブは，１論理行の中を別の構文に分けた誤読とする（列挙型の枝の `#define B B` の `B` を列挙子と読む等）
 * 行の最初の記号で始まるディレクティブの名前に名前の字が密着する行も，１つの名前を途中で分けた誤読とする（`#ifdef` を `#if` と `def` と読む等）
 * ノード数 N と本文長 B に対し O(N + B) と入力の位置への変換費用
 * @param Src 親子表を記録済の解析結果
 * @param Offsets 論理行又は制御文の開始の入力での位置の格納先
 * @param Spans 論理行又は制御文の入力での範囲の格納先
 * @throws std::bad_alloc 作業列又は，位置・範囲の格納先を確保出来ない場合
 * @throws std::length_error 作業列又は，位置・範囲の格納先の要素数上限を超える場合
 */
void ParseAdapter::CollectSplitDirectives(
	const ParsedTree &Src,
	std::vector<uint32_t> &Offsets,
	std::vector<UnreadableSpan> &Spans
) {
	const Core::SyntaxRules &Rules = Src.GetRules();
	const char Mark = static_cast<char>(Rules.SpaceableDirectiveMark);
	// ディレクティブを持たない文法の終了
	if(!Mark && !Src.GetProfile().FindSymbolWithRole(Core::Role::HardLineDirective)) return;
	const bool HasTreeError = ts_node_has_error(Src.GetRoot());
	const std::string_view Text = Src.GetCodeText();
	// 行の最初に在る位置かの判定
	const auto IsLineHead = [Text](const uint32_t Start) -> bool {
		const size_t Before = Start ? Text.find_last_not_of(" \t", Start - 1) : std::string_view::npos;
		// 前に行の字が無いかの返戻
		return Before == std::string_view::npos || Text[Before] == '\n';
	};
	// 枝又は文・宣言の並びの直下の子の内，夫々のノードを含む最も内側の物の終わり
	std::vector<uint32_t> ItemEnds(HasTreeError ? Src.GetRelationCount() : 0);
	// 外側へ結んだ `else` より近い，閉じて居ない `if` が何れかの経路の末尾に残るかの判定
	std::vector<std::pair<TSNode, uint32_t>> Pending;
	const auto HasOpenIf = [&Src, &Pending](const TSNode Body) -> bool {
		Pending.clear();
		Pending.emplace_back(Body, 0);
		while(!Pending.empty()) {
			const auto [Part, Closed] = Pending.back();
			Pending.pop_back();
			if(Src.Is(Part, Core::Role::IfStmtNode)) {
				const TSNode Alternative = Src.GetFieldChild(Part, Core::ChildRole::Alternative);
				if(!ts_node_is_null(Alternative)) Pending.emplace_back(Alternative, Closed);
				else {
					// 枝の外で既に結んだ節より多くの `if` が在る事の返戻
					if(!Closed) return true;
					Pending.emplace_back(Src.GetFieldChild(Part, Core::ChildRole::Consequence), Closed - 1);
				}
				continue;
			}
			if(ts_node_is_null(Part)) continue;
			const bool IsBranch = Src.Is(Part, Core::Role::PreprocBranch);
			const std::span<const ParsedChild> Children = Src.GetChildrenOf(Part);
			// 本体を共有する文では見出の選択と本体の両方を辿る
			const bool IsShared = !IsBranch && !Children.empty() && Src.Is(Children.front().Node, Core::Role::PreprocBranch);
			if(!IsBranch && !IsShared && !Src.Is(Part, Core::Role::BodyOwner) && !Src.Is(Part, Core::Role::Labeled)) continue;
			TSNode Last{};
			for(const ParsedChild &Child : Children) {
				if(!Child.IsNamed || Src.Is(Child.Node, Core::Role::Comment)) continue;
				if(IsBranch && Src.Is(Child.Node, Core::Role::PreprocBranch)) Pending.emplace_back(Child.Node, Closed);
				else Last = Child.Node;
			}
			// 全枝で共有する後続の節は，各枝の末尾の `if` を１つ閉じる
			if(IsShared) Pending.emplace_back(Children.front().Node, Closed + Src.Is(Last, Core::Role::ElseClause));
			if(!ts_node_is_null(Last)) Pending.emplace_back(Last, Closed);
		}
		// 外側の文へ結べる事の返戻
		return false;
	};
	// 走査中のエラー領域の終わりと，調べて居るディレクティブの論理行の開始・終わり・其れを含むエラー領域と並びの子の終わり
	uint32_t ErrorEnd = 0, LineStart = 0, LineEnd = 0, LineItemEnd = 0;
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Start = Node.GetStart();
		if(
			Node.IsNamed && Src.GetProfile().GetKindOf(Node.Symbol).Roles.test(static_cast<size_t>(Core::Role::ElseClause)) &&
			Src.GetReading().HasPreprocMacros
		) {
			const TSNode Owner = Src.GetParentOf(Node.Node);
			// 節の前の本体（見出を枝で選ぶ文は，枝の後の共有する本体）
			TSNode Body = Src.GetFieldChild(Owner, Core::ChildRole::Consequence);
			if(
				const std::span<const ParsedChild> Children = Src.GetChildrenOf(Owner);
				Src.Is(Children.front().Node, Core::Role::PreprocBranch)
			) for(const ParsedChild &Child : Children.subspan(1)) {
				if(ts_node_eq(Child.Node, Node.Node)) break;
				if(Child.IsNamed && !Src.Is(Child.Node, Core::Role::Comment)) Body = Child.Node;
			}
			if(HasOpenIf(Body)) {
				Offsets.push_back(Src.OffsetInInput(ts_node_start_byte(Owner)));
				Spans.push_back({Offsets.back(), Src.OffsetInInput(Node.End, true)});
			}
		}
		if(HasTreeError) {
			const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
			const TSNode Owner = Parent == std::numeric_limits<uint32_t>::max() ? TSNode() : Src.GetNodeAt(Parent).Node;
			const bool IsItem = Parent == std::numeric_limits<uint32_t>::max() ||
			!Src.IsError(Owner) && (Src.Is(Owner, Core::Role::DeclSeq) || Src.Is(Owner, Core::Role::PreprocBranch));
			ItemEnds[Idx] = IsItem ? Node.End : ItemEnds[Parent];
			if(Src.IsError(Node.Node)) ErrorEnd = std::max(ErrorEnd, Node.End);
		}
		if(
			Start >= Node.End || !Src.GetChildrenAt(Idx).empty() ||
			Src.GetProfile().GetKindOf(Node.Symbol).Roles.test(static_cast<size_t>(Core::Role::Comment))
		) continue;
		// 論理行の残りを並びの別の子に持つ行の記録
		if(Start < LineEnd && Start >= LineItemEnd) {
			Offsets.push_back(Src.OffsetInInput(LineStart));
			Spans.push_back({Offsets.back(), Src.OffsetInInput(LineEnd, true)});
			LineEnd = 0;
		}
		// ディレクティブの名前の途中で終わるトークンの行の記録
		if(
			!Node.IsNamed && Node.End < Text.size() && !Rules.IsFusionAlnum(Text[Start]) && Rules.IsFusionAlnum(Text[Node.End - 1]) && (
				Rules.IsFusionAlnum(Text[Node.End]) || Rules.IsFusionNameStart(Text[Node.End]) ||
				static_cast<unsigned char>(Text[Node.End]) > 0X7F
			) && IsLineHead(Start)
		) if(
			const TSNode Parent = Src.GetParentOf(Node.Node);
			Src.Is(Parent, Core::Role::PreprocNode) || Src.Is(Parent, Core::Role::HardLineDirective)
		) {
			const uint32_t End = static_cast<uint32_t>(std::min(Text.find('\n', Start), Text.size()));
			Offsets.push_back(Src.OffsetInInput(Start));
			Spans.push_back({Offsets.back(), Src.OffsetInInput(End, true)});
			continue;
		}
		// エラー領域の中の，行の最初に在るディレクティブの記号の照合
		if(!Mark || !HasTreeError || Start >= ErrorEnd || Text[Start] != Mark || !IsLineHead(Start)) continue;
		size_t Break = Text.find('\n', Start);
		while(Src.GetReading().HasPreprocMacros && Break != std::string_view::npos && Text[Break - 1] == '\\') {
			Break = Text.find('\n', Break + 1);
		}
		LineStart = Start;
		LineEnd = static_cast<uint32_t>(std::min(Break, Text.size()));
		LineItemEnd = std::max(ErrorEnd, ItemEnds[Idx]);
	}
	// 終了
	return;
}

/**
 * ヒアドキュメントの本文と行継続を越えて続く文の内，其の後で文を分けた誤読と，行継続を要する文の範囲の収集関数（整形仕様 5.4）
 * Ruby の終端の無い範囲と行継続は本文の後の行へ続くが，パーサーは本文の始まりを文の終わりと読む為，本文の後のトークンが別の文に属する時，両方の文を保護する
 * 行継続は次の行の字迄（空の行・コメントで終わる），範囲は次のトークン迄続き，括弧等の閉じと節の語は前の文を含む構文に属する為，別の文に為らない
 * 行継続の後のトークンが同じ文に属する時も，式を終えた後の，囲みの閉じとメンバー参照の他のトークンは，行継続を除くと文に続かない為，其の文を保護する
 * ノード数 N と本文長 B に対し O(N + B) と入力の位置への変換費用
 * @param Src 親子表を記録済の解析結果
 * @param Offsets 保護する文の開始の入力での位置の格納先
 * @param Spans 保護する文の入力での範囲の格納先
 * @throws std::bad_alloc 作業列又は，位置・範囲の格納先を確保出来ない場合
 * @throws std::length_error 作業列又は，位置・範囲の格納先の要素数上限を超える場合
 */
void ParseAdapter::CollectSplitStmts(
	const ParsedTree &Src,
	std::vector<uint32_t> &Offsets,
	std::vector<UnreadableSpan> &Spans
) {
	const std::string_view Text = Src.GetCodeText();
	enum class Break : uint8_t {None, Range, Line}; // 本文の前で途切れた文の状態（途切れて居ない，終端の無い範囲，行継続）
	Break State = Break::None;
	// 文の並びの直下の子（並びの閉じを除く）の内，夫々のノードを含む最も内側の物
	std::vector<uint32_t> Items(Src.GetRelationCount());
	// 本文の前の文，最後の本文の終わり，最後のトークン又はコメントの終わり，本文の外の最後のトークン
	uint32_t Owner = 0, BodyEnd = 0, TokenEnd = 0, Last = 0;
	for(uint32_t Idx = 1; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Start = Node.GetStart(), Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
		const TSNode Holder = Src.GetNodeAt(Parent).Node;
		const bool IsCloser = Src.Is(Node.Node, Core::Role::CloserToken);
		Items[Idx] = !IsCloser && (Src.Is(Holder, Core::Role::CommandStmtHost) || Src.Is(Holder, Core::Role::DelimitedStmtSeq)) ?
		Idx :
		Items[Parent];
		if(Start >= Node.End || Start < BodyEnd) continue;
		if(Src.Is(Node.Node, Core::Role::HeredocBody)) {
			// 改行から始まる本文の前の行の終わりの照合
			if(State == Break::None && Last) {
				if(Src.Is(Src.GetNodeAt(Last).Node, Core::Role::RangeOperator)) State = Break::Range;
				else if(TokenEnd < Start && Text[Start - 1] == '\\') State = Break::Line;
				Owner = Items[Last];
			}
			BodyEnd = Node.End;
			continue;
		}
		if(!Src.GetChildrenAt(Idx).empty()) continue;
		const bool IsComment = Src.Is(Node.Node, Core::Role::Comment);
		// 行継続の前で終えた文の照合（区切だけの項目を除く）
		if(
			State == Break::None && Last && Items[Idx] != Items[Last] && (Items[Last] != Last || Src.GetNodeAt(Last).IsNamed) &&
			Src.GetNodeAt(Items[Last]).End <= TokenEnd && Text[TextEdit::SkipSpaceRight(Text, Src.GetReading(), TokenEnd)] == '\\'
		) {
			State = Break::Line;
			Owner = Items[Last];
			BodyEnd = TokenEnd;
		}
		TokenEnd = Node.End;
		if(IsComment && State != Break::Line) continue;
		// 本文の後の最初のトークンが，別の文に属するか，行継続を除くと同じ文に続かない，途切れた文の記録
		if(
			const uint32_t Item = Items[Idx];
			State != Break::None && Src.GetNodeAt(Item).GetStart() >= BodyEnd ||
			State == Break::Line && Item == Owner && !IsCloser && !Src.Is(Node.Node, Core::Role::LeadingBreakToken) &&
			(Src.GetNodeAt(Last).IsNamed || Src.GetNodeAt(Src.Syntax.Relations->Parents.Records[Last].Parent).End <= Start)
		) {
			// 本文の終わりの行の次の行の始まり
			const size_t LineStart = std::min(Text.find('\n', BodyEnd), Text.size() - 1) + 1;
			// 次の行から始まるトークン迄の，行継続の付かない改行
			size_t LineEnd = Text.find('\n', LineStart);
			while(LineEnd < Start && Text[LineEnd - 1] == '\\') LineEnd = Text.find('\n', LineEnd + 1);
			const bool IsNextLine = Start <= LineEnd;
			if(
				(State == Break::Range || !IsComment && IsNextLine) &&
				Text.substr(Start, Node.End - Start) != Src.GetReading().TrailingDataMarker
			) {
				Offsets.push_back(Src.OffsetInInput(Src.GetNodeAt(Owner).GetStart()));
				Spans.push_back({Offsets.back(), Src.OffsetInInput(Src.GetNodeAt(Item).End, true)});
			}
		}
		State = Break::None;
		if(!IsComment) Last = Idx;
	}
	// 終了
	return;
}

/**
 * 除くと前後のトークンの読みが変わるコメントの位置の収集関数（整形仕様 5.3.1, 5.3.3, 5.4）
 * 空白が意味を持つ文法のコメントはトークンを終え，空白に為らない
 * 名前の中の本文の無い囲みと，擬似クラスの名前と引数の開きの間のコメントは，パーサーが其れを除いた後の１つのトークンと読んだ誤読とする
 * 除くと前後のトークンが融合する本文の無い囲みの内，空白でも前後の読みを表せない物も，投影で区別を表せない構文とする
 * PHP の開始タグ `<?php` は直後に空白を要し，コメントが密着する物は処理系が開始タグと読まない為，パーサーが開始タグの中へ取り込んだコメントを同じ誤読とし，其の後の原文がコードかを確定出来ない為に原文の終わり迄を範囲とする
 * エラー領域の中の物は不透明な入力の一部の為に数えない
 * ノード数 N，コメント数 C，コメントのテキストの総長 L，集める候補の祖先の数 D と其の子の照会費用 Q に対し O(N + C log(C + 1) + L + D + Q)
 * @param Src 修復を終え，親子表を記録済の解析結果
 * @param Offsets コメント又は開始タグの始まりの入力での位置の格納先
 * @param Unreadable 開始タグからの読取不能な範囲の格納先
 * @return 名前の途中・擬似クラスの引数の前・開始タグの直後をコメントが分けた，文法に違反する入力が在れば `true`
 * @throws std::bad_alloc 位置又は祖先の格納先を確保出来ない場合
 * @throws std::length_error 位置又は祖先の格納先の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParseAdapter::CollectCommentedTokens(
	const ParsedTree &Src,
	std::vector<uint32_t> &Offsets,
	std::vector<UnreadableSpan> &Unreadable
) {
	const Core::SyntaxRules &Rules = Src.GetRules();
	// 記録済の記号の役割の判定（全てのノードを調べる為，記号をパーサーから読み直さない）
	const auto HasRole = [&Profile = Src.GetProfile()](const ParsedChild &Record, const Core::Role Wanted) -> bool {
		// 固定の役割の返戻
		return Profile.GetKindOf(Record.Symbol).Roles.test(static_cast<size_t>(Wanted));
	};
	// 開始タグの中へ取り込んだコメントの検査
	if(Src.GetReading().HasOuterText) {
		for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
			const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
			if(
				Children.empty() || !HasRole(Src.GetNodeAt(Idx), Core::Role::CodeOpeningTag) || !HasRole(Children.front(), Core::Role::Comment)
			) continue;
			Offsets.push_back(Src.OffsetInInput(Src.GetNodeAt(Idx).GetStart()));
			Unreadable.push_back({Offsets.back(), Src.OffsetInInput(static_cast<uint32_t>(Src.GetCodeText().size())), false});
			// 最初の範囲が後の原文を全て含む事の返戻
			return true;
		}
	}
	// 空白とコメントの読みが同じ文法の返戻
	if(!Rules.IsWhitespaceSemantic) return false;
	const std::string_view Text = Src.GetCodeText();
	const std::vector<ParsedTree::CommentSpan> &Spans = Src.GetCommentSpans();
	const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	bool HasViolation = false;
	std::vector<uint32_t> Path; // コメントの親から根迄の記録番号
	for(uint32_t Idx = 0; !Spans.empty() && Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild *Next = nullptr; // 後に続く最初のコメントでない兄弟
		for(const ParsedChild &Child : Src.GetChildrenAt(Idx) | std::views::reverse) {
			if(!HasRole(Child, Core::Role::Comment)) {
				Next = &Child;
				continue;
			}
			// 間を空けずに続くコメントの列は，其の最初の物で１度だけ調べる
			const std::vector<ParsedTree::CommentSpan>::const_iterator First =
			std::ranges::lower_bound(Spans, Src.GetCommentRangeOf(Child.Node).first, {}, &ParsedTree::CommentSpan::Start);
			if(First == Spans.end() || First != Spans.begin() && std::prev(First)->End == First->Start) continue;
			bool IsEmpty = true;
			uint32_t End = First->Start;
			for(std::vector<ParsedTree::CommentSpan>::const_iterator Span = First; Span != Spans.end() && Span->Start == End; ++Span) {
				const std::string_view Comment = Text.substr(Span->Start, Span->End - Span->Start);
				const CommentNotation Notation = Core::CommentRepository::NotationOf(Rules.Notation, Comment, !Span->Start);
				IsEmpty = IsEmpty && Core::CommentRepository::IsEmptyBlock(Notation, Comment);
				End = Span->End;
			}
			const ParsedChild &Parent = Src.GetNodeAt(Idx);
			// 記号の前のコメントは，１つのトークンが成す名前の外に在る
			const bool IsSplitName = IsEmpty && Next && Next->IsNamed && HasRole(Parent, Core::Role::UndividedName);
			const bool IsSplitCall = Next && HasRole(Parent, Core::Role::AttachedSelector) && HasRole(*Next, Core::Role::CallArgs);
			// 前後のトークンへ密着し，除くと融合する物か（エスケープを終える空白は前のトークンの一部である）
			const unsigned char Before =
			First->Start ? static_cast<unsigned char>(Text[Rules.SkipEscapeSpace(Text, First->Start) - 1]) : ' ';
			const std::string_view After = Text.substr(End + Src.IsRepairedSpace(End)); // 後のトークンの綴り（修復が補った空白を除く）
			const bool IsFused = IsEmpty && !std::isspace(Before) && Core::SyntaxRules::CanFuseDimensionTokens(Before, After);
			if(!IsSplitName && !IsSplitCall && !IsFused) continue;
			Path.clear();
			for(uint32_t Up = Idx; Up != std::numeric_limits<uint32_t>::max(); Up = Relations.Parents.Records[Up].Parent) {
				Path.push_back(Up);
			}
			if(
				std::ranges::any_of(
					Path,
					[&Src](const uint32_t Up) -> bool {
						// エラー領域かの返戻
						return Src.IsError(Src.GetNodeAt(Up).Node);
					}
				)
			) continue;
			if(!IsSplitName && !IsSplitCall) {
				ParsedTree::SpacedInfixReach Reach{};
				for(const uint32_t Up : Path | std::views::reverse) Reach = Src.GetSpacedInfixReach(Src.GetNodeAt(Up).Node, Reach);
				// 空白で同じ読みを表せる境界は，投影が空白で区切る
				if(
					Src.CanSeparateBySpace(Before, After, Reach, Next && !Next->IsNamed && HasRole(Parent, Core::Role::AdjacencySensitiveInfix))
				) continue;
			}
			HasViolation = HasViolation || IsSplitName || IsSplitCall;
			Offsets.push_back(Src.OffsetInInput(First->Start));
		}
	}
	// 文法に違反する入力の有無の返戻
	return HasViolation;
}

/**
 * パーサーが最長一致に反して分けた演算子のトークンの位置の収集関数（整形仕様 5.3，5.4）
 * 二項式又は前置の単項式の演算子と，其の被演算子を成す前置の単項式の先頭の演算子又は被演算子と読んだ記号が原文で密着し，綴りの組が言語のトークンの最長一致では１つの演算子のトークンに為る場合（トークン間空白仕様 1.2 の融合と同じ事実），パーサーが文脈でトークンを分けた入力の文法違反とする（`foo ++x` を `foo + +x` と，`Int -> {}` の `->` を `-` と `>` と読む等）
 * 型引数の閉じ・省略可能の記号等の文法が文脈で字毎に読む記号は，此の演算子の組を成さず，言語の文法が２つの前置演算子と読む組と共に数えない
 * 組を成す葉の境界は前後の字が共に演算子の字の位置に在る為，其の位置に接しない部分木へ降りない（先行順の訪問は開始位置の昇順）
 * 本文長 B，演算子の字が隣り合う位置に接するノード数 N と演算子のトークンの最大長 K に対し O(B + NK)
 * @param Src 解析結果
 * @param Unreadable 分けたトークンの後の葉の入力での位置の格納先
 * @return 分けたトークンを持てば `true`
 * @throws std::bad_alloc 走査の作業列又は位置の格納先を確保出来ない場合
 * @throws std::length_error 走査の作業列又は位置の格納先の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::CollectSplitTokens(const ParsedTree &Src, std::vector<uint32_t> &Unreadable) {
	const Core::SyntaxRules &Rules = Src.GetRules();
	// 演算子の融合に関わる字かメンバー参照の点かの字毎の表
	std::array<bool, 256> OperatorChars{};
	for(size_t Byte = 0; Byte < OperatorChars.size(); ++Byte) {
		OperatorChars[Byte] = Rules.Operators.MemberAccess.find(static_cast<char>(Byte)) != std::string_view::npos ||
		Rules.CanFuseOperatorChar(static_cast<unsigned char>(Byte));
	}
	// 演算子の融合に関わる字かの判定
	const auto IsOperatorChar = [&OperatorChars](const char Char) -> bool {
		// 字毎の表の返戻
		return OperatorChars[static_cast<unsigned char>(Char)];
	};
	// 前後の字が共に演算子の字の位置（原文順）
	const std::string_view Text = Src;
	std::vector<uint32_t> Joints;
	for(size_t Pos = 1; Pos < Text.size(); ++Pos) if(IsOperatorChar(Text[Pos - 1]) && IsOperatorChar(Text[Pos])) {
		Joints.push_back(static_cast<uint32_t>(Pos));
	}
	const size_t KnownCount = Unreadable.size();
	// 直前の葉と其の親
	TSNode Prev{}, PrevParent{};
	size_t NextJoint = 0;
	if(!Joints.empty()) {
		WalkChildrenCursor(
			Src.GetRoot(),
			[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				// ノードの始まり以後で最初の演算子の字が隣り合う位置
				const uint32_t Start = Src.GetStart(Node);
				while(NextJoint < Joints.size() && Joints[NextJoint] < Start) ++NextJoint;
				// 演算子の字が隣り合う位置に始まりも終わりも接しない部分木とコメントへ降りない事の返戻
				if(NextJoint == Joints.size() || Joints[NextJoint] > Src.GetEnd(Node) || Src.Is(Node, Core::Role::Comment)) return false;
				// 子を持つノードの内側の走査の返戻
				if(ts_node_child_count(Node)) return true;
				// 綴りの無い葉の返戻
				if(Src.GetStart(Node) == Src.GetEnd(Node)) return false;
				const std::string_view Left = ts_node_is_null(Prev) ? std::string_view() : Src.GetView(Prev), Right = Src.GetView(Node);
				// 演算子と，其の被演算子の先頭の演算子又は被演算子と読んだ記号の組かの判定
				const auto IsOperatorPair = [&](const std::string_view Joined) -> bool {
					const TSNode Parent = Ancestors.back();
					// 名前付の葉を含む組の返戻
					if(ts_node_is_named(Prev) || ts_node_is_named(Node)) return false;
					// 同じ二項式の演算子と被演算子の組の返戻
					if(ts_node_eq(PrevParent, Parent)) return Src.Is(Parent, Core::Role::BinaryExpr);
					// 演算式と其の直接の子の単項式の無名の子の組の返戻
					return Ancestors.size() > 1 && Src.Is(Parent, Core::Role::UnaryPrefixExpr) && Src.GetStart(Parent) == Src.GetStart(Node) &&
					ts_node_eq(PrevParent, Ancestors[Ancestors.size() - 2]) && (
						Src.Is(PrevParent, Core::Role::BinaryExpr) ||
						Src.Is(PrevParent, Core::Role::UnaryPrefixExpr) && !Rules.SeparablePrefixPairs.contains(Joined)
					);
				};
				if(!Left.empty() && Src.GetEnd(Prev) == Src.GetStart(Node) && std::ranges::all_of(Left, IsOperatorChar)) {
					std::string Joined(Left);
					for(size_t Size = 0; Size < Right.size() && IsOperatorChar(Right[Size]); ++Size) {
						Joined.push_back(Right[Size]);
						if(!Rules.GetTokenDef(Joined)) continue;
						if(IsOperatorPair(Joined)) Unreadable.push_back(Src.OffsetInInput(Src.GetStart(Node)));
						break;
					}
				}
				Prev = Node;
				PrevParent = Ancestors.back();
				// 葉の内側へ降りない事の返戻
				return false;
			}
		);
	}
	// 分けたトークンの有無の返戻
	return Unreadable.size() > KnownCount;
}

/**
 * パーサーが分けた語と，隣接文字列のマクロの名前と読んだ予約語と，実引数から分けたアノテーションの位置の収集関数（整形仕様 5.3，5.4）
 * 語のトークンの直後に識別子の字が続く時は，言語の最長一致では１つの語に為る入力を分けた物とする（`inxs` を `in` と `xs` と読む等）
 * 文法は文字列に続く語を全てマクロの名前と読む為，終端を欠いた文字列の後の宣言・文の始まりも，エラーを出さずに文字列に続く値と読む
 * 対象言語の予約語だけを数え，他の言語だけの予約語（C の `char8_t` 等），下線で始まる処理系の語，使用位置で入力の定義が置き換える語は，文字列へ置き換わるマクロでも在り得る為に数えない
 * ノード数 N とマクロの状態の収集費用 M に対し平均 O(N + M)
 * @param Src 親子表を記録済の解析結果
 * @param Unreadable 分けた語と予約語とアノテーションの入力での位置の格納先
 * @param Spans 分けた語と，アノテーションと其の後の式の全体の，入力での範囲の格納先
 * @return 分けた語，予約語を読んだ隣接文字列又は実引数から分けたアノテーションを持てば `true`
 * @throws std::bad_alloc 位置の格納先とマクロの状態を確保出来ない場合
 * @throws std::length_error 位置の格納先又はマクロの状態の要素数上限を超える場合
 * @throws FormatLimitExceeded 解析が時間の上限を超える場合
 * @throws std::out_of_range 照会する識別子又は位置が参照先の表又はテキストの範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
bool ParseAdapter::CollectMisreadWords(
	const ParsedTree &Src,
	std::vector<uint32_t> &Unreadable,
	std::vector<UnreadableSpan> &Spans
) {
	const GrammarProfile &Profile = Src.GetProfile();
	const size_t KnownCount = Unreadable.size();
	const std::string_view Text = Src;
	uint32_t WordStart = 0, WordEnd = std::numeric_limits<uint32_t>::max(), ErrorEnd = 0; // 直前の葉が語のトークンの時の其の範囲 // 先行順で訪れたエラー領域の終点の最大（此れより前から始まる葉はエラー領域の内側）
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Literal = Src.GetNodeAt(Idx);
		const Core::RoleSet &Roles = Profile.GetKindOf(Literal.Symbol).Roles;
		if(Literal.HasError && Src.IsError(Literal.Node)) ErrorEnd = std::max(ErrorEnd, Literal.End);
		if(const uint32_t Start = Literal.GetStart(); Start < Literal.End && Src.GetChildrenAt(Idx).empty()) {
			// 語のトークンの直後に識別子の字で始まる葉が続く境界
			if(
				WordEnd == Start && Start >= ErrorEnd && (
					IsIdentifierChar(static_cast<unsigned char>(Text[Start])) ||
					static_cast<unsigned char>(Text[Start]) > 0X7F && !Roles.test(static_cast<size_t>(Core::Role::UserDefinedOperator))
				)
			) {
				// 分けた語の全体の範囲の格納
				Unreadable.push_back(Src.OffsetInInput(WordStart));
				Spans.push_back({Unreadable.back(), Src.OffsetInInput(Literal.End, true)});
			}
			const std::string_view Word = Text.substr(Start, Literal.End - Start);
			WordStart = Start;
			WordEnd = !Literal.IsNamed && std::ranges::all_of(Word, IsIdentifierChar) ? Literal.End : std::numeric_limits<uint32_t>::max();
		}
		// アノテーションの名前の後の `(` は，分解の宣言と型を除き実引数を開く為，後の式を別に読んだ物は，アノテーションを付ける対象が無い
		if(
			Roles.test(static_cast<size_t>(Core::Role::Annotation)) && IsIdentifierChar(static_cast<unsigned char>(Text[Literal.End - 1]))
		) {
			if(
				const TSNode Next = Src.GetNextSibling(Literal.Node);
				!ts_node_is_null(Next) && Src.GetLen(Next) && Text[Src.GetStart(Next)] == '('
			) {
				// 後の構文の先頭に在る，括弧から始まる分解の宣言又は型
				TSNode Lead = Next;
				while(
					!ts_node_is_null(Lead) && !Src.Is(Lead, Core::Role::TypeHintBindingGroup) && !Src.Is(Lead, Core::Role::FunctionType) &&
					!Src.Is(Lead, Core::Role::GroupingTypeParen)
				) Lead = ts_node_named_child(Lead, 0);
				if(ts_node_is_null(Lead)) {
					Unreadable.push_back(Src.OffsetInInput(Literal.GetStart()));
					Spans.push_back({Unreadable.back(), Src.OffsetInInput(Src.GetEnd(Next), true)});
				}
			}
		}
		if(!Roles.test(static_cast<size_t>(Core::Role::ConcatenatedLiteral))) continue;
		for(const ParsedChild &Child : Src.GetChildrenAt(Idx)) {
			const std::string_view Word = Src.GetView(Child.Node);
			if(
				!Src.Is(Child.Node, Core::Role::Identifier) || Word.starts_with('_') ||
				!Profile.GetTokenSymbol(Word) && !Profile.IsReservedTypeWord(Word)
			) continue;
			// 入力の定義が置き換える語は，予約語の綴りでもマクロの名前である（関数形式の定義は，実引数の括弧が続く語だけを置き換える）
			Src.CollectMacroStates();
			const bool IsCallee = Child.End == Literal.End && Src.Is(Src.GetParentOf(Literal.Node), Core::Role::CallExpr);
			if(
				!Src.HasMacroBinding(Word, Child.GetStart()) || !IsCallee && std::ranges::all_of(
					ParsedTree::GetMacroBranches(Src.FindMacroDef(Word, Child.GetStart())->Body),
					[](const std::shared_ptr<const ParsedTree::MacroBody> &Body) -> bool {
						// 関数形式の定義かの返戻
						return Body->IsFunctionLike;
					}
				)
			) Unreadable.push_back(Src.OffsetInInput(Child.GetStart()));
		}
	}
	// 分けた語と，予約語を読んだ隣接文字列と，実引数から分けたアノテーションの有無の返戻
	return Unreadable.size() > KnownCount;
}

/**
 * HTML 風コメントの開始記号の収集関数（古典スクリプトの言語仕様の附属書 B の読み）
 * パーサーが HTML 風コメントと読んだノードと，古典スクリプトではパーサーが演算子のトークンと読んだ開きと行頭の閉じを集める
 * 何方も開始記号の位置に接する為，其の位置に接しない部分木へ降りない１回の走査で集める（先行順の訪問は開始位置の昇順）
 * ソースの長さ N と，開始記号の位置を含むノード数 V，コメント数 C に対し O(N log(C + 1) + V)
 * @param Src 解析結果
 * @param IsScript 演算子の位置の開始記号も集めるか（古典スクリプトと，親がマークアップとして読む内容）
 * @return ノードの始まりと開始記号の位置の組（原文順，閉じの前のブロックコメントを含むノードでは両者が異なる）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::CollectMarkupComments(const ParsedTree &Src, const bool IsScript) {
	const std::string_view Text = Src;
	const std::string_view Open = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlOpenLine);
	const std::string_view Close = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlCloseLine);
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	// 開始記号の綴りの位置（原文順）
	std::vector<uint32_t> Markers;
	for(const std::string_view Marker : {Open, Close}) {
		for(size_t At = Text.find(Marker); At != std::string_view::npos; At = Text.find(Marker, At + 1)) {
			Markers.push_back(static_cast<uint32_t>(At));
		}
	}
	std::ranges::sort(Markers);
	std::vector<std::pair<uint32_t, uint32_t>> Comments;
	size_t NextMarker = 0;
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// ノードの始まり以後で最初の開始記号の綴りの位置
			const uint32_t Start = Src.GetStart(Node);
			while(NextMarker < Markers.size() && Markers[NextMarker] < Start) ++NextMarker;
			// 開始記号の綴りの位置に接しない部分木へ降りない事の返戻
			if(NextMarker == Markers.size() || Markers[NextMarker] > Src.GetEnd(Node)) return false;
			if(Src.Is(Node, Core::Role::UnsupportedComment)) {
				// 閉じの前の，同じノードに読まれたブロックコメントの読飛し
				uint32_t At = Start;
				while(Text.substr(At).starts_with(BlockOpen)) {
					At = static_cast<uint32_t>(Text.find(BlockClose, At + BlockOpen.size()) + BlockClose.size());
					At = TextEdit::SkipSpaceRight(Text, Src.GetReading(), At);
				}
				Comments.emplace_back(Start, At);
			} else if(
				IsScript && (
					Src.Is(Node, Core::Role::LessThanToken) && Text.substr(Start).starts_with(Open) ||
					!ts_node_child_count(Node) && Src.GetView(Node) == Src.GetRules().Operators.Decrement &&
					Text.substr(Start).starts_with(Close) && IsMarkupClosePosition(Src, Start, Start)
				)
			) Comments.emplace_back(Start, Start);
			// コメントの内側へ降りない事の返戻
			return !Src.Is(Node, Core::Role::Comment);
		}
	);
	// 開始記号の並びの返戻
	return Comments;
}

/**
 * HTML 風コメントの閉じを言語仕様がコメントと認める位置かの判定関数（ECMAScript の言語仕様の附属書 B.1.1）
 * コメントを除く直前のトークンとの間に行の終端が在るか，前にトークンの無い閉じだけをコメントとする
 * 遡るテキスト長 B とコメント数 C に対し O(B + log(C + 1))
 * @param Src 解析結果
 * @param Start 閉じを含むノードの始まり
 * @param At 閉じの開始記号の位置
 * @return コメントと認める位置なら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
bool ParseAdapter::IsMarkupClosePosition(const ParsedTree &Src, const uint32_t Start, const uint32_t At) {
	const std::string_view Text = Src;
	const ReadingRules &Reading = Src.GetReading();
	// テキストが行の終端を含むかの判定
	const auto HasBreak = [&Reading](const std::string_view Part) -> bool {
		// 行の終端の有無の返戻
		return std::ranges::any_of(
			Reading.CommentLineBreaks,
			[Part](const std::string_view Break) -> bool {
				// 登録した行の終端の有無の返戻
				return Part.find(Break) != std::string_view::npos;
			}
		);
	};
	// テキストが行の終端で終わるかの判定
	const auto IsAfterBreak = [&Reading](const std::string_view Part) -> bool {
		// 末尾の行の終端の有無の返戻
		return std::ranges::any_of(
			Reading.CommentLineBreaks,
			[Part](const std::string_view Break) -> bool {
				// 登録した行の終端で終わる事の返戻
				return Part.ends_with(Break);
			}
		);
	};
	// 同じノードに読まれたブロックコメントが行の終端を含む事の返戻
	if(HasBreak(Text.substr(Start, At - Start))) return true;
	const std::vector<ParsedTree::CommentSpan> &Spans = Src.GetCommentSpans();
	std::vector<ParsedTree::CommentSpan>::const_iterator Span =
	std::ranges::lower_bound(Spans, Start, std::less<uint32_t>(), &ParsedTree::CommentSpan::Start);
	for(uint32_t Pos = Start;; Pos = Span->Start) {
		const uint32_t Before = TextEdit::SkipSpaceLeft(Text, Reading, Pos);
		// ソースの始まり又は行の終端に至る事の返戻
		if(!Before || IsAfterBreak(Text.substr(0, Before))) return true;
		// 同じ行の前のトークンに至る事の返戻
		if(Span == Spans.begin() || std::prev(Span)->End != Before) return false;
		--Span;
		// 直前のコメントが行の終端を含む事の返戻
		if(HasBreak(Text.substr(Span->Start, Span->End - Span->Start))) return true;
	}
}

/**
 * 演算の最初の被演算子の取得関数
 * 被演算子の前のコメントと，被演算子を囲む括弧を読み飛ばす
 * 括弧の入れ子の深さ D と，被演算子の前のコメントの数 C に対し O(D + C^2)
 * @param Src 解析結果
 * @param Node 演算のノード
 * @return 括弧とコメントを除いた最初の被演算子（無ければ空）
 * @throws std::out_of_range 照会する識別子が表に無い場合
 */
TSNode ParseAdapter::GetTargetOf(const ParsedTree &Src, const TSNode Node) {
	TSNode Target = Node;
	do {
		const TSNode Outer = Target;
		uint32_t Idx = 0;
		do Target = ts_node_named_child(Outer, Idx++);
		while(Src.Is(Target, Core::Role::Comment));
	} while(Src.Is(Target, Core::Role::ValParens));
	// 最初の被演算子の返戻
	return Target;
}

/**
 * 言語仕様の文法で読める解析結果かの判定関数（整形仕様 3.1）
 * パーサーがエラーを立てずに読む，何方の文法でも認めない式（名前・参照・添字以外と省略可能な参照を増減する式，括弧の無い代入・アロー関数を被演算子とする演算）を，構文のエラーと同じに扱う
 * パーサーが値の語と読む名前 (`undefined`) は，名前として扱う
 * ノード数 V に対し O(V)
 * @param Src 解析結果
 * @return 構文のエラーと認めない式が無ければ `true`
 * @throws std::bad_alloc 走査のメモリーを確保出来ない場合
 * @throws std::length_error 作業列の長さが上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::IsReadable(const ParsedTree &Src) {
	bool IsValid = !ts_node_has_error(Src.GetRoot());
	if(IsValid) {
		WalkChildrenCursor(
			Src.GetRoot(),
			[&Src, &IsValid](const TSNode Node, const TSNode Parent) -> bool {
				// 認めない式を見付けた後の走査の省略の返戻
				if(!IsValid) return false;
				if(Src.Is(Node, Core::Role::UpdateExpr)) {
					TSNode Target = GetTargetOf(Src, Node);
					IsValid = Src.Is(Target, Core::Role::Identifier) || Src.Is(Target, Core::Role::MemberExpr) ||
					Src.Is(Target, Core::Role::SubscriptExprNode) || Src.GetView(Target) == Src.GetReading().PlainValName;
					// 参照を辿る式の何処かに省略可能な参照を持つ対象
					while(IsValid && ts_node_child_count(Target)) {
						IsValid = ts_node_is_null(Src.GetFirstNamedChild(Target, Core::Role::OptionalChain));
						Target = ts_node_child(Target, 0);
					}
				} else if(Src.Is(Node, Core::Role::AssignmentOperation) || Src.Is(Node, Core::Role::ArrowFunctionNode)) {
					IsValid = !Src.Is(Parent, Core::Role::BinaryOperation) && !Src.Is(Parent, Core::Role::UnaryOperation) &&
					!Src.Is(Parent, Core::Role::Await);
				}
				// エラーの無い間の走査の継続の返戻
				return IsValid;
			}
		);
	}
	// エラーの有無の返戻
	return IsValid;
}

/**
 * パーサーがエラーを立てずに読む，モジュールの文法の早期エラーの有無の判定関数（整形仕様 3.1）
 * 括弧の無い `??` と論理演算の混在，`**` の左の括弧の無い単項の演算，関数の宣言を直接の本体とする `if`・ラベル，初期化子を要する宣言子の欠落，反復の見出の初期化子，文字列の８進のエスケープ，省略記法の予約語，ジェネレーターの外の `yield`，`eval`・`arguments` の束縛と分割代入，同じ有効範囲の束縛の重複を調べる
 * ブロックの直下の関数は `let` と同じ束縛，関数の本体の直下の関数は `var` と同じ束縛とし，関数・捕捉の本体は仮引数と同じ有効範囲とする
 * ノード数 V と，束縛の数 B，木の深さ D に対し期待値 O(V + BD)
 * @param Read モジュールの読みの解析結果
 * @return 早期エラーを持てば `true`
 * @throws std::bad_alloc 走査又は束縛の表のメモリーを確保出来ない場合
 * @throws std::length_error 作業列又は表の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::HasModuleEarlyError(const ParsedTree &Read) {
	enum Binding : uint8_t {Lexical = 1, Var = 2, Param = 4}; // 有効範囲に在る名前の束縛の種類
	std::unordered_map<const void *, std::unordered_map<std::string_view, uint8_t>> Scopes; // 有効範囲毎の名前の束縛の種類の和
	const std::vector<std::string_view> &Reserved = Read.GetReading().ModuleReservedNames;
	const std::string_view Await = Read.GetRules().GetSpelling(Core::Word::AwaitName);
	bool HasError = false;
	// ノードの束縛の構造
	const auto ShapeOf = [&Read](const TSNode Node) -> Core::BindingSyntax {
		// 文法の定義が持つ構造の返戻
		return Read.GetProfile().GetKindOf(ts_node_symbol(Node)).Binding;
	};
	// フィールドの子かの判定
	const auto IsField = [&Read](const TSNode Parent, const TSNode Child, const Core::ChildRole Role) -> bool {
		const TSNode Found = Read.GetFieldChild(Parent, Role);
		// 同じノードかの返戻
		return !ts_node_is_null(Found) && ts_node_eq(Found, Child);
	};
	// 祖先の並びの位置から外側へ辿る，束縛の追加
	const auto Bind =
	[&](const std::span<const TSNode> Ancestors, size_t Up, const std::string_view Name, const Binding Kind) -> void {
		for(;; --Up) {
			const Core::BindingSyntax Shape = ShapeOf(Ancestors[Up]), Outer = Up ? ShapeOf(Ancestors[Up - 1]) : Core::BindingSyntax::None;
			const bool IsFunction = Read.Is(Ancestors[Up], Core::Role::FunctionScope) || Shape == Core::BindingSyntax::VarBlock;
			// 仮引数と同じ有効範囲を持つ本体のブロックと，有効範囲を作らない構文の読飛し
			const bool IsBody = Up && Shape == Core::BindingSyntax::Block && (
				Read.Is(Ancestors[Up - 1], Core::Role::FunctionScope) || Outer == Core::BindingSyntax::VarBlock ||
				Outer == Core::BindingSyntax::Catch
			);
			if(
				Up && (
					IsBody ||
					!IsFunction && Shape != Core::BindingSyntax::Block && Shape != Core::BindingSyntax::Catch && Shape != Core::BindingSyntax::Loop
				)
			) continue;
			uint8_t &Known = Scopes[Ancestors[Up].id][Name];
			HasError = HasError || (Kind == Var ? Known & Lexical : Known);
			Known |= Kind;
			// 最も内側の有効範囲又は関数の有効範囲へ束縛を加えた終了
			if(Kind != Var || IsFunction || !Up) return;
		}
	};
	WalkChildrenCursor(
		Read.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 早期エラーを見付けた後の走査の省略の返戻
			if(HasError) return false;
			const TSNode Parent = Ancestors.back();
			const Core::BindingSyntax Shape = ShapeOf(Node);
			const std::string_view View = Read.GetView(Node);
			if(!ts_node_child_count(Node)) {
				// 文字列の８進のエスケープ（数字の続かない `\0` を除く）
				if(Read.Is(Parent, Core::Role::QuotedStr) && View.size() > 1 && View[0] == '\\' && View[1] >= '0' && View[1] <= '9') {
					const std::string_view Following = std::string_view(Read).substr(Read.GetEnd(Node), 1);
					HasError = View != "\\0" || !Following.empty() && Following[0] >= '0' && Following[0] <= '9';
				}
				// 省略記法の予約語
				if(Shape == Core::BindingSyntax::Name && !Read.Is(Node, Core::Role::Identifier)) {
					HasError = View == Await || std::ranges::find(Reserved, View) != Reserved.end();
				}
				// パーサーが式の語と読む，ジェネレーターの外の予約語
				if(Read.Is(Node, Core::Role::YieldVal)) {
					size_t Up = Ancestors.size();
					while(Up && !Read.Is(Ancestors[Up - 1], Core::Role::FunctionScope)) --Up;
					HasError = !Up || !HasChildOf(
						Ancestors[Up - 1],
						[&Read](const TSNode Child) -> bool {
							// ジェネレーターの記号かの返戻
							return Read.Is(Child, Core::Role::AsteriskToken);
						}
					);
				}
			}
			if(Shape == Core::BindingSyntax::FunctionDecl) {
				HasError = Read.Is(Parent, Core::Role::If) || Read.Is(Parent, Core::Role::ElseClause) || Read.Is(Parent, Core::Role::Labeled);
			} else if(Shape == Core::BindingSyntax::Declarator) {
				// 初期化子の無い定数と分割の宣言子
				HasError = ts_node_is_null(Read.GetFieldChild(Node, Core::ChildRole::Val)) && (
					Read.GetProfile().IsSpelling(Read.GetView(Read.GetChild(Parent, 0)), Core::Word::ImmutableBinding) ||
					ShapeOf(Read.GetFieldChild(Node, Core::ChildRole::Name)) == Core::BindingSyntax::Pattern
				);
			} else if(Read.Is(Node, Core::Role::AssignmentToken)) HasError = Read.Is(Parent, Core::Role::Iteration);
			else if(Read.Is(Node, Core::Role::BinaryOperation)) {
				const TSNode Operator = Read.GetFieldChild(Node, Core::ChildRole::OperatorField);
				const TSNode Left = Read.GetFieldChild(Node, Core::ChildRole::Left);
				HasError =
				Read.Is(Operator, Core::Role::ExponentToken) && (Read.Is(Left, Core::Role::UnaryOperation) || Read.Is(Left, Core::Role::Await));
				if(Read.Is(Parent, Core::Role::BinaryOperation)) {
					const TSNode Enclosing = Read.GetFieldChild(Parent, Core::ChildRole::OperatorField);
					HasError = HasError || Read.Is(Operator, Core::Role::CoalescingToken) && Read.Is(Enclosing, Core::Role::LazyLogicalOperator) ||
					Read.Is(Enclosing, Core::Role::CoalescingToken) && Read.Is(Operator, Core::Role::LazyLogicalOperator);
				}
			}
			// 名前以外の走査の継続の返戻
			if(HasError || Shape != Core::BindingSyntax::Name) return !HasError;
			// 分割のパターンの外の，名前を導入又は書き換える構文
			TSNode Target = Node;
			size_t Up = Ancestors.size() - 1;
			for(; Up; --Up) {
				const Core::BindingSyntax Part = ShapeOf(Ancestors[Up]);
				if(
					Part != Core::BindingSyntax::Pattern && Part != Core::BindingSyntax::RestPattern &&
					!(Part == Core::BindingSyntax::PairPattern && IsField(Ancestors[Up], Target, Core::ChildRole::Val)) &&
					!(Part == Core::BindingSyntax::DefaultPattern && IsField(Ancestors[Up], Target, Core::ChildRole::Left))
				) break;
				Target = Ancestors[Up];
			}
			const TSNode Host = Ancestors[Up];
			const Core::BindingSyntax Part = ShapeOf(Host);
			const bool IsNamed = IsField(Host, Target, Core::ChildRole::Name);
			const bool IsParam = Part == Core::BindingSyntax::Params ||
			(Part == Core::BindingSyntax::Closure || Part == Core::BindingSyntax::Catch) && IsField(Host, Target, Core::ChildRole::Params);
			const bool IsLoop = Read.Is(Host, Core::Role::Iteration) && IsField(Host, Target, Core::ChildRole::Left);
			const bool IsDecl = Part == Core::BindingSyntax::Declarator && IsNamed;
			const bool IsFunction = Part == Core::BindingSyntax::FunctionDecl && IsNamed;
			const bool IsClass = Part == Core::BindingSyntax::ClassDecl && IsNamed;
			// 束縛と代入の対象でない名前の返戻
			if(
				!IsParam && !IsLoop && !IsDecl && !IsFunction && !IsClass &&
				!(IsNamed && (Part == Core::BindingSyntax::NamedExpr || Part == Core::BindingSyntax::ClassExpr)) &&
				!(Part == Core::BindingSyntax::Write && IsField(Host, Target, Core::ChildRole::Left))
			) return true;
			HasError = View == Read.GetRules().ImplicitFunctionBinding || Read.GetProfile().IsSpelling(View, Core::Word::DynamicScope);
			// 厳格モードで束縛と代入の対象に出来ない名前の返戻
			if(HasError) return false;
			if(IsParam) {
				// 分割のパターンで捕捉した名前は，本体の `var` とも重複出来ない
				const bool IsLexical = Part == Core::BindingSyntax::Catch && !ts_node_eq(Target, Node);
				Bind(Ancestors, Part == Core::BindingSyntax::Params ? Up - 1 : Up, View, IsLexical ? Lexical : Param);
			} else if(IsClass) Bind(Ancestors, Up - 1, View, Lexical);
			else if(IsFunction) {
				// 関数の本体の直下か
				const bool IsTop = Up > 1 &&
				(Read.Is(Ancestors[Up - 2], Core::Role::FunctionScope) || ShapeOf(Ancestors[Up - 2]) == Core::BindingSyntax::VarBlock);
				Bind(Ancestors, Up - 1, View, IsTop ? Var : Lexical);
			} else if(IsDecl || IsLoop) {
				// 宣言の語（宣言でない反復の見出では無）
				bool IsVar = false, IsLexical = false;
				const TSNode Owner = IsDecl ? Ancestors[Up - 1] : Host;
				const uint32_t Count = ts_node_child_count(Owner);
				for(uint32_t Idx = 0; Idx < Count && !IsVar && !IsLexical; ++Idx) {
					const TSNode Child = Read.GetChild(Owner, Idx);
					if(ts_node_eq(Child, Target)) break;
					const std::string_view Word = Read.GetView(Child);
					IsVar = Read.GetProfile().IsSpelling(Word, Core::Word::FunctionScopedBinding);
					IsLexical = Read.GetProfile().IsSpelling(Word, Core::Word::ImmutableBinding) ||
					Read.GetProfile().IsSpelling(Word, Core::Word::ReassignableBinding);
				}
				if(IsVar || IsLexical) Bind(Ancestors, Up, View, IsVar ? Var : Lexical);
			}
			// 早期エラーの無い間の走査の継続の返戻
			return !HasError;
		}
	);
	// 早期エラーの有無の返戻
	return HasError;
}

/**
 * HTML 風コメントの開きの綴りを演算子とするモジュールの文法で読める入力かの判定関数（整形仕様 3.1）
 * パーサーが開きの綴りをコメントと読まない様に，論理否定を結合の同じビット反転へ換えて解析する
 * モジュールの待機の語は常に単項の演算子の為，被演算子の無い物を名前と読まない様に，同じ長さの単項の演算子へ換えて確かめる
 * パーサーは，行の終わりで言語仕様が補う終端の一部（行を改めた後の開きの括弧・二項の演算子と同じ綴り等の前）を補わず，見出の中の行コメントの後には誤って補う為，エラーが残る時は，範囲の行の終わりの行コメントを除き，次に其の行の終わりへ終端を置いて読み直す
 * 開きの前にトークンが無いか，前のトークンが文の終端の時は，比較の演算子が左の被演算子を持てない為，解析せずに読めないと定まる
 * １回の解析の全てのエラーから，其々の直前の範囲を纏めて直す（エラーは範囲毎に立つ為，解析の回数は範囲の数に依らない）
 * 終端を置いて初めて読める入力は，パーサーの認識の失敗と文法の違反を区別出来ない為，モジュールの文法で読めるとする（終端が空の文に為る物は，言語仕様が補わない為に除く）
 * 厳格モードが認めない構文（予約語の名前，`with`，先頭に０を置く数値，名前だけの `delete`，`eval`・`arguments` への代入）と其の他の早期エラーを持つ入力は，モジュールの文法で読めない（JSX の要素の名前は束縛を参照しない為，予約語でも認める）
 * 本文の長さ N，解析の費用 P，エラーの数 E と範囲の数 M，エラーに隠れた範囲を直す読直の回数 R に対し O(R(N + P + E log M))（隠れた範囲が無ければ R は４以下）
 * @param Src 解析した入力
 * @param Script 開始記号を行コメントの記号へ換えた試行の解析結果
 * @param Markers 古典スクリプトの読みでコメントを始める開始記号の位置（昇順）
 * @param Ranges 読みの分かれる範囲（古典スクリプトの読みのコメントから，両方の読みでコメントと為る末尾と，行末の空白を除く，昇順）の追記先
 * @param Module 同じ長さの本文の，モジュールの読みの解析結果の格納先
 * @return モジュールの文法で読めるなら `true`
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::CanReadAsModule(
	const ParsedTree &Src,
	const ParsedTree &Script,
	const std::vector<uint32_t> &Markers,
	std::vector<std::pair<uint32_t, uint32_t>> &Ranges,
	std::optional<ParsedTree> &Module
) {
	const std::string_view Open = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlOpenLine);
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	std::string Text(Src.GetCodeText());
	std::vector<uint32_t> LineEnds; // 範囲毎の行の終わり
	for(const uint32_t At : Markers) {
		// 行頭の閉じから始まるコメントを持つ入力（モジュールの文法では，被演算子の無い減分）の返戻
		if(!std::string_view(Src).substr(At).starts_with(Open)) return false;
		// 空白と行の終端を除いた，前のテキストの終わり
		uint32_t Before = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), At);
		while(Before && (Src[Before - 1] == '\n' || Src[Before - 1] == '\r')) {
			Before = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), Before - 1);
		}
		// 左の被演算子を持たない開きの返戻
		if(
			!Before || std::string_view(Src).substr(0, Before).ends_with(Terminator) &&
			Script.Is(ts_node_descendant_for_byte_range(Script.GetRoot(), Before - 1, Before), Core::Role::StmtTerminatorToken)
		) return false;
		const uint32_t Body = At + static_cast<uint32_t>(Open.size());
		const TSNode Comment = ts_node_descendant_for_byte_range(Script.GetRoot(), Body - 1, Body);
		const uint32_t LineEnd = Script.GetEnd(Comment), End = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), LineEnd);
		Ranges.emplace_back(At, End);
		for(size_t Pos = Text.find(Open, At); Pos < End; Pos = Text.find(Open, Pos)) Text[Pos + 1] = '~';
		// パーサーが行の終端の前で空白と読まない Unicode の空白の，同じ長さの空白への置換
		Text.replace(End, LineEnd - End, LineEnd - End, ' ');
		LineEnds.push_back(LineEnd);
	}
	// 同じ長さの本文の，モジュールの文法での解析
	const auto ReadModule = [&Src, &Module, &Text] -> std::vector<uint32_t> {
		const ParsedTree &Trial = Module.emplace(Src.GetProfile(), Text);
		if(!Trial.IsParsed()) throw FormatLimitExceeded("module reading probe did not complete", GetTrialFailure(Trial).Val);
		std::vector<uint32_t> Broken;
		if(ts_node_has_error(Trial.GetRoot())) SyntaxParser::CountBrokenNodes(Trial, Trial.GetRoot(), &Broken);
		// エラーの位置の返戻
		return Broken;
	};
	// 範囲の末尾の，両方の読みでコメントと為る全ての部分の除外
	const auto CutTail = [&Src, &Module, &Ranges, &LineEnds](const size_t Idx) -> bool {
		uint32_t &End = Ranges[Idx].second;
		const uint32_t Original = End;
		while(true) {
			const TSNode Comment = ts_node_descendant_for_byte_range(Module->GetRoot(), End - 1, End);
			// コメントで終わらない範囲と，行を越えるコメントで終わる範囲の返戻
			if(!Module->Is(Comment, Core::Role::Comment) || Module->GetEnd(Comment) > LineEnds[Idx]) return End < Original;
			End = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), Module->GetStart(Comment));
		}
	};
	// エラーの直前の範囲の，行の終わりを言語仕様の読みへ直した読直
	std::vector<uint32_t> Terminators; // 置いた終端の位置
	std::vector<bool> IsTerminated(Ranges.size()); // 範囲の行の終わりへ終端を置いたか
	const std::vector<std::string_view> &Breaks = Src.GetReading().CommentLineBreaks;
	for(std::vector<uint32_t> Broken = ReadModule(); !Broken.empty(); Broken = ReadModule()) {
		std::vector<size_t> Owners;
		for(const uint32_t At : Broken) {
			const size_t Idx = static_cast<size_t>(
				std::ranges::upper_bound(Ranges, At, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::first) - Ranges.begin()
			);
			Owners.push_back(Idx ? Idx - 1 : 0);
		}
		std::ranges::sort(Owners);
		const std::ranges::subrange Rest = std::ranges::unique(Owners);
		Owners.erase(Rest.begin(), Rest.end());
		for(const size_t Idx : Owners) {
			// 直してもエラーの残る入力の返戻
			if(IsTerminated[Idx]) return false;
			const uint32_t LineEnd = LineEnds[Idx];
			if(CutTail(Idx)) {
				const uint32_t Start = Ranges[Idx].second;
				Text.replace(Start, LineEnd - Start, LineEnd - Start, ' ');
				continue;
			}
			const std::vector<std::string_view>::const_iterator Break = std::ranges::find_if(
				Breaks,
				[&Text, LineEnd](const std::string_view Candidate) -> bool {
					// 行の終わりに在る行の終端かの返戻
					return std::string_view(Text).substr(LineEnd).starts_with(Candidate);
				}
			);
			// 行の終わりの無い入力の返戻
			if(Break == Breaks.end()) return false;
			Text.replace(
				LineEnd,
				Break->size(),
				std::string(Src.GetRules().GetSpelling(Core::Word::StmtEnd)).append(Break->size() - 1, ' ')
			);
			Terminators.push_back(LineEnd);
			IsTerminated[Idx] = true;
		}
	}
	// 両方の読みでコメントと為る末尾は，トークンの列が同じ為に範囲に含めない
	for(size_t Idx = 0; Idx < Ranges.size(); ++Idx) CutTail(Idx);
	const ParsedTree &Read = *Module;
	// エラーと，コメントと認めない閉じを持つ入力と，置いた終端が空の文に為る入力の返戻
	if(
		!IsReadable(Read) || HasModuleEarlyError(Read) || !CollectMarkupComments(Read, false).empty() || std::ranges::any_of(
			Terminators,
			[&Read](const uint32_t At) -> bool {
				const TSNode Token = ts_node_descendant_for_byte_range(Read.GetRoot(), At, At + 1);
				// 空の文の終端かの返戻
				return Read.Is(Token, Core::Role::EmptyStmt) || Read.Is(Read.GetParentOf(Token), Core::Role::EmptyStmt);
			}
		)
	) return false;
	const std::string_view Await = Src.GetRules().GetSpelling(Core::Word::AwaitName);
	const std::string_view StandIn = Src.GetReading().ModuleAwaitStandIn;
	std::string Awaiting = Read;
	bool HasAwait = false, IsRejected = false; // 待機の語と，モジュールの文法が認めない構文の有無
	const std::vector<std::string_view> &Reserved = Src.GetReading().ModuleReservedNames;
	// 最初の被演算子の名前（名前以外は空）
	const auto GetTargetName = [&Read](const TSNode Node) -> std::string_view {
		const TSNode Target = GetTargetOf(Read, Node);
		const std::string_view View = Read.GetView(Target);
		// 名前の返戻
		return Read.Is(Target, Core::Role::Identifier) && !ts_node_child_count(Target) || View == Read.GetReading().PlainValName ?
		View :
		std::string_view();
	};
	// JSX の要素の名前かの判定（`.` で繋いだ名前を含む）
	const auto IsElementName = [&Read](const std::span<const TSNode> Ancestors) -> bool {
		size_t Up = Ancestors.size();
		while(Up && Read.Is(Ancestors[Up - 1], Core::Role::MemberExpr)) --Up;
		// 名前を直に持つタグの有無の返戻
		return Up && (Read.Is(Ancestors[Up - 1], Core::Role::MarkupOpen) || Read.Is(Ancestors[Up - 1], Core::Role::MarkupClose));
	};
	std::vector<bool> Scopes{true}; // 祖先毎の，待機の語を置ける有効範囲か
	WalkChildrenCursor(
		Read.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 認めない構文を見付けた後の走査の省略の返戻
			if(IsRejected) return false;
			// 最も内側の有効範囲への復帰と，子へ渡す有効範囲の追加
			Scopes.resize(Ancestors.size());
			const bool CanAwait = Scopes.back();
			Scopes.push_back(Read.Is(Node, Core::Role::FunctionScope) ? IsAsyncFunctionScope(Read, Node) : CanAwait);
			if(
				!ts_node_child_count(Node) && (Read.Is(Node, Core::Role::NameToken) || Read.Is(Node, Core::Role::AwaitVal)) &&
				!IsElementName(Ancestors) && Read.GetView(Node) == Await &&
				!(CanAwait && !ts_node_is_named(Node) && Read.Is(Ancestors.back(), Core::Role::AwaitMarked))
			) {
				HasAwait = true;
				IsRejected = !CanAwait;
				Awaiting.replace(Read.GetStart(Node), StandIn.size(), StandIn);
			} else if(!ts_node_child_count(Node)) {
				const std::string_view View = Read.GetView(Node);
				IsRejected =
				Read.Is(Node, Core::Role::NameToken) && std::ranges::find(Reserved, View) != Reserved.end() && !IsElementName(Ancestors) ||
				Read.Is(Node, Core::Role::NumLiteral) && View.size() > 1 && View.front() == '0' && View[1] >= '0' && View[1] <= '9';
			} else if(Read.Is(Node, Core::Role::UpdateExpr) || Read.Is(Node, Core::Role::AssignmentOperation)) {
				// 厳格モードで代入出来ない名前
				const std::string_view Name = GetTargetName(Node);
				IsRejected = Name == Src.GetRules().ImplicitFunctionBinding || Src.GetProfile().IsSpelling(Name, Core::Word::DynamicScope);
			} else if(Read.Is(Node, Core::Role::UnaryOperation)) {
				IsRejected = Read.GetView(ts_node_child(Node, 0)) == Read.GetReading().ModuleNamelessOperator && !GetTargetName(Node).empty();
			} else IsRejected = Read.GetProfile().GetKindOf(ts_node_symbol(Node)).Binding == Core::BindingSyntax::DynamicScope;
			// モジュールの文法が認めない構文の無い間の走査の継続の返戻
			return !IsRejected;
		}
	);
	// 待機の語の無い入力と，モジュールの文法が認めない構文を持つ入力の返戻
	if(!HasAwait || IsRejected) return !IsRejected;
	const ParsedTree Trial(Src.GetProfile(), std::move(Awaiting));
	if(!Trial.IsParsed()) throw FormatLimitExceeded("module await probe did not complete", GetTrialFailure(Trial).Val);
	// 全ての待機の語が被演算子を持つ事の返戻
	return !ts_node_has_error(Trial.GetRoot());
}

/**
 * 両方の文法で読める入力の，読みの分かれる範囲の逐語の葉への置換関数（整形仕様 3.1，5.6）
 * 古典スクリプトの読みで開きから行の終わり迄がコメントと為る範囲は，モジュールの読みでは比較の演算子と其の右の式の始まりの為，同じ長さの比較の演算子とリテラルへ換え，古典スクリプトの読みでもトークンから始まる範囲は，モジュールの読みでは待機の語の被演算子から始まる為，同じ長さのリテラルへ換える
 * 範囲の前の構文は両方の読みで同じ，範囲の後の構文の結合はモジュールの読みと同じに為り，文は古典スクリプトの読みで終わる
 * 範囲の後の，両方の読みでコメントと為る末尾は，普通のコメントとして残す
 * 古典スクリプトの読みで代入の左辺又はラベルの直後に在る範囲は，比較の式に為れない為に空白へ換え，代入又はラベルの文の全体と共に保つ
 * 本文の長さ N と解析の費用 P，範囲の後の構文の保護の費用 Q に対し O(N + P + Q)
 * @param Input 解析した入力（逐語の範囲は，解析の為に換えた空白を含まない入力の原文を保つ）
 * @param Script 同じ長さの本文の，古典スクリプトの読みの解析結果
 * @param Module 同じ長さの本文の，モジュールの読みの解析結果
 * @param Ranges 読みの分かれる範囲（昇順）
 * @throws FormatLimitExceeded 逐語保持する範囲を編集で失った場合（フォーマッターの不具合）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadSplitRanges(
	ParseInput &Input,
	const ParsedTree &Script,
	const ParsedTree &Module,
	const std::vector<std::pair<uint32_t, uint32_t>> &Ranges
) {
	ParsedTree &Src = *Input.Src;
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	std::vector<TextEdit> Edits;
	std::vector<LexemeRestoration> Added;
	for(const std::pair<uint32_t, uint32_t> &Range : Ranges) {
		std::string Original(Input.GetProtectedText(Src, Range.first, Range.second));
		const TSNode Comment = ts_node_descendant_for_byte_range(Script.GetRoot(), Range.second - 1, Range.second);
		const TSNode Host = Script.GetParentOf(Comment);
		const TSNode Last = ts_node_descendant_for_byte_range(Module.GetRoot(), Range.second - 1, Range.second);
		const bool IsLineComment = Script.GetView(Comment).starts_with(LineOpen);
		const bool IsModuleComment = Module.GetView(Last).starts_with(LineOpen);
		const uint32_t LineEnd = std::max(Script.GetEnd(Comment), IsModuleComment ? Module.GetEnd(Last) : Range.second);
		const uint32_t Tail = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), LineEnd);
		// パーサーが行の終端の前で空白と読まない Unicode の空白
		TextEdit::Push(Tail, LineEnd, std::string(LineEnd - Tail, ' '), Edits);
		if(IsLineComment && (Script.Is(Host, Core::Role::AssignmentOperation) || Script.Is(Host, Core::Role::Labeled))) {
			TextEdit::Push(Range.first, Range.second, std::string(Range.second - Range.first, ' '), Edits);
			Added.push_back({Range.first, Range.second, std::move(Original), false});
			Added.back().IsSplitReading = true;
			continue;
		}
		// 補間の無いテンプレートリテラル（古典スクリプトの読みでコメントだけの範囲は，モジュールの読みの比較の演算子の綴りの後に置く）
		const TSNode Lead = ts_node_descendant_for_byte_range(Script.GetRoot(), Range.first, Range.first + 1);
		const uint32_t Body = Range.first + (Script.GetStart(Lead) < Range.first);
		TextEdit::Push(Body, Range.second, "`" + std::string(Range.second - Body - 2, 'x') + "`", Edits);
		if(Body > Range.first) Added.push_back({Range.first, Body, std::string()});
		Added.push_back({Body, Range.second, std::move(Original), false});
		// 何方の読みで行コメントに終わる範囲も，後へ終端を補うとコメントの中へ入り，一方の読みだけで文を終える範囲の後の終端は，他方の読みの式を切る
		Added.back().IsSplitStmtEnd = !IsLineComment && !IsModuleComment && HasSplitStmtEnd(Script, Module, Range.second);
		Added.back().IsSplitReading = IsLineComment || IsModuleComment || Added.back().IsSplitStmtEnd;
	}
	TextEdit::Apply(Src, Edits);
	MergeLexemeRestorations(Src, Added);
	if(Src.IsParsed()) ProtectSplitSyntax(Src, Module, Ranges);
	// 終了
	return;
}

/**
 * 末尾のコメントを除く構文の終わりの取得関数（パーサーは，終端を欠く文へ末尾のコメントを含める）
 * 構文の末尾に続くコメントの数 K，木の深さ D に対し O((K + 1)D)
 * @param Read 解析結果
 * @param Node 構文
 * @return 最後のトークンの終わり（コメントだけの構文では，最初のコメントの終わり）
 */
uint32_t ParseAdapter::GetCodeEnd(const ParsedTree &Read, const TSNode Node) {
	uint32_t End = Read.GetEnd(Node);
	while(End > Read.GetStart(Node)) {
		// パーサーが構文の終わりに含める空白を越えた，最後の文字
		uint32_t Last = End - 1;
		while(Last > Read.GetStart(Node) && std::isspace(static_cast<unsigned char>(Read.GetCodeText()[Last]))) --Last;
		const TSNode Tail = ts_node_descendant_for_byte_range(Node, Last, Last + 1);
		const TSNode Before = Read.Is(Tail, Core::Role::Comment) ? ts_node_prev_sibling(Tail) : TSNode();
		// コメントで終わらない構文と，コメントだけの構文での走査の終了
		if(ts_node_is_null(Before) || Read.GetEnd(Before) <= Read.GetStart(Node)) break;
		End = Read.GetEnd(Before);
	}
	// 最後のトークンの終わりの返戻
	return End;
}

/**
 * 指定した位置で終わる，終端で終わる文の取得関数
 * 木の深さ D，構文の末尾に続くコメントの数 K に対し O(D^2 (K + 1))
 * @param Read 解析結果
 * @param End 末尾のコメントを除く構文の終わり
 * @return 最も内側の文（無ければ空）
 */
TSNode ParseAdapter::GetStmtEndingAt(const ParsedTree &Read, const uint32_t End) {
	TSNode Up = ts_node_descendant_for_byte_range(Read.GetRoot(), End - 1, End);
	while(!ts_node_is_null(Up) && GetCodeEnd(Read, Up) == End && !Read.Is(Up, Core::Role::TerminatedStmt)) {
		Up = Read.GetParentOf(Up);
	}
	// 見付けた文の返戻
	return ts_node_is_null(Up) || GetCodeEnd(Read, Up) != End ? TSNode() : Up;
}

/**
 * 指定した位置で，古典スクリプトとモジュールの一方の読みだけが文を終えるかの判定関数（整形仕様 3.1）
 * 木の深さ D，構文の末尾に続くコメントの数 K に対し O(D^2 (K + 1))
 * @param Script 古典スクリプトの読みの解析結果
 * @param Module モジュールの読みの解析結果
 * @param End 読みの分かれる範囲の終わり
 * @return 一方の読みだけが文を終えれば `true`
 */
bool ParseAdapter::HasSplitStmtEnd(const ParsedTree &Script, const ParsedTree &Module, const uint32_t End) {
	// 両方の読みの文の有無の比較の返戻
	return ts_node_is_null(GetStmtEndingAt(Script, End)) != ts_node_is_null(GetStmtEndingAt(Module, End));
}

/**
 * 読みの分かれる範囲の後で構造の異なる構文の保護関数（整形仕様 3.1，5.6）
 * 範囲の葉から，モジュールの読みに同じ位置・同じ種別の構文が在る最も内側の祖先へ辿り，其の子の並びで範囲の後の子が両方の読みに在れば，後の構文は両方の読みで一致する
 * 一致しない時は，文の並びでは一致する子の前迄の文を，其の他の構文では祖先の全体を，テキストの儘保つ
 * 保つ文の終わりが両方の読みで一致し，終端を欠く時は，終端だけを補う
 * パーサーが終端を欠く文へ含める末尾のコメントは，両方の読みで同じ物の為，文の終わりに数えず，保つ範囲にも含めない
 * 範囲の数 M，木の深さ D，範囲を持つ構文の子の総数 C，範囲の後で調べる子の数 S，構文の末尾に続くコメントの数 K に対し O(C + (M + S)(DK + log(M + C)))
 * @param Src 範囲を葉へ換えた解析結果（保護する範囲を足し，欠けた終端を補う）
 * @param Module 同じ長さの本文の，モジュールの読みの解析結果
 * @param Ranges 読みの分かれる範囲（昇順）
 * @throws FormatLimitExceeded 逐語保持する範囲を編集で失った場合（フォーマッターの不具合）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ProtectSplitSyntax(
	ParsedTree &Src,
	const ParsedTree &Module,
	const std::vector<std::pair<uint32_t, uint32_t>> &Ranges
) {
	// モジュールの読みの，同じ位置・同じ種別の構文
	const auto GetPeer = [&Src, &Module](const TSNode Node) -> TSNode {
		const uint32_t Start = Src.GetStart(Node), End = GetCodeEnd(Src, Node);
		TSNode Peer = ts_node_descendant_for_byte_range(Module.GetRoot(), Start, End);
		while(!ts_node_is_null(Peer) && Module.GetStart(Peer) == Start && GetCodeEnd(Module, Peer) == End) {
			// 同じ種別の構文の返戻
			if(Module.GetSymbol(Peer) == Src.GetSymbol(Node)) return Peer;
			Peer = Module.GetParentOf(Peer);
		}
		// 同じ構文が無い事の返戻
		return {};
	};
	const std::string Terminator(Src.GetRules().GetSpelling(Core::Word::StmtEnd));
	std::vector<TextEdit> Edits; // 欠けた終端の挿入
	std::vector<size_t> Terminated; // 終端を補う範囲の添字
	std::vector<std::pair<size_t, bool>> Closed; // 末尾のコメントの前で文を終える解析だけの終端を置く範囲の添字と，読みの分かれる範囲で終わるか
	uint32_t Covered = 0; // 保つ範囲の終わり
	// 構文の全体を保つ範囲の追加
	const auto Protect = [&](const TSNode Node) -> void {
		const uint32_t Start = Src.GetStart(Node), End = GetCodeEnd(Src, Node);
		const TSNode Stmt = GetStmtEndingAt(Src, End);
		const bool IsSplitEnd = std::ranges::binary_search(Ranges, End, std::less<uint32_t>(), &std::pair<uint32_t, uint32_t>::second);
		// 読みの分かれる範囲で終わらず，両方の読みの文が同じ位置で終わる構文への，欠けた終端の追加
		if(
			!ts_node_is_null(Stmt) && Src.GetStart(Stmt) >= Start && !ts_node_is_null(GetStmtEndingAt(Module, End)) &&
			!Src.Is(Src.GetChild(Stmt, ts_node_child_count(Stmt) - 1), Core::Role::StmtTerminatorToken) && !IsSplitEnd
		) {
			TextEdit::Push(End, End, Terminator, Edits);
			Terminated.push_back(Src.ProtectedOperatorChains.size());
		} else if(End < Src.GetEnd(Node)) {
			TextEdit::Push(End, End, Terminator, Edits);
			Closed.emplace_back(Src.ProtectedOperatorChains.size(), IsSplitEnd);
		}
		Src.ProtectedOperatorChains.emplace_back(Start, End);
		Covered = std::max(Covered, End);
		// 終了
		return;
	};
	struct Siblings {
		std::vector<TSNode> Children; // コメントを除く子の並び
		std::vector<TSNode> Peers; // モジュールの読みの，コメントを除く子の並び
	};
	std::unordered_map<const void *, Siblings> Hosts; // 範囲を持つ構文毎の子の並び
	// 並びの中の構文の位置（無ければ終わり）
	const auto FindIn =
	[](const ParsedTree &Read, const std::vector<TSNode> &Nodes, const TSNode Item) -> std::vector<TSNode>::const_iterator {
		// 並びに無い構文の返戻
		if(ts_node_is_null(Item)) return Nodes.end();
		const uint32_t Start = Read.GetStart(Item);
		std::vector<TSNode>::const_iterator Found = std::ranges::lower_bound(
			Nodes,
			Start,
			std::less<uint32_t>(),
			[&Read](const TSNode Node) -> uint32_t {
				// 構文の始まりの返戻
				return Read.GetStart(Node);
			}
		);
		while(Found != Nodes.end() && !ts_node_eq(*Found, Item)) {
			// 同じ位置に無い構文の返戻
			if(Read.GetStart(*Found) != Start) return Nodes.end();
			++Found;
		}
		// 見付けた位置の返戻
		return Found;
	};
	for(const std::pair<uint32_t, uint32_t> &Range : Ranges) {
		// 前の範囲と共に保つ構文の中の範囲の読飛し
		if(Range.first < Covered) continue;
		TSNode Child = ts_node_descendant_for_byte_range(Src.GetRoot(), Range.first + 1, Range.second);
		TSNode Node = Src.GetParentOf(Child), Peer = GetPeer(Node);
		while(ts_node_is_null(Peer) && !ts_node_is_null(Src.GetParentOf(Node))) {
			Child = Node;
			Node = Src.GetParentOf(Node);
			Peer = GetPeer(Node);
		}
		if(ts_node_is_null(Peer)) Peer = Module.GetRoot();
		auto [Entry, IsNew] = Hosts.try_emplace(Node.id);
		Siblings &Host = Entry->second;
		// 範囲を持つ構文毎に１度だけ行う，子の並びの収集
		if(IsNew) {
			for(const ParsedChild &Item : Src.GetChildrenOf(Node)) if(!Src.Is(Item.Node, Core::Role::Comment)) {
				Host.Children.push_back(Item.Node);
			}
			for(const ParsedChild &Item : Module.GetChildrenOf(Peer)) if(!Module.Is(Item.Node, Core::Role::Comment)) {
				Host.Peers.push_back(Item.Node);
			}
		}
		const std::vector<TSNode> &Children = Host.Children, &Peers = Host.Peers;
		// 両方の読みに在り，前の子が区切でない子か
		const auto IsShared = [&Src, &Module, &Peers, &FindIn, &GetPeer](const TSNode Item, const bool IsNext) -> bool {
			const std::vector<TSNode>::const_iterator Found = FindIn(Module, Peers, GetPeer(Item));
			// 並びに在り，範囲の直後の子なら範囲が区切で終わらない事の返戻
			return Found != Peers.end() && (!IsNext || Found == Peers.begin() || Src.IsNamed(*std::prev(Found)));
		};
		size_t Idx = static_cast<size_t>(FindIn(Src, Children, Child) - Children.begin());
		const bool IsTail = GetCodeEnd(Src, Child) == Range.second;
		// 範囲で終わる子の後が両方の読みで一致する構文は保護を要しない
		if(IsTail && (Idx + 1 >= Children.size() || IsShared(Children[Idx + 1], true))) continue;
		if(!Src.Is(Node, Core::Role::StmtHost)) {
			Protect(Node);
			continue;
		}
		// 範囲で終わる文は，前の構文が両方の読みで同じで，終端も補わない為に保護を要しない
		for(Idx += IsTail; Idx < Children.size() && !IsShared(Children[Idx], false); ++Idx) Protect(Children[Idx]);
	}
	// 補った終端も，文と共に保つ
	TextEdit::Apply(Src, Edits);
	for(const size_t Idx : Terminated) Src.ProtectedOperatorChains[Idx].second += static_cast<uint32_t>(Terminator.size());
	std::vector<LexemeRestoration> Added; // 出力に書かない終端
	for(const auto &[Idx, IsSplitEnd] : Closed) {
		const uint32_t Start = Src.ProtectedOperatorChains[Idx].second;
		Src.ProtectedOperatorChains[Idx].second += static_cast<uint32_t>(Terminator.size());
		Added.push_back({Start, Src.ProtectedOperatorChains[Idx].second, std::string(), false});
		Added.back().IsSplitReading = IsSplitEnd;
	}
	std::ranges::sort(Added, std::less<uint32_t>(), &LexemeRestoration::Start);
	MergeLexemeRestorations(Src, Added);
	std::ranges::sort(Src.ProtectedOperatorChains);
	// 終了
	return;
}

/**
 * 名前と読まれた待機の語の後の正規表現の読直関数（整形仕様 3.1，5.2）
 * 非同期の関数の中とモジュールの最上位の `await` は単項の演算子で，後に続く `/` は正規表現の開きだが，パーサーは `await` を名前とも読み，除算の読みがエラー無く続けば其方を採る
 * 待機の語を同じ長さの単項の演算子へ換えた試行で被演算子を求め，正規表現なら，其の本体を除算の読みではエラーに為る同じ長さの閉括弧へ換えて読み直す
 * パーサーの選ぶ読みは離れた位置のエラーでも変わる為，名前と読まれた物が在れば，演算子と読まれた物の正規表現も共に換える
 * 本文の長さ B，待機の語の綴りを含むノードと其の子の数 V，隠れた語が現れなく為る迄の試行の数 T，解析の費用 P，後に `/` の続く待機の語の数 A，其の祖先と祖先の子，被演算子の左端の子孫の数 D，非同期の語の後の間隙の長さ L，位置の逆変換の費用 Q に対し O(B + (T + 1)V + TP + A(D + L + Q) + A log(A + 1))（後に `/` の続く名前の `await` の無い入力は O(B + V)）
 * @param Input 解析した入力（正規表現の本体を換える）
 * @return 関数の外に在り，モジュールの読みと定まらない為に換えない正規表現（昇順）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<ParseAdapter::AwaitRegex> ParseAdapter::ReadAwaitRegexes(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const std::string_view Await = Src.GetRules().GetSpelling(Core::Word::AwaitName);
	const std::string_view StandIn = Src.GetReading().ModuleAwaitStandIn;
	std::string Text(Src.GetCodeText());
	std::vector<uint32_t> Awaits; // 後に `/` の続く `await` の位置
	bool HasName = false; // 其の中に名前と読まれた物が在るか
	// 木の中の，後に `/` の続く `await` の演算子への置換関数（前の語の誤読で，正規表現の末尾に隠れた物を含む）
	const auto Replace = [&](const ParsedTree &Read) -> bool {
		const size_t KnownCount = Awaits.size();
		// 語の記録と，本文の置換
		const auto Add = [&](const uint32_t At) -> void {
			Awaits.push_back(At);
			Text.replace(At, StandIn.size(), StandIn);
			// 終了
			return;
		};
		size_t Found = Read.find(Await); // 訪問中のノードの始まり以後の最初の綴り
		std::vector<bool> Scopes{true}; // 祖先毎の，待機の語を演算子と読み得る有効範囲か
		std::vector<TSNode> Words; // 祖先毎の，子の並びで次の兄弟を待つ待機の語（無ければ空ノード）
		WalkChildrenCursor(
			Read.GetRoot(),
			[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
				// 最も内側の有効範囲と子の並びへの復帰
				Scopes.resize(Ancestors.size());
				Words.resize(Ancestors.size());
				// コメントを除く次の兄弟での，待機の語の後の `/` の照合
				if(TSNode &Word = Words.back(); !ts_node_is_null(Word) && !ts_node_is_extra(Node)) {
					if(Read.GetView(Node).starts_with('/')) {
						HasName = HasName || Read.Is(Word, Core::Role::Identifier);
						Add(Read.GetStart(Word));
					}
					Word = TSNode();
				}
				while(Found < Read.GetStart(Node)) Found = Read.find(Await, Found + 1);
				// 綴りを含まないノードの中へ降りない事の返戻
				if(Found >= Read.GetEnd(Node)) return false;
				// 子へ渡す有効範囲の追加
				const bool CanAwait = Scopes.back();
				Scopes.push_back(Read.Is(Node, Core::Role::FunctionScope) ? IsAsyncFunctionScope(Read, Node) : CanAwait);
				if(CanAwait && Read.Is(Node, Core::Role::Regex)) {
					const uint32_t End = TextEdit::SkipSpaceLeft(Read, Read.GetReading(), Read.GetEnd(ts_node_named_child(Node, 0)));
					if(std::string_view(Read).substr(0, End).ends_with(Await)) Add(End - static_cast<uint32_t>(Await.size()));
				} else if(
					CanAwait && !ts_node_child_count(Node) && Read.GetView(Node) == Await &&
					(Read.Is(Node, Core::Role::Identifier) || Read.Is(Ancestors.back(), Core::Role::PrefixAwait))
				) Words.back() = Node;
				// コメントの中へ降りない走査の返戻
				return !Read.Is(Node, Core::Role::Comment);
			}
		);
		// 換えた語の有無の返戻
		return Awaits.size() > KnownCount;
	};
	Replace(Src);
	// 後に `/` の続く名前の `await` の無い入力の返戻
	if(!HasName) return {};
	std::optional<ParsedTree> Replaced; // 待機の語を演算子へ換えた試行
	// 隠れて居た語が現れなく為る迄の試行
	do {
		Replaced.emplace(Src.GetProfile(), std::string(Text));
		if(!Replaced->IsParsed()) throw FormatLimitExceeded("await operand probe did not complete", GetTrialFailure(*Replaced).Val);
	} while(Replace(*Replaced));
	const ParsedTree &Trial = *Replaced;
	std::ranges::sort(Awaits);
	std::vector<AwaitRegex> Undecided;
	std::vector<TextEdit> Edits;
	std::vector<LexemeRestoration> Added;
	for(const uint32_t At : Awaits) {
		// 演算子の後の式の始まり
		const TSNode Operator = ts_node_descendant_for_byte_range(Trial.GetRoot(), At, At + 1);
		TSNode Operand{};
		bool IsAfter = false;
		// コメントを除く次の兄弟の探索（深い入れ子で根から辿り直さない為，親の子列から読む）
		HasChildOf(
			Trial.GetParentOf(Operator),
			[&Operator, &Operand, &IsAfter](const TSNode Child) -> bool {
				if(IsAfter && !ts_node_is_extra(Child)) Operand = Child;
				IsAfter = IsAfter || ts_node_eq(Child, Operator);
				// 次の兄弟での走査の終了の返戻
				return !ts_node_is_null(Operand);
			}
		);
		while(!ts_node_is_null(Operand) && !Trial.Is(Operand, Core::Role::Regex)) Operand = ts_node_child(Operand, 0);
		// 正規表現で始まらない被演算子の読飛し
		if(ts_node_is_null(Operand)) continue;
		// 試行で読めた最も内側の関数
		TSNode Scope = Trial.GetParentOf(Operator);
		while(!ts_node_is_null(Scope) && !Trial.Is(Scope, Core::Role::FunctionScope)) Scope = Trial.GetParentOf(Scope);
		const bool IsOutside = ts_node_is_null(Scope);
		const AwaitRegex Regex{
			.Await = At,
			.Start = Trial.GetStart(Operand),
			.PatternEnd = Trial.GetEnd(ts_node_named_child(Operand, 0)),
			.End = Trial.GetEnd(Operand)
		};
		if(IsOutside && DecideSrcGoal(Src) != Lang::SrcGoal::Module) {
			Undecided.push_back(Regex);
			continue;
		}
		// 非同期でない関数の中の名前の読飛し
		if(!IsOutside && !IsAsyncFunctionScope(Trial, Scope)) continue;
		TextEdit::Push(Regex.Start + 1, Regex.PatternEnd, std::string(Regex.PatternEnd - Regex.Start - 1, ')'), Edits);
		Added.push_back({Regex.Start, Regex.End, std::string(Input.GetProtectedText(Src, Regex.Start, Regex.End)), false});
	}
	TextEdit::Apply(Src, Edits);
	MergeLexemeRestorations(Src, Added);
	// 読みの定まらない正規表現の返戻
	return Undecided;
}

/**
 * 関数の外の待機の語の後で読みの分かれる範囲の読直関数（整形仕様 3.1，5.6）
 * パーサーは関数の外の `await` をモジュールの単項の演算子と読むが，古典スクリプトでは名前の為，後に続く `/` は正規表現の開きでなく除算の演算子と為り，以後のトークンとコメントも異なり得る
 * 名前へ換えた同じ長さの本文も読める入力は，両方の読みのトークンの列を比べ，一致する位置に戻る迄の範囲を逐語の葉へ換える
 * 範囲の全体が１つの葉で，文の終わりも両方の読みで同じなら，葉が原文を其の儘保つ為に換えない
 * 古典スクリプトの読みで後の改行が文を終える待機の語は，モジュールの読みでは後の被演算子へ続く為，読みの分かれる語として記録し，後の改行を保つ
 * 待機の語の読みの定まる位置の正規表現は，両方の読みを比べる前に読み直す
 * ノード数 N と解析の費用 P，正規表現の読直と範囲の置換の費用 Q，関数の外の待機の語の数 A，其れを含む文の数 S，文の末尾のコメントの数 K，木の深さ D に対し O(N + P + Q + (A + S)log(S + 1) + (S + K)D)（待機の語の綴りの無い入力は本文の長さ B に対し O(B)）
 * @param Input 解析した入力（待機の語の後の正規表現の本体と，読みの分かれる範囲を換え，読みの分かれる語を記録する）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadSplitAwaits(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const std::string_view StandIn = Src.GetReading().ScriptAwaitStandIn;
	const std::string_view Await = Src.GetRules().GetSpelling(Core::Word::AwaitName);
	// モジュールと古典スクリプトを分けない文法の入力と，待機の語の綴りの無い入力の終了
	if(StandIn.empty() || Src.find(Await) == std::string::npos) return;
	const std::vector<AwaitRegex> Regexes = ReadAwaitRegexes(Input);
	// 目標の定まる入力と，解析を終えれない入力の終了
	if(Src.GetReading().SrcGoal != Lang::SrcGoal::Undetermined || !Src.IsParsed()) return;
	std::string Text(Src.GetCodeText()), Operators = Text;
	std::vector<uint32_t> Awaits; // 関数の外の待機の語の位置（昇順）
	// 古典スクリプトの読みの名前と，モジュールの読みの正規表現への置換
	for(const AwaitRegex &Regex : Regexes) {
		Text.replace(Regex.Await, StandIn.size(), StandIn);
		Operators.replace(Regex.Start + 1, Regex.PatternEnd - Regex.Start - 1, Regex.PatternEnd - Regex.Start - 1, ')');
	}
	WalkSpellingHolders(
		Src,
		Await,
		[&](const TSNode Node, const std::span<const TSNode>) -> bool {
			if(
				!ts_node_child_count(Node) && (Src.Is(Node, Core::Role::Identifier) || Src.Is(Node, Core::Role::AwaitVal)) &&
				Src.GetView(Node) == Await
			) {
				Awaits.push_back(Src.GetStart(Node));
				Text.replace(Awaits.back(), StandIn.size(), StandIn);
			}
			// 関数の中へ降りない走査の返戻
			return !Src.Is(Node, Core::Role::FunctionScope);
		}
	);
	// 関数の外の待機の語の無い入力と，何方か一方の文法で読む入力の終了
	if(Regexes.empty() && Awaits.empty() || DecideSrcGoal(Src) != Lang::SrcGoal::Undetermined) return;
	const ParsedTree Script(Src.GetProfile(), std::move(Text)), Module(Src.GetProfile(), std::move(Operators));
	for(const ParsedTree *const Trial : {&Script, &Module}) if(!Trial->IsParsed()) {
		throw FormatLimitExceeded("await reading probe did not complete", GetTrialFailure(*Trial).Val);
	}
	std::vector<uint32_t> Ends; // 古典スクリプトの読みの，待機の語を含む文の終わり（昇順）
	WalkSpellingHolders(
		Script,
		StandIn,
		[&Ends, &Script](const TSNode Node, const std::span<const TSNode>) -> bool {
			if(Script.Is(Node, Core::Role::TerminatedStmt)) Ends.push_back(GetCodeEnd(Script, Node));
			// 関数の中へ降りない走査の返戻
			return !Script.Is(Node, Core::Role::FunctionScope);
		}
	);
	std::ranges::sort(Ends);
	std::vector<LexemeRestoration> Splits; // 古典スクリプトの読みで，後の改行が文を終える待機の語
	for(const uint32_t At : Awaits) {
		const uint32_t End = At + static_cast<uint32_t>(Await.size());
		if(!std::ranges::binary_search(Ends, End)) continue;
		Splits.push_back({At, End, std::string(Await), false});
		Splits.back().IsSplitReading = true;
	}
	MergeLexemeRestorations(Src, Splits);
	// 待機の語を名前と演算子の一方だけで読める入力の終了
	if(!IsReadable(Src) || !IsReadable(Script) || !IsReadable(Module)) return;
	struct Token {
		uint32_t Start; // 始まりの位置
		uint32_t End; // 終わりの位置（含まない）
		bool IsComment; // コメントか

		bool operator==(const Token &) const = default;
	};
	// トークンとコメントの列
	const auto CollectTokens = [](const ParsedTree &Read) -> std::vector<Token> {
		std::vector<Token> Tokens;
		WalkChildrenCursor(
			Read.GetRoot(),
			[&Read, &Tokens](const TSNode Node) -> bool {
				const bool IsComment = Read.Is(Node, Core::Role::Comment);
				const bool IsToken = IsComment || Read.Is(Node, Core::Role::Regex) || !ts_node_child_count(Node);
				if(IsToken && Read.GetLen(Node)) Tokens.push_back({Read.GetStart(Node), Read.GetEnd(Node), IsComment});
				// トークンの内側へ降りない走査の返戻
				return !IsToken;
			}
		);
		// 原文順の列の返戻
		return Tokens;
	};
	const std::vector<Token> ScriptTokens = CollectTokens(Script), ModuleTokens = CollectTokens(Module);
	std::vector<std::pair<uint32_t, uint32_t>> Ranges;
	size_t Left = 0, Right = 0;
	// 両方の読みの次のトークンが同じかの判定
	const auto IsSame = [&] -> bool {
		// 範囲と種別の一致の返戻
		return Left < ScriptTokens.size() && Right < ModuleTokens.size() && ScriptTokens[Left] == ModuleTokens[Right];
	};
	while(Left < ScriptTokens.size() || Right < ModuleTokens.size()) {
		if(IsSame()) {
			++Left;
			++Right;
			continue;
		}
		const size_t First = Right;
		uint32_t Start = std::numeric_limits<uint32_t>::max(), End = 0;
		// 手前のトークンに掛からない同じトークンが揃う迄の，前に在る側のトークンの取込
		while((Left < ScriptTokens.size() || Right < ModuleTokens.size()) && (!IsSame() || ScriptTokens[Left].Start < End)) {
			const Token &Next =
			Right == ModuleTokens.size() || Left < ScriptTokens.size() && ScriptTokens[Left].Start <= ModuleTokens[Right].Start ?
			ScriptTokens[Left++] :
			ModuleTokens[Right++];
			Start = std::min(Start, Next.Start);
			End = std::max(End, Next.End);
		}
		End = TextEdit::SkipSpaceLeft(Src, Src.GetReading(), End);
		if(
			Right - First != 1 || ModuleTokens[First].Start != Start || ModuleTokens[First].End != End ||
			HasSplitStmtEnd(Script, Module, End)
		) Ranges.emplace_back(Start, End);
	}
	if(!Ranges.empty()) ReadSplitRanges(Input, Script, Module, Ranges);
	// 終了
	return;
}

/**
 * トークンの間の Unicode の空白の収集関数（整形仕様 5.2）
 * 改行の働きを決めるパーサーの語彙走査は ASCII の空白だけを読み飛ばす為，トークンの間に在る ASCII 以外の空白を，同じ長さの ASCII の空白へ換える対象とする
 * 空白の誤読はトークンの範囲も変え得る為，読み直した木でトークンの内側に入る空白は対象から除き，対象が定まる迄読み直す
 * 原文長 B，ノード数 N，読直の回数 R，１回の解析の費用 P に対し O(B + R(N + P))（トークンの間に ASCII 以外の空白の無い入力は解析無）
 * @param Src 解析結果
 * @param Trial 換える空白の範囲を換えた本文の試行の，空の格納先（範囲が無ければ参照しない）
 * @return 換える空白の範囲（昇順）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::CollectUnicodeSpaces(
	const ParsedTree &Src,
	std::optional<ParsedTree> &Trial
) {
	const std::string_view Code = Src.GetCodeText();
	struct Space {
		uint32_t Start; // 空白の始まり
		uint32_t Width; // 空白の UTF-8 の長さ
		bool IsReplaced; // ASCII の空白へ換えたか
		bool IsInToken; // 読み直した木でトークンの内側に入ったか
	};
	std::vector<Space> Spaces; // ASCII 以外の空白（原文順）
	for(uint32_t At = 0; At < Code.size(); ++At) if(static_cast<unsigned char>(Code[At]) > 0X7F) {
		const uint32_t Width = static_cast<uint32_t>(TextEdit::SpaceAt(Code, Src.GetReading(), At));
		if(Width) Spaces.push_back({At, Width, false, false});
	}
	// ASCII 以外の空白の無い入力の返戻
	if(Spaces.empty()) return {};
	std::string Text(Code);
	while(true) {
		const ParsedTree &Read = Trial ? *Trial : Src;
		bool HasChanged = false;
		// 空白の，トークンの内側に在るかに依る換え方の更新
		const auto Settle = [&Code, &Text, &HasChanged](Space &Target, const bool IsInside) -> void {
			// 換え方の変わらない空白の終了
			if(Target.IsInToken || IsInside != Target.IsReplaced) return;
			if(IsInside) Text.replace(Target.Start, Target.Width, Code.substr(Target.Start, Target.Width));
			else Text.replace(Target.Start, Target.Width, Target.Width, ' ');
			Target.IsReplaced = !IsInside;
			Target.IsInToken = IsInside;
			HasChanged = true;
			// 終了
			return;
		};
		size_t Next = 0;
		WalkChildrenCursor(
			Read.GetRoot(),
			[&](const TSNode Node) -> bool {
				// 子を持つノードの内側の走査の返戻
				if(ts_node_child_count(Node)) return true;
				for(; Next < Spaces.size() && Spaces[Next].Start < Read.GetStart(Node); ++Next) Settle(Spaces[Next], false);
				for(; Next < Spaces.size() && Spaces[Next].Start < Read.GetEnd(Node); ++Next) Settle(Spaces[Next], true);
				// 子の無いノードへ降りない事の返戻
				return false;
			}
		);
		for(; Next < Spaces.size(); ++Next) Settle(Spaces[Next], false);
		if(!HasChanged) break;
		Trial.emplace(Src.GetProfile(), Text);
		if(!Trial->IsParsed()) throw FormatLimitExceeded("Unicode space reading probe did not complete", GetTrialFailure(*Trial).Val);
	}
	std::vector<std::pair<uint32_t, uint32_t>> Ranges;
	for(const Space &Target : Spaces) if(Target.IsReplaced) Ranges.emplace_back(Target.Start, Target.Start + Target.Width);
	// トークンの間の空白の返戻
	return Ranges;
}

/**
 * Unicode の空白をパーサーの語彙走査へ伝える読直関数（整形仕様 5.2）
 * HTML 風コメントの読直の後に呼び，コメントの中の空白をトークンの間の空白と読まない
 * 空白の数 S と，収集・編集の適用の費用 Q に対し O(S + Q)
 * @param Input 解析した入力（トークンの間の空白を換える）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadUnicodeSpaces(ParseInput &Input) {
	std::optional<ParsedTree> Trial;
	std::vector<TextEdit> Edits;
	for(const auto &[Start, End] : CollectUnicodeSpaces(*Input.Src, Trial)) {
		TextEdit::Push(Start, End, std::string(End - Start, ' '), Edits);
	}
	// 換える空白の無い入力の終了
	if(Edits.empty()) return;
	AdoptTrial(*Input.Src, *Trial, std::move(Edits));
	// 終了
	return;
}

/**
 * 全ての位置へ同じ字を補った本文の生成関数
 * 本文の長さ B，位置の数 K と補う字の長さ L に対し O(B + KL)
 * @param Code 元の本文
 * @param Offsets 補う位置（昇順）
 * @param Text 補う字
 * @return 字を補った本文
 * @throws std::bad_alloc 本文のメモリーを確保出来ない場合
 * @throws std::length_error 本文が文字列の長さの上限を超える場合
 */
std::string ParseAdapter::InsertAt(
	const std::string_view Code,
	const std::vector<uint32_t> &Offsets,
	const std::string_view Text
) {
	std::string Result;
	Result.reserve(Code.size() + Text.size() * Offsets.size());
	size_t Copied = 0;
	for(const uint32_t At : Offsets) {
		Result.append(Code, Copied, At - Copied).append(Text);
		Copied = At;
	}
	Result.append(Code, Copied);
	// 字を補った本文の返戻
	return Result;
}

/**
 * 原文に無い文の終端を全ての位置へ補い，補った本文の試行の木を引き継ぐ関数（整形仕様 5.2）
 * 補う位置の数 K と，試行の引継の費用 Q に対し O(K + Q)
 * @param Src 終端を補う解析結果（補った終端は，出力に書かない解析用のトークンとして記録する）
 * @param Trial 同じ位置へ終端を補った本文の試行（木の所有権を移す）
 * @param Offsets 補う位置（昇順）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void ParseAdapter::InsertTerminators(ParsedTree &Src, ParsedTree &Trial, const std::vector<uint32_t> &Offsets) {
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	const uint32_t Width = static_cast<uint32_t>(Terminator.size());
	std::vector<TextEdit> Edits;
	std::vector<LexemeRestoration> Added;
	for(uint32_t Idx = 0; Idx < Offsets.size(); ++Idx) {
		TextEdit::Push(Offsets[Idx], Offsets[Idx], std::string(Terminator), Edits);
		const uint32_t Start = Offsets[Idx] + Width * Idx;
		Added.push_back({Start, Start + Width, std::string()});
	}
	AdoptTrial(Src, Trial, std::move(Edits), std::move(Added));
	// 終了
	return;
}

/**
 * 終了タグの終える空の本体の読直関数（整形仕様 2.1，5.2）
 * 処理系は終了タグを文の終端と読むが，パーサーは見出の直後の終了タグを空の本体と読まず，後の文を本体と，後の節の語を名前と読む
 * 文を終え得る全ての終了タグの前へ解析用の終端を補い，制御構文の空の本体に為った物だけを残す
 * 選別の回数 R，１回の解析と走査の費用 P に対し O(RP)（見出の直後の終了タグもエラーも無い入力は１回の走査，終了タグの無い入力は本文長 B に対し O(B)）
 * @param Input 解析した入力（補った終端は，原文に無い解析用のトークンとして記録する）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadTagBodies(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	constexpr std::string_view ClosingTag = "?>";
	const std::string_view Code = Src.GetCodeText();
	// 訪問したノード以後の最初の終了タグの綴りの位置（文字列・コメントの中の綴りも含む）
	size_t Tag = Src.GetReading().DoesMisbindEmbeddedBranches ? Code.find(ClosingTag) : std::string_view::npos;
	// 終了タグの終える本体を読み違えない文法と，終了タグの無い入力の終了
	if(Tag == std::string_view::npos) return;
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	const uint32_t Width = static_cast<uint32_t>(Terminator.size());
	std::vector<uint32_t> Ends, Misread; // 終了タグの終え得る文の終わりと，其の内の後の文を本体と読んだ見出の終わり（昇順）
	TSNode Last{}; // 同じタグの中で最後に読んだコードのトークン，又は内側へ降りなかった構文
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node, const TSNode Parent) -> bool {
			// コメントと，パーサーの補ったトークンの内側へ降りない事の返戻
			if(Src.Is(Node, Core::Role::Comment) || ts_node_is_missing(Node)) return false;
			if(!Src.Is(Node, Core::Role::CodeBoundary)) {
				// 先行順の訪問は開始位置の昇順の為，綴りの位置は戻らない
				if(Tag < Src.GetStart(Node)) Tag = Code.find(ClosingTag, Src.GetStart(Node));
				// 終了タグ又はパーサーの補ったトークンを含み得る構文の内側の走査の返戻
				if(ts_node_child_count(Node) && (Tag < Src.GetEnd(Node) || ts_node_has_error(Node))) return true;
				Last = Node;
				// 記録したトークン・構文の内側へ降りない事の返戻
				return false;
			}
			// 終了タグの直前の構文の，最後のトークン迄の降下
			for(bool HasInner = !ts_node_is_null(Last); HasInner;) {
				HasInner = false;
				WalkChildrenCursor(
					Last,
					[&Src, &Last, &HasInner](const TSNode Inner) -> bool {
						// コメント以外の直接の子の記録
						if(!Src.Is(Inner, Core::Role::Comment)) {
							Last = Inner;
							HasInner = true;
						}
						// 直接の子の内側へ降りない事の返戻
						return false;
					}
				);
			}
			// タグの始まりと本体の囲み・文の終端の直後では，終了タグの終える文が無い
			if(
				!ts_node_is_null(Last) && !Src.Is(Last, Core::Role::CodeOpeningTag) && !Src.Is(Last, Core::Role::StmtTerminatorToken) &&
				!Src.Is(Last, Core::Role::OpeningBraceToken) && !Src.Is(Last, Core::Role::ClosingBraceToken) &&
				!Src.Is(Last, Core::Role::ColonToken)
			) {
				Ends.push_back(Src.GetEnd(Last));
				// 終了タグの後の文を本体と読んだ制御構文か
				const TSNode Body = Src.Is(Parent, Core::Role::BodyOwner) ? Src.GetFieldChild(Parent, Core::ChildRole::Body) : TSNode{};
				if(!ts_node_is_null(Body) && Src.GetStart(Body) > Src.GetStart(Node)) Misread.push_back(Ends.back());
			}
			Last = {};
			// 地の文との境界の内側へ降りない事の返戻
			return false;
		}
	);
	// 終了タグの終える文を読み違え得ない入力の終了
	if(Misread.empty() && !ts_node_has_error(Src.GetRoot())) return;
	std::optional<ParsedTree> Trial;
	// 空の本体と読めない物が無く為る迄の，補った終端の選別
	for(bool IsSettled = false; !IsSettled && !Ends.empty();) {
		const size_t Count = Ends.size();
		Trial.emplace(Src.GetProfile(), InsertAt(Src.GetCodeText(), Ends, Terminator));
		if(!Trial->IsParsed()) throw FormatLimitExceeded("closing tag reading probe did not complete", GetTrialFailure(*Trial).Val);
		std::vector<uint32_t> Bodies;
		uint32_t Passed = 0; // 読んだ位置迄に補った終端の数
		WalkChildrenCursor(
			Trial->GetRoot(),
			[&](const TSNode Node, const TSNode Parent) -> bool {
				// 空の文でない構文の内側の走査の返戻
				if(!Trial->Is(Node, Core::Role::EmptyStmt)) return true;
				const uint32_t Start = Trial->GetStart(Node);
				while(Passed < Count && Ends[Passed] + Width * Passed < Start) ++Passed;
				if(Passed < Count && Ends[Passed] + Width * Passed == Start && Trial->Is(Parent, Core::Role::BodyOwner)) {
					Bodies.push_back(Ends[Passed]);
				}
				// 空の文の内側へ降りない事の返戻
				return false;
			}
		);
		IsSettled = Bodies.size() == Count;
		Ends.clear();
		// 全ての位置へ補うとエラーの読みも変わる為，見出の終わりは初回の試行に依らず残す
		std::ranges::set_union(Bodies, std::exchange(Misread, {}), std::back_inserter(Ends));
	}
	// 終了タグの終える空の本体の無い入力の終了
	if(Ends.empty()) return;
	InsertTerminators(Src, *Trial, Ends);
	// 終了
	return;
}

/**
 * 短い開始タグを地の文とする設定の読直関数（整形仕様 2.1，5.2）
 * 処理系は設定に依り `<?` をコードの開始とも地の文の字とも読む為，コードと読むと文法に反し，地の文と読めば文法に合う入力は，全ての `<?` を地の文とする（XML の宣言・処理命令を持つテンプレート）
 * 先の `<?` を地の文とすると後のタグの読みが変わり得る為，コードの開始が無く為る迄読み直す
 * エラーを持つ木の短い開始タグの世代の数 G，１回の解析と走査の費用 P に対し O(GP)（短い開始タグ又はエラーの無い入力は O(1) 又は１回の走査）
 * @param Input 解析した入力（地の文と読む時は，タグの字を元の綴りへ戻す地の文の字へ換える）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadShortTags(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	constexpr std::string_view ShortTag = "<?";
	// 短い開始タグを持ち得ない文法と，コードと読める入力の終了
	if(!Src.GetProfile().FindSymbolWithRole(Core::Role::CodeOpeningTag) || !ts_node_has_error(Src.GetRoot())) return;
	std::string Text(Src.GetCodeText());
	std::vector<uint32_t> Tags; // 地の文とする短い開始タグの位置
	std::optional<ParsedTree> Trial;
	while(true) {
		const ParsedTree &Read = Trial ? *Trial : Src;
		const size_t Known = Tags.size();
		WalkAst(
			Read.GetRoot(),
			[&](const TSNode Node) -> void {
				// 短い開始タグの記録
				if(Read.Is(Node, Core::Role::CodeOpeningTag) && Read.GetView(Node) == ShortTag) Tags.push_back(Read.GetStart(Node));
				// 終了
				return;
			}
		);
		if(Tags.size() == Known) break;
		for(size_t Idx = Known; Idx < Tags.size(); ++Idx) Text.replace(Tags[Idx], ShortTag.size(), ShortTag.size(), 'a');
		Trial.emplace(Src.GetProfile(), Text);
		if(!Trial->IsParsed()) throw FormatLimitExceeded("short tag reading probe did not complete", GetTrialFailure(*Trial).Val);
	}
	// 短い開始タグの無い入力と，地の文としても文法に合わない入力の終了
	if(!Trial || ts_node_has_error(Trial->GetRoot())) return;
	std::ranges::sort(Tags);
	std::vector<TextEdit> Edits;
	std::vector<LexemeRestoration> Added;
	for(const uint32_t At : Tags) {
		const uint32_t End = At + static_cast<uint32_t>(ShortTag.size());
		TextEdit::Push(At, End, std::string(ShortTag.size(), 'a'), Edits);
		Added.push_back({At, End, std::string(ShortTag), false});
	}
	AdoptTrial(Src, *Trial, std::move(Edits), std::move(Added));
	// 終了
	return;
}

/**
 * 原文の先頭でない `#!` の行の読直関数（整形仕様 4.2.3，5.4）
 * パーサーは原文の先頭でない `#!` の行も其の記法のコメントと読み，言語の文法が認めない行をコメントとエラー領域の両方にする為，記号を同じ長さの行コメントの記号へ置き換えて読み直し，其の行だけを入力エラーとして保護工程へ渡す
 * 手前の行を換えた読みで新しく現れる行も，現れなく為る迄換える
 * 記号の綴りの数 M，本文の長さ N，記号の綴りを含むノード数 V，１回の解析の費用 P に対し O((M + 1)(N + V + P))（１回の読みで現れる行を纏めて換える為，通常は解析の回数は M に依らない）
 * @param Input 解析した入力（保護する位置を足し，本文を書き換える）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadStrayHashBangs(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const Core::NotationRules &Notation = Src.GetRules().Notation;
	const std::string_view HashBang = Core::CommentRepository::GetOpenerOf(CommentNotation::HashBangLine);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// `#!` を原文の先頭だけの記法とする言語でない場合の終了
	if(!Notation.IsAvailable(CommentNotation::HashBangLine) || Notation.IsAvailable(CommentNotation::HashLine)) return;
	while(Src.IsParsed()) {
		const std::string_view Text = Src;
		size_t Marker = Text.find(HashBang, 1); // 走査の位置以後で最初の記号の綴りの位置（原文の先頭の物を除く）
		// 先頭でない記号の綴りの無い本文の終了
		if(Marker == std::string_view::npos) return;
		std::vector<TextEdit> Edits;
		std::vector<LexemeRestoration> Added;
		WalkChildrenCursor(
			Src.GetRoot(),
			[&](const TSNode Node) -> bool {
				// 先行順の訪問は開始位置の昇順の為，綴りの位置は戻らない
				const uint32_t Start = Src.GetStart(Node);
				if(Marker < Start) Marker = Text.find(HashBang, Start);
				// 綴りを含まない部分木へ降りない事の返戻
				if(Marker >= Src.GetEnd(Node)) return false;
				// コメントでない構文の子へ降りる事の返戻
				if(!Src.Is(Node, Core::Role::Comment)) return true;
				if(Marker == Start) {
					const uint32_t OpenEnd = Start + static_cast<uint32_t>(HashBang.size()), Offset = Src.OffsetInInput(Start);
					TextEdit::Push(Start, OpenEnd, std::string(LineOpen), Edits);
					Added.push_back({Start, OpenEnd, std::string(HashBang), false});
					Input.UnreadableOffsets.push_back(Offset);
					Input.UnreadableSpans.push_back({Offset, Src.OffsetInInput(Src.GetCommentRangeOf(Node).second)});
					Input.IssueOffset = std::min(Input.IssueOffset.value_or(Offset), Offset);
				}
				// コメントの内側へ降りない事の返戻
				return false;
			}
		);
		// 換える行の無い読みの確定の終了
		if(Edits.empty()) return;
		TextEdit::Apply(Src, Edits);
		MergeLexemeRestorations(Src, Added);
		Src.Issue = ParseIssue::InputSyntax;
	}
	// 書き換えた本文の解析の失敗を呼出側の判定へ渡す終了
	return;
}

/**
 * HTML 風コメントの読直関数（整形仕様 4.2.3, 5.2, 5.4）
 * パーサーは演算子の位置の開きと Unicode の空白の後の閉じを演算子と読み，HTML 風コメントの後の文の区切も行コメントの後と同じには読まない為，古典スクリプトの開始記号を同じ長さの空白と行コメントの記号へ置き換えて読み直す
 * 置き換えた位置から始まるコメントに為らない記号（演算子の並びの誤読が取り込んだリテラル・JSX の本文の中の物）は元のテキストへ戻し，全ての位置を試行の本文で確かめてから入力を１度だけ書き換える
 * 試行の読みは，換えるべき記号が残る最初の位置迄しか定まらない為，其の後の記号がコメントに為るかの判断は，手前の記号を換えた読みへ延ばす
 * 目標の定まらない入力は，モジュールの文法だけで読める時はモジュールと読み，両方の文法で読める時はコメントへ換えずに読みの分かれる範囲を逐語の葉とする（整形仕様 3.1）
 * コメントと認めない物（モジュール等の全ての物と，古典スクリプトの同じ行のトークンの後の閉じ等）は入力エラーとし，保護する位置を保護工程へ渡す
 * 親がマークアップとして読む内容の記号は，親のコメントの区切で JavaScript の字でない為，入力エラーとせずに，コメントの全体を其の終わりの行の残りと共に１つの行コメントへ換えて保護する（整形仕様 5.3.2）
 * 開始記号の数 M，本文の長さ N，１回の収集・解析の費用 P に対し O((M + 1)(N + P))（解析毎に最初の誤読より後の記号も纏めて換える為，通常は解析の回数は記号の数に依らない）
 * @param Input 解析した入力（保護する位置を足し，古典スクリプトと親がマークアップとして読む内容の本文を書き換える）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ReadMarkupComments(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const std::string_view Open = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlOpenLine);
	const std::string_view Close = Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlCloseLine);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	const std::string_view Code = Src.GetCodeText();
	// HTML 風コメントを読まない文法と，開始記号の綴りの無い本文の終了
	if(
		!Src.GetProfile().FindSymbolWithRole(Core::Role::UnsupportedComment) ||
		Code.find(Open) == std::string_view::npos && Code.find(Close) == std::string_view::npos
	) return;
	const bool IsInMarkup = Src.GetReading().IsInMarkup;
	bool IsScript =
	Src.GetRules().Notation.IsAvailable(CommentNotation::HtmlOpenLine) && Src.GetReading().SrcGoal != Lang::SrcGoal::Module &&
	!IsInMarkup;
	std::string Text(Code);
	std::vector<uint32_t> Accepted; // 行コメントへ置き換えた開始記号の位置
	std::unordered_set<uint32_t> Rejected; // コメントの始まりと為らず元のテキストへ戻した開始記号の位置
	std::optional<ParsedTree> Trial;
	// 位置に在る開始記号
	const auto MarkerAt = [Code, Open, Close](const uint32_t At) -> std::string_view {
		// 原文の綴りと一致する記号の返戻
		return Code.substr(At).starts_with(Open) ? Open : Close;
	};
	// 開始記号の位置から行コメントへ換える範囲の終わりと，其の範囲が閉じないコメントで終わるか
	const auto ReadRange = [&Src, &MarkerAt, Code, IsInMarkup, Open, Close](const uint32_t At) -> std::pair<uint32_t, bool> {
		size_t End = At + MarkerAt(At).size();
		// 開始記号だけを換える事の返戻
		if(!IsInMarkup) return {static_cast<uint32_t>(End), false};
		// 親の読みに依り，コメントの終わりの行の残りもコメントと為り得る
		for(size_t Next = At; Next < End;) {
			End = Code.find(Close, Next + Open.size());
			// 閉じないコメントが本文の終わり迄及ぶ事の返戻
			if(End == std::string_view::npos) return {static_cast<uint32_t>(Code.size()), true};
			const size_t CommentEnd = End + Close.size();
			End = Code.size();
			for(const std::string_view Break : Src.GetReading().CommentLineBreaks) {
				End = std::min(End, Code.substr(0, End).find(Break, CommentEnd));
			}
			Next = Code.find(Open, CommentEnd);
		}
		// 行の残りで開くコメントも含めた行の終わりの返戻
		return {static_cast<uint32_t>(End), false};
	};
	// 開始記号の位置から行コメントへ換える範囲の終わり
	const auto GetRangeEnd = [&ReadRange](const uint32_t At) -> uint32_t {
		// 範囲の終わりの返戻
		return ReadRange(At).first;
	};
	// 換えた範囲で行コメントが始まる位置
	const auto GetCommentStart = [&GetRangeEnd, LineOpen, IsInMarkup](const uint32_t At) -> uint32_t {
		// 親のコメントの始まり又は開始記号の末尾に置く行コメントの記号の位置の返戻
		return IsInMarkup ? At : GetRangeEnd(At) - static_cast<uint32_t>(LineOpen.size());
	};
	// 開始記号の位置から始まる範囲を換える，同じ長さの行コメント
	const auto GetStandIn = [&GetRangeEnd, &GetCommentStart, LineOpen](const uint32_t At) -> std::string {
		std::string Result(GetCommentStart(At) - At, ' ');
		Result.append(LineOpen).resize(GetRangeEnd(At) - At, 'x');
		// 長さを揃えた行コメントの返戻
		return Result;
	};
	while(IsScript || IsInMarkup) {
		const ParsedTree &Read = Trial ? *Trial : Src;
		std::vector<uint32_t> Opened; // 此の読みでコメントの始まりと為る，未だ換えて居ない開始記号の位置
		uint32_t LastEnd = 0; // 直前の開始記号が換える範囲の終わり
		for(const auto &[Start, At] : CollectMarkupComments(Read, true)) {
			if(At < LastEnd || Rejected.contains(At) || MarkerAt(At) == Close && (IsInMarkup || !IsMarkupClosePosition(Read, Start, At))) {
				continue;
			}
			LastEnd = GetRangeEnd(At);
			Opened.push_back(At);
		}
		const uint32_t Settled = Opened.empty() ? std::numeric_limits<uint32_t>::max() : Opened.front(); // 読みの定まる範囲の終わり
		// 読みの定まる範囲の，置き換えた記号の内，コメントの始まりと為らない物の復元（後の物は先頭の物の誤読が隠し得る為，先頭の物だけを以後の置換から除く）
		bool HasReverted = false;
		std::erase_if(
			Accepted,
			[&](const uint32_t At) -> bool {
				// 読みの定まらない記号を残す事の返戻
				if(At > Settled) return false;
				const uint32_t Start = GetCommentStart(At);
				const TSNode Node = ts_node_descendant_for_byte_range(Read.GetRoot(), Start, Start + 1);
				// コメントの始まりを残す事の返戻
				if(Read.Is(Node, Core::Role::Comment) && Read.GetStart(Node) == Start) return false;
				Text.replace(At, GetRangeEnd(At) - At, Code, At, GetRangeEnd(At) - At);
				if(!HasReverted) Rejected.insert(At);
				HasReverted = true;
				// 元のテキストへ戻した位置を除く事の返戻
				return true;
			}
		);
		if(!HasReverted && Opened.empty()) break;
		for(const uint32_t At : Opened) Text.replace(At, GetRangeEnd(At) - At, GetStandIn(At));
		Accepted.insert(Accepted.end(), Opened.begin(), Opened.end());
		std::ranges::sort(Accepted);
		// 手前の範囲が含む，先に換えた範囲の除去
		uint32_t CoveredEnd = 0;
		std::erase_if(
			Accepted,
			[&GetRangeEnd, &CoveredEnd](const uint32_t At) -> bool {
				// 手前の範囲の中の位置を除く事の返戻
				if(At < CoveredEnd) return true;
				CoveredEnd = GetRangeEnd(At);
				// 手前の範囲の外の位置を残す事の返戻
				return false;
			}
		);
		Trial.emplace(Src.GetProfile(), Text);
		if(!Trial->IsParsed()) throw FormatLimitExceeded("markup comment reading probe did not complete", GetTrialFailure(*Trial).Val);
	}
	// トークンの間の Unicode の空白をパーサーへ伝えた読み（空白の誤読を，文法の違反と数えない，整形仕様 5.2）
	const auto ReadSpaced = [](const ParsedTree &Read, std::optional<ParsedTree> &Spaced) -> const ParsedTree & {
		// 換える空白が無ければ元の読み，在れば空白を換えた読みの返戻
		return CollectUnicodeSpaces(Read, Spaced).empty() ? Read : *Spaced;
	};
	std::optional<ParsedTree> SpacedScript, SpacedSrc;
	const ParsedTree &Script = ReadSpaced(Trial ? *Trial : Src, SpacedScript);
	// モジュールの構文は，古典スクリプトの読みのコメントの外に在る物だけを数える（整形仕様 3.1）
	Src.DecidedGoal = DecideSrcGoal(Script);
	IsScript = IsScript && *Src.DecidedGoal != Lang::SrcGoal::Module;
	// 目標の定まらない入力の，モジュールの文法の読みの試行（整形仕様 3.1）
	if(IsScript && !Accepted.empty() && Src.GetReading().SrcGoal == Lang::SrcGoal::Undetermined) {
		std::vector<std::pair<uint32_t, uint32_t>> Ranges;
		std::optional<ParsedTree> Module;
		if(CanReadAsModule(ReadSpaced(Src, SpacedSrc), Script, Accepted, Ranges, Module)) {
			if(IsReadable(Script)) {
				ReadUnicodeSpaces(Input);
				ReadSplitRanges(Input, Script, *Module, Ranges);
				// 両方の文法で読める入力の，読みの分かれる範囲を換えた終了
				return;
			}
			// 古典スクリプトの文法で読めない入力の，モジュールの読みの確定
			Src.DecidedGoal = Lang::SrcGoal::Module;
			IsScript = false;
		}
	}
	if((IsScript || IsInMarkup) && !Accepted.empty()) {
		std::vector<TextEdit> Edits;
		std::vector<LexemeRestoration> Added;
		for(const uint32_t At : Accepted) {
			const auto [End, IsUnclosed] = ReadRange(At);
			TextEdit::Push(At, End, GetStandIn(At), Edits);
			Added.push_back({GetCommentStart(At), End, std::string(Input.GetProtectedText(Src, At, End)), false});
			Added.back().IsUnclosedTail = IsUnclosed;
			if(!IsInMarkup) continue;
			const uint32_t Offset = Src.OffsetInInput(At);
			Input.UnreadableOffsets.push_back(Offset);
			Input.UnreadableSpans.push_back({Offset, Src.OffsetInInput(End)});
			Input.IssueOffset = std::min(Input.IssueOffset.value_or(Offset), Offset);
		}
		AdoptTrial(Src, *Trial, std::move(Edits), std::move(Added));
	}
	// 言語仕様がコメントと認めない物と，行コメントへ換えれない親のコメントの区切の保護
	for(const auto &[Start, At] : CollectMarkupComments(Src, IsScript || IsInMarkup)) {
		const uint32_t Offset = Src.OffsetInInput(Start);
		Input.UnreadableOffsets.push_back(Offset);
		Input.IssueOffset = std::min(Input.IssueOffset.value_or(Offset), Offset);
		if(!IsInMarkup) Src.Issue = ParseIssue::InputSyntax;
	}
	// 終了
	return;
}

/**
 * Java のトークン化前 Unicode エスケープの展開関数
 * 原文の長さ B，展開前後に走査するノード数 V，再解析の費用 Q に対し O(B + V + Q)
 * @param LocalSrc 解析済の原文
 * @param Output 原文と独立した空の追記先（展開不要なら空の儘，失敗又は例外時は途中のテキストが残り得る）
 * @param Batches 展開前へ戻す位置の対応
 * @param Restorations 原文のエスケープのテキストへ戻すデコードデータ
 * @param Trial 確定テキストと一致する試行解析の格納先
 * @param Reason 入力エラー又は試行解析の失敗の格納先
 * @param IssueOffset 確定した入力エラーの原文位置の格納先
 * @return 展開完了又は展開不要なら `true`，桁不足・リテラルとコメントの外の不対サロゲート・試行解析の未完了なら `false`
 * @throws std::bad_alloc テキスト・エスケープ表・文脈表の確保に失敗する場合
 * @throws std::length_error テキスト又はデータが保持領域の上限を超えるか，展開後のテキストがパーサーの位置の範囲を超える場合
 */
bool ParseAdapter::CanExpandJavaUnicodeEscapes(
	const ParsedTree &LocalSrc,
	std::string &Output,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations,
	std::optional<ParsedTree> &Trial,
	FailureReason &Reason,
	std::optional<uint32_t> &IssueOffset
) {
	// 解析済原文
	const std::string &Src = LocalSrc;
	// エスケープのマーカーが無ければ展開する物が無い事の返戻（テキストのマーカーは此の工程の知識で，統括へ出さない）
	if(Src.find("\\u") == std::string::npos) return true;
	// エスケープ１個（サロゲートの対は１文字に纏める）の原文の範囲・値・全て展開した原文での位置
	struct Escape {
		size_t Start;
		size_t End;
		size_t Expanded; // エスケープを全て展開した本文内の開始バイト位置
		char32_t Val;
	};
	// 展開候補のエスケープシーケンス
	std::vector<Escape> Escapes;
	// 原文テキストの走査
	for(size_t Pos = 0; Pos < Src.size();) {
		// バックスラッシュ以外の場合
		if(Src[Pos] != '\\') {
			// 次のバイトへ移動
			++Pos;
			continue;
		}
		// バックスラッシュ列の先頭
		const size_t Begin = Pos;
		// バックスラッシュ列の終端探索
		while(Pos < Src.size() && Src[Pos] == '\\') ++Pos;
		// 偶数本のバックスラッシュは互いにエスケープし合い，最後のバックスラッシュも展開の対象外
		if(!((Pos - Begin) % 2) || Pos >= Src.size() || Src[Pos] != 'u') continue;
		// 展開対象のバックスラッシュ位置
		const size_t Start = Pos - 1;
		Pos = Start;
		// 最初の UTF-16 値
		char32_t Val = ReadUnicodeEscape(Src, Pos).value();
		// 上位サロゲートは直後の下位サロゲートのエスケープと組んで１文字に為る
		if(Val > 0XD7FF && Val < 0XDC00) { // 上位サロゲートの範囲
			// 下位サロゲートのバックスラッシュ位置
			size_t Next = Pos;
			if(const std::optional<char32_t> Low = ReadUnicodeEscape(Src, Next); Low && *Low > 0XDBFF && *Low < 0XE000) { // 下位サロゲートの範囲
				// 上位の偏り (`0XD800 << 10`) と下位の偏り 0XDC00 を除いて 0X10000 を足す（定数部を畳んだ値）
				Val = (Val << 10) + *Low - 0X35FDC00; // サロゲート対からコードポイントへの補正
				// 対の終端への移動
				Pos = Next;
			}
		}
		// 桁不足は，リテラル・コメントの中でもトークン化の前の展開で javac が拒むトークンエラーの為，失敗の返戻
		if(Val > 0X10FFFF) { // Unicode の最大コードポイント
			Reason = FailureReason::InputSyntaxError;
			IssueOffset = LocalSrc.OffsetInInput(static_cast<uint32_t>(Start));
			// 不正なエスケープの返戻
			return false;
		}
		// エスケープ範囲と値の記録
		Escapes.push_back({.Start = Start, .End = Pos, .Expanded = 0, .Val = Val});
	}
	// 昇順のエスケープとドキュメント順のリテラル・コメントを１度突合して型を取得（コード内は空，エスケープ毎の祖先走査を回避）
	const auto ContextsOf = [&LocalSrc, &Escapes](const TSNode Root, const bool IsInExpanded) -> std::vector<Core::Role> {
		// エスケープ位置に対応するトークン種別の収集
		std::vector<Core::Role> Contexts;
		Contexts.reserve(Escapes.size());
		WalkChildrenCursor(
			Root,
			[&](const TSNode Node) -> bool {
				// 包むトークン以外の子孫走査を続ける事の返戻
				if(!LocalSrc.Is(Node, Core::Role::UnicodeEscapeHost) && !LocalSrc.Is(Node, Core::Role::Identifier)) return true;
				const Core::Role Ctx = LocalSrc.Is(Node, Core::Role::EscapeLiteralHost) ?
				Core::Role::EscapeLiteralHost :
				LocalSrc.Is(Node, Core::Role::LineCommentNode) ? Core::Role::LineCommentNode : LocalSrc.Is(Node, Core::Role::BlockCommentNode) ?
				Core::Role::BlockCommentNode :
				LocalSrc.Is(Node, Core::Role::Identifier) ? Core::Role::Identifier : Core::Role::Count;
				const size_t Start = ts_node_start_byte(Node), End = ts_node_end_byte(Node);
				// 未割当エスケープの走査
				for(size_t Next = Contexts.size(); Next < Escapes.size(); ++Next) {
					const size_t At = IsInExpanded ? Escapes[Next].Expanded : Escapes[Next].Start;
					if(At >= End) break;
					// 行コメントの開きを成すエスケープは，コメント内部でなくコードとして展開
					Contexts.push_back(At < Start || Ctx == Core::Role::LineCommentNode && At < Start + 2 ? Core::Role::Count : Ctx);
				}
				// 包むトークンの内側へ降りない事の返戻
				return false;
			}
		);
		Contexts.resize(Escapes.size(), Core::Role::Count);
		// エスケープ毎の場所の返戻
		return Contexts;
	};
	// 其の場所で区切・エスケープ・コメントの終端を作らず，トークンの境界を変えない値かの判定
	const auto IsBenign = [](const Core::Role Ctx, const char32_t Val) -> bool {
		// 文脈毎のトークン境界の判定
		switch(Ctx) {
		case Core::Role::BlockCommentNode:
			return Val != '*' && Val != '/';
		case Core::Role::EscapeLiteralHost:
			return Val != '"' && Val != '\'' && Val != '\\' && Val != '\r' && Val != '\n';
		case Core::Role::LineCommentNode:
			return Val != '\r' && Val != '\n';
		default:
			return false;
		}
	};
	// 展開前の木で全て境界を変えなければ，先に在る展開が後の場所を変える事も無い為，原文の儘で確定する
	const std::vector<Core::Role> Before = ContextsOf(LocalSrc.GetRoot(), false);
	// 先頭から安全なエスケープ数
	size_t Benign = 0;
	while(Benign < Escapes.size() && IsBenign(Before[Benign], Escapes[Benign].Val)) ++Benign;
	// 展開不要の返戻
	if(Benign == Escapes.size()) return true;
	// javac のトークン化と同じく全て展開した原文を解析し直し，其の木で場所の判定
	std::string Full;
	Full.reserve(Src.size());
	size_t Copied = 0;
	for(Escape &Sequence : Escapes) {
		// エスケープ間の原文と代替テキストの結合
		Full.append(Src, Copied, Sequence.Start - Copied);
		Sequence.Expanded = Full.size();
		// 対を成さないサロゲートの代替文字に依る位置保持
		TextEdit::EncodeUtf8(Sequence.Val > 0XD7FF && Sequence.Val < 0XE000 ? 0XFFFD : Sequence.Val, Full); // 単独のサロゲートは置換文字 U+FFFD
		Copied = Sequence.End;
	}
	Full.append(Src, Copied, std::string::npos);
	Trial.emplace(LocalSrc.GetProfile(), std::move(Full));
	// 展開後の試行解析を完了出来なかった事の返戻
	if((Reason = GetTrialFailure(*Trial)) != FailureReason::None) return false;
	const std::vector<Core::Role> After = ContextsOf(Trial->GetRoot(), true);
	// 再解析で確定した文脈に応じたエスケープの展開
	Copied = 0;
	// 展開しない区間の保護済の本文と復元位置を一緒に移す（整形仕様 5.2）
	const std::vector<LexemeRestoration> &Previous = LocalSrc.GetLexemeRestorations();
	size_t Next = 0;
	const auto AppendUntil = [&](const size_t End) -> void {
		while(Next < Previous.size() && Previous[Next].Start < End) {
			LexemeRestoration Part = Previous[Next++];
			Part.Start = static_cast<uint32_t>(Output.size() + Part.Start - Copied);
			Part.End = static_cast<uint32_t>(Output.size() + Part.End - Copied);
			Restorations.push_back(std::move(Part));
		}
		Output.append(Src, Copied, End - Copied);
		// 終了
		return;
	};
	// 各エスケープの走査
	for(size_t Idx = 0; Idx < Escapes.size(); ++Idx) {
		const Escape &Sequence = Escapes[Idx];
		if(IsBenign(After[Idx], Sequence.Val)) {
			// パーサーはリテラルの中の u を重ねたエスケープをエスケープと読まない為，u を１個に揃える（値は変わらない）
			if(
				After[Idx] != Core::Role::EscapeLiteralHost ||
				std::string_view(Src).substr(Sequence.Start, Sequence.End - Sequence.Start).find("uu") == std::string_view::npos
			) continue;
			AppendUntil(Sequence.Start);
			const size_t ChangedAt = Output.size();
			// 対を成す各エスケープの正規化
			for(size_t Pos = Sequence.Start; Pos < Sequence.End; Pos += 4) { // エスケープの固定４バイト単位
				Pos = Src.find_first_not_of('u', Pos + 1);
				Output += "\\u";
				Output.append(Src, Pos, 4); // エスケープの固定４バイト単位
			}
			RecordPreparationEdit(ChangedAt, ChangedAt + Sequence.End - Sequence.Start, Output.size() - ChangedAt, Batches);
			Restorations.push_back(
				{
					static_cast<uint32_t>(ChangedAt),
					static_cast<uint32_t>(Output.size()),
					Src.substr(Sequence.Start, Sequence.End - Sequence.Start),
					false
				}
			);
			Copied = Sequence.End;
			continue;
		}
		// 対を成さないサロゲートをリテラル・コメント内で保持し，外への不正な展開を失敗とする事の返戻
		if(Sequence.Val > 0XD7FF && Sequence.Val < 0XE000) { // 単独のサロゲートの範囲
			Reason = FailureReason::InputSyntaxError;
			IssueOffset = LocalSrc.OffsetInInput(static_cast<uint32_t>(Sequence.Start));
			// コード内の不対サロゲートの返戻
			return false;
		}
		// javac と同じ UTF-8 で展開し，パーサーがコメント内で改行と読めない CR は LF 化（直後の LF と組む物は１改行へ）
		AppendUntil(Sequence.Start);
		const size_t ChangedAt = Output.size();
		if(
			const bool IsCrBeforeLf = Sequence.Val == '\r' && (
				Sequence.End < Src.size() && Src[Sequence.End] == '\n' ||
				Idx + 1 < Escapes.size() && Escapes[Idx + 1].Start == Sequence.End && Escapes[Idx + 1].Val == '\n'
			);
			!IsCrBeforeLf
		) TextEdit::EncodeUtf8(Sequence.Val == '\r' ? '\n' : Sequence.Val, Output);
		RecordPreparationEdit(ChangedAt, ChangedAt + Sequence.End - Sequence.Start, Output.size() - ChangedAt, Batches);
		if(After[Idx] != Core::Role::Count && ChangedAt < Output.size()) {
			Restorations.push_back(
				{
					static_cast<uint32_t>(ChangedAt),
					static_cast<uint32_t>(Output.size()),
					Src.substr(Sequence.Start, Sequence.End - Sequence.Start),
					false
				}
			);
		}
		Copied = Sequence.End;
	}
	if(Copied) AppendUntil(Src.size());
	// 保持するリテラル等で本文が異なる場合だけ，確定後に新しく解析する
	if(Output != static_cast<const std::string &>(*Trial)) Trial.reset();
	// トークンエラーが無かった事の返戻
	return true;
}

/**
 * Ruby の埋込ドキュメントの誤読の回避関数
 * Ruby とパーサーで異なる埋込ドキュメントの終端判定を補正する
 * 早く閉じると残りの本文をコードと読み，整形で構文を壊す為，本文中の `=end` の `=` を原文に無い制御文字へ置き換えて解析し直す
 * 置き換えた文字はコメントの分離で元へ戻す (`SourceProjector::Project`)
 * ソースの長さ L，ノード数 N，行頭語の判定・制御文字の選択の費用 Q に対し O(L + N + Q)
 * @param LocalSrc 逐語データを切り分けた解析済の原文
 * @param Marker 置換用の制御文字の格納先（置換しない場合は '\0'）
 * @return マーカーで置き換えた原文（置き換える箇所が無い場合は空，コードが候補の制御文字を全て含みマーカーを選べない場合は無い）
 * @throws std::bad_alloc 本文又は位置の対応を確保出来ない場合
 * @throws std::length_error 本文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::EscapeRubyEmbeddedDoc(const ParsedTree &LocalSrc, unsigned char &Marker) {
	// 原文と保護用のマーカーの準備
	const std::string_view Src = LocalSrc.GetCodeText();
	Marker = '\0';
	// 埋込ドキュメントの開始記号と終端記号
	const std::string_view Opener = Core::CommentRepository::GetOpenerOf(CommentNotation::RubyEmbeddedDocument);
	const std::string_view Closer = Core::CommentRepository::GetCloserOf(CommentNotation::RubyEmbeddedDocument);
	// 埋込ドキュメントのマーカーが無ければ退避する物が無い事の返戻（テキストのマーカーは此の工程の知識で，統括へ出さない）
	if(!LocalSrc.IsParsed() || Src.find(Opener) == std::string::npos) return std::string();
	std::vector<size_t> Escapes;
	size_t DocEnd = 0;
	WalkChildrenCursor(
		LocalSrc.GetRoot(),
		[&](const TSNode Node) -> bool {
			// コメント以外の子孫走査を続ける事の返戻
			if(!LocalSrc.Is(Node, Core::Role::Comment)) return true;
			const size_t Start = LocalSrc.GetStart(Node);
			// 前の埋込ドキュメントの内側と，行頭の `=begin` で始まらないコメントは対象外の返戻
			if(
				Start < DocEnd || Start && Src[Start - 1] != '\n' ||
				!Core::CommentRepository::IsLineHeadWord(std::string_view(Src).substr(Start), Opener)
			) return false;
			const size_t Found = Escapes.size();
			for(size_t LineEnd = Src.find('\n', Start); LineEnd != std::string::npos;) {
				const size_t Head = LineEnd + 1;
				LineEnd = Src.find('\n', Head);
				if(Core::CommentRepository::IsLineHeadWord(std::string_view(Src).substr(Head), Closer)) {
					DocEnd = Head;
					// Ruby が閉じる行頭の `=end` に行着いた場合の走査打切の返戻
					return false;
				}
				// 行の中だけを探す（行に無い時にドキュメントの終わり迄探すと，長い埋込ドキュメントで２乗の費用に為る）
				const std::string_view Line(Src.data() + Head, (LineEnd == std::string::npos ? Src.size() : LineEnd) - Head);
				for(size_t Pos = Line.find(Closer); Pos != std::string_view::npos; Pos = Line.find(Closer, Pos + Closer.size())) {
					Escapes.push_back(Head + Pos);
				}
			}
			// 閉じの無い埋込ドキュメント（Ruby の構文エラー）は置換しない為，控えを取り消す
			Escapes.resize(Found);
			// コメントの内側へ降りない事の返戻
			return false;
		}
	);
	// 置換箇所が無い場合の空の返戻
	if(Escapes.empty()) return std::string();
	// マーカーはコードに無い制御文字から選び，本文へ戻す時にコードのテキストと取り違えない様にする
	Marker = TextEdit::AbsentControlChar(Src);
	// マーカーを選べず誤読を修復出来ない事の返戻
	if(!Marker) return std::nullopt;
	// タグ境界・逐語データの位置を保った儘，埋込ドキュメントの本文だけを置換する
	std::string Escaped(LocalSrc);
	for(const size_t Pos : Escapes) Escaped[Pos] = Marker;
	// 再解析用の原文の返戻
	return Escaped;
}

/**
 * 解析の為に原文へ置いたマーカーと退避したコメントの記録関数（マーカーは投影が本来のトークンへデコードし，退避したコメントは投影がコメントの記録にする，整形仕様 5.2）
 * 退避するコメント数 C とマーカーを置くテキスト長 B に対し O(C + B)
 * @param Src マーカーを置いた原文の解析結果
 * @param Marker 置いたマーカー（置いて居なければ '\0'）
 * @param Escaped 解析用の入力から退避したコメント（位置はマーカーを置いた原文の位置）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 */
void ParseAdapter::RecordMark(ParsedTree &Src, const unsigned char Marker, std::vector<EscapedComment> &&Escaped) {
	// 解析の為に原文へ置いたマーカーと退避したコメントの記録関数（マーカーは投影が本来のトークンへデコードし，退避したコメントは投影がコメントの記録にする，整形仕様 5.2）
	Src.AnalysisMark = Marker;
	Src.EscapedComments.insert(
		Src.EscapedComments.end(),
		std::make_move_iterator(Escaped.begin()),
		std::make_move_iterator(Escaped.end())
	);
	// 終了
	return;
}

/**
 * 空の実引数の実トークンの判定関数
 * 直接の子数 C と子の間隙の総長 B に対し O(C + B)
 * @param Src 空引数を誤読する文法の解析結果
 * @param Node 仮引数のインクルードの子
 * @return エラーノードがコメント以外に実在する丸括弧の対だけを持つ場合 `true`
 */
bool ParseAdapter::HasEmptyArgTokens(const ParsedTree &Src, const TSNode Node) {
	// エラー以外のノードの返戻
	if(!Src.Is(Node, Core::Role::Error)) return false;
	uint32_t Tokens = 0, End = Src.GetStart(Node);
	for(uint32_t Idx = 0; Idx < ts_node_child_count(Node); ++Idx) {
		const TSNode Child = ts_node_child(Node, Idx);
		// パーサーが子へ出さなかった値を空の実引数と看做さない事の返戻
		if(std::string_view(Src).substr(End, Src.GetStart(Child) - End).find_first_not_of(" \t\r\n") != std::string_view::npos) {
			// 間隙に値を持つ事の返戻
			return false;
		}
		End = Src.GetEnd(Child);
		if(Src.Is(Child, Core::Role::Comment)) continue;
		// 補完された括弧は正常な空引数でない事の返戻
		if(ts_node_is_missing(Child)) return false;
		switch(Tokens) {
		case 0:
			if(!Src.Is(Child, Core::Role::OpeningParenToken)) return false;
			break;
		case 1:
			if(!Src.Is(Child, Core::Role::ClosingParenToken)) return false;
			break;
		default:
			return false;
		}
		++Tokens;
	}
	// コメントと空白を除く実在の丸括弧の対だけを空引数とする事の返戻
	return Tokens == 2 &&
	std::string_view(Src).substr(End, Src.GetEnd(Node) - End).find_first_not_of(" \t\r\n") == std::string_view::npos;
}

/**
 * 方言で引用の読みが変わるリテラル全体の可逆な保護関数
 * 同じ長さの引用トークンへ置き換え，接頭辞・区切・本文の全バイトを投影時に戻す
 * 保護本文長 B と既存の復元数 R に対し O(B + R)
 * @param Text 解析用の本文
 * @param Literals 論理トークン走査で確定した原文順のリテラル範囲
 * @param Restorations 元のリテラルと位置の対応の格納先
 * @throws std::bad_alloc 復元の本文又は対応列を確保出来ない場合
 * @throws std::length_error 本文又は対応列の要素数上限を超える場合
 */
void ParseAdapter::MaskUncertainLiterals(
	std::string &Text,
	const std::span<const std::pair<uint32_t, uint32_t>> Literals,
	std::vector<LexemeRestoration> &Restorations
) {
	// 既存の復元と同じ原文順で合成し，リテラル毎の列の移動を避ける
	std::vector<LexemeRestoration> Combined;
	if(Literals.size() > Combined.max_size() - Restorations.size()) throw std::length_error("too many literal restorations");
	Combined.reserve(Restorations.size() + Literals.size());
	size_t Restored = 0;
	for(const auto &[Start, End] : Literals) {
		while(Restored < Restorations.size() && Restorations[Restored].Start < Start) {
			Combined.push_back(std::move(Restorations[Restored++]));
		}
		Combined.push_back({Start, End, Text.substr(Start, End - Start), false, false, true});
		std::fill(Text.begin() + Start, Text.begin() + End, 'a');
		Text[Start] = Text[End - 1] = '"';
	}
	while(Restored < Restorations.size()) Combined.push_back(std::move(Restorations[Restored++]));
	Restorations = std::move(Combined);
	// 終了
	return;
}

/**
 * 同じ入力世代の読取と保護範囲の解析が共有する準備の関数
 * 準備する本文長 B と修復・保護の費用 Q に対し O(B + Q)
 * @param Profile 入力の文法
 * @param Src 原文
 * @param DataStart コードの後のデータの開始位置（無ければ `std::string::npos`）
 * @param Prepared 準備の結果の格納先
 * @throws std::bad_alloc 準備する本文又は対応列を確保出来ない場合
 * @throws std::length_error 本文又は対応列の要素数上限を超える場合
 * @throws FormatLimitExceeded 準備の試行解析が時間の上限を超えるか，パーサーを初期化出来ない場合
 */
void ParseAdapter::PrepareInput(
	const GrammarProfile &Profile,
	const std::string &Src,
	const size_t DataStart,
	ParsePreparation &Prepared
) {
	// データを除いたコードの準備
	const std::string Code = DataStart == std::string::npos ? std::string() : Src.substr(0, DataStart);
	Prepared.Text = PrepareSrc(Profile, DataStart == std::string::npos ? Src : Code, DataStart != std::string::npos, Prepared);
	// 終了
	return;
}

/**
 * 地の文と文字列・コメントの本文の NUL をパーサーの終端と区別する関数（整形仕様 5.1，5.2）
 * 処理系は地の文の NUL を其の儘出力し，文字列・コメントの本文の NUL を受理するが，パーサーは入力の終わりと読む為，其等の NUL だけを別の字で読ませて投影で戻す
 * 準備で本文を変えた入力は準備後の本文の位置で記録し，準備の置換と位置の順に並べる
 * 原文長 B，試行解析の費用 P と置換の数 R に対し O(B + P + R log(R + 1))
 * @param Profile 地の文を持つ文法，又は文字列・コメントの本文に NUL を書ける文法
 * @param Src 正規化した原文
 * @param Prepared 同じ入力世代の準備の結果
 * @throws std::bad_alloc 本文と位置対応の確保に失敗した場合
 * @throws FormatLimitExceeded 試行解析が完了しなかった場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::ProtectTextNuls(const GrammarProfile &Profile, const std::string &Src, ParsePreparation &Prepared) {
	// 準備出来なかった入力の返戻
	if(!Prepared.Text) return;
	// 準備で変えた本文は其の本文で，変えて居ない本文は原文で読む
	const std::string &Base = Prepared.Text->empty() ? Src : *Prepared.Text;
	// 準備の置換の数
	const size_t Count = Prepared.Restorations.size();
	std::string Masked = Base;
	std::ranges::replace(Masked, '\0', 'a');
	// トークン化前の展開で区切が変わる言語では展開後の木で本文を判定する（整形仕様 5.2）
	std::optional<LexemeReading> Expanded;
	if(Profile.GetRules().Notation.ShouldDecodeUnicodeEscapes && Base.find("\\u") != std::string::npos) {
		Expanded = ReadUnicodeEscapes(Masked);
	}
	const ParsedTree Trial(Profile, Expanded ? Expanded->Text : Masked);
	if(const FailureReason Reason = GetTrialFailure(Trial); Reason != FailureReason::None) {
		throw FormatLimitExceeded(Reason.GetText(), Reason.Val);
	}
	WalkChildrenCursor(
		Trial.GetRoot(),
		[&](const TSNode Node) -> bool {
			const bool IsQuoted = Profile.GetReading().CanQuoteNul && Trial.Is(Node, Core::Role::StrLikeAll);
			// 地の文と文字列・コメント以外の内側の走査の返戻
			if(
				!Trial.Is(Node, Core::Role::InlineText) && !IsQuoted &&
				!(Profile.GetReading().CanCommentNul && Trial.Is(Node, Core::Role::Comment))
			) return true;
			// 範囲の中の NUL の記録
			const auto Record = [&](const uint32_t Start, const uint32_t End) -> void {
				const size_t Limit = Expanded ? Expanded->OriginalOffsets[End] : End;
				for(
					size_t Pos = Base.find('\0', Expanded ? Expanded->OriginalOffsets[Start] : Start);
					Pos < Limit;
					Pos = Base.find('\0', Pos + 1)
				) Prepared.Restorations.push_back({static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 1), std::string(1, '\0'), false});
				// 終了
				return;
			};
			// 文字列の補間の式はコードの為，其の外の本文だけを記録する
			uint32_t From = Trial.GetStart(Node);
			if(IsQuoted) for(const ParsedChild &Child : Trial.GetChildrenOf(Node)) if(Trial.Is(Child.Node, Core::Role::StrInterpolation)) {
				Record(From, Child.GetStart());
				From = Child.End;
			}
			Record(From, Trial.GetEnd(Node));
			// 地の文・文字列・コメントの内側へ降りない事の返戻
			return false;
		}
	);
	// 地の文・文字列・コメントに NUL を持たない入力の返戻
	if(Prepared.Restorations.size() == Count) return;
	std::string Text = Base;
	for(size_t Idx = Count; Idx < Prepared.Restorations.size(); ++Idx) Text[Prepared.Restorations[Idx].Start] = 'a';
	Prepared.Text = std::move(Text);
	// 準備の置換との位置の順の整列
	if(Count) {
		std::ranges::stable_sort(
			Prepared.Restorations,
			[](const LexemeRestoration &Left, const LexemeRestoration &Right) -> bool {
				// 始まりの位置の比較の返戻
				return Left.Start < Right.Start;
			}
		);
	}
	// 終了
	return;
}

/**
 * テンプレートを処理系の変換したプログラムで読む試行解析の関数（整形仕様 3.1，5.1.1）
 * 地の文と区切を変換したプログラムの語へ置き換え，其の復元と準備前の位置の対応を持つ木を返す
 * 原文長 B と試行解析の費用 P に対し O(B + P)
 * @param Profile テンプレートの文法
 * @param Src 正規化した本文
 * @param HasDataBoundary 入力で確定したデータ境界を末尾に持つ本文か
 * @return 準備した本文の試行解析（準備で本文が変わらないか，何れの読みでも読めない入力は無）
 * @throws std::bad_alloc 本文と対応表の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 準備の試行解析を完了出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<ParsedTree> ParseAdapter::ParseTemplateTrial(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary
) {
	// テンプレートの準備
	std::vector<EscapedComment> Escaped;
	std::vector<AppliedEdit> Edits;
	std::vector<LexemeRestoration> Restorations;
	std::vector<uint32_t> UnreadableOffsets;
	std::optional<std::string> Prepared =
	PrepareTemplateSrc(Profile, Src, HasDataBoundary, Escaped, Edits, Restorations, UnreadableOffsets, nullptr);
	// 準備で本文が変わらないか，準備出来ない入力の返戻
	if(!Prepared || Prepared->empty()) return std::nullopt;
	std::optional<ParsedTree> Trial(std::in_place, Profile, std::move(*Prepared));
	Trial->PreparationEdits = std::move(Edits);
	Trial->LexemeRestorations = std::move(Restorations);
	// 準備した本文の試行解析の返戻
	return Trial;
}

/**
 * 地の文・文字列・コメントの NUL を区別する解析用の準備の関数
 * 原文長 B と試行解析の費用 P に対し O(B + P)
 * @param Profile 地の文を持つ文法，又は文字列・コメントの本文に NUL を書ける文法
 * @param Src NUL を含む正規化した本文
 * @param HasDataBoundary 入力で確定したデータ境界を末尾に持つ本文か
 * @param Prepared 同じ入力世代の準備の結果の格納先
 * @throws std::bad_alloc 本文と対応表の確保に失敗した場合
 * @throws FormatLimitExceeded 準備又は試行解析を完了出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::PrepareTextNuls(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary,
	ParsePreparation &Prepared
) {
	// 同じ入力世代の既存の準備と地の文・文字列・コメントの NUL の保護
	PrepareInput(Profile, Src, HasDataBoundary ? Src.size() : std::string::npos, Prepared);
	ProtectTextNuls(Profile, Src, Prepared);
	// 終了
	return;
}

/**
 * 行頭の閉じの無いコメントの開きをパーサーがエラーの無い構文と読んだ時に，開きから後を逐語の末尾とする関数（整形仕様 5.4，9.1）
 * 処理系は其の開きから後の原文を全てコメントと読む為，開きの前だけを構文として読み直す
 * 閉じを持つ記法の数 M，原文長 B，ノード数 N，開きの数 K，開きの字へ降りる途中で走査する子の数 C，木の深さ D と解析費用 P に対し平均 O(M(B + N) + K log K + C + D + P)
 * @param Input 解析した入力（逐語データを持つ入力と未解析の入力は変えない）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノードの記録番号が親子表の範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
void ParseAdapter::HaltMisreadOpener(ParseInput &Input) {
	// 未解析の入力と逐語データを持つ入力の終了
	if(!Input.Src->IsParsed() || Input.Src->GetHaltedDataStart() != std::string::npos) return;
	const std::optional<uint32_t> Open = SyntaxParser::UnclosedCommentAt(*Input.Src);
	// 閉じの無い開きを持たない入力の終了
	if(!Open) return;
	// 解析用の本文と，開きの行の前の改行
	const std::string_view Code = Input.Src->GetCodeText();
	const size_t Break = *Open ? Code.find_last_of('\n', *Open - 1) : std::string_view::npos;
	// 開きの字の葉と其の祖先（記録済の親子表で辿る）にコメントのノードもエラーのノードも無い（パーサーが開きをエラーの無い構文と読んだ）かの判定
	bool IsMisread = true;
	for(
		TSNode Node = ts_node_descendant_for_byte_range(Input.Src->GetRoot(), *Open, *Open + 1);
		IsMisread && !ts_node_is_null(Node);
		Node = Input.Src->GetParentOf(Node)
	) IsMisread = !Input.Src->Is(Node, Core::Role::Comment) && !Input.Src->IsError(Node);
	// 行頭でない開きと，パーサーが開きをエラーの無い構文と読まなかった入力の終了
	if(!IsMisread || Code.find_first_not_of(" \t", Break == std::string_view::npos ? 0 : Break + 1) != *Open) return;
	Input.Src->HaltAt(*Open);
	Input.IsTailHalted = true;
	Input.HasPreparedError = true;
	// 終了
	return;
}

/**
 * 解析用の入力の読取の実装関数（整形仕様 4.4 の `Adapt` の前段，5.2）
 * テキストの段の可逆な保護・解析・トークン化前のエスケープの展開迄を行い，パーサーの読違の修復の前の解析結果を返す
 * 入力の準備・解析・読取事実の収集の総費用 Q に対し O(Q)
 * @param Profile 入力で選んだ文法
 * @param Src 整形対象のソース（改行の正規化済）
 * @param DataStart 正規化したソースの逐語データの開始位置（無ければ `std::string::npos`）
 * @param HasFilePreamble ファイル先頭の BOM を持ち得る入力か
 * @param Trial 確定したテキストと文法が一致する試行解析の結果
 * @param Preparation 同じ入力世代で既に得た準備の結果
 * @return 読取の結果
 * @throws std::bad_alloc 入力・解析結果又は読取事実の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::runtime_error パーサー又は文法の初期化に失敗した場合
 */
ParseInput ParseAdapter::ReadPrepared(
	const GrammarProfile &Profile,
	const std::string &Src,
	const size_t DataStart,
	const bool HasFilePreamble,
	std::optional<ParsedTree> *const Trial,
	std::shared_ptr<ParsePreparation> *const Preparation
) {
	ParseInput Input{.Profile = &Profile, .HasFilePreamble = HasFilePreamble, .SrcText = Src};
	// 適応を止めた区分の記録
	const auto Stop = [&Input](const ParseDecision Decision) -> ParseInput {
		// 対象の状態の更新
		Input.Decision = Decision;
		// 止めた結果の返戻
		return std::move(Input);
	};
	// C / C++ の行継続のトークン化前結合と前処理コメント・リテラル，CSS のエスケープしたバックスラッシュの保護（整形仕様 5.2）
	std::shared_ptr<ParsePreparation> Cached;
	if(Preparation) Cached = std::move(*Preparation);
	ParsePreparation Local;
	ParsePreparation &PreparationResult = Cached ? *Cached : Local;
	if(!Cached) PrepareInput(Profile, Src, DataStart, PreparationResult);
	unsigned char &Marker = PreparationResult.Marker;
	Input.UnreadableOffsets = std::move(PreparationResult.UnreadableOffsets);
	Input.UnreadableSpans = std::move(PreparationResult.UnreadableSpans);
	// テンプレートの準備が構文のエラーで逐語として保護したタグは，解析用の本文の外の入力のエラーとし，最初の物を部分整形の位置とする（整形仕様 5.4）
	if(Profile.GetReading().HasTemplateTags && !Input.UnreadableOffsets.empty()) {
		Input.FirstBroken = std::ranges::min(Input.UnreadableOffsets);
		Input.HasPreparedError = true;
		Input.UnreadableOffsets.clear();
	}
	std::vector<EscapedComment> &Escaped = PreparationResult.Escaped;
	std::vector<AppliedEdit> &PreparationEdits = PreparationResult.Edits;
	std::vector<LexemeRestoration> &PreparationRestorations = PreparationResult.Restorations;
	std::vector<std::pair<uint32_t, uint32_t>> &DirectiveLines = PreparationResult.DirectiveLines;
	std::vector<std::pair<uint32_t, uint32_t>> &UncertainLiterals = PreparationResult.UncertainLiterals;
	std::optional<std::string> &Prepared = PreparationResult.Text;
	Input.Failure = PreparationResult.Reason;
	if(!Prepared) {
		if(Input.Failure == FailureReason::None) Input.Failure = FailureReason::ParserUnreadable;
		// マーカーの不足・解析の期限切は見送，初期化失敗は失敗とする判定の返戻
		return Stop(Input.Failure == FailureReason::ParserInitFailed ? ParseDecision::Fail : ParseDecision::Skip);
	}
	// CSS のパーサーが名前の字として読めない先頭の U+FEFF を位置に対応するテキストで保護する
	if(
		const size_t First = std::min(Src.find_first_not_of(" \t\r\n"), Src.size());
		Profile.GetReading().ShouldMaskEscapedBackslashes && std::string_view(Src).substr(First).starts_with("\xEF\xBB\xBF")
	) {
		if(Prepared->empty()) *Prepared = DataStart == std::string::npos ? Src : Src.substr(0, DataStart);
		size_t End = First + 3; // UTF-8 の BOM の３バイト
		while(std::string_view(Src).substr(End).starts_with("\xEF\xBB\xBF")) End += 3;
		Prepared->replace(First, End - First, End - First, 'a');
		PreparationRestorations.insert(
			PreparationRestorations.begin(),
			{static_cast<uint32_t>(First), static_cast<uint32_t>(End), Src.substr(First, End - First), false}
		);
	} else if(
		const ReadingRules &Reading = Profile.GetReading();
		HasFilePreamble && Reading.WideBom == WideBomReading::Opaque && !Reading.HasTemplateTags && Src.starts_with("\xEF\xBB\xBF")
	) {
		// 処理系が地の文の内容と読む先頭の BOM を，パーサーが読み飛ばさない地の文の字で保護する（整形仕様 5.1.1，5.2）
		if(Prepared->empty()) *Prepared = DataStart == std::string::npos ? Src : Src.substr(0, DataStart);
		Prepared->replace(0, 3, 3, 'a');
		PreparationRestorations.insert(PreparationRestorations.begin(), {0, 3, Src.substr(0, 3), false});
	} else if(!HasFilePreamble && Src.starts_with("\xEF\xBB\xBF")) {
		// JSON は本文のエラーとして検出させ，JavaScript は本文の空白として読ませる
		if(Prepared->empty()) *Prepared = DataStart == std::string::npos ? Src : Src.substr(0, DataStart);
		RecordPreparationEdit(0, 0, 1, PreparationEdits);
		Prepared->insert(0, 1, '\n');
		for(LexemeRestoration &Restoration : PreparationRestorations) {
			++Restoration.Start;
			++Restoration.End;
		}
		for(std::pair<uint32_t, uint32_t> &Line : DirectiveLines) {
			++Line.first;
			++Line.second;
		}
	}
	if(!Prepared->empty() && DataStart != std::string::npos) Prepared->append(Src, DataStart);
	if(!UncertainLiterals.empty()) {
		if(Prepared->empty()) *Prepared = Src;
		MaskUncertainLiterals(*Prepared, UncertainLiterals, PreparationRestorations);
	}
	const std::string &Text = !Prepared->empty() ? *Prepared : Src;
	const size_t PreparedDataStart = DataStart == std::string::npos ? DataStart : Text.size() - (Src.size() - DataStart);
	// 構文木の初回構築
	if(
		const bool HasReusableTrial = Trial && *Trial && (*Trial)->IsParsed() &&
		(*Trial)->GetProfile().GetLang().GetTreeSitterLang() == Input.Profile->GetLang().GetTreeSitterLang() &&
		static_cast<const std::string &>(**Trial) == Text;
		HasReusableTrial
	) {
		// 同じ文法のテスト木を確定後の記法規則へ結び直す
		(*Trial)->Grammar = Input.Profile;
		// テスト木で求めた派生の情報（親子表・コメントの事実等）は前の記法規則と控えの無い状態の物の為，同じ木の儘で捨てる
		(*Trial)->ReplaceTree((*Trial)->Syntax.Tree.release());
		if(DataStart != std::string::npos) (*Trial)->AttachTrailingData(std::string_view(Src).substr(DataStart));
		Input.Src.emplace(std::move(**Trial));
		Trial->reset();
	} else if(!Prepared->empty()) Input.Src.emplace(*Input.Profile, std::move(*Prepared), PreparedDataStart);
	else Input.Src.emplace(*Input.Profile, Text, PreparedDataStart);
	Input.Src->PreparationEdits = std::move(PreparationEdits);
	Input.Src->LexemeRestorations = std::move(PreparationRestorations);
	Input.Src->DirectiveLines = std::move(DirectiveLines);
	HaltMisreadOpener(Input);
	if(Input.Src->IsParsed()) ReadTagBodies(Input);
	if(Input.Src->IsParsed()) ReadShortTags(Input);
	if(Input.Src->IsParsed()) ReadStrayHashBangs(Input);
	if(Input.Src->IsParsed()) ReadMarkupComments(Input);
	if(Input.Src->IsParsed()) ReadUnicodeSpaces(Input);
	if(Input.Src->IsParsed()) ReadSplitAwaits(Input);
	// 初回解析の失敗
	if(!Input.Src->IsParsed()) {
		Input.Failure = GetTrialFailure(*Input.Src);
		// 時間切を通常の見送，パーサーの初期化失敗を内部の失敗とする判定の返戻
		return Stop(Input.Failure == FailureReason::ParseTimeExceeded ? ParseDecision::Skip : ParseDecision::Fail);
	}
	const bool CanMisreadLineComments = Input.Profile->GetReading().CanMisreadCssLineComments;
	const Core::NotationRules &Notation = Input.Profile->GetRules().Notation;
	const std::string_view CodeText = Input.Src->GetCodeText();
	// パーサーは NUL を入力の終わりと読む為，解析用に区別しなかった NUL で終えたコメントと，NUL の前に閉じを持てず開始記号が記号のトークンに分かれた囲みのコメントは，処理系の読む終わりと一致しない（整形仕様 5.1，5.3）
	const bool HasNul = CodeText.find('\0') != std::string_view::npos;
	if(CanMisreadLineComments || HasNul || Core::CommentRepository::HasLineCommentBreak(Notation, CodeText)) {
		WalkAst(
			Input.Src->GetRoot(),
			[&Input, CanMisreadLineComments, &Notation, CodeText, HasNul](const TSNode Node) -> void {
				// NUL の前に閉じの無い囲みのコメントの開始記号を，開始記号より短いトークンで始めた位置から其の NUL の行の終わり迄の保護
				if(HasNul && !ts_node_child_count(Node)) {
					const uint32_t Head = Input.Src->GetStart(Node), Tail = Input.Src->GetEnd(Node);
					for(const Core::AvailableNotation &Available : Notation.AvailableNotations) {
						const std::string_view Opener = Core::CommentRepository::GetOpenerOf(Available.Notation);
						if(
							!Core::CommentRepository::IsBlockNotation(Available.Notation) || Tail - Head >= Opener.size() ||
							!CodeText.substr(Head).starts_with(Opener)
						) continue;
						const size_t Nul = CodeText.find('\0', Head + Opener.size());
						if(
							Nul == std::string_view::npos || CodeText.substr(Head + Opener.size(), Nul - Head - Opener.size()).find(
								Core::CommentRepository::GetCloserOf(Available.Notation)
							) != std::string_view::npos
						) continue;
						const uint32_t Start = Input.Src->OffsetInInput(Head);
						const size_t Break = std::min(CodeText.find('\n', Nul), CodeText.size());
						Input.UnreadableOffsets.push_back(Start);
						Input.UnreadableSpans.push_back({Start, Input.Src->OffsetInInput(static_cast<uint32_t>(Break)), false});
						// 共通の保護単位の判定へ渡す範囲の記録の終了
						return;
					}
				}
				// コメントでないノードの読飛し
				if(!Input.Src->Is(Node, Core::Role::Comment)) return;
				// 原文でのコメントの始まりと，解析用の本文での終わり
				const uint32_t Start = Input.Src->OffsetInInput(Input.Src->GetStart(Node)), End = Input.Src->GetEnd(Node);
				if(HasNul && End < CodeText.size() && CodeText[End] == '\0') {
					// NUL で終えたコメントは，其の行の終わり迄の後続の兄弟を含めて保護する
					const size_t Break = std::min(CodeText.find('\n', End), CodeText.size());
					Input.UnreadableOffsets.push_back(Start);
					Input.UnreadableSpans.push_back({Start, Input.Src->OffsetInInput(static_cast<uint32_t>(Break)), false});
					// 共通の保護単位の判定へ渡す範囲の記録の終了
					return;
				}
				// コメントの終端が処理系と一致するトークンの読飛し
				if(
					!Input.Src->GetView(Node).starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine)) ||
					!CanMisreadLineComments && !Core::CommentRepository::HasLineCommentBreak(Notation, Input.Src->GetView(Node))
				) return;
				Input.UnreadableOffsets.push_back(Start);
				// 共通の保護単位の判定へ渡す位置の記録の終了
				return;
			}
		);
	}
	// 開いた要素の名前をパーサーが失った後の読みは境界を確定出来ない為，失った位置を含む最小の外側の単位から原文の終わり迄を保護する（整形仕様 5.4，5.5，附属書 A.1）
	if(Input.Src->GetReading().HasLimitedElementNameSerialization) {
		if(const std::optional<uint32_t> LostAt = LostHtmlElementMisreadAt(*Input.Src)) {
			Input.UnreadableOffsets.push_back(*LostAt);
			Input.UnreadableSpans.push_back({*LostAt, Input.Src->OffsetInInput(static_cast<uint32_t>(CodeText.size())), false});
		}
	}
	// 使用を終えた別文法・別世代の試行解析の解放
	if(Trial) Trial->reset();
	// Java Unicode エスケープの展開と構文木の実トークンへの一致
	if(Input.Src->GetRules().Notation.ShouldDecodeUnicodeEscapes) {
		std::string Expanded;
		std::vector<AppliedEdit> ExpandedEdits;
		std::vector<LexemeRestoration> Restorations;
		std::optional<ParsedTree> Trial;
		// javac と同じトークン展開に失敗
		if(
			!ParseAdapter::CanExpandJavaUnicodeEscapes(
				*Input.Src,
				Expanded,
				ExpandedEdits,
				Restorations,
				Trial,
				Input.Failure,
				Input.IssueOffset
			)
		// 展開不能又は期限切は見送，初期化失敗は失敗とする判定の返戻
		) return Stop(Input.Failure == FailureReason::ParserInitFailed ? ParseDecision::Fail : ParseDecision::Skip);
		if(!Expanded.empty()) {
			std::vector<AppliedEdit> Prev = std::move(Input.Src->PreparationEdits);
			if(Trial) Input.Src = std::move(Trial);
			else Input.Src.emplace(*Input.Profile, std::move(Expanded));
			Prev.insert(Prev.end(), std::make_move_iterator(ExpandedEdits.begin()), std::make_move_iterator(ExpandedEdits.end()));
			Input.Src->PreparationEdits = std::move(Prev);
			Input.Src->LexemeRestorations = std::move(Restorations);
		}
	}
	// ソース補正後の解析失敗
	if(!Input.Src->IsParsed()) {
		Input.Failure = GetTrialFailure(*Input.Src);
		// 補正後の時間切とパーサー故障の区分の返戻
		return Stop(Input.Failure == FailureReason::ParseTimeExceeded ? ParseDecision::Skip : ParseDecision::Fail);
	}
	// 埋込ドキュメントを含む Ruby
	if(Input.Src->GetRules().Notation.IsAvailable(CommentNotation::RubyEmbeddedDocument)) {
		std::optional<std::string> Escaped = ParseAdapter::EscapeRubyEmbeddedDoc(*Input.Src, Marker);
		if(!Escaped) {
			Input.Failure = FailureReason::ParserUnreadable;
			// マーカーを選べず埋込ドキュメントの誤読を修復出来ないソースの返戻（整形仕様 5.2）
			return Stop(ParseDecision::Skip);
		}
		if(!Escaped->empty()) {
			std::vector<AppliedEdit> Prev = std::move(Input.Src->PreparationEdits);
			std::vector<LexemeRestoration> Restorations = std::move(Input.Src->LexemeRestorations);
			const size_t TailStart = Input.Src->GetHaltedDataStart();
			Input.Src.emplace(*Input.Profile, std::move(*Escaped), TailStart);
			Input.Src->PreparationEdits = std::move(Prev);
			Input.Src->LexemeRestorations = std::move(Restorations);
			// 埋込ドキュメント退避後の解析失敗
			if(!Input.Src->IsParsed()) {
				Input.Failure = GetTrialFailure(*Input.Src);
				// 埋込ドキュメント退避後の時間切とパーサー故障の区分の返戻
				return Stop(Input.Failure == FailureReason::ParseTimeExceeded ? ParseDecision::Skip : ParseDecision::Fail);
			}
		}
	}
	// 投影が本来のトークンへデコードする解析用のマーカーの記録（整形仕様 5.2）
	RecordMark(*Input.Src, Marker, std::move(Escaped));
	ParsedTree &LocalSrc = *Input.Src;
	// 名前で始まる式を囲む解析用の括弧は，内側の式だけを投影する
	if(!LocalSrc.GetReading().TrailingDataMarker.empty() && !LocalSrc.PreparationEdits.empty()) {
		WalkChildrenCursor(
			LocalSrc.GetRoot(),
			[&LocalSrc](const TSNode Node) -> bool {
				// 単一の式を囲むノード以外へ降りる事の返戻
				if(ts_node_named_child_count(Node) != 1) return true;
				const uint32_t Begin = LocalSrc.GetStart(Node), End = LocalSrc.GetEnd(Node);
				// 原文に在る括弧，欠落した括弧，又は内側のノードの括弧を解析用の囲みとしない事の返戻
				if(
					End <= Begin + 1 || LocalSrc[Begin] != '(' || LocalSrc[End - 1] != ')' ||
					LocalSrc.GetEnd(ts_node_child(Node, 0)) != Begin + 1 ||
					LocalSrc.OffsetBeforePreparation(Begin) != LocalSrc.OffsetBeforePreparation(Begin + 1) ||
					LocalSrc.OffsetBeforePreparation(End - 1) != LocalSrc.OffsetBeforePreparation(End)
				) return true;
				// エラーに続く名前を囲み，実引数の括弧と読まれた物は，実引数の並びを保って括弧だけを除く
				if(LocalSrc.Is(Node, Core::Role::ArgSeq)) {
					LocalSrc.AddLexemeRestoration(Begin, Begin + 1, "");
					LocalSrc.AddLexemeRestoration(End - 1, End, "");
					// 内側の式の走査を続ける事の返戻
					return true;
				}
				// 単独の `__END__` をデータ開始へ変えない式の括弧は出力にも保持する（パターンは文頭に為らない）
				if(
					const TSNode Inner = ts_node_named_child(Node, 0);
					!LocalSrc.Is(Node, Core::Role::GroupingParen) || !LocalSrc.Is(Inner, Core::Role::Identifier) ||
					LocalSrc.GetView(Inner) != LocalSrc.GetReading().TrailingDataMarker
				) LocalSrc.SyntheticGroups.emplace_back(Begin, End - 1);
				// 内側の式の走査を続ける事の返戻
				return true;
			}
		);
	}
	// 実引数を逐語保持するマクロと文へ展開して本体の波括弧を要するマクロを収集
	if(LocalSrc.GetReading().HasPreprocMacros) LocalSrc.CollectMacroStates();
	// 言語別の修復自身が壊したノードも最終の構文検査で見付ける為，修復の前に壊れて居たノードの数を控える（健全な入力では数えない）
	if(!LocalSrc.GetReading().RejectedSyntax.empty()) LocalSrc.RecordNodeRelations();
	if(LocalSrc.HasError(LocalSrc.GetRoot())) {
		std::vector<uint32_t> Broken;
		if(SyntaxParser::CountBrokenNodes(LocalSrc, LocalSrc.GetRoot(), &Broken)) {
			Input.FirstBroken = static_cast<uint32_t>(LocalSrc.OffsetBeforePreparation(Broken.front()));
		}
	}
	// 修復の前の読取結果の返戻
	return Input;
}

/**
 * 前置型の連続を誤読した解析結果の修復関数
 * `readonly` の被演算子へ吸った合併・交差・条件を分け，`keyof` の直後の型と共に解析用に囲む
 * 共有表の収集費用 Q，ノード数 N，編集数 E に対し，開始候補が無ければ O(Q + 1)，在れば O(Q + N + E log(E + 1))
 * @param Src 読違を含む解析用の入力
 * @param Edits 同じ世代の木から収集する編集の格納先
 * @param Groups 今回挿入する解析用の囲みの元の本文位置の格納先
 * @throws std::bad_alloc 修復の編集又は構文木を確保出来ない場合
 * @throws std::length_error 編集後の本文が保持領域の上限を超える場合
 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::CollectPrefixTypeErrors(
	const ParsedTree &Src,
	std::vector<TextEdit> &Edits,
	std::vector<std::pair<uint32_t, uint32_t>> &Groups
) {
	// 同じ世代の共有走査で前置型の開始候補を確かめる
	Src.RecordNodeRelations();
	// 開始トークンが無ければ隣接する型を読む走査を行わない
	if(!Src.Syntax.Relations->HasPrefixTypeCandidates) return;
	// 修復用の編集列の準備
	const std::vector<PrefixTypePart> &Parts = Src.GetReading().PrefixTypes;
	const auto PartOf = [&](const TSNode Node) -> PrefixTypePart {
		// 前置型の記号の分類
		const TSSymbol Symbol = Src.GetSymbol(Node);
		// エラー等の文法の表に無い記号を対象外とした分類の返戻
		return Symbol < Parts.size() ? Parts[Symbol] : PrefixTypePart::None;
	};
	const auto FirstOperand = [&Src](const TSNode Node) -> TSNode {
		// 最初の被演算子の探索
		// コメントでない最初の型の返戻
		for(const ParsedChild &Part : Src.GetChildrenOf(Node)) if(Part.IsNamed && !Src.Is(Part.Node, Core::Role::Comment)) {
			return Part.Node;
		}
		// 被演算子の無い事の返戻
		return TSNode{};
	};
	TSNode Prefix{};
	PrefixTypePart Previous = PrefixTypePart::None;
	bool HasOuterPrefix = false;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 前置型のトークンの走査
			// コメントの中をトークンの続きとして読まない場合の返戻
			if(Src.Is(Node, Core::Role::Comment)) return false;
			const PrefixTypePart Part = PartOf(Node);
			if(!ts_node_is_null(Prefix) && ts_node_is_named(Node) && !ts_node_has_error(Node)) {
				TSNode Operand = Node;
				// 前置型の直接の被演算子だけを取り，明示した括弧を越えない
				while(!ts_node_is_null(Operand) && PartOf(Operand) == PrefixTypePart::Weak) Operand = FirstOperand(Operand);
				if(
					!ts_node_is_null(Operand) && PartOf(Operand) == PrefixTypePart::Operand &&
					(HasOuterPrefix || Src.GetEnd(Operand) < Src.GetEnd(Node))
				) {
					const uint32_t Begin = Src.GetStart(Prefix), End = Src.GetEnd(Operand);
					TextEdit::Push(Begin, Begin, "(", Edits);
					TextEdit::Push(End, End, ")", Edits);
					Groups.emplace_back(Begin, End);
				}
				Prefix = TSNode{};
			}
			if(!ts_node_child_count(Node)) {
				// 回復の `ERROR` を跨いでも，隣接する前置語と健全な型の範囲だけを繋ぐ
				HasOuterPrefix = Previous == PrefixTypePart::Operator;
				Prefix = !ts_node_is_missing(Node) && Part == PrefixTypePart::Prefix &&
				(HasOuterPrefix || PartOf(Ancestors.back()) == PrefixTypePart::Wrapper) ? Node : TSNode{};
				Previous = ts_node_is_missing(Node) ? PrefixTypePart::None : Part;
			}
			// 型の中の別の前置演算へ走査を続ける判定結果の返戻
			return true;
		}
	);
	std::ranges::sort(Groups);
	// 終了
	return;
}

/**
 * 空の実引数と閉括弧前の空白を誤読した解析結果の修復関数
 * 構文木のノード数 N，閉境界の空白長 B，修復区間の登録・編集適用の費用 Q に対し O(N + B + Q)
 * @param Src 読違を含む解析用の入力
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairArgumentErrors(ParsedTree &Src) {
	// 誤読された実引数の括弧と閉境界の編集収集
	std::vector<TextEdit> Edits;
	WalkAst(
		Src.GetRoot(),
		[&](const TSNode Node) -> void {
			// 対象の呼出以外を編集しない場合の終了
			if(!Src.Is(Node, Core::Role::IncludeStmtNode)) return;
			for(uint32_t Idx = 0; Idx < ts_node_child_count(Node); ++Idx) {
				const TSNode Child = ts_node_child(Node, Idx);
				const bool HasEmptyArgs = HasEmptyArgTokens(Src, Child);
				// 値の脱落と後続構文の吸込が在っても，実在する閉括弧の直前のコード外の空白だけを修復する
				if(
					!HasEmptyArgs && (Src.Is(Child, Core::Role::CallArgs) || Src.Is(Child, Core::Role::Error)) &&
					Src.Is(ts_node_child(Child, 0), Core::Role::OpeningParenToken)
				) {
					uint32_t LineCommentEnd = 0, SlashEnd = 0;
					const uint32_t Begin = Src.GetStart(Child);
					WalkChildrenCursor(
						Child,
						[&Src, &Edits, &LineCommentEnd, &SlashEnd, Begin](const TSNode Part) -> bool {
							// 行コメントの復元候補の照合
							// 回復時に２つのトークンへ分かれた行コメントも，本文と終端の改行を保つ
							if(Src.Is(Part, Core::Role::SlashToken)) {
								if(SlashEnd == Src.GetStart(Part)) LineCommentEnd = static_cast<uint32_t>(std::min(Src.find('\n', SlashEnd), Src.size()));
								SlashEnd = Src.GetEnd(Part);
							}
							if(Src.Is(Part, Core::Role::Comment)) {
								if(Src.GetView(Part).starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine))) {
									LineCommentEnd = Src.GetEnd(Part);
								}
								// コメント本文を走査しない事の返戻
								return false;
							}
							// 別の規則の本体と URL・リテラル本文を編集しない事の返戻
							if(
								Src.Is(Part, Core::Role::IncludeStmtNode) || Src.Is(Part, Core::Role::CallArgs) && Src.IsCssUrlArgs(Part) ||
								Src.Is(Part, Core::Role::SpaceSkip) || Src.Is(Part, Core::Role::SrcLeaf)
							) return false;
							if(Src.Is(Part, Core::Role::ClosingParenToken) && !ts_node_is_missing(Part) && Src.GetStart(Part) >= LineCommentEnd) {
								const uint32_t End = Src.GetStart(Part);
								uint32_t Start = End;
								while(Start > Begin && std::string_view(" \t\r\n").find(Src[Start - 1]) != std::string_view::npos) --Start;
								if(Start < End && Start != LineCommentEnd) TextEdit::Push(Start, End, "", Edits);
							}
							// 回復ノードの内側も閉境界を収集する事の返戻
							return true;
						}
					);
				}
				if(!HasEmptyArgs) continue;
				// 括弧だけを除き，内側のコメントは解析・投影するテキストに保持する
				for(uint32_t Part = 0; Part < ts_node_child_count(Child); ++Part) {
					if(const TSNode Token = ts_node_child(Child, Part); !Src.Is(Token, Core::Role::Comment)) {
						TextEdit::Push(Src.GetStart(Token), Src.GetEnd(Token), "", Edits);
					}
				}
				// 最初の括弧の並びだけを消した場合の終了
				return;
			}
			// 終了
			return;
		}
	);
	// 本文と構文木の世代及び修復前への座標マッピングを同じ編集で更新
	TextEdit::Apply(Src, Edits);
	// 終了
	return;
}

/**
 * PHP の本体の範囲の取得関数（整形仕様 5.6 の PHP の地の文）
 * PHP の地の文は出力其の物で，構文木の外に在る空白（最初のトークンの前と，閉タグの後に続く地の文）も出力に現れる
 * 最後の閉タグの後に開始タグが戻らない範囲は地の文とする
 * 根の直接子数 C，先頭の役割を持つ子の取得費用の費用 Q に対し O(C + Q)
 * @param Src 解析済のソース
 * @return 本体の始まりと終わり（其の外のテキストは投影が逐語の地の文として保つ，PHP 以外と外に地の文の無いソースはソース全体）
 */
std::pair<uint32_t, uint32_t> ParseAdapter::GetOuterTextBounds(const ParsedTree &Src) {
	// 対象とする本文の長さの取得
	const uint32_t Size =
	static_cast<uint32_t>(Src.GetHaltedDataStart() == std::string::npos ? Src.size() : Src.GetHaltedDataStart());
	// 地の文を持たない言語と解析して居ないソースの返戻
	if(!Src.GetReading().HasOuterText || !Src.IsParsed()) return {0, Size};
	// 構文木範囲の取得
	const TSNode Root = Src.GetRoot();
	const uint32_t RootCount = ts_node_named_child_count(Root);
	// 地の文で終わる本体は末尾空白を覆う根でなく最後のトークンで閉鎖（`?>` 直後の空白も地の文，開始タグ無は全体が地の文）
	bool IsTextTail = true, IsAfterEndTag = false;
	uint32_t BodyEnd = Src.GetEnd(Root);
	if(RootCount) {
		// 最終名前付子からの後続断片の切離
		const TSNode Last = ts_node_named_child(Root, RootCount - 1);
		IsTextTail = Src.Is(Last, Core::Role::InlineText) && ts_node_is_null(Src.GetFirstNamedChild(Last, Core::Role::CodeOpeningTag));
		if(IsTextTail) {
			// 地の文の終わりと，終了タグだけで終わるかの確定
			const TSNode EndTag = Src.GetFirstNamedChild(Last, Core::Role::PhpEndTag);
			BodyEnd = Src.GetEnd(Last);
			IsAfterEndTag = !ts_node_is_null(EndTag) && Src.GetEnd(EndTag) == BodyEnd;
		}
	}
	const uint32_t BodyStart = std::min(Src.GetStart(Root), Size), End = IsTextTail ? std::max(BodyStart, BodyEnd) : Size;
	// 閉タグの直後の改行１個を処理系が読み捨てる為，其れを超えるテキストが在る時だけ地の文とした範囲の返戻
	return {BodyStart, IsAfterEndTag && End + 1 == Size && (Src[End] == '\n' || Src[End] == '\r') ? Size : End};
}

/**
 * 解析用のマーカーの本来の字へのデコード関数（整形仕様 5.2，マーカーは位置に依らず字毎に戻せる）
 * C / C++ の連結指定の波括弧と前処理リテラルの `*`，CSS のエスケープしたバックスラッシュを戻す（Ruby の埋込ドキュメントのマーカーはコメントの分離で戻す）
 * テキスト長 B に対し O(B)
 * @param Src マーカーを置いた原文の解析結果
 * @param Text マーカーを含み得るテキスト（コメントを除いて繋いだ物でも良い）
 * @return マーカーを本来の字へ戻したテキスト
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string ParseAdapter::DecodeMarks(const ParsedTree &Src, std::string Text) {
	// 解析用の退避マーカーの取得
	const unsigned char Marker = Src.AnalysisMark;
	// マーカーを含まないテキストの返戻
	if(!Marker || Text.find(Marker) == std::string::npos) return Text;
	if(Src.GetReading().ShouldMaskEscapedBackslashes) std::replace(Text.begin(), Text.end(), static_cast<char>(Marker), '\\');
	else if(Src.GetRules().HasLineDirectives) {
		// 連結指定の波括弧と前処理リテラルの `*` の復元
		RestoreLinkageGuards(Src.GetReading(), Text, Marker);
		std::replace(Text.begin(), Text.end(), static_cast<char>(Marker), '*');
	}
	// デコードしたテキストの返戻
	return Text;
}

/**
 * 逐語要素を閉じる終了タグの位置の取得関数（HTML 仕様の内容を文字として読む要素の本文のトークン化の状態を辿る）
 * `script` の本文は `<!--` でエスケープ状態に入り，其の中の `<script` で二重のエスケープ状態に入り，二重のエスケープの中の `</script` は要素を閉じない
 * 本文の長さ N に対し O(N)
 * @param Rules 入力の読取規則
 * @param Text 要素の本文から始まるテキスト
 * @param Name 要素の小文字の名前（`script` だけがエスケープ状態を持つ）
 * @return 要素を閉じる終了タグの開始の位置（無ければ `npos`）と，閉じが無い場合のテキストの終わりで二重のエスケープ状態か
 */
ParseAdapter::RawTextClose ParseAdapter::FindRawTextClose(
	const ReadingRules &Rules,
	const std::string_view Text,
	const std::string_view Name
) {
	// エスケープ状態を持つ要素かの判定
	const bool IsScript = Name == Rules.RawTextEscapeElement;
	// 位置からタグ名が始まり，其の後に名前の区切（空白・`/`・`>`）が続くか
	const auto IsTagAt = [Text, Name, &Rules](const size_t At) -> bool {
		// テキストの終わりは後に続く終了タグの `<` で区切でない事を含めた一致の返戻
		return Text.size() - At > Name.size() && IsHtmlNameEqual(Text.substr(At, Name.size()), Name) &&
		Rules.RawTextNameTerminators.find(Text[At + Name.size()]) != std::string_view::npos;
	};
	enum class ScriptState : uint8_t {Data, DoubleEscaped, Escaped}; // `script` 本文を読む状態（初期の `Data` を先頭に保持）
	ScriptState State = ScriptState::Data;
	size_t Dashes = 0;
	for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
		const unsigned char Char = Text[Pos];
		const bool IsClosingTag = Text.substr(Pos).starts_with(Rules.RawTextEndOpen) && IsTagAt(Pos + Rules.RawTextEndOpen.size());
		// 要素を閉じる終了タグの位置の返戻
		if(IsClosingTag && State != ScriptState::DoubleEscaped) return {.Pos = Pos};
		if(!IsScript) continue;
		if(State == ScriptState::Data) {
			// エスケープ状態の開始
			if(!Rules.RawTextEscapeOpen.empty() && Text.substr(Pos).starts_with(Rules.RawTextEscapeOpen)) {
				State = ScriptState::Escaped;
				Dashes = 2;
				Pos += Rules.RawTextEscapeOpen.size() - 1;
			}
			continue;
		}
		if(Char == '-') {
			++Dashes;
			continue;
		}
		if(Char == '>' && Dashes > 1) State = ScriptState::Data;
		// 二重のエスケープ状態の開始と終了
		else if(Char == '<' && State == ScriptState::Escaped && IsTagAt(Pos + 1)) State = ScriptState::DoubleEscaped;
		else if(IsClosingTag) State = ScriptState::Escaped;
		Dashes = 0;
	}
	// 閉じる終了タグが無い事と，終わりのエスケープ状態の返戻
	return {.IsDoubleEscaped = State == ScriptState::DoubleEscaped};
}

/**
 * 正規化結果からの解析用の入力の読取関数
 * 入力の準備・解析・読取事実の収集の総費用 Q に対し O(Q)
 * @param Profile 対象の文法
 * @param Input 入力の指定と正規化したテキスト
 * @return 読取の結果
 * @throws std::bad_alloc 入力・解析結果又は読取事実の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 識別子又は参照する範囲が対象の表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 * @throws std::runtime_error パーサー又は文法の初期化に失敗した場合
 */
ParseInput ParseAdapter::Read(const GrammarProfile &Profile, InputNormalizer::NormalizedInput &Input) {
	// 読取結果の返戻
	return ReadPrepared(Profile, Input.Text, Input.DataStart, Input.HasFilePreamble, &Input.Trial, &Input.Preparation);
}

/**
 * 実在する波括弧のトークンの対を得る関数
 * エラーへ取り込まれたトークンも原文順に対応させ，パーサーが補ったトークンを除く
 * 同じ世代の最初の照会で収集して親子表に置き，以後の照会は其の表を返す（表は木の差替と本文の編集で親子表と共に失効する）
 * 初回はノード数 N に対し O(N)，以後は O(1)
 * @param Src 親子表を記録済の解析結果
 * @return 開波括弧に対応する閉波括弧の番号（対応無は最大値，親子表と同じ世代の間だけ有効）
 * @throws std::bad_alloc 対応表又は未閉の列のメモリーを確保出来ない場合
 * @throws std::length_error 対応表又は未閉の列の要素数上限を超える場合
 */
const std::vector<uint32_t> &ParseAdapter::MatchBraces(const ParsedTree &Src) {
	ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	// 同じ世代で収集済の対応の返戻
	if(Relations.BraceMatches) return *Relations.BraceMatches;
	const GrammarProfile &Profile = Src.GetProfile();
	const size_t Count = Relations.Parents.Records.size();
	std::vector<uint32_t> Matches(Count, std::numeric_limits<uint32_t>::max()), Body, Directive;
	size_t Line = 0;
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(Node.IsMissing || !Src.GetChildrenAt(Idx).empty()) continue;
		// ディレクティブ内の対は保ち，対応の無い括弧を外側の本体へ持ち出さない
		const uint32_t Start = Line < Src.DirectiveLines.size() ? Src.OffsetInInput(Node.GetStart()) : 0;
		while(Line < Src.DirectiveLines.size() && Src.DirectiveLines[Line].second <= Start) {
			Directive.clear();
			++Line;
		}
		std::vector<uint32_t> &Open = Line < Src.DirectiveLines.size() && Src.DirectiveLines[Line].first <= Start ? Directive : Body;
		// 親子表を作った訪問で取得した記号の役割
		const Core::RoleSet &Roles = Profile.GetKindOf(Node.Symbol).Roles;
		if(
			Roles.test(static_cast<size_t>(Core::Role::OpeningBraceToken)) ||
			Roles.test(static_cast<size_t>(Core::Role::InterpolationOpenToken)) && Src.GetView(Node.Node).ends_with('{')
		) Open.push_back(Idx);
		else if(
			!Open.empty() && (
				Roles.test(static_cast<size_t>(Core::Role::ClosingBraceToken)) ||
				Roles.test(static_cast<size_t>(Core::Role::InterpolationCloseToken)) && Src.GetView(Node.Node).ends_with('}')
			)
		) {
			Matches[Open.back()] = Idx;
			Open.pop_back();
		}
	}
	// 収集を終えて世代の表へ置いた，原文順のトークンの対応の返戻
	return Relations.BraceMatches.emplace(std::move(Matches));
}

/**
 * 実在する丸括弧・角括弧のトークンの対を得る関数
 * エラーへ取り込まれたトークンも原文順に種類毎に対応させ，パーサーが補ったトークンを除く
 * ノード数 N に対し O(N)
 * @param Src 親子表を記録済の解析結果
 * @param HasMissingCloser パーサーが閉括弧を補った構文のマーカーの格納先（空で渡す）
 * @return 対の相手の記録番号（対の無い物は最大値）
 * @throws std::bad_alloc 対応表又は未閉の列のメモリーを確保出来ない場合
 * @throws std::length_error 対応表又は未閉の列の要素数上限を超える場合
 */
std::vector<uint32_t> ParseAdapter::MatchBrackets(const ParsedTree &Src, std::vector<bool> &HasMissingCloser) {
	std::vector<uint32_t> Partners(Src.GetRelationCount(), std::numeric_limits<uint32_t>::max()), Parens, Squares;
	HasMissingCloser.resize(Partners.size());
	for(uint32_t Idx = 0; Idx < Partners.size(); ++Idx) {
		const ParsedChild &Leaf = Src.GetNodeAt(Idx);
		if(!Src.GetChildrenAt(Idx).empty()) continue;
		const bool IsParenClose = Src.Is(Leaf.Node, Core::Role::ClosingParenToken);
		if(Leaf.IsMissing) {
			if(IsParenClose || Src.Is(Leaf.Node, Core::Role::ClosingSquareToken)) {
				HasMissingCloser[Src.Syntax.Relations->Parents.Records[Idx].Parent] = true;
			}
			continue;
		}
		if(Src.Is(Leaf.Node, Core::Role::OpeningParenToken)) Parens.push_back(Idx);
		else if(Src.Is(Leaf.Node, Core::Role::OpeningBracketToken)) Squares.push_back(Idx);
		else if(
			std::vector<uint32_t> &Open = IsParenClose ? Parens : Squares;
			(IsParenClose || Src.Is(Leaf.Node, Core::Role::ClosingSquareToken)) && !Open.empty()
		) {
			Partners[Idx] = Open.back();
			Partners[Open.back()] = Idx;
			Open.pop_back();
		}
	}
	// 対の相手の返戻
	return Partners;
}

/**
 * 本体の閉じを内側のノードへ取り込んだかの判定関数
 * O(1)
 * @param Src 親子表を記録済の解析結果
 * @param Idx 対象ノードの番号
 * @param Matches 実在する波括弧の対応表
 * @return 最初の子の閉じが最後の子と異なる場合（最初の子の開きが閉じを持たず，最後の子の実在する閉じが内側の開きと対応する場合を含む）`true`
 * @throws std::out_of_range 記録番号が親子表の範囲外の場合
 */
bool ParseAdapter::HasBorrowedCloser(const ParsedTree &Src, const uint32_t Idx, const std::span<const uint32_t> Matches) {
	const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
	// 子が１つ以下のノードの返戻
	if(Children.size() < 2) return false;
	const ParsedChild &First = Children.front(), &Last = Children.back();
	// 最初の子の開きに対応する閉じが在る場合の返戻
	if(Matches[First.Relation] != std::numeric_limits<uint32_t>::max()) return Matches[First.Relation] != Last.Relation;
	// 閉じを持たない開きと，内側の開きが対応を取った実在する最後の閉じの返戻
	return !First.IsMissing && Src.Is(First.Node, Core::Role::OpeningBraceToken) && !Last.IsMissing &&
	Src.Is(Last.Node, Core::Role::ClosingBraceToken);
}

/**
 * 本体の閉じを内部へ取り込んだノードの範囲の取得関数
 * 実在する波括弧の対応が構文の両端と食い違うノードは，エラーの回復が借りた閉じで終わり，其の境界を確定出来ない（整形仕様 5.4）
 * 本体の開きと対を成す閉じがノードの後に在れば，ノードの後の兄弟と読まれた其の閉じ迄が本体に属する
 * ノード数 N に対し O(N)
 * @param Src 解析結果
 * @return エラー領域の外で本体の閉じを内部へ取り込んだノードの始まりと，ノードの後に在る本体の終わり（後に無ければ始まりと同じ位置，原文順）
 * @throws std::bad_alloc 対応表・未閉の列又は結果のメモリーを確保出来ない場合
 * @throws std::length_error 対応表・未閉の列又は結果の要素数上限を超える場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::GetBorrowedCloserRanges(const ParsedTree &Src) {
	Src.RecordNodeRelations();
	const std::vector<uint32_t> &Matches = MatchBraces(Src);
	std::vector<std::pair<uint32_t, uint32_t>> Ranges;
	std::vector<bool> IsInError(Matches.size()); // エラー領域の内側か（エラー領域として既に保護される）
	for(uint32_t Idx = 0; Idx < Matches.size(); ++Idx) {
		const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
		IsInError[Idx] =
		Parent != std::numeric_limits<uint32_t>::max() && (IsInError[Parent] || Src.IsError(Src.GetNodeAt(Parent).Node));
		if(IsInError[Idx] || !HasBorrowedCloser(Src, Idx, Matches)) continue;
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Closer = Matches[Src.GetChildrenAt(Idx).front().Relation];
		Ranges.emplace_back(
			Node.GetStart(),
			Closer == std::numeric_limits<uint32_t>::max() || Src.GetNodeAt(Closer).End <= Node.End ?
			Node.GetStart() :
			Src.GetNodeAt(Closer).End
		);
	}
	// 閉じを借りたノードの範囲の返戻
	return Ranges;
}

/**
 * CSS の１つのトークンの読飛し関数
 * コメント・引用文字列・引用符の無い URL・補間・エスケープした文字は其の全体を，其の他は１バイトを読み飛ばす
 * 補間を持つ文字列が閉じを欠けばトークンの終わりより後も読み，控えを共有する走査は，閉じを欠くと分かった補間を読み直さない
 * 読む長さ L に対し平均 O(L)
 * @param Src 解析用の入力
 * @param Pos トークンの始まり（本文の長さ未満）
 * @param Unclosed 同じ走査の，文字列の中で閉じを欠くと分かった波括弧の後の位置の集合（此の読みで分かった物を加える）
 * @return トークンの終わり（閉じの無いブロックコメントは本文の終わり，改行で終わる不正な文字列は其の改行の前）
 */
size_t ParseAdapter::SkipCssToken(const ParsedTree &Src, const size_t Pos, std::unordered_set<size_t> &Unclosed) {
	const std::string_view Text = Src.GetCodeText();
	const ReadingRules &Reading = Src.GetReading();
	// 引用符の無い URL の終わりの返戻
	if(const std::optional<size_t> End = FindUnquotedUrlEnd(Reading, Text, Pos)) return *End;
	const std::string_view Interpolation = Reading.ValueInterpolationOpen;
	// 補間の終わりの返戻
	if(!Interpolation.empty() && Text.substr(Pos).starts_with(Interpolation)) {
		return std::min(FindValueInterpolationEnd(Reading, Text, Pos), Text.size());
	}
	if(
		Src.GetRules().Notation.IsAvailable(CommentNotation::SlashLine) &&
		Text.substr(Pos).starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine))
	// 行コメントの終わりの返戻
	) return std::min(Text.find('\n', Pos), Text.size());
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	if(Text.substr(Pos).starts_with(BlockOpen)) {
		const size_t End = Text.find(BlockClose, Pos + BlockOpen.size());
		// ブロックコメントの終わりの返戻
		return End == std::string_view::npos ? Text.size() : End + BlockClose.size();
	}
	const char Char = Text[Pos];
	if(Char == '"' || Char == '\'') {
		size_t End = Pos + 1;
		for(; End < Text.size() && Text[End] != Char && Text[End] != '\n'; ++End) if(Text[End] == '\\') ++End;
		End = std::min(Text.size(), End < Text.size() && Text[End] == Char ? End + 1 : End);
		// 補間の開きを持たないか，パーサーが同じ範囲を文字列と読んだ引用文字列の終わりの返戻
		if(Interpolation.empty() || !Text.substr(Pos, End - Pos).contains(Interpolation) || HasStringAt(Src, Pos, End)) return End;
		const size_t Closed = FindValueInterpolationEnd(Reading, Text, Pos, &Unclosed);
		// 補間を持つ引用文字列の終わり（閉じを欠けば行の終わり）の返戻
		return std::min(Closed == std::string_view::npos ? Text.find('\n', End) : Closed, Text.size());
	}
	// エスケープした文字又は１バイトの終わりの返戻
	return std::min(Text.size(), Pos + (Char == '\\' ? 2 : 1));
}

/**
 * パーサーが範囲の全体を１つのエラーの無い文字列と読んだかの判定関数
 * ノード数 N と，範囲の始まりから始まる祖先の数 A に対し O(log(N + 1) + A)
 * @param Src 親子表を記録済の解析結果
 * @param Start 範囲の始まり
 * @param End 範囲の終わり
 * @return エラーの無い文字列のノードが範囲と一致すれば `true`
 */
bool ParseAdapter::HasStringAt(const ParsedTree &Src, const size_t Start, const size_t End) {
	for(
		TSNode Node = Src.GetInnermostAt(static_cast<uint32_t>(Start)).Node;
		!ts_node_is_null(Node) && Src.GetStart(Node) == Start;
		Node = Src.GetParentOf(Node)
	// 範囲と一致する文字列の返戻
	) if(Src.GetEnd(Node) == End && !ts_node_has_error(Node) && Src.Is(Node, Core::Role::StrLikeAll)) return true;
	// 範囲と一致する文字列の無い事の返戻
	return false;
}

/**
 * CSS のブロック（CSS Syntax の simple block）の開閉の更新関数
 * 開きは対応する閉じを積み，最も内側のブロックの閉じだけが其のブロックを閉じる（其の他の閉じはブロックの中の値）
 * 償却 O(1)
 * @param Char 読んだトークンの先頭の文字
 * @param Closers 開いて居るブロックの閉じの文字の列（外側から順）
 * @return 閉じたブロックの閉じの文字（閉じなければ '\0'）
 * @throws std::bad_alloc 列のメモリーを確保出来ない場合
 * @throws std::length_error 列の要素数上限を超える場合
 */
char ParseAdapter::StepCssBlock(const char Char, std::string &Closers) {
	if(Char == '{' || Char == '(' || Char == '[') {
		Closers.push_back(Char == '{' ? '}' : Char == '(' ? ')' : ']');
		// ブロックを開いた事の返戻
		return '\0';
	}
	// 最も内側のブロックの閉じでない文字の返戻
	if(Closers.empty() || Closers.back() != Char) return '\0';
	Closers.pop_back();
	// 閉じたブロックの閉じの返戻
	return Char;
}

/**
 * CSS の構文として読む不正な規則・宣言の終わりの取得関数
 * 本体の中ではブロック（波括弧・丸括弧・角括弧の対）の外の `;` の後か本体を閉じる閉波括弧の前の最後のトークンの後で終わり，最上位では余った閉波括弧を前置部に含め，何方も始めた波括弧の対の後で終わる
 * 構文の後の空白は構文に含めず，後続の境界へ渡す
 * 走査する長さ L，読む波括弧の数 C，ノード数 N，木の深さ H とタグの数 T に対し O(L + C(log(N + 1) + H) + log(T + 1))
 * @param Src 解析用の入力
 * @param Start 不正な構文の始まり
 * @param IsNested 本体の中の構文か（偽なら最上位の構文）
 * @param Limit 構文の終わりを探す範囲の終わり（本文の終わり迄なら `npos`）
 * @param Tags 字が構文を区切らないサーバー側のタグの，開きの２字目から閉じの終わり迄の範囲（始まりの昇順）
 * @return 不正な構文の終わり（終わりが無ければ範囲の最後のトークンの後）
 * @throws std::bad_alloc ブロックの列のメモリーを確保出来ない場合
 * @throws std::length_error ブロックの列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 */
size_t ParseAdapter::GetCssConstructEnd(
	const ParsedTree &Src,
	const size_t Start,
	const bool IsNested,
	const size_t Limit,
	const std::span<const std::pair<size_t, size_t>> Tags
) {
	const std::string_view Text = Src.GetCodeText().substr(0, Limit);
	std::string Closers; // 構文の中で開いて居るブロックの閉じの文字の列
	std::unordered_set<size_t> Unclosed; // 閉じを欠くと分かった波括弧の後の位置
	size_t LastEnd = Start; // 構文の最後の空白でないトークンの終わり
	// 走査位置以後に始まる最初のタグ
	std::span<const std::pair<size_t, size_t>>::iterator Tag =
	std::ranges::upper_bound(Tags, Start, std::less<size_t>(), &std::pair<size_t, size_t>::first);
	for(size_t Pos = Start, Next = Start; Pos < Text.size(); Pos = Next) {
		while(Tag != Tags.end() && Tag->first <= Pos) ++Tag;
		// 別の処理系が先に読むタグの読飛し
		if(Tag != Tags.end() && Tag->first == Pos + 1) {
			LastEnd = Next = Tag->second;
			continue;
		}
		const char Char = Text[Pos];
		// パーサーが閉じ迄読めた補間の読飛し（中の波括弧は構文の終わりを決めない）
		if(Char == '{') {
			const ParsedChild &Opener = Src.GetInnermostAt(static_cast<uint32_t>(Pos));
			const TSNode Interpolation = Src.GetParentOf(Opener.Node);
			if(Src.Is(Opener.Node, Core::Role::InterpolationOpenToken) && !ts_node_has_error(Interpolation)) {
				LastEnd = Next = Src.GetEnd(Interpolation);
				continue;
			}
		}
		Next = SkipCssToken(Src, Pos, Unclosed);
		// 宣言の終わりの後又は本体の閉じの前の最後のトークンの後の返戻
		if(IsNested && Closers.empty() && (Char == '}' || Char == ';')) return Char == ';' ? Pos + 1 : LastEnd;
		// 始めた波括弧の対の後の返戻
		if(StepCssBlock(Char, Closers) == '}' && Closers.empty()) return Pos + 1;
		if(!IsCssWhitespace(Char)) LastEnd = Next;
	}
	// 範囲の終わりで閉じない構文の最後のトークンの後の返戻
	return LastEnd;
}

/**
 * CSS の読みと食い違う不正な規則・宣言の読直関数
 * 素の CSS がコメントと認めない斜線（最上位と本体の並びの物）と最上位で余った閉波括弧は不正な規則・宣言の始まりで，CSS のトークンとして読んだ其の構文の終わり迄を１つのブロックコメントへ置き換えて読み直す（整形仕様 5.3，5.4）
 * 共有する文法も読めない補間（補間の開きで始まるエラー）は，其れを含む規則・宣言の始まりから同じ終わり迄を置き換える
 * 置き換えた範囲の始まりを保護する位置として保護工程へ渡し，解析用の本文から原文へ戻す復元データを残す
 * 本文長 B，ノード数 N，木の深さ H，波括弧の数 C，編集と再解析の費用 Q に対し O(B + N + C(log(N + 1) + H) + Q)
 * @param Src 解析用の入力
 * @param Offsets 保護する修復前の位置の格納先（置き換えた範囲の内側の位置を除き，余った閉波括弧の位置を足す）
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集又は位置の列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 * @throws FormatLimitExceeded 再解析の期限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairMisreadCssRules(ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	// 斜線も構文のエラーも無い入力の返戻
	if(Offsets.empty() && !ts_node_has_error(Src.GetRoot())) return;
	const std::string_view Text = Src.GetCodeText();
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// 最上位又は本体の並びに在る斜線のコメントの原文順の開始位置と，読めない補間の原文順の開始位置
	std::vector<uint32_t> Starts;
	std::vector<std::pair<uint32_t, uint32_t>> Interpolations; // 読めない補間の原文順の始まりと開きの波括弧の位置
	Src.RecordNodeRelations();
	const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	for(uint32_t Idx = 1; Idx < Relations.Parents.Records.size(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		if(
			!Offsets.empty() && Src.Is(Node.Node, Core::Role::Comment) && Src.GetView(Node.Node).starts_with(LineOpen) &&
			(!Parent || Src.Is(Src.GetNodeAt(Parent).Node, Core::Role::Block))
		) Starts.push_back(Node.GetStart());
		if(!Src.IsError(Node.Node) || !Interpolations.empty() && Interpolations.back().first == Node.GetStart()) continue;
		// エラーの最初のトークン（補間の開きで始まるエラーを読めない補間とする）
		uint32_t First = Idx;
		while(!Src.GetChildrenAt(First).empty()) First = Src.GetChildrenAt(First).front().Relation;
		const ParsedChild &Opener = Src.GetNodeAt(First);
		if(Src.Is(Opener.Node, Core::Role::InterpolationOpenToken) && Src.GetView(Opener.Node).ends_with('{')) {
			Interpolations.emplace_back(Node.GetStart(), Opener.End - 1);
		}
	}
	std::ranges::sort(Interpolations);
	std::vector<std::pair<uint32_t, uint32_t>> Ranges; // 置き換える範囲の始まりと終わり
	std::string Closers; // CSS の読みで開いて居るブロックの閉じの文字の列
	std::unordered_set<size_t> Unclosed; // 閉じを欠くと分かった波括弧の後の位置
	uint32_t Depth = 0; // 其の内の本体（波括弧のブロック）の数
	size_t Next = 0, NextInterpolation = 0, ConstructStart = std::string_view::npos, BodyConstructStart = std::string_view::npos; // 次に照合する斜線の番号 // 次に照合する読めない補間の番号 // CSS の読みで最上位の構文の始まり（構文の間なら `npos`） // 最も内側の本体の並びの構文の始まり（構文の間なら `npos`）
	for(size_t Pos = 0; Pos < Text.size();) {
		while(Next < Starts.size() && Starts[Next] < Pos) ++Next;
		while(NextInterpolation < Interpolations.size() && Interpolations[NextInterpolation].first < Pos) ++NextInterpolation;
		const char Char = Text[Pos];
		const bool IsSlash = Next < Starts.size() && Starts[Next] == Pos;
		const bool IsInterpolation = NextInterpolation < Interpolations.size() && Interpolations[NextInterpolation].first == Pos;
		// 最上位の構文は其の始まりから，本体の中の構文は斜線から（読めない補間は其れを含む構文の始まりから）置き換える
		if(IsSlash || IsInterpolation || Closers.empty() && Char == '}') {
			const size_t Owner = Depth ? IsInterpolation ? BodyConstructStart : std::string_view::npos : ConstructStart;
			const size_t Start = Owner == std::string_view::npos ? Pos : Owner;
			// 補間の中の波括弧は構文の終わりを決めない為，CSS のトークンとして読んだ補間の閉じの後から終わりを探す
			size_t From = Pos;
			if(IsInterpolation) {
				std::string Inner; // 補間の中で開いて居るブロックの閉じの文字の列
				for(size_t At = Interpolations[NextInterpolation].second; At < Text.size() && From == Pos;) {
					const size_t After = SkipCssToken(Src, At, Unclosed);
					if(StepCssBlock(Text[At], Inner) == '}' && Inner.empty()) From = After;
					At = After;
				}
			}
			const size_t End = GetCssConstructEnd(Src, From, static_cast<bool>(Depth));
			Ranges.emplace_back(static_cast<uint32_t>(Start), static_cast<uint32_t>(End));
			if(!IsSlash || Start < Pos) Offsets.push_back(Src.OffsetInInput(Ranges.back().first));
			ConstructStart = BodyConstructStart = std::string_view::npos;
			Pos = End;
			continue;
		}
		const bool IsCodeStart =
		!IsCssWhitespace(Char) && !Text.substr(Pos).starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::Block));
		// 構文の間の `;` は空の文で，後続の構文に含めない
		if(Closers.empty() && ConstructStart == std::string_view::npos && IsCodeStart && Char != ';') ConstructStart = Pos;
		if(
			Depth && Closers.back() == '}' && BodyConstructStart == std::string_view::npos && IsCodeStart && Char != '}' && Char != ';'
		) BodyConstructStart = Pos;
		if(const char Closed = StepCssBlock(Char, Closers); Closed == '}') {
			--Depth;
			BodyConstructStart = std::string_view::npos;
		} else if(Char == '{') {
			++Depth;
			BodyConstructStart = std::string_view::npos;
		} else if(Char == ';' && !Closers.empty() && Closers.back() == '}') BodyConstructStart = std::string_view::npos;
		// 本体の閉じ又はアット規則の `;` で終わる最上位の構文
		if(Closers.empty() && (Char == '}' || Char == ';' && ConstructStart != std::string_view::npos && Text[ConstructStart] == '@')) {
			ConstructStart = std::string_view::npos;
		}
		Pos = SkipCssToken(Src, Pos, Unclosed);
	}
	MaskCssConstructs(Src, Ranges, Offsets);
	// 終了
	return;
}

/**
 * 後の宣言を取り込んだ宣言の範囲の取得関数
 * パーサーは，値の先頭の余った閉じを読めないと，宣言を終える `;` を飛ばして後の宣言を値と読む
 * 読み直した後に前のエラーが同じ様に後の宣言を取り込む為，取り込んだ宣言より前の，エラーと `;` だけの構文も含める
 * 並びの子と宣言の子の数 N，エラーと宣言の値の総長 L，其の中の波括弧の数 C，木のノード数 M と深さ H，タグの数 T に対し O(N + L + C(log(M + 1) + H) + N log(T + 1))
 * @param Src 解析用の入力
 * @param Body 宣言の並びを持つノードの記録番号
 * @param Tags 字が構文を区切らないサーバー側のタグの，開きの２字目から閉じの終わり迄の範囲（始まりの昇順）
 * @return CSS のトークンとして読んだ構文の始まりと終わり（原文順）
 * @throws std::bad_alloc 範囲の列のメモリーを確保出来ない場合
 * @throws std::length_error 範囲の列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 */
std::vector<std::pair<size_t, size_t>> ParseAdapter::GetMisreadCssDecls(
	const ParsedTree &Src,
	const uint32_t Body,
	const std::span<const std::pair<size_t, size_t>> Tags
) {
	std::vector<std::pair<size_t, size_t>> Ranges;
	size_t Count = 0; // 取り込んだ宣言迄の範囲の数
	const std::span<const ParsedChild> Items = Src.GetChildrenAt(Body);
	for(size_t Idx = 0; Idx < Items.size(); ++Idx) {
		const ParsedChild &Item = Items[Idx];
		const uint32_t Start = Item.GetStart();
		if(Src.IsError(Item.Node)) {
			size_t Next = Idx + 1;
			while(Next < Items.size() && Src.Is(Items[Next].Node, Core::Role::Comment)) ++Next;
			if(
				Next < Items.size() && Src.GetView(Items[Next].Node) == ";" &&
				GetCssConstructEnd(Src, Start, true, Items[Next].End, Tags) == Items[Next].End
			) Ranges.emplace_back(Start, Items[Next].End);
			continue;
		}
		// パーサーがエラーから回復する時に `;` を飛ばし得る宣言だけを対象とする
		if(!ts_node_has_error(Item.Node) || !Src.Is(Item.Node, Core::Role::TypedDecl)) continue;
		uint32_t ValEnd = Start; // 値の終わり（本体を値に持つ宣言は其の本体の前）
		for(const ParsedChild &Part : Src.GetChildrenAt(Item.Relation)) {
			if(Src.Is(Part.Node, Core::Role::Block)) break;
			ValEnd = Part.End;
		}
		const size_t End = GetCssConstructEnd(Src, Start, true, ValEnd, Tags);
		if(End >= ValEnd) continue;
		Ranges.emplace_back(Start, End);
		Count = Ranges.size();
	}
	Ranges.resize(Count);
	// 読み直す構文の範囲の返戻
	return Ranges;
}

/**
 * 本体の並びの中の，エラーを含む構文の範囲の取得関数
 * 並びの構文を CSS のトークンとして順に読み，エラーの位置を越えて終わる最初の構文を求める
 * 始まりから構文の終わり迄の長さ L，其の中の波括弧の数 C，ノード数 N と木の深さ H に対し O(L + C(log(N + 1) + H))
 * @param Src 解析用の入力
 * @param Start 本体の並びの構文の始まり以前の位置（本体の開きの後等）
 * @param Error エラーの始まり
 * @return 構文の始まりと終わり（波括弧の値で終わる宣言は後の区切を含む，本体がエラーの前で終われば無い）
 * @throws std::bad_alloc ブロックの列のメモリーを確保出来ない場合
 * @throws std::length_error ブロックの列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 */
std::optional<std::pair<size_t, size_t>> ParseAdapter::FindCssConstruct(
	const ParsedTree &Src,
	const size_t Start,
	const size_t Error
) {
	const std::string_view Text = Src.GetCodeText();
	std::unordered_set<size_t> Unclosed; // 閉じを欠くと分かった波括弧の後の位置
	for(size_t Pos = Start; Pos < Text.size() && Text[Pos] != '}';) {
		// 構文の間の空白・区切・コメントの読飛し
		const size_t Next = SkipCssToken(Src, Pos, Unclosed);
		if(IsCssWhitespace(Text[Pos]) || Text[Pos] == ';' || Text[Pos] == '/' && Next > Pos + 1) {
			Pos = Next;
			continue;
		}
		const size_t End = GetCssConstructEnd(Src, Pos, true);
		if(End <= Error) {
			Pos = std::max(End, Next);
			continue;
		}
		// 波括弧の値で終わる宣言の区切を含める
		size_t After = End;
		while(After < Text.size() && IsCssWhitespace(Text[After])) ++After;
		// エラーを含む構文の範囲の返戻
		return std::pair(Pos, After < Text.size() && Text[After] == ';' ? After + 1 : End);
	}
	// エラーを含む構文が無い事の返戻
	return std::nullopt;
}

/**
 * 後の波括弧と `;` の読みを失わせた構文の範囲の取得関数
 * エラーの回復は，読めない宣言の文字列の閉じを次の文字列の開きと読む等して，後の波括弧と `;` を文字列へ含めるか，文字列の中の物を構文と読む
 * 木の波括弧と `;` の位置を，CSS のトークンとして読んだ位置と原文順に照合し，双方が最後に一致した位置と食違の間の最初のエラー（エラーを中に持つ文字列を含む）を含み，単独でも読めない構文を，読みを失わせた物とする
 * エラーの回復が読み飛ばした `;` は，構文の終わりとして読んだ物でない為，双方が一致した位置に含めない
 * 食違の後は，双方が同じ位置に波括弧又は `;` を読む所から照合を続け，其れ迄に終わる宣言の内，引用符の対をずらし得る，引用符を持つ単独でも読めない物も含める
 * 本文長 B，ノード数 N，木の深さ H，波括弧の数 C，タグの数 T と構文の試行解析の費用 Q に対し O(B + (N + C) log(N + 1) + C H + T + Q)
 * @param Src 親子表を記録済の解析結果
 * @param Tags 字が構文を区切らないサーバー側のタグの，開きの２字目から閉じの終わり迄の範囲（始まりの昇順）
 * @return CSS のトークンとして読んだ構文の始まりと終わり（原文順）
 * @throws std::bad_alloc 位置又は範囲の列のメモリーを確保出来ない場合
 * @throws std::length_error 位置又は範囲の列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 * @throws FormatLimitExceeded 試行解析の期限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<size_t, size_t>> ParseAdapter::GetMisreadCssMarks(
	const ParsedTree &Src,
	const std::span<const std::pair<size_t, size_t>> Tags
) {
	const std::string_view Text = Src.GetCodeText();
	const std::string_view InterpolationOpen = Src.GetReading().ValueInterpolationOpen;
	std::vector<size_t> Marks, Errors, Skipped; // 木の波括弧と `;` の位置と，エラー又はエラーを中に持つ文字列の始まりと，エラーの回復が読み飛ばした `;` の位置（何れも原文順）
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(Src.IsError(Node.Node) || Node.HasError && Src.Is(Node.Node, Core::Role::StrLikeAll)) Errors.push_back(Node.GetStart());
		if(Node.IsMissing || !Src.GetChildrenAt(Idx).empty()) continue;
		if(
			Src.Is(Node.Node, Core::Role::OpeningBraceToken) || Src.Is(Node.Node, Core::Role::ClosingBraceToken) ||
			Src.Is(Node.Node, Core::Role::StmtTerminatorToken) ||
			Src.Is(Node.Node, Core::Role::InterpolationOpenToken) && Src.GetView(Node.Node).ends_with('{') ||
			Src.Is(Node.Node, Core::Role::InterpolationCloseToken) && Src.GetView(Node.Node).ends_with('}')
		) Marks.push_back(Node.End - 1);
		if(
			Src.Is(Node.Node, Core::Role::StmtTerminatorToken) &&
			Src.IsError(Src.GetNodeAt(Src.Syntax.Relations->Parents.Records[Idx].Parent).Node)
		) Skipped.push_back(Node.End - 1);
	}
	std::vector<std::pair<size_t, size_t>> Ranges;
	std::string Closers; // 開いて居るブロックの閉じの文字の列
	std::unordered_set<size_t> Unclosed; // 閉じを欠くと分かった波括弧の後の位置
	size_t Synced = 0, Start = 0; // 双方が最後に同じ位置に読んだ，本体の並びの波括弧又は `;` の後（食違の後で，未だ双方が何れも読まなければ `npos`） // CSS のトークンとして最後に読んだ，本体の並びの波括弧又は `;` の後
	bool HasQuote = false, IsLost = false; // `Start` の後に引用符を持つか // 読みを失わせた構文に依る食違の間か
	// 前の食違の為に誤読した構文と，加えた構文の内側の構文を除き，単独でも読めない構文の追加
	const auto AddUnreadable = [&Src, &Ranges, Text](const std::optional<std::pair<size_t, size_t>> &Range) -> bool {
		// 調べる構文の無い事の返戻
		if(!Range || !Ranges.empty() && Range->first < Ranges.back().second) return false;
		const ParsedTree Trial(Src.GetProfile(), "a{" + std::string(Text.substr(Range->first, Range->second - Range->first)) + "}");
		if(!Trial.IsParsed()) throw FormatLimitExceeded("CSS construct reading probe did not complete", GetTrialFailure(Trial).Val);
		const bool HasError = ts_node_has_error(Trial.GetRoot());
		if(HasError) Ranges.push_back(*Range);
		// 構文を加えたかの返戻
		return HasError;
	};
	std::vector<size_t>::const_iterator Mark = Marks.begin();
	std::span<const std::pair<size_t, size_t>>::iterator Tag = Tags.begin();
	for(size_t Pos = 0, Next = 0; Pos < Text.size(); Pos = Next) {
		while(Tag != Tags.end() && Tag->first <= Pos) ++Tag;
		const bool IsTag = Tag != Tags.end() && Tag->first == Pos + 1;
		Next = IsTag ? Tag->second : SkipCssToken(Src, Pos, Unclosed);
		const size_t Read = Mark != Marks.end() && *Mark < Next ? *Mark : std::string_view::npos; // 木がトークンの中に読んだ最初の波括弧又は `;`
		while(Mark != Marks.end() && *Mark < Next) ++Mark;
		// 別の処理系が先に読むタグと，補間の中は照合しない
		if(IsTag || !InterpolationOpen.empty() && Text.substr(Pos).starts_with(InterpolationOpen)) continue;
		const char Char = Text[Pos];
		const bool IsMark = Char == '{' || Char == '}' || Char == ';', IsSame = Read == (IsMark ? Pos : std::string_view::npos);
		if(!IsSame) {
			if(Synced != std::string_view::npos) {
				const std::vector<size_t>::const_iterator Error = std::ranges::lower_bound(Errors, Synced);
				IsLost = Closers.contains('}') && Error != Errors.end() && *Error < (IsMark ? Pos : Read) &&
				AddUnreadable(FindCssConstruct(Src, Synced, *Error));
			}
			if(IsLost && HasQuote && (Char == '}' || Char == ';') && Closers.ends_with('}')) {
				AddUnreadable(FindCssConstruct(Src, Start, Start));
			}
			Synced = std::string_view::npos;
		}
		HasQuote = HasQuote || Char == '"' || Char == '\'';
		StepCssBlock(Char, Closers);
		if(!IsMark || !Closers.empty() && Closers.back() != '}') continue;
		Start = Pos + 1;
		HasQuote = false;
		if(IsSame && !std::ranges::binary_search(Skipped, Pos)) Synced = Start;
	}
	// 読み直す構文の範囲の返戻
	return Ranges;
}

/**
 * 波括弧と `;` を読み誤った構文木の読直関数
 * 後の波括弧と `;` の読みを失わせた構文を，CSS のトークンとして読んだ其の終わり迄１つのブロックコメントへ置き換えて読み直し，後続の構文の読みを取り戻す（整形仕様 5.3，5.4）
 * 本文長 B，ノード数 N，木の深さ H，波括弧の数 C，読直の回数 K と編集・再解析の費用 Q に対し O(K(B + (N + C) log(N + 1) + C H + Q))
 * @param Src 解析用の入力
 * @param Offsets 保護する修復前の位置の格納先
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集又は位置の列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 * @throws FormatLimitExceeded 再解析の期限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairMisreadCssMarks(ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	while(Src.IsParsed() && ts_node_has_error(Src.GetRoot())) {
		Src.RecordNodeRelations();
		std::vector<std::pair<uint32_t, uint32_t>> Ranges; // 置き換える範囲の始まりと終わり
		std::vector<uint32_t> Decls; // 区切を誤って読んだ構文の始まり
		for(const auto &[Start, End] : GetMisreadCssMarks(Src, GetServerTagRanges(Src))) {
			Ranges.emplace_back(static_cast<uint32_t>(Start), static_cast<uint32_t>(End));
			Decls.push_back(Ranges.back().first);
			Offsets.push_back(Src.OffsetInInput(Ranges.back().first));
		}
		// 置き換える構文の無い入力の終了
		if(Ranges.empty()) return;
		MaskCssConstructs(Src, Ranges, Offsets, Decls);
	}
	// 終了
	return;
}

/**
 * 終わりを誤って読んだ構文の読直関数
 * パーサーは，波括弧の値を持つ宣言等を読めないと，値の閉じで外側の本体を終え，後の規則を全て誤読する
 * 閉じを内側へ取り込んだ本体の並びの最初のエラーを含む構文と，後の宣言を取り込んだ宣言を，CSS のトークンとして読んだ其の終わり迄１つのブロックコメントへ置き換えて読み直し，後続の構文の読みを取り戻す（整形仕様 5.3，5.4）
 * 本文長 B，ノード数 N，木の深さ H，波括弧の数 C，読めない構文の数 K と編集・再解析の費用 Q に対し O(K(B + N + C(log(N + 1) + H) + Q))
 * @param Src 解析用の入力
 * @param Offsets 保護する修復前の位置の格納先
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集又は位置の列の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 * @throws FormatLimitExceeded 再解析の期限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairMisreadCssEnds(ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	// 波括弧と `;` を読み誤った木は，本体の対応と宣言の範囲も誤る為，其れ等を読み直してから調べる
	for(
		RepairMisreadCssMarks(Src, Offsets);
		Src.IsParsed() && ts_node_has_error(Src.GetRoot());
		RepairMisreadCssMarks(Src, Offsets)
	) {
		Src.RecordNodeRelations();
		const std::vector<uint32_t> &Matches = MatchBraces(Src);
		std::vector<bool> IsInError(Matches.size()); // エラー領域の内側か
		const std::vector<std::pair<size_t, size_t>> Tags = GetServerTagRanges(Src);
		std::vector<uint32_t> Errors, Bodies; // エラーの始まりと，閉じを取り込んだ本体の開きの後の位置（何れも原文順）
		std::vector<std::pair<uint32_t, uint32_t>> Ranges; // 置き換える範囲の始まりと終わり
		std::vector<uint32_t> Decls; // 其の内の，終わりを誤って読んだ宣言の始まり
		// 終わりを読み直した構文の追加
		const auto AddRange = [&Src, &Offsets, &Ranges](const size_t Start, const size_t End) -> void {
			Ranges.emplace_back(static_cast<uint32_t>(Start), static_cast<uint32_t>(End));
			Offsets.push_back(Src.OffsetInInput(Ranges.back().first));
			// 終了
			return;
		};
		for(uint32_t Idx = 0; Idx < Matches.size(); ++Idx) {
			const ParsedChild &Node = Src.GetNodeAt(Idx);
			const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
			IsInError[Idx] = Parent != std::numeric_limits<uint32_t>::max() && IsInError[Parent] || Src.IsError(Node.Node);
			if(Src.IsError(Node.Node)) Errors.push_back(Node.GetStart());
			if(IsInError[Idx]) continue;
			if(Node.HasError && (!Idx || Src.Is(Node.Node, Core::Role::Block))) {
				for(const auto &[Start, End] : GetMisreadCssDecls(Src, Idx, Tags)) {
					AddRange(Start, End);
					Decls.push_back(Ranges.back().first);
				}
			}
			if(!HasBorrowedCloser(Src, Idx, Matches)) continue;
			const ParsedChild &Opener = Src.GetChildrenAt(Idx).front();
			if(Src.Is(Opener.Node, Core::Role::OpeningBraceToken)) Bodies.push_back(Opener.End);
		}
		// 内側の本体を先に調べ，其の構文だけで読める物を外側の構文ごと置き換えない
		for(const uint32_t Body : Bodies | std::views::reverse) {
			const std::vector<uint32_t>::const_iterator Error = std::ranges::lower_bound(Errors, Body);
			if(Error == Errors.end()) break;
			if(!Ranges.empty() && Ranges.back().first <= *Error && *Error < Ranges.back().second) continue;
			if(const std::optional<std::pair<size_t, size_t>> Range = FindCssConstruct(Src, Body, *Error)) {
				AddRange(Range->first, Range->second);
			}
		}
		// 置き換える構文の無い入力の終了
		if(Ranges.empty()) return;
		std::ranges::sort(Ranges);
		uint32_t Reach = 0; // 直前迄の範囲の終わりの最大
		std::erase_if(
			Ranges,
			[&Reach](const std::pair<uint32_t, uint32_t> &Range) -> bool {
				const uint32_t Before = std::exchange(Reach, std::max(Reach, Range.second));
				// 外側の範囲に含まれる範囲かの返戻
				return Range.first < Before;
			}
		);
		std::ranges::sort(Decls);
		MaskCssConstructs(Src, Ranges, Offsets, Decls);
	}
	// 終了
	return;
}

/**
 * 不正な構文の範囲をブロックコメントへ置き換える関数
 * 置き換えた範囲の内側の位置を保護する位置から除き，解析用の本文から原文へ戻す復元データを残す
 * 範囲の総長 L，範囲の数 K，位置の数 P，宣言の数 D，編集と再解析の費用 Q に対し O(L + P log(K + 1) + K log(D + 1) + Q)
 * @param Src 解析用の入力
 * @param Ranges 重ならない範囲の始まりと終わり（原文順）
 * @param Offsets 保護する修復前の位置の格納先
 * @param Decls 終わりを誤って読んだ宣言の始まり（原文順）
 * @throws std::bad_alloc 編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集の要素数上限を超える場合
 * @throws std::out_of_range 範囲が本文の外に在る場合
 * @throws FormatLimitExceeded 再解析の期限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::MaskCssConstructs(
	ParsedTree &Src,
	const std::span<const std::pair<uint32_t, uint32_t>> Ranges,
	std::vector<uint32_t> &Offsets,
	const std::span<const uint32_t> Decls
) {
	// 置き換える構文の無い入力の終了
	if(Ranges.empty()) return;
	const std::string Mask = std::string(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) +
	std::string(Core::CommentRepository::GetCloserOf(CommentNotation::Block));
	std::vector<TextEdit> Edits;
	std::vector<std::string> Originals; // 置き換えた範囲の解析用の本文
	std::vector<std::pair<uint32_t, uint32_t>> Masked; // 置き換えた範囲の修復前の始まりと終わり
	for(const auto &[Start, End] : Ranges) {
		Masked.emplace_back(Src.OffsetInInput(Start), Src.OffsetInInput(End));
		Originals.emplace_back(Src.GetCodeText().substr(Start, End - Start));
		TextEdit::Push(Start, End, Mask, Edits);
	}
	// 置き換えた範囲の内側に始まる斜線は，其の範囲の保護本文に含める
	std::erase_if(
		Offsets,
		[&Masked](const uint32_t Offset) -> bool {
			const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After = std::upper_bound(
				Masked.begin(),
				Masked.end(),
				Offset,
				[](const uint32_t Pos, const std::pair<uint32_t, uint32_t> &Range) -> bool {
					// 範囲の始まりとの比較の返戻
					return Pos < Range.first;
				}
			);
			// 直前の範囲の内側に始まるかの返戻
			return After != Masked.begin() && std::prev(After)->first < Offset && Offset < std::prev(After)->second;
		}
	);
	// 本文と構文木の世代及び修復前への座標マッピングを同じ編集で更新
	TextEdit::Apply(Src, Edits);
	// 置き換えたコメントを解析用の本文から原文へ戻す復元データ
	std::vector<LexemeRestoration> Added;
	size_t Idx = 0;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) {
		Added.push_back({Edit.NewStart, Edit.NewEnd, std::move(Originals[Idx]), false});
		Added.back().HasMisreadEnd = std::ranges::binary_search(Decls, Ranges[Idx++].first);
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 宣言の未知の接頭部と列挙内容の保護境界の確定関数
 * 行を跨いで吸収した宣言と型名の実引数を解析用に分離し，未知の本文は原文で保護する
 * ノード数 N，コメントの総数 C，対象の間隙長 B，編集と再解析の費用 Q に対し O(N log(C + 1) + B + Q)
 * @param Src 解析済の入力
 * @param Offsets 保護する本文の修復前の開始位置の格納先
 * @throws std::bad_alloc 走査又は編集のメモリーを確保出来ない場合
 * @throws std::length_error 編集又は本文の要素数上限を超える場合
 * @throws std::out_of_range ノードの番号が表の範囲外の場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::runtime_error パーサーの初期化に失敗した場合
 */
void ParseAdapter::RepairDeclarationBoundaries(ParsedTree &Src, std::vector<uint32_t> &Offsets) {
	// 前処理の無い文法の返戻
	if(!Src.GetReading().HasPreprocMacros) return;
	Src.RecordNodeRelations();
	std::vector<TextEdit> Edits;
	const GrammarProfile &Profile = Src.GetProfile();
	std::span<const uint32_t> Matches;
	std::vector<bool> HasUncertainBody;
	if(ts_node_has_error(Src.GetRoot())) {
		Matches = MatchBraces(Src);
		HasUncertainBody.resize(Matches.size());
	}
	for(uint32_t Idx = 1; Idx < Src.Syntax.Relations->Parents.Records.size(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
		const TSNode ParentNode = Src.GetNodeAt(Parent).Node;
		// 本体の閉じが内部へ取り込まれた範囲を，終端の補完で別の所属へ読み替えない
		if(!HasUncertainBody.empty()) {
			HasUncertainBody[Idx] = HasUncertainBody[Parent] || HasBorrowedCloser(Src, Idx, Matches);
			if(HasUncertainBody[Idx]) continue;
		}
		// 列挙の中の前処理の呼出と，文の本体を仮引数の並びに置く宣言子（言語の文法に無く，実引数を宣言子と誤読した構造）は，其の親を含む外側の構文単位を保護する（整形仕様 5.3）
		if(
			Src.Is(Node.Node, Core::Role::PreprocCall) && Src.Is(ParentNode, Core::Role::EnumeratorSeq) ||
			Src.Is(Node.Node, Core::Role::CompoundBody) && Src.Is(ParentNode, Core::Role::DeclaratorParams)
		) {
			Offsets.push_back(Src.OffsetInInput(Src.GetStart(ParentNode)));
			continue;
		}
		// 行末の終端の解析用の補完と原文の保護（型と宣言子の何方かを欠く宣言は，名前だけの未知の行とする）
		if(
			Node.IsMissing && Node.Symbol == Profile.GetTokenSymbol(";") && (
				Src.Is(ParentNode, Core::Role::ExprStmt) || Src.Is(ParentNode, Core::Role::Decl) && (
					ts_node_is_null(Src.GetFieldChild(ParentNode, Core::ChildRole::Type)) ||
					ts_node_is_null(Src.GetFieldChild(ParentNode, Core::ChildRole::Declarator))
				)
			)
		) {
			uint32_t End = Node.End;
			while(End < Src.size() && (Src.GetCodeText()[End] == ' ' || Src.GetCodeText()[End] == '\t')) ++End;
			if(End == Src.size() || Src.GetCodeText()[End] == '\n' || Src.GetCodeText()[End] == '\r') {
				// 補う終端は最後のコードの直後へ置き，同じ行のコメントの本文へ入れない
				uint32_t At = Node.End;
				for(const ParsedChild &Part : Src.GetChildrenAt(Parent) | std::views::reverse) {
					if(Part.IsMissing || Src.Is(Part.Node, Core::Role::Comment)) continue;
					At = Part.End;
					break;
				}
				Offsets.push_back(Src.OffsetInInput(Src.GetStart(ParentNode)));
				TextEdit::Push(At, At, ";", Edits);
			}
			continue;
		}
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		// 型名の実引数を関数の宣言子へ誤読した定義の保護
		if(
			Src.Is(Node.Node, Core::Role::FunctionDef) && Children.size() > 2 && Src.Is(Children.front().Node, Core::Role::ClassLike) &&
			Src.Is(Children[1].Node, Core::Role::ParenthesizedDeclarator)
		) {
			Offsets.push_back(Src.OffsetInInput(Node.GetStart()));
			TextEdit::Push(Children[1].GetStart(), Children[1].End, "", Edits);
			continue;
		}
		if(
			Parent && !Src.Is(ParentNode, Core::Role::DeclSeq) || Children.size() < 2 ||
			!(Src.Is(Children.front().Node, Core::Role::TypeName) || Src.Is(Children.front().Node, Core::Role::MacroTypeSpec))
		) continue;
		// 名前の行と後続の宣言の間のコメントは，宣言の部品の並びに数えない
		size_t After = 1;
		while(After < Children.size() && Src.Is(Children[After].Node, Core::Role::Comment)) ++After;
		if(After == Children.size()) continue;
		const ParsedChild &Name = Children.front(), &Next = Children[After];
		if(!Src.FindLineBreak(Name.End, Next.GetStart())) continue;
		// 未知の行とラベルに吸われた宣言の分離
		if(
			After + 1 < Children.size() && Children[After + 1].HasError && Src.Is(Children[After + 1].Node, Core::Role::SizedDeclarator)
		) {
			const std::span<const ParsedChild> BitfieldParts = Src.GetChildrenAt(Children[After + 1].Relation);
			if(BitfieldParts.size() > 1 && Src.IsError(BitfieldParts[1].Node)) {
				const std::string_view Type = Src.GetView(BitfieldParts[1].Node);
				if(GrammarProfile::IsBuiltinCastType(Type)) {
					Offsets.push_back(Src.OffsetInInput(Node.GetStart()));
					TextEdit::Push(BitfieldParts.front().GetStart(), BitfieldParts.front().End, ";", Edits);
					continue;
				}
			}
		}
		const std::string_view Text = Src.GetView(Next.Node);
		// 組込型の語は名前に為らない為，エラーと読まれても宣言子の名前と読まれても後続の宣言の始まりとする
		if(!Profile.IsAccessWord(Text) && !GrammarProfile::IsBuiltinCastType(Text)) continue;
		Offsets.push_back(Src.OffsetInInput(Node.GetStart()));
		TextEdit::Push(Name.End, Name.End, ";", Edits);
	}
	// 境界を補わない入力の終了
	if(Edits.empty()) return;
	TextEdit::Apply(Src, Edits);
	// 補った終端は，保護する行の外の兄弟とも読まれる為，出力に書かない
	std::vector<LexemeRestoration> Added;
	for(const AppliedEdit &Edit : Src.EditBatches.back()) if(Edit.Start == Edit.End) {
		Added.push_back({Edit.NewStart, Edit.NewEnd, {}});
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * コメントの開きを演算子と読んだ位置の収集関数
 * コメントの開きはトークンの途中でもコメントを始め，利用者定義の演算子に含まれ得ない為，其の様に読んだ演算子はパーサーの読違として保護工程へ渡す（整形仕様 5.3，5.4）
 * 字句解析の規則で求めたコメント・文字列のリテラルの範囲と，木のコメント・文字列のリテラルの範囲を突き合わせ，対応しない範囲（何方か一方だけが其の範囲のコメント又は文字列と読む物）も，後続の兄弟へ及び得る範囲として同じく保護工程へ渡す
 * 行毎のディレクティブ・正規表現のリテラルの中に収まり，木が分けて読まない字句解析の範囲は，突合せから除く
 * 其のトークンの範囲が字句解析のコメント・文字列の中で始まる時は，同じく対応しない範囲とする（終わりを跨ぐ字句解析の範囲は除かれずに不一致と為る）
 * 本文長 N，ノード数 V，演算子の本文の総長 L，コメント・文字列とトークンの数 K に対し O(N + V + L + K log(K + 1))
 * @param Src 修復を終えた解析用の本文
 * @param Offsets 修復前の入力の位置の格納先
 * @param Spans 後続の兄弟へ及び得る修復前の入力の範囲の格納先
 * @throws std::bad_alloc 位置の列を確保出来ない場合
 * @throws std::length_error 列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::CollectCommentOperators(
	const ParsedTree &Src,
	std::vector<uint32_t> &Offsets,
	std::vector<UnreadableSpan> &Spans
) {
	// 範囲の開始・終了と，コメントか（偽なら文字列のリテラル）
	using Lexeme = std::tuple<uint32_t, uint32_t, bool>;
	const auto &[Comments, Strings] = CollectSwiftLexemes(Src);
	std::vector<Lexeme> Lexed, Parsed;
	Lexed.reserve(Comments.size() + Strings.size());
	for(const auto &[Start, End] : Comments) Lexed.emplace_back(Start, End, true);
	for(const auto &[Start, End] : Strings) Lexed.emplace_back(Start, End, false);
	// 木が中を分けない部分を持つ行毎のディレクティブの範囲（先行順の走査の為原文順）
	std::vector<std::pair<uint32_t, uint32_t>> Tokens;
	// 木の１度の走査で，本文にコメントの開きを含む演算子を集め，木のコメント・文字列のリテラルとトークンの範囲を控える
	const auto Collect = [&Src, &Offsets, &Parsed, &Tokens](const TSNode Node) -> bool {
		if(Src.Is(Node, Core::Role::HardLineDirective)) Tokens.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
		if(Src.Is(Node, Core::Role::Comment)) Parsed.emplace_back(Src.GetStart(Node), Src.GetEnd(Node), true);
		else if(Src.Is(Node, Core::Role::OpaqueLiteral) || Src.Is(Node, Core::Role::RegexLiteralNode)) {
			Parsed.emplace_back(Src.GetStart(Node), Src.GetEnd(Node), false);
		} else if(Src.Is(Node, Core::Role::UserDefinedOperator)) {
			const std::string_view Text = Src.GetView(Node);
			for(const CommentNotation Kind : {CommentNotation::Block, CommentNotation::SlashLine}) {
				if(
					!Src.GetRules().Notation.IsAvailable(Kind) || Text.find(Core::CommentRepository::GetOpenerOf(Kind)) == std::string_view::npos
				) continue;
				Offsets.push_back(Src.OffsetInInput(Src.GetStart(Node)));
				break;
			}
		}
		// 子の走査を続ける事の返戻
		return true;
	};
	const TSNode Root = Src.GetRoot();
	Collect(Root);
	WalkRecordedChildren(Src, Root, Collect);
	std::ranges::sort(Lexed);
	std::ranges::sort(Parsed);
	std::vector<Lexeme> Mismatched, Compared;
	// 字句解析の範囲の開始迄の終わりの最大値（トークンの開始が字句解析の範囲の中かの判定）
	std::vector<std::pair<uint32_t, uint32_t>> MaxEnds;
	MaxEnds.reserve(Lexed.size());
	for(const auto &[Start, End, IsComment] : Lexed) {
		MaxEnds.emplace_back(Start, std::max(MaxEnds.empty() ? 0 : MaxEnds.back().second, End));
	}
	for(size_t Next = 0; const auto &[Start, End] : Tokens) {
		while(Next < MaxEnds.size() && MaxEnds[Next].first < Start) ++Next;
		if(Next && MaxEnds[Next - 1].second > Start) Mismatched.emplace_back(Start, End, false);
	}
	// トークンの中に収まり，木が分けて読まない字句解析の範囲の除外
	Compared.reserve(Lexed.size());
	for(size_t Next = 0; const Lexeme &Range : Lexed) {
		const auto &[Start, End, IsComment] = Range;
		while(Next < Tokens.size() && Tokens[Next].second <= Start) ++Next;
		if(
			Next < Tokens.size() && Tokens[Next].first <= Start && End <= Tokens[Next].second && !std::ranges::binary_search(Parsed, Range)
		) continue;
		Compared.push_back(Range);
	}
	// 字句解析と木の何方か一方だけに在る範囲の，後続の兄弟へ及び得る範囲としての保護
	std::ranges::set_symmetric_difference(Compared, Parsed, std::back_inserter(Mismatched));
	for(const auto &[Start, End, IsComment] : Mismatched) {
		Offsets.push_back(Src.OffsetInInput(Start));
		Spans.push_back({Src.OffsetInInput(Start), Src.OffsetInInput(End), false});
	}
	// 終了
	return;
}

/**
 * 引用で囲むリテラルの閉じの探索関数（整形仕様 5.4）
 * 開きの後の長さ B に対し O(B)（行を跨げないリテラルは行の残りだけ）
 * @param Text 開きを持つ本文
 * @param Start 開きの位置
 * @param Literal 開きの読取規則
 * @return 閉じの位置又は閉じない時の内容の終わり（行を跨げなければ行の終わり，跨げれば本文の終わり）と，閉じるか
 */
std::pair<uint32_t, bool> ParseAdapter::FindLiteralEnd(
	const std::string_view Text,
	const uint32_t Start,
	const LiteralReading &Literal
) {
	for(size_t Pos = Start + Literal.Open.size(); Pos < Text.size(); ++Pos) {
		// 行の中で閉じない事の返戻
		if(Text[Pos] == '\n' && !Literal.CanCrossLine) return {static_cast<uint32_t>(Pos), false};
		if(!Literal.Escape.empty() && Text[Pos] == Literal.Escape.front()) ++Pos;
		// エスケープされて居ない閉じの返戻
		else if(Text.substr(Pos).starts_with(Literal.Close)) return {static_cast<uint32_t>(Pos), true};
	}
	// 本文の終わり迄閉じない事の返戻
	return {static_cast<uint32_t>(Text.size()), false};
}

/**
 * 後の行の構文を失わせた，行を跨げないリテラルの収集関数（整形仕様 5.4）
 * 閉じないリテラルの内容は行の終わり迄だが，パーサーの回復は後の行のトークンを同じエラーへ取り込む為，開きより前に開いた波括弧の閉じを取り込むと，外側の構文の境界を失う
 * 閉じるリテラルは，回復が開きを記号として読み飛ばすと，閉じを次のリテラルの開きと読んで行の残りを内容へ取り込む為，文の終わりを失う
 * ラベルの記号と同じ綴りの開きと，接頭辞で読みが変わる開きは，リテラルの範囲が定まらない為に含めない
 * エラーを含む部分木のノード数 N，行の長さの和 B，読取規則の数 K に対し O(N + B + QK)（引用の開きの数 Q）
 * @param Src 解析結果
 * @param HasClosing 閉じるリテラルを集めるか（偽なら閉じないリテラル）
 * @return 開きから，閉じ又は行の終わり迄の範囲
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::CollectMisreadLiterals(const ParsedTree &Src, const bool HasClosing) {
	struct OpenLine {
		uint32_t Start; // 開きの位置
		uint32_t End; // 行の終わり
		uint32_t ErrorEnd; // 開きを直接持つエラーの終わり
		int Depth; // 開きの位置の波括弧のネストの深さ
	};
	struct SkippedLiteral {
		uint32_t Start; // 開きの位置
		uint32_t Body; // 内容の始まり
		uint32_t End; // 閉じの後の位置
	};
	const ReadingRules &Reading = Src.GetReading();
	const std::string_view Code = Src.GetCodeText();
	std::vector<std::pair<uint32_t, uint32_t>> Literals;
	std::vector<OpenLine> Opens; // 外側の波括弧の閉じを待つ行（原文順で，深さの昇順）
	std::optional<SkippedLiteral> Skipped; // 開きをエラーの直接の子に持つ，直前の閉じるリテラル
	uint32_t ReadEnd = 0; // 読み終えたリテラルの終わり
	int Depth = 0; // エラーを含む部分木の波括弧のネストの深さ
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			const uint32_t Start = Src.GetStart(Node);
			if(Skipped) {
				const bool IsContent = Src.Is(Node, Core::Role::LiteralContent) || Src.Is(Node, Core::Role::InterpolationOpenToken);
				// 開きに続けて内容を読んだリテラルは，開きを正しく読めて居る
				if(IsContent && Start == Skipped->Body) Skipped.reset();
				else if(
					IsContent && Start == Skipped->End ||
					Src.Is(Node, Core::Role::StrLikeAll) && Start < Skipped->End && Src.GetEnd(Node) > Skipped->End
				) {
					Literals.emplace_back(Skipped->Start, Skipped->End);
					Skipped.reset();
					// 同じ行の後の引用は対がずれて居る為，換えた本文の読みで調べる
					ReadEnd = static_cast<uint32_t>(std::min(Code.find('\n', Start), Code.size()));
				}
			}
			// エラーを含む構文の内側だけの走査の返戻（健全な構文の波括弧は対を成す）
			if(ts_node_child_count(Node)) return ts_node_has_error(Node);
			// 補ったトークンと，リテラルの内容のトークンの返戻
			if(ts_node_is_missing(Node) || Start < ReadEnd) return false;
			while(!Opens.empty() && Opens.back().ErrorEnd <= Start) Opens.pop_back();
			if(Src.Is(Node, Core::Role::OpeningBraceTail)) ++Depth;
			else if(Src.Is(Node, Core::Role::ClosingBraceToken)) {
				for(--Depth; !Opens.empty() && Opens.back().Depth > Depth; Opens.pop_back()) {
					Literals.emplace_back(Opens.back().Start, Opens.back().End);
				}
			} else if(Src.Is(Node, Core::Role::QuoteToken)) {
				// 其の位置で始まる最長の開きの読取規則
				const std::vector<LiteralReading>::const_iterator Literal = std::ranges::find_if(
					Reading.Literals,
					[Code, Start](const LiteralReading &Candidate) -> bool {
						// 同じ綴りの開きかの返戻
						return Code.substr(Start).starts_with(Candidate.Open);
					}
				);
				if(
					Literal == Reading.Literals.end() || Literal->Delimiter != LiteralDelimiter::Fixed || Literal->CanCrossLine ||
					Literal->Open == Reading.LabelPrefix || std::ranges::any_of(
						Reading.StrPrefixes,
						[Code, Start](const std::string_view Prefix) -> bool {
							// 開きの直前の接頭辞の有無の返戻
							return Code.substr(0, Start).ends_with(Prefix);
						}
					)
				// リテラルの範囲の定まらない開きの返戻
				) return false;
				const auto [End, IsClosed] = FindLiteralEnd(Code, Start, *Literal);
				ReadEnd = IsClosed ? End + static_cast<uint32_t>(Literal->Close.size()) : End;
				Skipped.reset();
				const TSNode Parent = Ancestors.back();
				// 集める種類でない，又はエラーの直接の子でない開きの返戻
				if(IsClosed != HasClosing || !Src.IsError(Parent)) return false;
				const uint32_t Body = Start + static_cast<uint32_t>(Literal->Open.size());
				if(IsClosed) Skipped.emplace(Start, Body, ReadEnd);
				// 同じ長さの閉じたリテラルを置ける開きの追加
				else if(End > Body) Opens.push_back({Start, End, Src.GetEnd(Parent), Depth});
			}
			// トークンの内側へ降りない事の返戻
			return false;
		}
	);
	std::ranges::sort(Literals);
	// 原文順の範囲の返戻
	return Literals;
}

/**
 * 呼出の範囲を失わせた，文字列化・連結する呼出の実引数の修復関数（整形仕様 5.2, 5.4, 5.6）
 * 前処理は構文を見ずに対の閉括弧迄を実引数として読む為，対の閉括弧迄を１つの構文と読んで居ないか，直下のエラーの範囲を限らない呼出の中の構文の端と，呼出の中の対の無い括弧は，構文の境界でない
 * 其の呼出の実引数を同じ長さの値へ換えて呼出の範囲を先に確定し，後の構文を読み直して，換えた範囲だけを保護工程へ渡す
 * 値は数値とし，数値を読めない位置だけは名前とする
 * 区切も文字列化される可変長の実引数で区切を読めない時は，区切の前後の空白の有無も値に為る為，間の区切と併せて１つの値へ換える
 * 文字列化だけされる実引数でなければ，中の括弧が呼出の外の括弧と対を成し得る為，其れだけで対を成す時に限り換える
 * 換えた範囲をエラーの直下でない１つの構文と読めない呼出は，範囲が木に現れない為，元の読みを保つ
 * 指示と閉じの無い引用領域は，行の中の位置が読みを決める為，前後の改行の有無を保つ範囲として記録する
 * ノード数 N，本文長 B，呼出の解析費用の和 Q，１回の解析の費用 P，換える実引数の数 K，木の深さ D に対し O(N log N + B + Q + (K + 1)(P + KD))（エラーの無い入力は O(1)）
 * @param Input 読取済の入力（換えた範囲を，トークンの復元と保護する位置として記録する）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するテキスト又はノードが範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairObservedCalls(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	// エラーの無い入力の終了
	if(!ts_node_has_error(Src.GetRoot())) return;
	Src.RecordNodeRelations();
	constexpr uint32_t NoNode = std::numeric_limits<uint32_t>::max();
	// 値へ換える単位の実引数
	struct ArgRange {
		uint32_t Start; // 開括弧又は前の区切の終わり
		uint32_t End; // 後の区切又は閉括弧の始まり
		uint8_t Uses; // 観測のビット
	};
	constexpr uint8_t Stringized = static_cast<uint8_t>(ParsedTree::MacroUse::Stringized);
	constexpr uint8_t Joined = static_cast<uint8_t>(ParsedTree::MacroUse::Comma);
	constexpr uint8_t Outward =
	static_cast<uint8_t>(ParsedTree::MacroUse::Pasted) | static_cast<uint8_t>(ParsedTree::MacroUse::Result);
	const std::vector<ParsedTree::NodeRelation> &Records = Src.Syntax.Relations->Parents.Records;
	const std::string_view Code = Src.GetCodeText();
	// 本文でのトークンの始まりの取得関数
	const auto GetTokenStart = [Code](const ParsedTree::MacroToken &Token) -> uint32_t {
		// 本文の始まりからの長さの返戻
		return static_cast<uint32_t>(Token.Text.data() - Code.data());
	};
	// 本文でのトークンの終わりの取得関数
	const auto GetTokenEnd = [Code](const ParsedTree::MacroToken &Token) -> uint32_t {
		// 本文の始まりからの長さの返戻
		return static_cast<uint32_t>(Token.Text.data() - Code.data() + Token.Text.size());
	};
	// 中の括弧が其れだけで対を成すか
	const auto IsPaired = [](const std::span<const ParsedTree::MacroToken> Tokens) -> bool {
		std::string Closers; // 閉じを待つ括弧
		for(const ParsedTree::MacroToken &Token : Tokens) {
			// 開きの無い閉じを持つ事の返戻
			if(const char Char = Token.Text.front(); !Token.IsOpaque && !StepCssBlock(Char, Closers) && IsCloseBracketChar(Char)) {
				return false;
			}
		}
		// 閉じの無い開きを持たないかの返戻
		return Closers.empty();
	};
	// 範囲の中で始まる前処理の指示の論理行を持つか
	const auto HasDirectiveLine = [&Input, &Src](const uint32_t Start, const uint32_t Last) -> bool {
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Line = std::ranges::lower_bound(
			std::as_const(Input.DirectiveLines),
			Src.OffsetInInput(Start),
			{},
			&std::pair<uint32_t, uint32_t>::first
		);
		// 範囲の始まり以後の最初の論理行が，範囲の中で始まるかの返戻
		return Line != Input.DirectiveLines.end() && Line->first <= Src.OffsetInInput(Last);
	};
	// 行の中の位置が読みを決める綴り（行頭に置けば指示を始める `#`，行の終わりで終わる閉じの無い引用領域）を持つか
	const auto IsLineBound = [](const std::span<const ParsedTree::MacroToken> Tokens) -> bool {
		// トークンの無い範囲の返戻
		if(Tokens.empty()) return false;
		// `#` で始まるか，閉じの無い引用領域を持つかの返戻
		return Tokens.front().Text.front() == '#' || std::ranges::any_of(Tokens, &ParsedTree::MacroToken::IsUnclosed);
	};
	std::vector<TextEdit> Edits; // 解析用の値へ換える実引数（原文順）
	std::unordered_set<uint32_t> LineBound; // 行の中の位置が読みを決める実引数の始まり
	uint32_t Name = NoNode, ReadEnd = 0; // 直前のトークンの記録番号と，実引数を換える呼出の終わり
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Token = Src.GetNodeAt(Idx);
		const uint32_t Start = Token.GetStart();
		if(!Src.GetChildrenAt(Idx).empty() || Start == Token.End || Start < ReadEnd || Src.Is(Token.Node, Core::Role::Comment)) {
			continue;
		}
		uint32_t Owner = std::exchange(Name, Idx);
		if(Owner == NoNode || !Src.Is(Token.Node, Core::Role::OpeningParenToken)) continue;
		const uint32_t NameEnd = Src.GetNodeAt(Owner).End;
		// 定義の見出の名前と，前の行のディレクティブの中の名前は，実引数列を伴わない
		while(Owner != NoNode && Src.GetNodeAt(Owner).End <= Start && !Src.Is(Src.GetNodeAt(Owner).Node, Core::Role::Preproc)) {
			Owner = Records[Owner].Parent;
		}
		if(Owner != NoNode && Src.Is(Src.GetNodeAt(Owner).Node, Core::Role::Preproc)) continue;
		const ParsedTree::MacroCall *const Call = Src.GetMacroCall(Start, NameEnd, TSNode{});
		if(!Call) continue;
		const uint32_t Host = Records[Idx].Parent;
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Host);
		// エラーの中へ取り込まれずに，区切か閉じとして読めたかの判定
		const auto HasToken = [&Src, Parts](const uint32_t Pos, const Core::Role Role) -> bool {
			const std::span<const ParsedChild>::iterator Part = std::ranges::upper_bound(Parts, Pos, {}, &ParsedChild::End);
			// 区切又は閉じのトークンの有無の返戻
			return Part != Parts.end() && Part->GetStart() == Pos && Src.Is(Part->Node, Role);
		};
		const bool IsClosed = HasToken(Call->Close, Core::Role::ClosingParenToken);
		// 対の閉括弧迄をエラーの無い１つの構文と読んだ呼出の読飛し
		if(IsClosed && !ts_node_has_error(Src.GetNodeAt(Host).Node)) continue;
		std::vector<ArgRange> Ranges;
		for(size_t Argument = 0; Argument < Call->Args.size(); ++Argument) {
			const uint32_t End = Argument < Call->Commas.size() ? Call->Commas[Argument] : Call->Close;
			if(
				Argument && Call->Args[Argument] & Joined &&
				(!IsClosed || !Call->IsPaired || !HasToken(Call->Commas[Argument - 1], Core::Role::SeparatorToken))
			) {
				// 区切も文字列化される実引数の，前の実引数への併合
				Ranges.back().End = End;
				Ranges.back().Uses |= Call->Args[Argument];
			} else Ranges.push_back({Argument ? Call->Commas[Argument - 1] + 1 : Token.End, End, Call->Args[Argument]});
		}
		const bool HasDirectives = HasDirectiveLine(Token.End, Call->Close);
		// 直下のエラーだけでは，呼出の範囲の境界が確定しないか
		const auto IsMisread = [&] -> bool {
			// エラーの外に在る物を含む，中の対の無い括弧又は指示の論理行の有無の返戻
			if(!Call->IsPaired || HasDirectives) return true;
			for(const ParsedChild &Part : Parts) if(Src.IsError(Part.Node) && Part.GetStart() >= Token.End && Part.End <= Call->Close) {
				const std::vector<ParsedTree::MacroToken> Tokens =
				Src.TokenizeMacroBody(Code.substr(Part.GetStart(), Part.End - Part.GetStart()));
				// 対の無い括弧か，行の中の位置が読みを決める綴りを持つ事の返戻
				if(!IsPaired(Tokens) || IsLineBound(Tokens)) return true;
				// 実引数の区切を除き，直下のエラーに含まれるトークンを文字列化する範囲全体の保護
				for(const ParsedTree::MacroToken &Item : Tokens) {
					const uint32_t Pos = GetTokenStart(Item);
					const std::vector<ArgRange>::const_iterator Range = std::ranges::upper_bound(Ranges, Pos, {}, &ArgRange::End);
					// 文字列化する実引数の一部を読めない事の返戻
					if(Range != Ranges.end() && Range->Start <= Pos && Range->Uses & Stringized && !std::ranges::binary_search(Call->Commas, Pos)) {
						return true;
					}
				}
			}
			// 直下のエラーの範囲を限れる事の返戻
			return false;
		};
		// 直下のエラーの範囲を限った呼出の読飛し
		if(IsClosed && !IsMisread()) continue;
		for(const ArgRange &Range : Ranges) {
			const std::vector<ParsedTree::MacroToken> Tokens = Src.TokenizeMacroBody(Code.substr(Range.Start, Range.End - Range.Start));
			if(Tokens.empty() || !IsPaired(Tokens) && (!(Range.Uses & Stringized) || Range.Uses & Outward)) continue;
			// 前後のコメントは，換えた後も構文木のコメントとして読む
			const uint32_t First = GetTokenStart(Tokens.front()), End = GetTokenEnd(Tokens.back());
			if(IsLineBound(Tokens) || HasDirectives && HasDirectiveLine(First, GetTokenStart(Tokens.back()))) LineBound.insert(First);
			TextEdit::Push(First, End, std::string(End - First, '1'), Edits);
		}
		ReadEnd = Call->Close;
	}
	std::optional<ParsedTree> Trial;
	// 換えた範囲を，エラーの直下でない１つの健全な構文と読めないか
	const auto IsUnread = [&Trial](const TextEdit &Edit) -> bool {
		const TSNode Node = ts_node_descendant_for_byte_range(Trial->GetRoot(), Edit.StartPos, Edit.EndPos);
		// 範囲と一致する健全な構文と読めないか，呼出がエラーの儘の実引数かの返戻
		return Trial->GetStart(Node) != Edit.StartPos || Trial->GetEnd(Node) != Edit.EndPos || ts_node_has_error(Node) ||
		Trial->IsError(Trial->GetParentOf(Node));
	};
	for(bool IsNamed = false; !Edits.empty();) {
		std::string Text(Code);
		for(const TextEdit &Edit : Edits) Text.replace(Edit.StartPos, Edit.NewText.size(), Edit.NewText);
		Trial.emplace(Src.GetProfile(), std::move(Text));
		if(!Trial->IsParsed()) throw FormatLimitExceeded("observed call reading probe did not complete", GetTrialFailure(*Trial).Val);
		if(std::ranges::none_of(Edits, IsUnread)) break;
		if(std::exchange(IsNamed, true)) std::erase_if(Edits, IsUnread);
		else for(TextEdit &Edit : Edits) if(IsUnread(Edit)) Edit.NewText.assign(Edit.NewText.size(), 'a');
	}
	// 換える実引数の無い入力の終了
	if(Edits.empty()) return;
	std::vector<LexemeRestoration> Added;
	for(const TextEdit &Edit : Edits) {
		Added.push_back({Edit.StartPos, Edit.EndPos, std::string(Input.GetProtectedText(Src, Edit.StartPos, Edit.EndPos)), false});
		Added.back().IsLineBound = LineBound.contains(Edit.StartPos);
		Input.UnreadableOffsets.push_back(Src.OffsetInInput(Edit.StartPos));
	}
	AdoptTrial(Src, *Trial, std::move(Edits), std::move(Added));
	// 終了
	return;
}

/**
 * 後の行の構文を失わせた，行を跨げないリテラルの修復関数（整形仕様 5.2，5.4）
 * 閉じないリテラルは同じ長さの閉じたリテラルへ，閉じるリテラルは引用符に依らず読める同じ長さの数値へ換え，該当する物が無く為る迄読み直す
 * 閉じないリテラルの内容は行の終わりで終わる為，換えたリテラルで始まる式の文が後の行へ及べば，其のリテラルを文末の区切で終え，後の行の文を分ける
 * 換えた範囲を１つの構文と読めない入力は，元の読みを保つ
 * 換えるリテラルの世代の数 G，１回の解析と走査の費用 P，換えるリテラルの数 L，木の深さ D に対し O((G + 1)(P + LD))（エラーの無い入力は O(1)）
 * @param Input 読取済の入力（換えた範囲を，閉じないリテラル又は保護する位置として記録する）
 * @param HasClosing 閉じるリテラルを直すか（偽なら閉じないリテラル）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairMisreadLiterals(ParseInput &Input, const bool HasClosing) {
	ParsedTree &Src = *Input.Src;
	// エラーの無い入力の終了
	if(!ts_node_has_error(Src.GetRoot())) return;
	std::vector<TextEdit> Edits; // 解析用の値へ換えるリテラル
	std::string Text(Src.GetCodeText());
	std::optional<ParsedTree> Trial;
	// 換えた範囲を，各々１つの健全な構文と読むか
	const auto CanReadEdits = [](const ParsedTree &Read, const std::vector<TextEdit> &Literals) -> bool {
		// 全ての範囲と一致する健全な構文の有無の返戻
		return std::ranges::all_of(
			Literals,
			[&Read](const TextEdit &Edit) -> bool {
				const TSNode Node = ts_node_descendant_for_byte_range(Read.GetRoot(), Edit.StartPos, Edit.EndPos);
				// 範囲と一致する健全な構文かの返戻
				return Read.GetStart(Node) == Edit.StartPos && Read.GetEnd(Node) == Edit.EndPos && !ts_node_has_error(Node);
			}
		);
	};
	// 本文の試行の解析
	const auto Parse = [&Src, &Text] -> ParsedTree {
		ParsedTree Read(Src.GetProfile(), Text);
		if(!Read.IsParsed()) throw FormatLimitExceeded("misread literal reading probe did not complete", GetTrialFailure(Read).Val);
		// 解析を終えた試行の返戻
		return Read;
	};
	while(true) {
		const ParsedTree &Read = Trial ? *Trial : Src;
		// 換えた範囲を１つの構文と読めない入力の終了
		if(!CanReadEdits(Read, Edits)) return;
		const std::vector<std::pair<uint32_t, uint32_t>> Literals = CollectMisreadLiterals(Read, HasClosing);
		if(Literals.empty()) break;
		for(const auto &[Start, End] : Literals) {
			TextEdit::Push(Start, End, HasClosing ? std::string(End - Start, '1') : "\"" + std::string(End - Start - 2, 'a') + "\"", Edits);
			Text.replace(Start, End - Start, Edits.back().NewText);
		}
		Trial = Parse();
	}
	// 換えるリテラルの無い入力の終了
	if(Edits.empty()) return;
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	std::vector<TextEdit> Ended(Edits);
	bool HasEnded = false;
	// 後の行へ及ぶ式の文を始める閉じないリテラルの，文末の区切で終わるリテラルへの置換
	if(!HasClosing && !Terminator.empty()) {
		for(TextEdit &Edit : Ended) {
			TSNode Stmt = ts_node_descendant_for_byte_range(Trial->GetRoot(), Edit.StartPos, Edit.EndPos);
			while(!ts_node_is_null(Stmt) && Trial->GetStart(Stmt) == Edit.StartPos && !Trial->Is(Stmt, Core::Role::ExprStmt)) {
				Stmt = Trial->GetParentOf(Stmt);
			}
			if(
				ts_node_is_null(Stmt) || Trial->GetStart(Stmt) != Edit.StartPos || Trial->GetEnd(Stmt) <= Edit.EndPos ||
				Edit.NewText.size() < Terminator.size() + 2
			) continue;
			Edit.NewText = "\"" + std::string(Edit.NewText.size() - Terminator.size() - 2, 'a') + "\"" + std::string(Terminator);
			Text.replace(Edit.StartPos, Edit.NewText.size(), Edit.NewText);
			HasEnded = true;
		}
	}
	if(HasEnded) {
		ParsedTree Read = Parse();
		if(CanReadEdits(Read, Ended)) {
			Trial = std::move(Read);
			Edits = std::move(Ended);
		}
	}
	std::ranges::sort(Edits, {}, &TextEdit::StartPos);
	std::vector<LexemeRestoration> Added;
	for(const TextEdit &Edit : Edits) {
		Added.push_back({Edit.StartPos, Edit.EndPos, std::string(Input.GetProtectedText(Src, Edit.StartPos, Edit.EndPos)), false});
		Added.back().IsUnclosedLine = !HasClosing;
		if(HasClosing) Input.UnreadableOffsets.push_back(Src.OffsetInInput(Edit.StartPos));
	}
	AdoptTrial(Src, *Trial, std::move(Edits), std::move(Added));
	// 終了
	return;
}

/**
 * 後の文を取り込んだ，式・型を欠く文の末尾の区切の修復関数（整形仕様 5.2，5.4）
 * パーサーは，式・型を欠く文の末尾の区切をエラーとして読み飛ばし，後の文を同じ文の続きと読み得る
 * 区切の直前へ解析用の名前を補い，其の区切で終わるエラーの無い文と読める物だけを残して，文を最小の構文単位とする保護工程へ渡す
 * 名前を補う区切の世代の数 G，補った名前を戻す回数 R，１回の解析と走査の費用 P，区切の数 K，木の深さ D に対し O((G + R)(P + KD))（エラーの無い入力は O(1)）
 * @param Input 読取済の入力（名前を補った本文と，区切の位置を保護する位置へ加える）
 * @return 名前を補った場合 `true`
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::RepairStrandedTerminators(ParseInput &Input) {
	ParsedTree &Src = *Input.Src;
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	// 文末の区切を持たない文法の入力と，エラーの無い入力の返戻
	if(Terminator.empty() || !ts_node_has_error(Src.GetRoot())) return false;
	constexpr std::string_view Operand = " a"; // 解析用に補う名前
	constexpr uint32_t Width = static_cast<uint32_t>(Operand.size());
	// 名前を補った区切が，名前の前から始まるエラーの無い文を終えるかの判定
	const auto IsCompleted = [](const ParsedTree &Read, const uint32_t At) -> bool {
		const TSNode End = ts_node_descendant_for_byte_range(Read.GetRoot(), At, At + 1), Stmt = Read.GetParentOf(End);
		// 区切が節に現れず（Swift 等の文の並びは区切を含んで終わる），又は其の文を終えない事の返戻
		if(
			Read.GetStart(End) != At || ts_node_is_null(Stmt) || ts_node_has_error(Stmt) || Read.Is(Stmt, Core::Role::StmtHost) ||
			Read.GetEnd(Stmt) != At + 1 || Read.GetStart(Stmt) + Width >= At
		) return false;
		TSNode Outer = Stmt;
		while(!ts_node_is_null(Outer) && !Read.IsError(Outer)) Outer = Read.GetParentOf(Outer);
		// 文がエラーの外に在るかの返戻
		return ts_node_is_null(Outer);
	};
	std::vector<uint32_t> Tried, Kept; // 名前を補う事を試した区切と，補う区切の原文の位置（昇順）
	std::optional<ParsedTree> Trial;
	while(true) {
		const ParsedTree &Read = Trial ? *Trial : Src;
		std::vector<uint32_t> Added;
		uint32_t Passed = 0; // 読んだ位置迄に補った名前の数
		WalkChildrenCursor(
			Read.GetRoot(),
			[&](const TSNode Node) -> bool {
				// エラーを含む構文の内側だけの走査の返戻
				if(!Read.IsError(Node)) return ts_node_has_error(Node);
				if(Read.GetView(Node) == Terminator) {
					const uint32_t At = Read.GetStart(Node);
					while(Passed < Kept.size() && Kept[Passed] + Width * Passed < At) ++Passed;
					if(const uint32_t Origin = At - Width * Passed; !std::ranges::binary_search(Tried, Origin)) Added.push_back(Origin);
				}
				// エラーの内側へ降りない事の返戻
				return false;
			}
		);
		if(Added.empty()) break;
		for(std::vector<uint32_t> *const Offsets : {&Tried, &Kept}) {
			Offsets->insert(Offsets->end(), Added.begin(), Added.end());
			std::ranges::sort(*Offsets);
		}
		// 区切で終わる文と読めない物が無く為る迄の，補った名前の選別
		for(size_t Count = 0; !Kept.empty() && Count != Kept.size();) {
			Count = Kept.size();
			Trial.emplace(Src.GetProfile(), InsertAt(Src.GetCodeText(), Kept, Operand));
			if(!Trial->IsParsed()) {
				throw FormatLimitExceeded("stranded terminator reading probe did not complete", GetTrialFailure(*Trial).Val);
			}
			std::vector<uint32_t> Completed;
			for(uint32_t Idx = 0; Idx < Count; ++Idx) if(IsCompleted(*Trial, Kept[Idx] + Width * (Idx + 1))) Completed.push_back(Kept[Idx]);
			Kept = std::move(Completed);
		}
		if(Kept.empty()) Trial.reset();
	}
	// 名前を補う区切の無い入力の返戻
	if(Kept.empty()) return false;
	std::vector<TextEdit> Edits;
	for(const uint32_t At : Kept) {
		Input.UnreadableOffsets.push_back(Src.OffsetInInput(At));
		TextEdit::Push(At, At, std::string(Operand), Edits);
	}
	AdoptTrial(Src, *Trial, std::move(Edits));
	// 名前を補った事の返戻
	return true;
}

// 条件コンパイルのディレクティブを取り込んだエラー
struct ParseAdapter::AbsorbingError {
	uint32_t Start; // 空白を除く最初の字の位置
	uint32_t End; // 空白を除く最後の字の後の位置
	std::vector<uint32_t> Directives; // 取り込んだディレクティブの始まり（昇順）
	std::vector<uint32_t> Ends; // 終端を補う，次のディレクティブの前の最後のコードの終わり（昇順）
};

/**
 * ディレクティブを取り込んだエラーの収集関数（整形仕様 5.2，5.4）
 * ディレクティブの前の行に在る最後のコードの終わりを，其のディレクティブを持つエラーと，前のディレクティブから其のコードの行迄を持つエラーの終端を補う位置とする
 * 囲みの開き・本体の閉じ・文の終端・コロンの直後では，終える文が無い
 * ノード数 N と本文長 B に対し O(N + B)
 * @param Src 解析結果
 * @return 終端を補う位置の在る，最も外側のエラー（原文順）
 * @throws std::bad_alloc 処理のメモリーを確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<ParseAdapter::AbsorbingError> ParseAdapter::CollectAbsorbingErrors(const ParsedTree &Src) {
	const std::string_view Text = Src.GetCodeText();
	// 範囲の空白を除く最後の字の後の位置の取得（空白だけの範囲は始まり）
	const auto GetTrimmedEnd = [Text](const uint32_t Start, const uint32_t End) -> uint32_t {
		// 最後の空白でない字の後の位置の返戻
		return Start + static_cast<uint32_t>(Text.substr(Start, End - Start).find_last_not_of(" \t\r\n") + 1);
	};
	// 範囲が行を跨ぐかの判定
	const auto IsBroken = [Text](const uint32_t Start, const uint32_t End) -> bool {
		// 改行の有無の返戻
		return Start < End && Text.substr(Start, End - Start).find('\n') != std::string_view::npos;
	};
	std::vector<AbsorbingError> Result;
	uint32_t ErrorEnd = 0, Seen = 0, CodeEnd = 0; // 最も外側のエラーの終わり，読んだ葉の終わりと，コメントでない最後のコードの終わり
	std::optional<uint32_t> Directive; // 直前のディレクティブの始まり
	size_t Owner = std::numeric_limits<size_t>::max(); // 直前のディレクティブを持つエラーの番号（エラーの外に在れば無効値）
	bool IsClosed = true; // 最後のコードの後に終える文が無いか
	Src.RecordNodeRelations();
	for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Start = Node.GetStart();
		if(Start >= Node.End) continue;
		if(Start >= ErrorEnd && Src.IsError(Node.Node)) {
			ErrorEnd = Node.End;
			const uint32_t End = GetTrimmedEnd(Start, ErrorEnd);
			if(End > Start) Result.push_back({static_cast<uint32_t>(Text.find_first_not_of(" \t\r\n", Start)), End, {}, {}});
		}
		const uint32_t End = GetTrimmedEnd(Start, Node.End);
		if(!Src.GetChildrenAt(Idx).empty() || End == Start) continue;
		// パーサーが葉にせず読み飛ばした字も，コードとする
		if(Seen < Start) if(const uint32_t Skipped = GetTrimmedEnd(Seen, Start); Skipped > Seen) {
			CodeEnd = Skipped;
			IsClosed = false;
		}
		Seen = Node.End;
		if(Src.Is(Node.Node, Core::Role::Comment)) continue;
		if(Src.Is(Node.Node, Core::Role::PreprocDirectiveOpen) || Src.Is(Node.Node, Core::Role::PreprocDirectiveClose)) {
			const bool IsInError = Start < ErrorEnd;
			const bool HasTail = Owner != std::numeric_limits<size_t>::max() && IsBroken(*Directive, Result[Owner].End);
			if(!IsClosed && (!Directive || IsBroken(*Directive, CodeEnd))) {
				if(HasTail) Result[Owner].Ends.push_back(CodeEnd);
				if(IsInError && CodeEnd > Result.back().Start && !(HasTail && Owner + 1 == Result.size())) {
					Result.back().Ends.push_back(CodeEnd);
				}
			}
			Owner = IsInError ? Result.size() - 1 : std::numeric_limits<size_t>::max();
			if(IsInError) Result.back().Directives.push_back(Start);
			Directive = Start;
		}
		CodeEnd = End;
		IsClosed = Src.Is(Node.Node, Core::Role::OpeningBraceToken) || Src.Is(Node.Node, Core::Role::OpeningBracketToken) ||
		Src.Is(Node.Node, Core::Role::OpeningParenToken) || Src.Is(Node.Node, Core::Role::ClosingBraceToken) ||
		Src.Is(Node.Node, Core::Role::StmtTerminatorToken) || Src.Is(Node.Node, Core::Role::ColonToken);
	}
	std::erase_if(
		Result,
		[](const AbsorbingError &Error) -> bool {
			// 分けるディレクティブの無いエラーかの返戻
			return Error.Directives.empty() || Error.Ends.empty();
		}
	);
	// ディレクティブを取り込んだエラーの返戻
	return Result;
}

/**
 * 隣の読めない文のエラーに取り込まれたディレクティブの分離関数（整形仕様 5.2，5.4）
 * パーサーは，文として読めない行と其の前後のディレクティブの行を１つのエラーに纏め，外側の本体迄崩し得る
 * ディレクティブの前のコードの直後へ解析用の終端を補い，エラーの全てのディレクティブがエラーの外の構文と為り，残るエラーが前へ広がらない物だけを残す
 * ノード数 N，本文長 B，補う終端の世代と選別の回数 R，１回の解析の費用 P，終端とディレクティブの数 K，木の深さ D に対し O(R(N + B + P + K(D + log(K + 1))))（エラーの無い入力は O(1)）
 * @param Src 解析済の入力（補った終端は，原文に無い解析用のトークンとして記録する）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::RepairAbsorbedDirectives(ParsedTree &Src) {
	// ディレクティブを独立した構文に持たない文法の入力と，エラーの無い入力の終了
	if(!Src.GetProfile().FindSymbolWithRole(Core::Role::HardLineDirective) || !ts_node_has_error(Src.GetRoot())) return;
	const std::string_view Terminator = Src.GetRules().GetSpelling(Core::Word::StmtEnd);
	const uint32_t Width = static_cast<uint32_t>(Terminator.size());
	std::vector<uint32_t> Tried, Offsets; // 終端を試した位置と，補う位置（原文の昇順）
	std::vector<AbsorbingError> Kept; // 終端を補うエラー（原文の位置）
	std::optional<ParsedTree> Trial;
	// 終端を補った本文での位置の取得
	const auto Move = [&Offsets, Width](const uint32_t At) -> uint32_t {
		// 前に補った終端の長さを足した位置の返戻
		return At + Width * static_cast<uint32_t>(std::ranges::upper_bound(Offsets, At) - Offsets.begin());
	};
	// 位置を含む最も外側のエラーの，空白を除く最初の字の位置の取得
	const auto FindError = [&Trial](const uint32_t At) -> std::optional<uint32_t> {
		std::optional<uint32_t> Result;
		for(
			TSNode Node = ts_node_descendant_for_byte_range(Trial->GetRoot(), At, At + 1);
			!ts_node_is_null(Node);
			Node = Trial->GetParentOf(Node)
		) if(Trial->IsError(Node)) {
			Result = static_cast<uint32_t>(Trial->GetCodeText().find_first_not_of(" \t\r\n", Trial->GetStart(Node)));
		}
		// エラーの最初の字の位置の返戻
		return Result;
	};
	// 取り込んだ儘のディレクティブか，前へ広がるエラーを持つかの判定
	const auto IsUnresolved = [&Trial, &Move, &FindError](const AbsorbingError &Error) -> bool {
		for(const uint32_t Directive : Error.Directives) {
			const uint32_t Start = Move(Directive);
			const TSNode Token = ts_node_descendant_for_byte_range(Trial->GetRoot(), Start, Start + 1);
			// ディレクティブの構文に為らないか，エラーの中に在る事の返戻
			if(!Trial->Is(Trial->GetParentOf(Token), Core::Role::HardLineDirective) || FindError(Start)) return true;
		}
		// 補った終端の前のエラーが，元のエラーより前から始まるかの返戻
		return std::ranges::any_of(
			Error.Ends,
			[&Move, &FindError, &Error](const uint32_t End) -> bool {
				const std::optional<uint32_t> Start = FindError(Move(End - 1));
				// 前へ広がるエラーかの返戻
				return Start && *Start < Move(Error.Start);
			}
		);
	};
	while(true) {
		// 補った終端を除く原文の位置の取得
		const auto Restore = [&Offsets, Width](const uint32_t At) -> uint32_t {
			uint32_t Passed = 0; // 前に補った終端の数
			for(uint32_t Low = 0, High = static_cast<uint32_t>(Offsets.size()); Low < High;) {
				const uint32_t Middle = Low + (High - Low >> 1);
				if(Offsets[Middle] + Width * Middle < At) Low = Passed = Middle + 1;
				else High = Middle;
			}
			// 前の終端の長さを引いた位置の返戻
			return At - Width * Passed;
		};
		std::vector<uint32_t> Added;
		for(AbsorbingError &Error : CollectAbsorbingErrors(Trial ? *Trial : Src)) {
			Error.Start = Restore(Error.Start);
			for(std::vector<uint32_t> *const Positions : {&Error.Directives, &Error.Ends}) for(uint32_t &At : *Positions) At = Restore(At);
			if(
				std::ranges::all_of(
					Error.Ends,
					[&Tried](const uint32_t End) -> bool {
						// 既に試した位置かの返戻
						return std::ranges::binary_search(Tried, End);
					}
				)
			) continue;
			Added.insert(Added.end(), Error.Ends.begin(), Error.Ends.end());
			Kept.push_back(std::move(Error));
		}
		if(Added.empty()) break;
		Tried.insert(Tried.end(), Added.begin(), Added.end());
		std::ranges::sort(Tried);
		// ディレクティブを取り込むエラーが無く為る迄の，終端を補うエラーの選別
		for(size_t Count = 0; !Kept.empty() && Count != Kept.size();) {
			Count = Kept.size();
			Offsets.clear();
			for(const AbsorbingError &Error : Kept) Offsets.insert(Offsets.end(), Error.Ends.begin(), Error.Ends.end());
			std::ranges::sort(Offsets);
			Offsets.erase(std::ranges::unique(Offsets).begin(), Offsets.end());
			Trial.emplace(Src.GetProfile(), InsertAt(Src.GetCodeText(), Offsets, Terminator));
			if(!Trial->IsParsed()) {
				throw FormatLimitExceeded("absorbed directive reading probe did not complete", GetTrialFailure(*Trial).Val);
			}
			std::erase_if(Kept, IsUnresolved);
		}
		if(Kept.empty()) {
			Trial.reset();
			Offsets.clear();
		}
	}
	// 分けるディレクティブの無い入力の終了
	if(Kept.empty()) return;
	InsertTerminators(Src, *Trial, Offsets);
	// 終了
	return;
}

/**
 * 条件付前処理で選ぶ並びの要素の読取関数（整形仕様 5.2，5.3.1）
 * 全ての要素を含む並びと見出の木を別々に読み，区切の状態が全経路で成立する並びの親子関係を合流する
 * 本文長 B，ノード数 V，見出数 L，編集の組数 K，準備・解析・修復の総費用 Q に対し O(B + V + (K + 1)L + Q)
 * @param Input 読取済の入力（合流出来れば修復済の木へ更新する）
 * @return 並びの子の間で完結する条件を合流出来れば `true`
 * @throws std::bad_alloc 構文木又は作業列のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
bool ParseAdapter::ReadListBranches(ParseInput &Input) {
	const GrammarProfile &Profile = *Input.Profile;
	const ReadingRules &Rules = Profile.GetReading();
	const ParsedTree &Initial = *Input.Src;
	const auto IsList = [](const ParsedTree &Tree, const TSNode Node) -> bool {
		// カンマで要素を区切る並びかの返戻
		return Tree.Is(Node, Core::Role::DelimitedList) || Tree.Is(Node, Core::Role::ParamContainer) ||
		Tree.Is(Node, Core::Role::AngleBracketList) || Tree.Is(Node, Core::Role::InitializerExpr) ||
		Tree.Is(Node, Core::Role::EnumeratorSeq) || Tree.Is(Node, Core::Role::EvaluationEntry);
	};
	ListPlan Plan;
	bool HasCandidate = std::ranges::any_of(Input.UnreadableSpans, &UnreadableSpan::CoveredStart);
	for(const auto &[Start, End] : Initial.DirectiveLines) {
		const std::string_view Name = ReadDirectiveName(Initial.GetCodeText().substr(Start, End - Start));
		if(std::ranges::find(Rules.CondDirectives, Name) == Rules.CondDirectives.end()) continue;
		const ParsedChild &First = Initial.GetInnermostAt(Start);
		if(First.Relation) {
			const ParsedChild &Parent = Initial.GetNodeAt(Initial.Syntax.Relations->Parents.Records[First.Relation].Parent);
			if(Parent.Relation && Initial.Is(Parent.Node, Core::Role::PreprocBranch)) {
				const ParsedTree::NodeRelation &Branch = Initial.Syntax.Relations->Parents.Records[Parent.Relation];
				const uint32_t Begin = Initial.Syntax.Relations->Parents.Records[Branch.Parent].Begin;
				uint32_t Prev = Branch.Slot;
				while(Prev > Begin && Initial.Is(Initial.Syntax.Relations->Children[Prev - 1].Node, Core::Role::Comment)) --Prev;
				const TSNode Container = Initial.GetNodeAt(Branch.Parent).Node;
				if(
					(
						!Branch.Parent || Initial.Is(Container, Core::Role::DeclSeq) || Initial.Is(Container, Core::Role::StmtHost) ||
						Initial.Is(Container, Core::Role::PreprocBranch) ||
						Initial.Is(Container, Core::Role::InitializerExpr) && !Initial.GetNodeAt(Branch.Parent).HasError
					) && (Prev == Begin || !Initial.Syntax.Relations->Children[Prev - 1].HasError)
				) {
					if(
						Initial.Is(Container, Core::Role::InitializerExpr) ||
						!IsList(Initial, Container) && (Initial.Is(Container, Core::Role::StmtHost) || Initial.Is(Container, Core::Role::DeclSeq))
					) Plan.Independent.insert(Initial.OffsetInInput(Start));
					continue;
				}
			}
		}
		HasCandidate = true;
	}
	// 並びに属し得る条件の無い事の返戻
	if(!HasCandidate) return false;
	const std::string Original(Input.SrcText);
	using Edge = SplitCondReader::Edge;
	// 本文の修復と同じ位置へ移す論理行
	struct Header {
		uint32_t Start; // 先頭
		uint32_t End; // 末尾の次
		ListPlan::Line Boundary; // 条件の所属
		std::string Text; // 見出の原文
		uint32_t Owner = 0; // 本文の並び
	};
	std::vector<Header> Lines;
	ParseInput Trial;
	while(true) {
		std::shared_ptr<ParsePreparation> State = std::make_shared<ParsePreparation>();
		State->Text = PrepareCSrc(
			Rules,
			Original,
			Profile.GetRules().Notation.LineSplices,
			Profile.GetRules().Notation.CanSpliceAfterSpaces,
			*State,
			&Plan
		);
		// 準備で読みの定まらない事の返戻
		if(!State->Text || !State->UncertainLiterals.empty()) return false;
		std::string &Code = *State->Text;
		if(Code.empty()) Code = Original;
		for(const auto &[Start, End] : State->DirectiveLines) {
			const std::unordered_map<size_t, ListPlan::Line>::const_iterator Found = Plan.Lines.find(Start);
			if(Found == Plan.Lines.end() || !Plan.Selected.contains(Found->second.Group)) continue;
			Lines.push_back({Start, End, Found->second, Code.substr(Start, End - Start)});
			for(uint32_t Pos = Start; Pos < End; ++Pos) if(Code[Pos] != '\n' && Code[Pos] != '\r') Code[Pos] = ' ';
			if(Found->second.NeedsComma) Code[Start] = ',';
		}
		// 選んだ条件の開きの無い事の返戻
		if(
			std::ranges::none_of(
				Lines,
				[](const Header &Line) -> bool {
					// 条件の開きかの返戻
					return Line.Boundary.Edge == Edge::Open;
				}
			)
		) return false;
		// 最初の木で見出と異なる範囲だけを編集し，其の外の部分木を再利用する
		std::optional<ParsedTree> Previous;
		if(Code.size() == Initial.GetCodeText().size()) {
			std::vector<AppliedEdit> Edits;
			for(uint32_t At = 0; At < Code.size();) {
				if(Code[At] == Initial[At]) {
					++At;
					continue;
				}
				const uint32_t Begin = At;
				while(At < Code.size() && Code[At] != Initial[At]) ++At;
				Edits.push_back({Begin, At, Begin, At});
			}
			Previous.emplace(ParsedTree::CreateUnparsed(Profile, std::string(Initial.GetCodeText())));
			Previous->ReplaceTree(ts_tree_copy(Initial.Syntax.Tree.get()));
			Previous->Assign(std::string(Code), Edits);
			const TSNode Root = Previous->GetRoot();
			// 読み直した木の無い事の返戻
			if(ts_node_is_null(Root)) return false;
			// 開きが全て別の構文の内部で確定し，本文全体の修復と親子表の再収集を省く事の返戻
			if(
				std::ranges::none_of(
					Lines,
					[&](const Header &Line) -> bool {
						// 開きでない見出の除外の返戻
						if(Line.Boundary.Edge != Edge::Open) return false;
						const TSNode Parent = ts_node_descendant_for_byte_range(Root, Line.Start, Line.Start + 1);
						// 未確定の親は修復後の判定へ残す
						return ts_node_is_null(Parent) || ts_node_is_error(Parent) || IsList(*Previous, Parent);
					}
				)
			) return false;
		}
		Trial = ReadPrepared(Profile, Original, std::string::npos, Input.HasFilePreamble, &Previous, &State);
		// 全ての枝を並べた本文を読めない事の返戻
		if(Trial.Decision != ParseDecision::Continue || !CanRepair(Trial) || !Trial.Src->IsParsed()) return false;
		const ParsedTree &Tree = *Trial.Src;
		for(const std::vector<AppliedEdit> &Batch : Tree.EditBatches) {
			size_t Next = 0;
			int64_t Shift = 0;
			for(Header &Line : Lines) {
				while(Next < Batch.size() && Batch[Next].End <= Line.Start) {
					Shift = static_cast<int64_t>(Batch[Next].NewEnd) - Batch[Next].End;
					++Next;
				}
				// 修復が見出の範囲を変える事の返戻
				if(Next < Batch.size() && Batch[Next].Start < Line.End) return false;
				Line.Start = static_cast<uint32_t>(Line.Start + Shift);
				Line.End = static_cast<uint32_t>(Line.End + Shift);
			}
		}
		// 見出を跨ぐ子，診断を含む並び，開閉の所属が違う条件を元の読取へ戻す
		const size_t Count = Plan.Selected.size();
		std::unordered_map<size_t, uint32_t> Owners;
		std::unordered_set<uint32_t> Lists;
		uint32_t Parent = 0;
		size_t Next = 1;
		for(Header &Line : Lines) {
			while(Next < Tree.GetRelationCount() && Tree.GetNodeAt(Next).GetStart() < Line.Start) {
				const ParsedChild &Part = Tree.GetNodeAt(Next++);
				if(!Tree.Is(Part.Node, Core::Role::Comment)) Parent = Part.Relation;
			}
			while(
				Parent && Tree.GetNodeAt(Parent).End <= Line.Start && !Tree.Is(Tree.GetNodeAt(Parent).Node, Core::Role::EvaluationEntry)
			) Parent = Tree.Syntax.Relations->Parents.Records[Parent].Parent;
			const ParsedChild &List = Tree.GetNodeAt(Parent);
			Line.Owner = Parent;
			if(
				!Parent || List.HasError || !IsList(Tree, List.Node) || Owners.try_emplace(Line.Boundary.Group, Parent).first->second != Parent
			) Plan.Selected.erase(Line.Boundary.Group);
			else if(Line.Boundary.Edge == Edge::Open) Lists.insert(Parent);
		}
		for(const Header &Line : Lines) if(!Lists.contains(Line.Owner)) Plan.Selected.erase(Line.Boundary.Group);
		// 条件の開きを持つ並びの無い事の返戻
		if(Lists.empty()) return false;
		if(Count != Plan.Selected.size()) {
			// 除いた後に読み直せる並びの無い事の返戻
			if(Plan.Selected.empty() || Plan.IsRetry) return false;
			Plan.IsRetry = true;
			Plan.Lines.clear();
			Lines.clear();
			continue;
		}
		ParsedTree &Src = *Trial.Src;
		// 枝の末尾に空文を置き，代替の枝のノードにも本文の終わりを持たせる
		std::string Skeleton(Src.size(), ' ');
		for(size_t Pos = 0; Pos < Src.size(); ++Pos) if(Src[Pos] == '\n' || Src[Pos] == '\r') Skeleton[Pos] = Src[Pos];
		std::vector<bool> Markers(Src.size()), Commas(Src.size());
		std::unordered_map<uint32_t, uint32_t> Ends;
		uint32_t Last = 0;
		size_t Depth = 0;
		for(const Header &Line : Lines) {
			// 見出の位置と本文が合わない事の返戻
			if(Line.Start < Last || Line.End > Src.size() || Line.End - Line.Start != Line.Text.size()) return false;
			if(Line.Boundary.NeedsComma) Commas[Line.Start] = true;
			if(Line.End > Src.GetNodeAt(Line.Owner).End) Ends[Line.Owner] = Line.End;
			if(Depth) {
				uint32_t Pos = Line.Start;
				while(Pos > Last && std::string_view(" \t\r\n").find(Src[Pos - 1]) != std::string_view::npos) --Pos;
				if(Pos > Last) {
					Skeleton[Pos - 1] = ';';
					Markers[Pos - 1] = true;
				}
			}
			if(Line.Boundary.Edge == Edge::Open) ++Depth;
			else if(Line.Boundary.Edge != Edge::None) {
				// 開きの無い境界の在る事の返戻
				if(!Depth) return false;
				if(Line.Boundary.Edge == Edge::Close) --Depth;
			}
			Skeleton.replace(Line.Start, Line.Text.size(), Line.Text);
			Last = Line.End;
		}
		// 閉じない条件の在る事の返戻
		if(Depth) return false;
		ParsedTree Directives(Profile, std::move(Skeleton));
		// 見出だけの木を読めない事の返戻
		if(!Directives.IsParsed() || ts_node_has_error(Directives.GetRoot())) return false;
		Directives.RecordNodeRelations();
		// 並びの各経路で直前に読んだ物の集合
		constexpr unsigned Opening = 1, Element = 2, Comma = 4;
		struct Choice {
			unsigned Entry; // 条件の直前
			unsigned Exits = 0; // 既に閉じた枝の末尾
			bool HasElse = false; // 何れかの枝が必ず選ばれるか
		};
		struct Frame {
			size_t Index; // 合流後の親の位置
			uint32_t End; // 親の末尾の次
			uint32_t Relation; // 本文の木での位置（見出なら０）
			size_t Owner; // 自身を含む最も内側の，本文の木の親の番号
			unsigned State = Opening; // 直前の要素又は区切
			bool HasChoice = false; // 条件で選ぶ子を持つか
		};
		std::vector<ParsedTree::BranchNode> Nodes{{Src.GetRoot(), 0, 0}};
		std::vector<Frame> Path{{0, static_cast<uint32_t>(Src.size()), 0, 0}};
		std::vector<Choice> Choices;
		size_t LineIdx = 0;
		uint32_t PreviousEnd = 0, MacroEnd = 0;
		std::unordered_set<uint32_t> Invalid;
		// ２本の木の先行順を，本文位置と囲みの終わりで合流する
		for(size_t Body = 1, Head = 1; Body < Src.GetRelationCount() || Head < Directives.GetRelationCount();) {
			const bool IsHead = Head < Directives.GetRelationCount() &&
			(Body == Src.GetRelationCount() || Directives.GetNodeAt(Head).GetStart() < Src.GetNodeAt(Body).GetStart());
			const ParsedChild &Part = IsHead ? Directives.GetNodeAt(Head++) : Src.GetNodeAt(Body++);
			const uint32_t Start = Part.GetStart();
			if(Start < Markers.size() && (IsHead ? Markers[Start] : Commas[Start])) continue;
			const uint32_t Parent = IsHead ? 0 : Src.Syntax.Relations->Parents.Records[Part.Relation].Parent;
			// 欠落ノードも元の親の子として残し，位置だけで親を閉じない
			while(Path.size() > 1 && Path.back().End <= Start && (IsHead || !Parent || Path.back().Relation != Parent)) Path.pop_back();
			Frame &List = Path[Path.back().Owner];
			// 親の範囲を越える子の在る事の返戻
			if(Part.End > Path.back().End) return false;
			if(IsHead && LineIdx < Lines.size() && Start == Lines[LineIdx].Start) {
				const Header &Line = Lines[LineIdx++];
				// 見出の所属が２本の木で異なる事の返戻
				if(List.Relation != Line.Owner) return false;
				List.HasChoice = true;
				if(Start < MacroEnd) Invalid.insert(Line.Owner);
				unsigned &StateAtEdge = List.State;
				if(Line.Boundary.Edge == Edge::Open) Choices.push_back({StateAtEdge});
				else if(Line.Boundary.Edge != Edge::None) {
					// 開きの無い境界の在る事の返戻
					if(Choices.empty()) return false;
					Choice &Branch = Choices.back();
					Branch.Exits |= StateAtEdge;
					if(Line.Boundary.Edge == Edge::Alternative) {
						Branch.HasElse = Directives.Is(Part.Node, Core::Role::PreprocElse);
						StateAtEdge = Branch.Entry;
					} else {
						StateAtEdge = Branch.Exits | (Branch.HasElse ? 0U : Branch.Entry);
						Choices.pop_back();
					}
				}
			}
			if(!IsHead) {
				// 枝の子が並びの直接の子でない事の返戻
				if(List.Relation != Parent && !(Src.Is(Part.Node, Core::Role::Comment) && Ends.contains(List.Relation))) return false;
				if(!Src.Is(Part.Node, Core::Role::Comment)) {
					// 枝に依って実引数の番号が変わる呼出では，綴りの観測範囲を１組の区切から決めれない
					if(Src.GetChildrenAt(Part.Relation).empty()) {
						if(LineIdx < Lines.size() && Lines[LineIdx].Start < List.End && Src.Is(Part.Node, Core::Role::OpeningParenToken)) {
							if(Src.GetMacroCall(Start, PreviousEnd, TSNode{})) MacroEnd = std::max(MacroEnd, List.End);
						}
						PreviousEnd = Part.End;
					}
					const std::string_view Token = Src.GetView(Part.Node);
					if(List.HasChoice && Part.End == List.End && !Src.Is(Nodes[List.Index].Node, Core::Role::EvaluationEntry)) {
						if(List.State & Comma && Token != "}") Invalid.insert(List.Relation);
					} else if(Token == ",") {
						if(List.HasChoice && List.State != Element) Invalid.insert(List.Relation);
						List.State = Comma;
					} else if(Nodes[List.Index].Count) {
						if(List.HasChoice && List.State & Element) Invalid.insert(List.Relation);
						List.State = Element;
					}
				}
			}
			++Nodes[Path.back().Index].Count;
			Nodes.push_back({Part.Node, Part.Field, 0});
			if(!(IsHead ? Directives : Src).GetChildrenAt(Part.Relation).empty()) {
				const std::unordered_map<uint32_t, uint32_t>::const_iterator Found = Ends.find(Part.Relation);
				const uint32_t End = !IsHead && Found != Ends.end() ? Found->second : Part.End;
				Path.push_back({Nodes.size() - 1, End, IsHead ? 0 : Part.Relation, IsHead ? Path.back().Owner : Path.size()});
			}
		}
		// 合流しない見出の残る事の返戻
		if(LineIdx != Lines.size() || !Choices.empty()) return false;
		if(!Invalid.empty()) {
			for(const Header &Line : Lines) if(Invalid.contains(Line.Owner)) Plan.Selected.erase(Line.Boundary.Group);
			// 除いた後に読み直せる並びの無い事の返戻
			if(Plan.IsRetry || Plan.Selected.empty()) return false;
			Plan.IsRetry = true;
			Plan.Lines.clear();
			Lines.clear();
			continue;
		}
		for(const Header &Line : Lines) std::ranges::copy(Line.Text, Src.begin() + Line.Start);
		Src.ReplaceTree(Src.Syntax.Tree.release());
		Src.RecordRelations<true>(Nodes);
		if(!Ends.empty()) for(size_t Idx = 1; Idx < Nodes.size(); ++Idx) {
			const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
			if(Children.empty()) continue;
			ParsedChild &Part = Src.Syntax.Relations->Children[Src.Syntax.Relations->Parents.Records[Idx].Slot];
			if(Part.End < Children.back().End) {
				Part.End = Children.back().End;
				Src.Syntax.Relations->ErrorEnds.emplace(Part.Node.id, Part.End);
			}
		}
		Src.Syntax.Relations->Directives = std::move(Directives.Syntax.Tree);
		Src.CollectMacroStates();
		Trial.SrcText = Input.SrcText;
		Input = std::move(Trial);
		// 合流した木の採用の返戻
		return true;
	}
}

/**
 * パーサーの読違の修復関数（整形仕様 4.4 の `Adapt` の後段，5.2）
 * コメントを紐付ける前にパーサーの読違を修復し，投影の前提を揃える
 * 有効な修復の総費用 R，直接の宣言収集の費用 D，JSX の境界処理の費用 J，前処理の見出を集めるノード数 N と本文長 B に対し O(R + D + J + N + B)
 * @param Input `Src` と `Profile` を持つ読取済の入力（修復後へ更新し，例外時は修復途中の状態が残り得る）
 * @return 必要な修復手順を終えれば `true`，既知の読違を修復出来なければ見送へ更新して `false`
 * @throws FormatLimitExceeded 再解析の期限を超えるか，可逆修復が構造又は記号の対応を保てない場合
 * @throws std::bad_alloc 修復テキスト・編集列・位置マッピング・宣言又は演算子データの確保に失敗した場合
 * @throws std::length_error テキスト又はデータが保持領域の上限を超えるか，修復後のテキストがパーサーの位置の範囲を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::CanRepair(ParseInput &Input) {
	// 修復する解析済のソースへの参照
	ParsedTree &Src = *Input.Src;
	// 解析用の囲みで読みを直せなかった位置は，誤った読みを投影せず保護工程へ渡す（整形仕様 5.3，5.4）
	const auto PassUnwrapped = [&Input, &Src] -> void {
		// 戻した囲みの位置の移動
		Input.UnreadableOffsets.insert(Input.UnreadableOffsets.end(), Src.UnwrappedOffsets.begin(), Src.UnwrappedOffsets.end());
		Src.UnwrappedOffsets.clear();
		// 終了
		return;
	};
	if(Src.GetReading().HasPreprocMacros) {
		// 準備時の位置は，本文を変える修復の前に１度だけ入力の位置へ移す
		for(const auto &[Begin, End] : Src.DirectiveLines) {
			Input.DirectiveLines.emplace_back(Src.OffsetInInput(Begin), Src.OffsetInInput(End, true));
		}
		Src.DirectiveLines = Input.DirectiveLines;
	} else if(
		const char Mark = static_cast<char>(Src.GetRules().SpaceableDirectiveMark);
		Mark && ts_node_has_error(Src.GetRoot())
	) {
		// 準備で前処理を走査しない言語では，行の最初に在る記号で始まるトークンから行の終わり迄を前処理の見出とする
		Src.RecordNodeRelations();
		const std::string_view Text = Src.GetCodeText();
		for(uint32_t Idx = 0; Idx < Src.GetRelationCount(); ++Idx) {
			const ParsedChild &Node = Src.GetNodeAt(Idx);
			const uint32_t Start = Node.GetStart();
			if(Start >= Node.End || Text[Start] != Mark || !Src.GetChildrenAt(Idx).empty()) continue;
			const size_t Before = Start ? Text.find_last_not_of(" \t", Start - 1) : std::string_view::npos;
			if(Before != std::string_view::npos && Text[Before] != '\n') continue;
			const uint32_t End = static_cast<uint32_t>(std::min(Text.find('\n', Start), Text.size()));
			Input.DirectiveLines.emplace_back(Src.OffsetInInput(Start), Src.OffsetInInput(End, true));
		}
	}
	// 呼出の範囲は，中のコメントを退避する前に，前処理の読みだけで確定する
	if(Src.IsParsed() && Src.GetReading().HasPreprocMacros) RepairObservedCalls(Input);
	if(Src.IsParsed()) RepairCommentedErrors(Input);
	for(const bool HasClosing : {false, true}) if(Src.IsParsed()) RepairMisreadLiterals(Input, HasClosing);
	if(Src.IsParsed()) RepairAbsorbedDirectives(Src);
	if(Src.IsParsed() && Src.GetReading().CanMisreadCssLineComments) RepairMisreadCssRules(Src, Input.UnreadableOffsets);
	if(!Src.GetReading().CustomPropertyHead.empty()) RepairMisreadCssEnds(Src, Input.UnreadableOffsets);
	// 宣言の境界は，宣言の中のマクロを読み終えた木から確定する
	if(Src.IsParsed() && Src.GetReading().HasPreprocMacros && RepairInnerMacros(Src, Input.UnreadableOffsets) && Src.IsParsed()) {
		// 本体の対応が直って初めて文の並びに入る見出は，直した木から読む
		RepairInnerMacros(Src, Input.UnreadableOffsets);
	}
	// 見出へ吸った次の論理行の境界も，宣言の中のマクロを読み終えた木から確定し，外側で保護する位置として控える
	if(Src.IsParsed()) if(const std::optional<uint32_t> End = GetMisreadDirectiveEnd(Input)) Input.IssueOffset = End;
	// 記号の実引数は，宣言の中のマクロを綴りの儘読み終えてから読み替える
	if(Src.IsParsed() && Src.GetReading().HasPreprocMacros) RepairSymbolArgs(Src);
	if(Src.IsParsed()) RepairDeclarationBoundaries(Src, Input.UnreadableOffsets);
	// パーサーが文脈で分けた演算子のトークンは，言語の最長一致では１つのトークンに為る入力の文法違反として保護する
	if(Src.IsParsed() && CollectSplitTokens(Src, Input.UnreadableOffsets)) Src.Issue = ParseIssue::InputSyntax;
	if(Src.IsParsed() && Src.GetReading().HasPreprocMacros) RepairDeclarationMacros(Src, Input.UnreadableOffsets);
	// 式・型を欠く文の末尾の区切は，名前である `await` 等の語を読み直した木から決め，区切を直して現れた文の継目は，もう１度読み直す（読み直す前の語は，後の文を被演算子に取る）
	for(bool HasNewReading = Src.IsParsed(); HasNewReading; HasNewReading = Src.IsParsed() && RepairStrandedTerminators(Input)) {
		// 束縛から決めた実引数の開始を受理しない位置は，入力の構文エラーとして保護する
		if(Src.GetReading().CanMisreadCommandArgBoundary) {
			const size_t Count = Input.UnreadableOffsets.size();
			for(std::vector<uint32_t> Signs; RepairRubyCommandArgs(Src, Signs, Input.UnreadableOffsets););
			if(Count < Input.UnreadableOffsets.size()) Src.Issue = ParseIssue::InputSyntax;
		}
		if(const FailureReason Reason = RepairBeforeProjection(Src); Reason.Val != FailureReason::None) {
			if(Reason == FailureReason::ParserUnreadable && Src.IsParsed()) {
				Input.UnreadableOffsets.push_back(Src.OffsetInInput(Src.IssueOffset.value_or(0)));
				PassUnwrapped();
				// 修復出来なかった境界を保護工程へ渡す事の返戻
				return true;
			}
			Input.Decision = ParseDecision::Skip;
			Input.Failure = Reason;
			// 構文木の喪失又は独立した修復上限の返戻
			return false;
		}
	}
	// 前置型の連続の誤読の修復
	std::vector<TextEdit> Edits;
	std::vector<std::pair<uint32_t, uint32_t>> Groups;
	if(!Src.GetReading().PrefixTypes.empty()) CollectPrefixTypeErrors(Src, Edits, Groups);
	TextEdit::Apply(Src, Edits, false, Groups.empty() ? nullptr : &Groups);
	RevertUnwrappedGroups(Src, Groups);
	if(Src.GetReading().CanMisreadRuleArgs && ts_node_has_error(Src.GetRoot())) RepairArgumentErrors(Src);
	// 修復後の前処理の状態を共有し，宣言の表は必要な照会でだけ収集する
	if(Src.GetReading().HasPreprocMacros) {
		Src.CollectMacroStates();
		RepairParamLists(Src);
		RepairValDecls(Src);
	}
	PassUnwrapped();
	// 修復を終えた世代の親子表は受理の判定が必ず収集する為，以後の木の走査もカーソルでなく同じ表で行う
	if(Src.IsParsed()) Src.RecordNodeRelations();
	if(Src.GetProfile().FindSymbolWithRole(Core::Role::UserDefinedOperator)) {
		CollectCommentOperators(Src, Input.UnreadableOffsets, Input.UnreadableSpans);
	}
	if(Src.IsParsed()) CollectSplitDirectives(Src, Input.UnreadableOffsets, Input.UnreadableSpans);
	if(Src.IsParsed() && Src.GetReading().CanMisreadCommandArgBoundary) {
		CollectSplitStmts(Src, Input.UnreadableOffsets, Input.UnreadableSpans);
	}
	if(Src.IsParsed()) CollectSplitTagNames(Src, Input.UnreadableOffsets);
	// パーサーが分けた語と，文字列に続くマクロの名前と読んだ予約語と，コメントを除いて１つのトークンに読んだ名前・開始タグは，入力の文法違反として保護する
	if(Src.IsParsed()) {
		const bool HasMisreadWord = CollectMisreadWords(Src, Input.UnreadableOffsets, Input.UnreadableSpans);
		if(CollectCommentedTokens(Src, Input.UnreadableOffsets, Input.UnreadableSpans) || HasMisreadWord) {
			Src.Issue = ParseIssue::InputSyntax;
		}
	}
	// 修復を完了した事の返戻
	return true;
}

/**
 * 保護領域の外にコードが残るかの判定関数（整形仕様 5.4 の表の４行目，9.1）
 * 保護領域と重ならない空白以外の字を持つ葉（トークンとコメント，ディレクティブを終える改行等の空白だけの葉を除く）を，保護領域の外に残るコードとする
 * 構文のノード数 N と範囲の数 R に対し O(N + R)
 * @param Src 親子表を記録済の解析結果
 * @param Ranges 始まりの順に並べた保護領域（重なりを含む）
 * @return 保護領域の外にコードが残れば `true`
 */
bool ParseAdapter::HasCodeOutside(const ParsedTree &Src, const std::span<const std::pair<uint32_t, uint32_t>> Ranges) {
	size_t Range = 0;
	uint32_t Reach = 0; // 葉の始まり迄に始まる保護領域の終わりの最大
	for(uint32_t Idx = 0; Idx < Src.Syntax.Relations->Parents.Records.size(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(!Src.GetChildrenAt(Idx).empty()) continue;
		for(; Range < Ranges.size() && Ranges[Range].first <= Node.GetStart(); ++Range) Reach = std::max(Reach, Ranges[Range].second);
		// 保護領域と重ならない空白だけでない葉の返戻
		if(
			Reach <= Node.GetStart() && (Range == Ranges.size() || Node.End <= Ranges[Range].first) &&
			Src.GetCodeText().substr(Node.GetStart(), Node.End - Node.GetStart()).find_first_not_of(" \t\r\n") != std::string_view::npos
		) return true;
	}
	// 保護領域の外に葉が無い事の返戻
	return false;
}

/**
 * 後に続く読めない字を含むエラー領域の終わりの取得関数
 * パーサーが木に残さず読み飛ばした字と，文の区切だけのエラーが続く時は，其の終わり迄を同じ領域とし，間のコメントを領域の内部の物とする（整形仕様 5.4）
 * 後に続くコメントと文の区切の数 K，其の間の本文長 B に対し O(K + B)
 * @param Src 解析結果
 * @param Relation エラー領域の親子表の番号
 * @return 後に続く読めない字の終わり（続かなければエラー領域の終わり）
 * @throws std::out_of_range 照会する記号の番号が対応する表の範囲外の場合
 */
uint32_t ParseAdapter::GetErrorEnd(const ParsedTree &Src, const uint32_t Relation) {
	const ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	const uint32_t Parent = Relations.Parents.Records[Relation].Parent;
	uint32_t End = Src.GetNodeAt(Relation).End, From = End;
	// 根のエラーと，範囲の空のエラーの終わりの返戻
	if(Parent == std::numeric_limits<uint32_t>::max() || Src.GetNodeAt(Relation).GetStart() == End) return End;
	// 位置迄の本文に在る最後の読めない字の終わりへの更新
	const auto Extend = [&Src, &End, &From](const uint32_t To) -> void {
		while(From < To) {
			const size_t Width = TextEdit::IntertokenSpaceAt(Src.GetCodeText(), Src.GetReading(), From);
			From += static_cast<uint32_t>(std::max<size_t>(Width, 1));
			if(!Width) End = From;
		}
		// 終了
		return;
	};
	for(
		const ParsedChild &Next :
		Src.GetChildrenAt(Parent).subspan(Relations.Parents.Records[Relation].Slot - Relations.Parents.Records[Parent].Begin + 1)
	) {
		Extend(Next.GetStart());
		const bool IsNote = Src.Is(Next.Node, Core::Role::Comment);
		const bool IsMark = Src.IsError(Next.Node) &&
		(Next.GetStart() == Next.End || Src.GetProfile().IsSpelling(Src.GetView(Next.Node), Core::Word::StmtEnd));
		// 次の構文の前迄に続く読めない字の終わりの返戻
		if(!IsNote && !IsMark) return End;
		if(IsNote) From = Next.End;
		else Extend(Next.End);
	}
	Extend(Src.GetNodeAt(Parent).End);
	// 親の終わり迄に続く読めない字の終わりの返戻
	return End;
}

/**
 * 修復前の位置に対応する解析用の本文の位置の取得関数
 * 解析用の本文長 B と位置の逆変換の費用 Q に対し O(Q log(B + 1))
 * @param Src 解析結果
 * @param Offset 修復前の位置
 * @return 修復前の位置が `Offset` 以後に為る最初の位置（無ければ本文の終わり）
 */
uint32_t ParseAdapter::GetCodeOffset(const ParsedTree &Src, const uint32_t Offset) {
	// 対応する位置の二分探索
	uint32_t Start = 0, End = static_cast<uint32_t>(Src.GetCodeText().size());
	while(Start < End) {
		const uint32_t Middle = Start + (End - Start >> 1);
		if(Src.OffsetInInput(Middle) < Offset) Start = Middle + 1;
		else End = Middle;
	}
	// 解析用の本文の位置の返戻
	return Start;
}

/**
 * 空白で覆ったコードを含めた終わりの取得関数（整形仕様 5.2，5.4）
 * 解析用の本文の空白の内，準備が覆った範囲は原文のコードで，隣接する構文境界へ渡さない
 * 覆った範囲の数 S，本文長 B，位置の逆変換の費用 Q に対し O(log(S + 1) + Q log(B + 1))
 * @param Src 解析結果
 * @param Input 覆った範囲を持つ入力
 * @param Pos 解析用の本文で最後の空白でない字の後の位置
 * @param End 範囲の終わり（含まず）
 * @return 原文のコードの終わり
 */
uint32_t ParseAdapter::GetCoveredEnd(const ParsedTree &Src, const ParseInput &Input, const uint32_t Pos, const uint32_t End) {
	// 終わりより前に始まる最後の覆った範囲
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
	std::ranges::lower_bound(Input.CoveredReaches, Src.OffsetInInput(End, true), {}, &std::pair<uint32_t, uint32_t>::first);
	// 後に覆ったコードの無い位置の返戻
	if(After == Input.CoveredReaches.begin() || std::prev(After)->second <= Src.OffsetInInput(Pos)) return Pos;
	// 覆ったコードの終わりの返戻
	return std::clamp(GetCodeOffset(Src, std::prev(After)->second), Pos, End);
}

/**
 * 保護本文の末尾の空白を除いた終わりの取得関数（整形仕様 5.4，7.4）
 * 末尾の空白は隣接する構文境界へ渡し，トークンの内容の空白と，後の１字と結び付くバックスラッシュ・行継続の記法の後の空白（入力の末尾迄の単独の CR を含む）は保護本文に残す
 * 範囲の長さ N，終わりの前で終わる祖先の数 A，構文のノード数 V，閉じないリテラルの行の数 L，覆った範囲の数 S，本文長 B と位置の逆変換の費用 Q に対し O(N + A + log(V + L + S + 1) + Q log(B + 1))
 * @param Src 親子表を記録済の解析結果
 * @param Input 修復前のテキストと閉じないリテラルの範囲を持つ入力
 * @param Start 保護する範囲の始まり
 * @param End 保護する範囲の終わり（含まず）
 * @return 末尾の空白を除いた終わり
 */
uint32_t ParseAdapter::GetProtectedEnd(
	const ParsedTree &Src,
	const ParseInput &Input,
	const uint32_t Start,
	const uint32_t End
) {
	// 最後のコードの後と，其れに続く水平空白の終わり
	const std::string_view Code = Src.GetCodeText(), Text = Code.substr(0, End);
	const size_t Last = Text.substr(Start).find_last_not_of(" \t\r\n");
	const uint32_t Result =
	GetCoveredEnd(Src, Input, Last == std::string_view::npos ? Start : Start + static_cast<uint32_t>(Last + 1), End);
	// 入力の末尾迄続く単独の CR は行を終えず，除くと前のバックスラッシュが出力の末尾の改行と結び付く事の返戻
	if(
		Result > Start && Code[Result - 1] == '\\' && End == Code.size() && Code.find('\n', Result) == std::string_view::npos &&
		Code.find('\r', Result) != std::string_view::npos
	) return End;
	const uint32_t Run = static_cast<uint32_t>(std::min(Text.find_first_not_of(" \t", Result), Text.size()));
	// 続く水平空白の無い範囲の終わりの返戻
	if(Run == Result) return Result;
	// 空白だけの範囲，閉じないリテラルの内容，空白が内容に為る文書の行末の空白の終わりの返戻
	if(
		Result == Start || Input.IsInUnclosedLine(Result) || Run == Code.size() && Input.UnclosedTail ||
		Src.GetReading().HasCommentDocContent && (Run == Code.size() || Code[Run] == '\n' || Code[Run] == '\r')
	) return Run;
	// バックスラッシュと行継続の記法は，後の空白を除くと改行と結び付く
	std::string_view Before = Input.GetSrcText().substr(0, Src.OffsetInInput(Run));
	Before = Before.substr(0, Before.find_last_not_of(" \t") + 1);
	const ParsedChild &Inner = Src.GetInnermostAt(Result);
	const bool IsContent = Before.ends_with('\\') || GetEndingSpliceWidth(Before, Src.GetRules().Notation.LineSplices) ||
	Src.GetChildrenAt(Inner.Relation).empty() && !Src.IsError(Inner.Node);
	// 保護本文の終わりの返戻
	return IsContent ? Run : Result;
}

/**
 * 開始タグの終わりを確定出来るかの判定関数（整形仕様 5.4）
 * 引用符の中と，タグの中で開いた別のタグの中の `>` は，タグの終わりでない
 * タグの長さ L に対し O(L)
 * @param Tag パーサーが読んだ，エラーを含む開始タグ
 * @return 最初にタグを閉じる `>` がタグの最後の字なら `true`
 */
bool ParseAdapter::HasSettledTagEnd(const std::string_view Tag) {
	char Quote = 0;
	uint32_t Depth = 0;
	for(size_t Idx = 0; Idx < Tag.size(); ++Idx) {
		const char Char = Tag[Idx];
		if(Quote) {
			if(Char == Quote) Quote = 0;
		} else if(Char == '"' || Char == '\'') Quote = Char;
		else if(Char == '<') ++Depth;
		// タグを閉じる字が最後に在るかの返戻
		else if(Char == '>' && !--Depth) return Idx + 1 == Tag.size();
	}
	// タグを閉じる字の無い事の返戻
	return false;
}

/**
 * 境界を確定出来ないエラーを外側の構文単位へ広げる関数
 * 親から最小の完全な単位を引き継ぎ，最上位では前後の独立した単位を残す
 * 構文のノード数 N，本文長 B，後続の行へ及ぶ読取不能な範囲の数 S，行を跨げない閉じないリテラルの数 L，対の開きの無い波括弧の閉じの数 C，コメントの総数 M，解析用の値へ換えた範囲の数 R，読取不能な位置の数 U に対し O(N log(S + L + C + M + 1) + S log(S + B + 1) + (R + U) log(R + 1) + B)
 * @param Src 受理判定を済ませた解析結果
 * @param Input 保護するノードの格納先
 * @return 入力全体以外を保護出来た場合 `true`
 * @throws FormatLimitExceeded 関数の宣言子を確かめる解析が時間の上限を超える場合
 * @throws std::runtime_error マクロの宣言子を確かめるパーサーを初期化出来ない場合
 * @throws std::bad_alloc 保護範囲のメモリーを確保出来ない場合
 * @throws std::length_error ノードの表が上限を超える場合
 * @throws std::out_of_range 照会するノード・記号又は名前の番号が対応する表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断が要求された場合
 */
bool ParseAdapter::ProtectErrors(const ParsedTree &Src, ParseInput &Input) {
	// 同じ木の親子表と境界の共有
	Src.RecordNodeRelations();
	ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	const size_t Count = Relations.Parents.Records.size();
	// 親子表を作った訪問で取得した記号での役割の判定（記録の記号は其のノードのパーサーの記号で，ノードから読む判定と同じ結果に為る）
	const auto IsAt = [&Src](const ParsedChild &Record, const Core::Role Wanted) -> bool {
		// 記録した記号の文法の定義の役割の返戻
		return Src.GetProfile().GetKindOf(Record.Symbol).Roles.test(static_cast<size_t>(Wanted));
	};
	const std::vector<uint32_t> &BraceMatches = MatchBraces(Src);
	std::unordered_map<uint32_t, uint32_t> UnreadableOwners, SpanEnds; // 読取不能な位置毎の保護単位 // 後続の兄弟へ及び得る読取不能な範囲の修復前の開始毎の終わり
	// エラー毎の最小保護単位と最上位の独立した単位
	std::vector<uint32_t> Initial;
	std::vector<TSNode> Units;
	// 修復が解析用の値へ換えた範囲の，修復前の始まりの順の並び
	std::vector<std::pair<uint32_t, uint32_t>> Replaced;
	for(const LexemeRestoration &Restoration : Src.GetLexemeRestorations()) {
		Replaced.emplace_back(Src.OffsetInInput(Restoration.Start), Src.OffsetInInput(Restoration.End, true));
	}
	std::ranges::sort(Replaced);
	// 換えた範囲の中の位置は木に残らない為，換えた値の始まりで照合する
	const auto GetAnchor = [&Replaced](const uint32_t Offset) -> uint32_t {
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::ranges::upper_bound(std::as_const(Replaced), Offset, {}, &std::pair<uint32_t, uint32_t>::first);
		// 位置を含む換えた範囲の始まり（無ければ位置自身）の返戻
		return After != Replaced.begin() && Offset < std::prev(After)->second ? std::prev(After)->first : Offset;
	};
	for(const uint32_t Offset : Input.UnreadableOffsets) UnreadableOwners.emplace(GetAnchor(Offset), 0);
	Input.CoveredReaches.clear();
	for(const UnreadableSpan &Span : Input.UnreadableSpans) {
		SpanEnds.emplace(Span.Start, Span.End);
		if(Span.CoveredStart) Input.CoveredReaches.emplace_back(Span.CoveredStart, Span.End);
	}
	std::ranges::sort(Input.CoveredReaches);
	for(size_t Idx = 1; Idx < Input.CoveredReaches.size(); ++Idx) {
		Input.CoveredReaches[Idx].second = std::max(Input.CoveredReaches[Idx].second, Input.CoveredReaches[Idx - 1].second);
	}
	// 其の構文の範囲で境界を確定出来る読取不能な構文の範囲と，其の構文が保護の単位かのマーカー
	std::unordered_set<uint64_t> LocalExprs;
	for(const std::pair<uint32_t, uint32_t> &Expr : Input.LocalUnreadableExprs) {
		LocalExprs.insert(static_cast<uint64_t>(Expr.first) << 32 | Expr.second);
	}
	std::vector<bool> IsLocalUnit(Count), IsLeftBroken(Count), IsRightBroken(Count), HasBrokenEdge(Count), HasBreakage(Count);
	std::vector<bool> IsNodeUnsettled(Count), IsCloserBorrowed(Count), IsLocked(Count), HasMissingTerminator(Count);
	// 本体の境界は波括弧の対が確定する為，本体より前の部品の中のエラーは部品だけを単位とし，本体は独立した単位の並びと為る（整形仕様 5.4）
	std::vector<bool> IsFollowingBodyPart(Count), HasLocalError(Count), IsHeaderPart(Count), IsUnbounded(Count), HasOpenEnd(Count); // 波括弧の対が両端を成す本体を後に持つ構文の本体より前の部品か（祖先から順に求める），終わりを確定出来ないマーカーのエラーを部分木に持つか，終わりを確定出来ないマーカーの子を持って自身も終わりを定めない構文か
	// 部分木の波括弧の原文の対の相手の最も前の始まりと最も後の終わり（対の無い波括弧は入力の全体に及ぶ）
	std::vector<uint32_t> Owners(Count), PartnerStarts(Count, std::numeric_limits<uint32_t>::max()), PartnerEnds(Count);
	std::vector<bool> IsSectionItem(Count), IsInBlock(Count); // 節見出を終える区切より後の，原文の字を持つ子（文の並びの子と同じく，始まりの境界を確定出来る） // 文のブロックの中か（祖先から順に求める）
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		if(const uint32_t Match = BraceMatches[Idx]; Match != std::numeric_limits<uint32_t>::max()) {
			PartnerStarts[Idx] = Src.GetNodeAt(Match).GetStart();
			PartnerEnds[Idx] = Src.GetNodeAt(Match).End;
			PartnerStarts[Match] = Src.GetNodeAt(Idx).GetStart();
			PartnerEnds[Match] = Src.GetNodeAt(Idx).End;
		}
	}
	// 部分木の丸括弧・角括弧の対の相手の最も前の始まりと最も後の終わり
	std::vector<uint32_t> BracketStarts(Count, std::numeric_limits<uint32_t>::max()), BracketEnds(Count), CondReaches(Count); // 部分木の構文が開いた条件の，其の構文の後に在る終わりの最大
	std::vector<bool> HasMissingCloser;
	std::vector<uint32_t> BracketMatches = MatchBrackets(Src, HasMissingCloser);
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		if(const uint32_t Match = BracketMatches[Idx]; Match != std::numeric_limits<uint32_t>::max()) {
			BracketStarts[Idx] = Src.GetNodeAt(Match).GetStart();
			BracketEnds[Idx] = Src.GetNodeAt(Match).End;
		}
	}
	// 条件コンパイルの指示も，条件を開く物と終える物が対を成し，間の枝の物は其の対に属する（対の無い物は入力の全体に及ぶ）
	std::vector<std::pair<uint32_t, uint32_t>> DirectiveOpens; // 終わりを待つ，条件を開く指示と，其の後の波括弧の対の相手の最も前の始まり
	std::vector<uint32_t> BranchOpens; // 条件の終わりを待つ，次の枝を始める指示
	std::unordered_set<uint32_t> ClosedBranches; // 条件の前で開いた波括弧を前の枝が閉じた，次の枝を始める指示
	std::unordered_map<uint32_t, uint32_t> BranchCloses; // 次の枝を始める指示毎の，其の条件を終える指示
	if(const ReadingRules &Reading = Src.GetReading(); !Reading.CondDirectives.empty()) {
		for(uint32_t Idx = 0; Idx < Count; ++Idx) {
			const ParsedChild &Leaf = Src.GetNodeAt(Idx);
			if(!DirectiveOpens.empty()) DirectiveOpens.back().second = std::min(DirectiveOpens.back().second, PartnerStarts[Idx]);
			const std::string_view Name = SyntaxParser::ReadDirective(Src, Leaf);
			if(Name.empty()) continue;
			const bool IsEnd = Name == Reading.CondEndDirective;
			if(std::ranges::find(Reading.CondDirectives, Name) != Reading.CondDirectives.end()) {
				DirectiveOpens.emplace_back(Idx, std::numeric_limits<uint32_t>::max());
				BracketEnds[Idx] = std::numeric_limits<uint32_t>::max();
			} else if(IsEnd || std::ranges::find(Reading.CondAlternativeDirectives, Name) != Reading.CondAlternativeDirectives.end()) {
				BracketStarts[Idx] = 0;
				if(DirectiveOpens.empty()) continue;
				const auto [Open, PartnerStart] = DirectiveOpens.back();
				BracketStarts[Idx] = Src.GetNodeAt(Open).GetStart();
				if(!IsEnd) {
					BranchOpens.push_back(Idx);
					if(PartnerStart < BracketStarts[Idx]) ClosedBranches.insert(Idx);
					continue;
				}
				const uint32_t Opener = Relations.Parents.Records[Open].Parent, Outer = Relations.Parents.Records[Opener].Parent;
				const uint32_t Closer = Relations.Parents.Records[Idx].Parent;
				DirectiveOpens.pop_back();
				if(!DirectiveOpens.empty()) DirectiveOpens.back().second = std::min(DirectiveOpens.back().second, PartnerStart);
				BracketMatches[Open] = Idx;
				for(; !BranchOpens.empty() && BranchOpens.back() > Open; BranchOpens.pop_back()) BranchCloses.emplace(BranchOpens.back(), Idx);
				BracketEnds[Open] = Leaf.End;
				// エラーが開いて後のエラーが閉じる条件は，開くエラー自身の範囲で保護出来る為，其のエラーを含む構文だけの右端を開く
				if(
					Outer != std::numeric_limits<uint32_t>::max() && Src.IsError(Src.GetNodeAt(Opener).Node) &&
					Src.IsError(Src.GetNodeAt(Closer).Node)
				) CondReaches[Outer] = std::max(CondReaches[Outer], Leaf.End);
			}
		}
	}
	// 関数の宣言子を確認出来ない定義は，見出が本体の種類（関数の本体か型のメンバーの並びか）を定めず，見出と本体を分けれない（整形仕様 5.4）
	std::unordered_set<uint64_t> MalformedDefs; // 其の様な定義の始まりと終わり
	if(Src.GetReading().ShouldRequireFunctionDeclarator && SyntaxParser::CountMalformedCDefs(Src)) {
		for(const auto &[Start, End] : Relations.MalformedFunctionDefs) MalformedDefs.insert(static_cast<uint64_t>(Start) << 32 | End);
	}
	// 山括弧のタグで内容を区切る並びの中で，タグの開きで始まり閉じを持たないエラーの開きは，次のタグの開きのエラー迄の後の兄弟の最後の閉じのトークンと対を成す（整形仕様 5.4）
	// 其の間の閉じのトークンは何れも本文の `>` と区別出来ず，手前の物を閉じとすると其の後の閉じ迄の本文を独立した単位と読む
	// 後にも其のエラーの中にも閉じの無い開きは，パーサーが開きの名前を読めなければ並びの終わり迄を対とし，名前を読めれば本文の `<` と区別出来ず其のエラーの領域だけを保護する
	std::vector<uint32_t> InnerEnds(Count); // 閉じを持たないタグの開き，前で開いた波括弧を閉じる枝を始める指示，波括弧を開き得るマクロの使用毎の，後の構文を内側に含む範囲の終わり（無ければ０）
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		if(!IsAt(Src.GetNodeAt(Idx), Core::Role::MarkupContainer)) continue;
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		uint32_t CloserStart = 0, CloserEnd = 0;
		for(const ParsedChild &Child : Children | std::views::reverse) {
			const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Child.Relation);
			if(Parts.empty() && !Child.IsMissing && Src.IsTokenSpelling(Child.Node, Core::Role::GreaterThanToken)) {
				if(CloserEnd) continue;
				CloserStart = Child.GetStart();
				CloserEnd = Child.End;
			} else if(
				Src.IsError(Child.Node) && !Parts.empty() && !Parts.front().IsMissing && IsAt(Parts.front(), Core::Role::LessThanToken)
			) {
				if(!IsAt(Parts.back(), Core::Role::GreaterThanToken) && !IsAt(Parts.back(), Core::Role::SelfClosingTagToken)) {
					// 最後の山括弧のトークンが開きのエラーだけを，其のエラーの中で閉じて居ない物とする（先頭の子が開きの為に必ず在る）
					const bool IsOpenTag = IsAt(
						*std::ranges::find_if(
							Parts | std::views::reverse,
							[&IsAt](const ParsedChild &Part) -> bool {
								// 山括弧のトークンかの返戻
								return IsAt(Part, Core::Role::LessThanToken) || IsAt(Part, Core::Role::GreaterThanToken) ||
								IsAt(Part, Core::Role::SelfClosingTagToken);
							}
						),
						Core::Role::LessThanToken
					);
					if(!CloserEnd && IsOpenTag && Parts.size() > 1 && Src.IsError(Parts[1].Node)) CloserStart = CloserEnd = Src.GetNodeAt(Idx).End;
					if(CloserEnd) {
						InnerEnds[Parts.front().Relation] = CloserEnd;
						PartnerStarts[Parts.front().Relation] = CloserStart;
						PartnerEnds[Parts.front().Relation] = CloserEnd;
					}
				}
				CloserStart = CloserEnd = 0;
			}
		}
	}
	// 条件を開く指示で始まる構文の後に在り，其の指示と対を成す独立した `#endif` の終わり（対が無いか，条件コンパイル・エラーの中に在れば無効値）
	const auto GetStrayEndifEnd = [&Src, &Relations, &IsAt, &BracketMatches](const uint32_t Opener) -> std::optional<uint32_t> {
		const uint32_t Match = BracketMatches[Src.GetChildrenAt(Opener).front().Relation];
		// 対の無い指示の返戻
		if(Match == std::numeric_limits<uint32_t>::max()) return std::nullopt;
		const ParsedChild &Host = Src.GetNodeAt(Relations.Parents.Records[Match].Parent);
		// 独立した `#endif` の終わりの返戻
		return IsAt(Host, Core::Role::PreprocCall) && Host.GetStart() >= Src.GetNodeAt(Opener).End ?
		std::optional(Host.End) :
		std::nullopt;
	};
	std::vector<uint32_t> ExtraClosers; // 対の開きの無い波括弧の閉じ（原文の逆順）
	for(size_t Idx = Count; --Idx;) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		// 対の無い波括弧のトークンと，パーサーがトークンを読まずにエラーとした波括弧（文法の定義で其の綴りのトークンが持つ囲みの役割で決める）
		if(
			PartnerStarts[Idx] == std::numeric_limits<uint32_t>::max() && !Node.IsMissing && Children.empty() && (
				IsAt(Node, Core::Role::OpeningBraceToken) || IsAt(Node, Core::Role::ClosingBraceToken) || Src.IsError(Node.Node) &&
				(Src.IsTokenSpelling(Node.Node, Core::Role::OpeningBraceToken) || Src.IsTokenSpelling(Node.Node, Core::Role::ClosingBraceToken))
			)
		) {
			PartnerStarts[Idx] = 0;
			PartnerEnds[Idx] = std::numeric_limits<uint32_t>::max();
			if(Src.IsTokenSpelling(Node.Node, Core::Role::ClosingBraceToken)) ExtraClosers.push_back(static_cast<uint32_t>(Idx));
		}
		// 次の枝の始まりから条件の終わり迄の，対の開きの無い波括弧の閉じは，前の枝も閉じた条件の前の開きを閉じる為，最後の其の閉じ迄が其の開きの内側に在る（整形仕様 5.2，5.4）
		if(
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Close = BranchCloses.find(static_cast<uint32_t>(Idx));
			Close != BranchCloses.end() && ClosedBranches.contains(Close->first)
		) {
			const std::vector<uint32_t>::const_iterator Last = std::ranges::partition_point(
				ExtraClosers,
				[Close](const uint32_t Closer) -> bool {
					// 条件の終わりより後の閉じかの返戻
					return Closer > Close->second;
				}
			);
			if(Last != ExtraClosers.end()) {
				PartnerStarts[Idx] = Src.GetNodeAt(*Last).GetStart();
				InnerEnds[Idx] = PartnerEnds[Idx] = Src.GetNodeAt(*Last).End;
			}
		}
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		if(
			Src.GetReading().HasPreprocMacros && IsAt(Node, Core::Role::PreprocBranch) && !Children.empty() && Children.back().IsMissing
		) {
			std::optional<uint32_t> End = GetStrayEndifEnd(static_cast<uint32_t>(Idx));
			// 囲む条件が終端を取った時は，枝の後に余る波括弧の閉じが，其の条件コンパイルを含む構文を閉じる
			const std::vector<uint32_t>::const_iterator Inner = std::ranges::partition_point(
				ExtraClosers,
				[&Src, &Node](const uint32_t Closer) -> bool {
					// 枝の後に始まる閉じかの返戻
					return Src.GetNodeAt(Closer).GetStart() >= Node.End;
				}
			);
			if(!End && Inner != ExtraClosers.begin()) End = Src.GetNodeAt(*std::prev(Inner)).End;
			CondReaches[Parent] = std::max(CondReaches[Parent], End.value_or(0));
		}
		CondReaches[Parent] = std::max(CondReaches[Parent], CondReaches[Idx]);
		PartnerStarts[Parent] = std::min(PartnerStarts[Parent], PartnerStarts[Idx]);
		PartnerEnds[Parent] = std::max(PartnerEnds[Parent], PartnerEnds[Idx]);
		BracketStarts[Parent] = std::min(BracketStarts[Parent], BracketStarts[Idx]);
		BracketEnds[Parent] = std::max(BracketEnds[Parent], BracketEnds[Idx]);
		if(Idx < Input.WideErrors.size() && Input.WideErrors[Idx] & 6) IsUnbounded[Idx] = true;
		if(IsUnbounded[Idx]) IsUnbounded[Parent] = true;
	}
	uint32_t CodeEnd = 0; // コメントと欠落を除く最後のトークンの終わり
	for(uint32_t Idx = Count; !CodeEnd && Idx;) {
		const ParsedChild &Leaf = Src.GetNodeAt(--Idx);
		if(Src.GetChildrenAt(Idx).empty() && !IsAt(Leaf, Core::Role::Comment) && Leaf.GetStart() < Leaf.End) CodeEnd = Leaf.End;
	}
	// 両端のトークンが対を成す波括弧の構文か
	const auto HasBraceEnds = [&Src, &BraceMatches](const uint32_t Idx) -> bool {
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx);
		// 最初と最後の子の対の返戻
		return Parts.size() > 1 && BraceMatches[Parts.front().Relation] == Parts.back().Relation;
	};
	// 両端のトークンが対を成し，其の閉じを終わりと確定出来る波括弧の構文か
	// 閉じの波括弧の前で終端を失った条件コンパイルの枝は，外側の波括弧の対も入力の終わりも範囲を限らない時だけ，閉じの後の構文へ続き得て，其の閉じを終わりと確定出来ない（整形仕様 5.2，5.4）
	const auto HasBracePair = [&Src, &Relations, &IsAt, &HasBraceEnds, CodeEnd](const uint32_t Idx) -> bool {
		// 両端が対を成さない場合の返戻
		if(!HasBraceEnds(Idx)) return false;
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx);
		const ParsedChild &Last = Parts[Parts.size() - 2];
		const std::span<const ParsedChild> LastParts = Src.GetChildrenAt(Last.Relation);
		// 終端を失った条件コンパイルで終わらない構文と，後にコードの無い構文の返戻
		if(
			!IsAt(Last, Core::Role::PreprocBranch) || LastParts.empty() || !LastParts.back().IsMissing || Src.GetNodeAt(Idx).End >= CodeEnd
		) return true;
		uint32_t Outer = Relations.Parents.Records[Idx].Parent;
		while(Outer != std::numeric_limits<uint32_t>::max() && !HasBraceEnds(Outer)) Outer = Relations.Parents.Records[Outer].Parent;
		// 外側の波括弧の対が範囲を限るかの返戻
		return Outer != std::numeric_limits<uint32_t>::max();
	};
	// 境界を確定した波括弧の対が両端を成す本体か
	const auto IsSettledBody = [&HasBracePair, &IsAt](const ParsedChild &Child) -> bool {
		// 本体の役割を持つ波括弧の構文かの返戻
		return HasBracePair(Child.Relation) && (IsAt(Child, Core::Role::Block) || IsAt(Child, Core::Role::DeclSeq));
	};
	// エラーの中でも独立した単位と為る文・宣言・ディレクティブ・インポートと，本体又は区切で終わる，セレクター・アットキーワードで始まる規則かの判定
	const auto IsStmtUnit = [&IsAt, &Src](const ParsedChild &Child) -> bool {
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Child.Relation);
		// 文の単位の役割又は規則の終わりの境界の有無の返戻
		return IsAt(Child, Core::Role::Decl) || IsAt(Child, Core::Role::ExprStmt) || IsAt(Child, Core::Role::FunctionDef) ||
		IsAt(Child, Core::Role::StmtOnly) || IsAt(Child, Core::Role::TerminatedStmt) || IsAt(Child, Core::Role::Preproc) ||
		IsAt(Child, Core::Role::ImportedPathBinding) || IsAt(Child, Core::Role::NonValDecl) && !IsAt(Child, Core::Role::EmptyStmt) ||
		Src.GetRules().IsWhitespaceSemantic && !Parts.empty() &&
		(IsAt(Parts.back(), Core::Role::Block) || IsAt(Parts.back(), Core::Role::StmtTerminatorToken));
	};
	// 最上位に置ける単位かの判定（前処理のマクロを持つ言語の最上位の式文は，マクロの呼出だけで，他の式文は読めない構文の中に在る）
	const auto IsTopUnit = [&IsAt, &IsStmtUnit, &Src](const ParsedChild &Child) -> bool {
		// 文・宣言の単位で，最上位に置けない式文でないかの返戻
		return IsStmtUnit(Child) && (
			!Src.GetReading().HasPreprocMacros || !IsAt(Child, Core::Role::ExprStmt) || std::ranges::any_of(
				Src.GetChildrenAt(Child.Relation),
				[&IsAt](const ParsedChild &Part) -> bool {
					// 呼出の式かの返戻
					return IsAt(Part, Core::Role::CallExpr);
				}
			)
		);
	};
	// 最上位の並びの末尾を覆う根の直下のエラーは，コメントの他に兄弟を持たないか独立した単位を含む物なら，根自身のエラーと同じく並びを失った物として開く（整形仕様 5.4）
	uint32_t TailError = std::numeric_limits<uint32_t>::max();
	size_t TopCount = 0; // 最上位の名前付のコメントでない子の数
	bool HasTailUnit = false;
	for(const ParsedChild &Child : Src.GetChildrenAt(0)) {
		if(!Child.IsNamed || IsAt(Child, Core::Role::Comment)) continue;
		++TopCount;
		TailError = Src.IsError(Child.Node) ? Child.Relation : std::numeric_limits<uint32_t>::max();
	}
	if(TailError != std::numeric_limits<uint32_t>::max()) {
		HasTailUnit = (!Input.UnclosedTail || Src.GetNodeAt(TailError).End <= *Input.UnclosedTail) &&
		std::ranges::any_of(Src.GetChildrenAt(TailError), IsTopUnit);
		if(!HasTailUnit && TopCount > 1) TailError = std::numeric_limits<uint32_t>::max();
	}
	// 祖先から引き継ぐ境界の固定，後続の本体と，其のエラー自身の範囲で保護出来るエラーの判定（他の領域のエラーに依らないローカルの事実，整形仕様 5.4）
	std::vector<TSNode> Ancestors; // 判定するノードの祖先の経路
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		while(
			!Ancestors.empty() && (Parent == std::numeric_limits<uint32_t>::max() || Ancestors.back().id != Src.GetNodeAt(Parent).Node.id)
		) Ancestors.pop_back();
		IsCloserBorrowed[Idx] = HasBorrowedCloser(Src, Idx, BraceMatches);
		IsLocked[Idx] = IsCloserBorrowed[Idx];
		if(Parent != std::numeric_limits<uint32_t>::max()) {
			const ParsedChild &ParentRecord = Src.GetNodeAt(Parent);
			// 並びへ開くエラーの直下の，境界を確定した本体で終わる構文は，最上位の並びの構文と同じく，中の境界を本体の対が定める（整形仕様 5.4 の表の２行目）
			const bool IsOpenedUnit = HasTailUnit && Parent == TailError && !Children.empty() && IsSettledBody(Children.back());
			IsLocked[Idx] =
			IsLocked[Parent] || Src.IsError(ParentRecord.Node) && !IsOpenedUnit || IsAt(ParentRecord, Core::Role::IndentedBody) ||
			Src.GetReading().HasKeywordClosedBlocks && IsAt(ParentRecord, Core::Role::KeywordBlock) || IsLocked[Idx];
			IsInBlock[Idx] = IsInBlock[Parent] || IsAt(ParentRecord, Core::Role::Block);
		}
		// 回復で落ちたトークンを含む所有者の内側では，見掛の文境界を採用しない
		if(Src.GetReading().CanDropTokensOnRecovery) {
			uint32_t End = Node.GetStart();
			for(const ParsedChild &Child : Children) {
				const uint32_t Start = Child.GetStart();
				if(End < Start) {
					IsLocked[Idx] =
					Src.GetCodeText().substr(End, Start - End).find_first_not_of(" \t\r\n;") != std::string_view::npos || IsLocked[Idx];
				}
				End = Child.End;
			}
		}
		// 文・宣言の並びの子，条件コンパイルの枝の子と，関数の宣言子を確認出来ない定義の部品は，後の本体の見出でない
		const bool CanHaveHeader =
		Parent != std::numeric_limits<uint32_t>::max() && !IsAt(Node, Core::Role::StmtHost) && !IsAt(Node, Core::Role::DeclSeq) &&
		!IsAt(Node, Core::Role::PreprocBranch) && !MalformedDefs.contains(static_cast<uint64_t>(Node.GetStart()) << 32 | Node.End);
		size_t HeaderEnd = CanHaveHeader ? Children.size() : 0; // 最後の本体の前の部品の数
		while(HeaderEnd && !IsSettledBody(Children[HeaderEnd - 1])) --HeaderEnd;
		if(HeaderEnd) --HeaderEnd;
		// 単独の行に在る見出の先頭の型の名前は，其れだけで完結するマクロの呼出とも読め，後の改行が読みを決める（整形仕様 5.2，5.4）
		// 次の部品がエラーを含めば，其の部品の保護が改行を保つ
		const ParsedChild *const Next = HeaderEnd && Src.GetReading().HasPreprocMacros && IsAt(Children.front(), Core::Role::TypeName) ?
		SyntaxParser::GetNextCodeSibling(Src, Children.front().Relation) :
		nullptr;
		const bool HasUncertainHead = Next && !Next->HasError && Src.FindLineBreak(Children.front().End, Next->GetStart());
		// 先頭の名前が見出に属すると確定出来ない構文，見出の中のトークンの対が見出の外に及ぶ構文と，終わりを確定出来ないエラーを見出に持つ構文は，見出と本体の境界を確定出来ない
		const bool HasSettledHeader = !HasUncertainHead && std::ranges::all_of(
			Children.first(HeaderEnd),
			[&](const ParsedChild &Child) -> bool {
				// 本体・コメントか，境界を確定出来る部品かの返戻
				return IsSettledBody(Child) || IsAt(Child, Core::Role::Comment) ||
				!IsUnbounded[Child.Relation] && std::min(PartnerStarts[Child.Relation], BracketStarts[Child.Relation]) >= Node.GetStart() &&
				std::max(PartnerEnds[Child.Relation], BracketEnds[Child.Relation]) <= Children[HeaderEnd].GetStart();
			}
		);
		bool IsFollowingBody = false;
		for(size_t Idx = Children.size(); Idx;) {
			const ParsedChild &Child = Children[--Idx];
			// エラーを持つ開始タグは，終わりを確定出来れば要素の内容の見出で，属性が内容の言語を決める埋込の要素は要素の全体を単位とする（整形仕様 5.4，5.6）
			IsHeaderPart[Child.Relation] = HasSettledHeader && Idx < HeaderEnd ||
			IsAt(Child, Core::Role::StartTag) && Child.HasError && !IsAt(Node, Core::Role::EmbeddedCodeElement) &&
			HasSettledTagEnd(Src.GetView(Child.Node));
			// 部品の中のトークンの対が部品の外に及ぶ物と，終わりを確定出来ないエラーを含む物は，部品の境界を確定出来ない
			IsHeaderPart[Child.Relation] = !IsAt(Child, Core::Role::Comment) && !IsUnbounded[Child.Relation] &&
			std::min(PartnerStarts[Child.Relation], BracketStarts[Child.Relation]) >= Child.GetStart() &&
			std::max(PartnerEnds[Child.Relation], BracketEnds[Child.Relation]) <= Child.End && IsHeaderPart[Child.Relation];
			IsFollowingBodyPart[Child.Relation] = IsFollowingBody && !IsHeaderPart[Child.Relation];
			if(!IsAt(Child, Core::Role::Comment)) IsFollowingBody = IsAt(Child, Core::Role::StmtHost);
		}
		// 前処理のマクロを持つ言語のラベルと `case` は文のブロックの中だけに置ける為，外の物は読めない構文の断片で，後の構文との境界を確定出来ない（整形仕様 5.4）
		if(IsAt(Node, Core::Role::SectionHeader) && (IsInBlock[Idx] || !Src.GetReading().HasPreprocMacros)) {
			bool IsHeaderClosed = false;
			for(const ParsedChild &Child : Children) {
				// 解析用に補った終端だけの文は，出力の位置を持たない
				IsSectionItem[Child.Relation] = IsHeaderClosed && Src.OffsetInInput(Child.GetStart()) < Src.OffsetInInput(Child.End, true);
				IsHeaderClosed = IsHeaderClosed || !Child.IsMissing &&
				(IsAt(Child, Core::Role::ColonToken) || Src.GetRules().DoesCaseOpenWithStmtEnd && IsAt(Child, Core::Role::StmtTerminatorToken));
			}
		}
		// 其のエラー自身の範囲だけで保護出来るエラー（波括弧の対を跨ぐエラーは，其の範囲で対を閉じれない）と，実在する宣言の区切で範囲を限定出来る初期値の欠落
		// 其の様なエラーの内側は，自身の境界を確定出来ないエラーを除き，最外のエラーの領域が保護する
		// 根のエラーと，独立した単位を含んで並びの末尾を覆うエラーは，最上位の並びを失った物で，前後の確定出来る最上位の構文単位の間を保護する為に除く（整形仕様 5.4 の表の３行目）
		HasLocalError[Idx] = Parent != std::numeric_limits<uint32_t>::max() && !(HasTailUnit && Idx == TailError) && (
			HasLocalError[Parent] && (Idx >= Input.WideErrors.size() || !Input.WideErrors[Idx]) || !IsLocked[Idx] && (
				!Node.IsMissing && Src.IsError(Node.Node) && (Idx >= Input.WideErrors.size() || !Input.WideErrors[Idx]) && (
					PartnerStarts[Idx] == std::numeric_limits<uint32_t>::max() ||
					PartnerStarts[Idx] >= Node.GetStart() && PartnerEnds[Idx] <= Node.End
				) || Node.IsMissing && SyntaxParser::IsLocalMissingValue(Src, Node.Node, Ancestors)
			)
		);
		Ancestors.push_back(Node.Node);
	}
	// 節見出を取り込んだエラーか（節は，文の終端を越えて，後の兄弟の文も所有する）
	const auto HasSectionLabel = [&Src, &IsAt](const ParsedChild &Child) -> bool {
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Child.Relation);
		const std::span<const ParsedChild>::iterator Label = std::ranges::find_if(
			Parts,
			[&Src](const ParsedChild &Part) -> bool {
				const std::string_view Text = Src.GetView(Part.Node);
				// `case` か既定節の語かの返戻
				return Src.GetProfile().IsSpelling(Text, Core::Word::Case) || Src.GetProfile().IsSpelling(Text, Core::Word::Default);
			}
		);
		// 節を始める語の後に見出の区切を持つエラーかの返戻
		return Src.IsError(Child.Node) && std::any_of(
			Label,
			Parts.end(),
			[&IsAt](const ParsedChild &Part) -> bool {
				// 見出の区切かの返戻
				return IsAt(Part, Core::Role::ColonToken);
			}
		);
	};
	std::vector<bool> HasBoundedHeader(Count); // 末尾だけが欠け，後に続く実在の本体の開きで終わりを確定出来るセレクターの並びか
	for(size_t Idx = Count; Idx;) {
		--Idx;
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		if(
			IsAt(Node, Core::Role::SelectorList) && !IsAt(Node, Core::Role::SpacedValue) && !Children.empty() &&
			Children.back().IsMissing && std::ranges::none_of(
				Children.first(Children.size() - 1),
				[](const ParsedChild &Child) -> bool {
					// 末尾より前の破損の有無の返戻
					return Child.IsMissing || Child.HasError;
				}
			)
		) {
			const ParsedChild *const Body = SyntaxParser::GetNextCodeSibling(Src, static_cast<uint32_t>(Idx));
			HasBoundedHeader[Idx] = Body && !Body->IsMissing && IsAt(*Body, Core::Role::Block);
		}
		const bool IsBroken = IsCloserBorrowed[Idx] || Node.IsMissing || Src.IsError(Node.Node) ||
		Src.HasEmptyBlock() && IsAt(Node, Core::Role::IndentedBody) && Node.GetStart() == Node.End;
		// パーサーが補った終端の `;` の前の兄弟は，其の `;` で閉じる文・宣言の途中で終わり，右端を確定出来ない
		for(size_t Child = 1, Prev = std::numeric_limits<size_t>::max(); Child < Children.size(); ++Child) {
			if(!IsAt(Children[Child - 1], Core::Role::Comment)) Prev = Child - 1;
			if(
				Children[Child].IsMissing && IsAt(Children[Child], Core::Role::StmtTerminatorToken) &&
				Prev != std::numeric_limits<size_t>::max()
			) {
				const uint32_t Relation = Children[Prev].Relation;
				HasBreakage[Relation] = IsNodeUnsettled[Relation] = IsRightBroken[Relation] = HasBrokenEdge[Relation] = true;
			}
		}
		// 其の領域だけで保護出来るエラーは，含む構文の境界を変えない
		const bool IsUnreadable = UnreadableOwners.contains(Src.OffsetInInput(Node.GetStart()));
		HasBreakage[Idx] = IsBroken || IsUnreadable;
		IsNodeUnsettled[Idx] = IsBroken && !HasLocalError[Idx] || IsUnreadable;
		for(const ParsedChild &Child : Children) if(HasBreakage[Child.Relation]) HasBreakage[Idx] = true;
		// 終端の欠落の直後の本体と，最初の枝が本体で始まる条件コンパイル（左端の境界も確定出来ない）は，直前の文との境界を確定出来ない
		for(size_t Child = 0, Prev = std::numeric_limits<size_t>::max(); Child < Children.size(); ++Child) {
			if(IsAt(Children[Child], Core::Role::Comment)) continue;
			if(Prev != std::numeric_limits<size_t>::max() && IsRightBroken[Children[Prev].Relation]) {
				const uint32_t Relation = Children[Child].Relation;
				uint32_t Lead = Relation;
				while(IsAt(Src.GetNodeAt(Lead), Core::Role::PreprocBranch)) {
					const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Lead);
					const std::span<const ParsedChild>::iterator Body = std::ranges::find_if(
						Parts,
						[&Src, &Lead, &IsAt](const ParsedChild &Part) -> bool {
							// 見出とコメントでない名前付の子かの返戻
							return Part.IsNamed && !IsAt(Part, Core::Role::Comment) && !Src.IsHeaderField(Src.GetNodeAt(Lead).Node, Part.Node);
						}
					);
					if(Body == Parts.end()) break;
					Lead = Body->Relation;
				}
				if(IsAt(Src.GetNodeAt(Lead), Core::Role::Block)) {
					HasBreakage[Relation] = IsNodeUnsettled[Relation] = true;
					if(Lead != Relation) IsLeftBroken[Relation] = HasBrokenEdge[Relation] = true;
				}
			}
			Prev = Child;
		}
		// 端の子の同じ側の端だけが其のノードの境界を成す（内側の欠落は実在する両端の間に閉じる）
		IsLeftBroken[Idx] = IsBroken || !Children.empty() && IsLeftBroken[Children.front().Relation];
		// 終わりを確定出来ないエラー（受理検査のマーカー）を持つ構文も，実在する終端で終わり，内側の括弧の対が全て其の終端より前で閉じれば，終わりを確定出来る（節の外で節見出を取り込んだ構文を除く，整形仕様 5.4）
		HasOpenEnd[Idx] = std::ranges::any_of(
			Children,
			[&Input](const ParsedChild &Child) -> bool {
				// 終わりを確定出来ないマーカーの子かの返戻
				return Child.Relation < Input.WideErrors.size() && Input.WideErrors[Child.Relation] & 2;
			}
		) && (
			Children.back().IsMissing || !IsAt(Children.back(), Core::Role::StmtTerminatorToken) ||
			std::max(PartnerEnds[Idx], BracketEnds[Idx]) > Node.End ||
			Idx && !IsAt(Src.GetNodeAt(Relations.Parents.Records[Idx].Parent), Core::Role::SectionHeader) &&
			std::ranges::any_of(Children, HasSectionLabel)
		);
		// 終わりを確定出来ない最上位でない構文は，右端を確定出来ない（最上位の物は後の兄弟迄を単位とする）
		IsRightBroken[Idx] = IsBroken || !Children.empty() && !HasBoundedHeader[Idx] && IsRightBroken[Children.back().Relation] ||
		Relations.Parents.Records[Idx].Parent && HasOpenEnd[Idx];
		HasBrokenEdge[Idx] = IsLeftBroken[Idx] || IsRightBroken[Idx];
		HasMissingTerminator[Idx] = Node.IsMissing && IsAt(Node, Core::Role::StmtTerminatorToken) ||
		!Children.empty() && HasMissingTerminator[Children.back().Relation];
	}
	// 終端を欠く条件コンパイルと，エラーが開いて後のエラーが閉じる条件は，対応する `#endif` か余る波括弧の閉じを含む構文迄右端を確定出来ない（整形仕様 5.4）
	for(uint32_t Idx = 0; Idx < Count; ++Idx) if(CondReaches[Idx] > Src.GetNodeAt(Idx).End) {
		HasBreakage[Idx] = IsNodeUnsettled[Idx] = IsRightBroken[Idx] = HasBrokenEdge[Idx] = true;
	}
	// 本体の中で始まりの境界を確定出来るエラー・文の，本体の終わり迄の後の兄弟を含む保護単位の終わり
	std::unordered_map<uint32_t, uint32_t> BodyTailEnds;
	// 閉じない本文（閉じの無いコメント・終端の無い本文）の末尾を原文の終わり迄覆う読取不能な範囲の開きと，其の範囲の修復前の終わり（無ければ０）
	// 読みが分かれる行継続の範囲は，原文の終わり迄及んでも閉じない本文でない為に含めない
	uint32_t OpenTail = 0, OpenTailReach = 0;
	const uint32_t InputEnd = Src.OffsetInInput(static_cast<uint32_t>(Src.GetCodeText().size()));
	for(const auto &[Start, End] : SpanEnds) if(
		Input.UnclosedTail && Start <= Src.OffsetInInput(*Input.UnclosedTail) && End >= InputEnd && (!OpenTailReach || Start < OpenTail)
	) {
		OpenTail = Start;
		OpenTailReach = End;
	}
	// 其の開きで始まる最小の名前付のノード（前順で最後の物）と，其のノードが単位に為った時の其のノード（無ければ０）
	// 開きより前に始まるノードは，開きの前を其のノードの読みで読んだ範囲を含み，範囲が其のノードの始まりを定めない為に含めない
	uint32_t OpenTailHead = 0, SpanHead = 0;
	if(OpenTailReach) for(uint32_t Idx = 1; Idx < Count; ++Idx) {
		if(Src.GetNodeAt(Idx).IsNamed && Src.OffsetInInput(Src.GetNodeAt(Idx).GetStart()) == OpenTail) OpenTailHead = Idx;
	}
	// 閉じたリテラルへ換えて読んだ閉じないリテラルか（同じ行の後へトークンを置けない為，其れだけを単位とせず，含む文・宣言を単位とする）
	const auto IsUnclosedLine = [&Input](const ParsedChild &Node) -> bool {
		// 開きの位置の一致の返戻
		return std::ranges::binary_search(Input.UnclosedLines, Node.GetStart(), {}, &std::pair<uint32_t, uint32_t>::first);
	};
	// 最上位のエラー（インデントでブロックを成す文法）と，見出が実在するエラーを含む条件コンパイルだけを開き，式・関数・本体の内部は其の所有者に残す
	// 条件コンパイルの本体の宣言は翻訳単位の最上位の宣言で，分岐の境界はディレクティブの論理行で確定する（整形仕様 5.2）
	std::vector<uint32_t> Pending, Sequence; // 並びへ開く前の物 // 境界を確定した条件コンパイルも開いた，原文順の並び
	std::vector<bool> IsOpened(Count); // 子を並びへ開いたノード
	std::vector<uint32_t> SeqStarts(Count, std::numeric_limits<uint32_t>::max()); // 並びへ開いた条件コンパイルの見出の終わり（見出が無ければ０）
	for(const ParsedChild &Child : Src.GetChildrenAt(0) | std::views::reverse) Pending.push_back(Child.Relation);
	while(!Pending.empty()) {
		const uint32_t Relation = Pending.back();
		Pending.pop_back();
		const TSNode Node = Src.GetNodeAt(Relation).Node;
		IsOpened[Relation] = (Src.GetReading().HasIndentBlocks || Relation == TailError) && Src.IsError(Node) ||
		Src.GetReading().HasPreprocMacros && HasBreakage[Relation] && !IsLeftBroken[Relation] &&
		Src.Is(Node, Core::Role::PreprocBranch);
		Sequence.push_back(Relation);
		if(!IsOpened[Relation]) continue;
		const bool IsBranch = Src.Is(Node, Core::Role::PreprocBranch);
		if(IsBranch) SeqStarts[Relation] = 0;
		for(const ParsedChild &Child : Src.GetChildrenAt(Relation) | std::views::reverse) {
			Pending.push_back(Child.Relation);
			if(IsBranch && Src.IsHeaderField(Node, Child.Node)) SeqStarts[Relation] = std::max(SeqStarts[Relation], Child.End);
		}
	}
	// 並びへ開いた条件コンパイルの見出より後の子は，最上位の並びの構文で，其の条件コンパイルの単位に属さない（整形仕様 5.2，5.4）
	const auto GetOuterOwner = [&Src, &Relations, &Owners, &SeqStarts](const uint32_t Idx) -> uint32_t {
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		// 最上位の並び又は親の単位の返戻
		return Src.GetNodeAt(Idx).IsNamed && Src.GetNodeAt(Idx).GetStart() >= SeqStarts[Parent] ? 0 : Owners[Parent];
	};
	// 祖先の最小単位を各ノードへ１度だけ伝播
	for(uint32_t Idx = 1; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		const ParsedChild &ParentRecord = Src.GetNodeAt(Parent);
		Owners[Idx] = GetOuterOwner(Idx);
		// 原文の終わり迄及ぶ範囲の開きより後で其の範囲の中に始まるノードは，処理系がコメント・本文と読む字をパーサーが読んだ構文で，其の開きで始まるノードの単位に属する（整形仕様 5.4，9.1）
		if(SpanHead && Src.OffsetInInput(Node.GetStart()) > OpenTail && Src.OffsetInInput(Node.GetStart()) < OpenTailReach) {
			Owners[Idx] = SpanHead;
			continue;
		}
		// 両端がトークンの対を成す波括弧の文・宣言・メンバーの並びの本体（関数・制御の本体のブロックを含む）と，単一のルート値の文法の値は，内側のエラーに依らず境界を確定出来る
		// 文・宣言を持つ文法の式の波括弧（オブジェクトのリテラル等）は，其の式を含む文・宣言を単位とする
		const bool IsBraceUnit =
		HasBracePair(Idx) && (IsAt(Node, Core::Role::DeclSeq) || IsAt(Node, Core::Role::Block) || Src.GetReading().HasSingleRootVal);
		// 宣言の並び又は最上位でコメントと誤読し，不正な宣言・規則の全体としてトークンの範囲を確定したコードと，後続の行へ及ぶ読取不能なコメントの判定
		// 後続の行へ及ぶコメントは，両端の波括弧で境界を確定出来るメンバーの並びの中でも其のコメントを単位とする（整形仕様 5.4）
		const bool IsInBracePair = HasBracePair(Parent);
		const bool IsMisreadComment = IsAt(Node, Core::Role::Comment) && (
			(!Parent || IsAt(ParentRecord, Core::Role::Block)) && UnreadableOwners.contains(Src.OffsetInInput(Node.GetStart())) &&
			Src.IsMisreadCode(Node) ||
			(!Parent || IsAt(ParentRecord, Core::Role::Block) || IsInBracePair) && SpanEnds.contains(Src.OffsetInInput(Node.GetStart()))
		);
		// 閉じない本文の開きから原文の終わり迄の読取不能な範囲は，処理系が其の開きから後を全て１つのトークンと読み，範囲が単位の始まりと終わりを定める為，其の開きで始まる最小の名前付のノードは，ノードの種類と破損に依らず其の単位とする（整形仕様 5.4，9.1）
		const bool IsOpenTailStart = Idx == OpenTailHead;
		IsLocalUnit[Idx] = !LocalExprs.empty() &&
		LocalExprs.contains(static_cast<uint64_t>(Src.OffsetInInput(Node.GetStart())) << 32 | Src.OffsetInInput(Node.End));
		// 破損の無い名前付のノードと閉じない本文の開きで始まる最小の名前付のノードは，最上位・列挙の並び又は境界を確定出来る親の下で其のノードだけを保護の単位とする
		// 本体の前の部品は，エラー自身も其の部品だけを単位とする
		// 文の並びの直下の読めない記号のトークンは，文の位置を占める物として，名前付のノードと同じく其のトークンだけを単位とする
		if(
			(Node.IsNamed || IsAt(ParentRecord, Core::Role::StmtHost) && Src.IsUnreadOperand(Node.Node)) && (
				IsOpenTailStart || Src.IsError(Node.Node) && IsHeaderPart[Idx] || !Src.IsError(Node.Node) && !HasBrokenEdge[Idx] &&
				(!IsAt(Node, Core::Role::Comment) || IsAt(Node, Core::Role::UnsupportedComment) || IsMisreadComment)
			) && !Node.IsMissing && (
				!Parent || IsAt(Node, Core::Role::EnumeratorSeq) || !IsLocked[Idx] && (
					IsBraceUnit || IsHeaderPart[Idx] || IsLocalUnit[Idx] || HasBoundedHeader[Idx] || IsAt(ParentRecord, Core::Role::DeclSeq) ||
					IsAt(ParentRecord, Core::Role::StmtHost) || IsSectionItem[Idx] ||
					!Node.HasError && (IsAt(Node, Core::Role::NumLiteral) || IsAt(Node, Core::Role::QuotedStr) && !IsUnclosedLine(Node)) ||
					IsAt(ParentRecord, Core::Role::PreprocBranch) && !Src.IsHeaderField(ParentRecord.Node, Node.Node) ||
					IsAt(ParentRecord, Core::Role::MarkupContainer) &&
					(IsAt(Node, Core::Role::MarkupContainer) || IsAt(Node, Core::Role::MarkupText))
				)
			)
		) {
			Owners[Idx] = Idx;
			// 閉じない本文の開きで始まるノードの単位の記録
			if(IsOpenTailStart) SpanHead = Idx;
		} else if(
			const bool IsEndMissing = HasMissingTerminator[Idx] && !IsLeftBroken[Idx];
			!Node.IsMissing &&
			(Src.IsError(Node.Node) ? Idx < Input.WideErrors.size() && Input.WideErrors[Idx] == 4 : HasOpenEnd[Idx] || IsEndMissing)
		) {
			// 終わりだけを確定出来ないエラー・文を閉じる対を成す波括弧の本体は，其の親か，親が其の本体の唯一の名前付の子の文の並びの時は其の本体
			const uint32_t Outer = Relations.Parents.Records[Parent].Parent;
			const bool IsInBodySeq = !IsAt(ParentRecord, Core::Role::Block) && IsAt(ParentRecord, Core::Role::StmtHost) &&
			Outer != std::numeric_limits<uint32_t>::max() && IsAt(Src.GetNodeAt(Outer), Core::Role::Block) && std::ranges::count_if(
				Src.GetChildrenAt(Outer),
				[](const ParsedChild &Child) -> bool {
					// 名前付の子かの返戻
					return Child.IsNamed;
				}
			) == 1;
			const uint32_t Body = IsInBodySeq ? Outer : Parent;
			if(
				Owners[Body] != Body || !(IsAt(Src.GetNodeAt(Body), Core::Role::Block) || IsEndMissing && IsSettledBody(Src.GetNodeAt(Body))) ||
				PartnerStarts[Idx] != std::numeric_limits<uint32_t>::max() &&
				(PartnerStarts[Idx] < Node.GetStart() || PartnerEnds[Idx] > Src.GetNodeAt(Body).End)
			) continue;
			// 本体の文の並びの中のエラー・文の，前のコメント・文の終端でない兄弟と，本体の閉じの前の最後の兄弟
			const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Parent);
			size_t Before = Relations.Parents.Records[Idx].Slot - Relations.Parents.Records[Parent].Begin;
			while(
				Before && (
					IsAt(Siblings[Before - 1], Core::Role::Comment) ||
					!Siblings[Before - 1].IsNamed && !Siblings[Before - 1].IsMissing && IsAt(Siblings[Before - 1], Core::Role::StmtTerminatorToken)
				)
			) --Before;
			const ParsedChild *const Prev = Before ? &Siblings[Before - 1] : nullptr;
			// 前は本体の開き（文の並びの先頭を含む）又は破損の無い完結した文（パーサーが終端を補った文は右端を確定出来ない）で，予約語を含み終わりを確定出来ないエラーでも，始まりの境界は確定する
			const bool IsPrevSettled = Prev ?
			Before == 1 && !Prev->IsNamed && !IsInBodySeq ||
			Prev->IsNamed && !Prev->IsMissing && !HasBreakage[Prev->Relation] && !IsRightBroken[Prev->Relation] :
			IsInBodySeq;
			// 始まりの境界を確定出来るエラー・文は，其処から本体の閉じの前迄を保護の単位とし，前の完結した文を単位の外に残す（整形仕様 5.4 の最小の単位）
			if(IsPrevSettled) {
				Owners[Idx] = Idx;
				const ParsedChild &Last =
				!IsInBodySeq && Siblings.size() > 1 && !Siblings.back().IsNamed ? Siblings[Siblings.size() - 2] : Siblings.back();
				if(Last.Relation != Idx) BodyTailEnds[Idx] = Last.End;
			}
		}
	}
	// パーサーがディレクティブと読めずエラーへ入れた前処理の論理行の，原文順の始まりと，行の中で始まる最後のコードの終わり，行の中で始まる最後の文・宣言の始まり（無ければ０）
	struct DirectiveSpan {
		uint32_t Start;
		uint32_t End;
		uint32_t StmtStart;
	};
	std::vector<DirectiveSpan> UnreadLines;
	std::vector<bool> IsListItem(Input.DirectiveLines.empty() ? 0 : Count); // 文・宣言の並びの直下（条件コンパイルの枝を含む）に在るか
	for(uint32_t Idx = 1, LineEnd = 0; Idx < IsListItem.size(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		const ParsedChild &ParentRecord = Src.GetNodeAt(Parent);
		IsListItem[Idx] = !Parent || IsAt(ParentRecord, Core::Role::StmtHost) || IsAt(ParentRecord, Core::Role::DeclSeq) ||
		IsListItem[Parent] && IsAt(ParentRecord, Core::Role::PreprocBranch);
		if(Node.IsMissing || IsAt(Node, Core::Role::Comment)) continue;
		if(Node.GetStart() < LineEnd) {
			if(Src.GetChildrenAt(Idx).empty()) UnreadLines.back().End = std::max(UnreadLines.back().End, Node.End);
			if(Node.IsNamed && IsListItem[Idx]) UnreadLines.back().StmtStart = Node.GetStart();
			continue;
		}
		if(!Src.GetChildrenAt(Idx).empty() || !Src.IsError(ParentRecord.Node)) continue;
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator Line = std::ranges::lower_bound(
			std::as_const(Input.DirectiveLines),
			Src.OffsetInInput(Node.GetStart()),
			{},
			&std::pair<uint32_t, uint32_t>::first
		);
		if(Line == Input.DirectiveLines.end() || Line->first != Src.OffsetInInput(Node.GetStart())) continue;
		LineEnd = GetCodeOffset(Src, Line->second);
		UnreadLines.push_back({Node.GetStart(), Node.End, 0});
	}
	// 最外のエラーと，パーサーが欠落と報告しない空の本体の所有者の選択
	std::unordered_map<uint32_t, uint32_t> UnitEnds(BodyTailEnds); // 後続の兄弟を含む保護単位の終わり
	std::vector<std::pair<uint32_t, uint32_t>> LocalRanges; // 投影が保護する最外のローカルのエラーの原文順の範囲
	std::vector<TSNode> Path;
	uint32_t LocationOwner = 0;
	bool HasIssueError = false;
	uint32_t BranchEnd = 0; // 並びへ開いた条件コンパイルの終わりの最大
	std::ptrdiff_t BranchErrors = 0; // 並びへ開いた条件コンパイルの中で，構文の境界を確定出来ないエラーの数
	// 論理行と異なる範囲に誤読した見出（別の構文と読んだ論理行の残りを含む）だけを単位とする条件コンパイルの，見出の終わり
	// 見出より後の構文は其の単位に属さず，自身の境界と保護を持つ（整形仕様 5.4）
	std::unordered_map<uint32_t, uint32_t> HeaderEnds;
	// 保護単位を加える処理（見出の中で終わる理由は，見出だけの単位が覆う）
	const auto AddUnit = [&Initial, &UnitEnds, &HeaderEnds](const uint32_t Owner, const uint32_t ReasonEnd) -> void {
		const std::unordered_map<uint32_t, uint32_t>::const_iterator Header = HeaderEnds.find(Owner);
		if(Header == HeaderEnds.end() || ReasonEnd > Header->second || UnitEnds.contains(Owner)) Initial.push_back(Owner);
		// 終了
		return;
	};
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		if(
			Owners[Idx] == Idx && IsAt(Node, Core::Role::PreprocBranch) && UnreadableOwners.contains(Src.OffsetInInput(Node.GetStart()))
		) {
			uint32_t HeaderEnd = Node.GetStart();
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Span = SpanEnds.find(Src.OffsetInInput(HeaderEnd));
			for(const ParsedChild &Child : Src.GetChildrenAt(Idx)) {
				if(Src.IsHeaderField(Node.Node, Child.Node) || Span != SpanEnds.end() && Src.OffsetInInput(Child.GetStart()) < Span->second) {
					HeaderEnd = std::max(HeaderEnd, Child.End);
				}
			}
			if(HeaderEnd > Node.GetStart()) HeaderEnds.emplace(Idx, HeaderEnd);
		}
		if(SeqStarts[Idx] != std::numeric_limits<uint32_t>::max()) BranchEnd = std::max(BranchEnd, Node.End);
		while(!Path.empty() && (Parent == std::numeric_limits<uint32_t>::max() || Path.back().id != Src.GetNodeAt(Parent).Node.id)) {
			Path.pop_back();
		}
		// 問題の位置を含むノード（幅０のノードは其の位置に在る物だけ）
		const bool HasIssue = Src.IssueOffset && Node.GetStart() <= *Src.IssueOffset &&
		(*Src.IssueOffset < Node.End || Node.GetStart() == Node.End && Node.GetStart() == *Src.IssueOffset);
		if(HasIssue) LocationOwner = Owners[Idx];
		// 同じ位置で始まる祖先と子孫の内，其の範囲で境界を確定出来る構文を単位とした後は，其の内側で単位を替えない
		if(
			const std::unordered_map<uint32_t, uint32_t>::iterator Found = UnreadableOwners.find(Src.OffsetInInput(Node.GetStart()));
			Found != UnreadableOwners.end() && !IsLocalUnit[Found->second]
		) Found->second = Owners[Idx];
		if(
			const bool IsEmptyBody = Src.HasEmptyBlock() && IsAt(Node, Core::Role::IndentedBody) && Node.GetStart() == Node.End;
			IsEmptyBody || SyntaxParser::IsBrokenNode(Src, Node.Node, Path)
		) {
			HasIssueError = HasIssueError || HasIssue;
			// 其の領域だけで保護出来るエラーは，広げた保護単位を持たず，投影が其のエラーの領域だけを保護する
			if(HasLocalError[Idx]) {
				if(Parent == std::numeric_limits<uint32_t>::max() || !HasLocalError[Parent]) {
					LocalRanges.emplace_back(Node.GetStart(), Node.End);
				}
				Path.push_back(Node.Node);
				continue;
			}
			uint32_t Owner = Owners[Idx];
			if(HasMissingTerminator[Owner] && IsFollowingBodyPart[Owner]) Owner = GetOuterOwner(Owner);
			// 本体と同じ記号で始まる後の兄弟を本体と読める最上位の関数と，見出の中で開いた条件コンパイルの枝で本体を選ぶ最上位の関数（受理検査のマーカー）は，終わりを其の兄弟又は対応する `#endif` の終わり迄広げた単位とし，前後の確定出来る最上位の構文単位の間を保護する（整形仕様 5.4）
			if(Idx < Input.WideErrors.size() && Input.WideErrors[Idx] & 2 && Owner && !Relations.Parents.Records[Owner].Parent) {
				const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx);
				if(!Parts.empty() && IsAt(Parts.front(), Core::Role::PreprocDirectiveOpen)) {
					if(const std::optional<uint32_t> TerminatorEnd = GetStrayEndifEnd(Idx)) {
						UnitEnds[Owner] = std::max(UnitEnds[Owner], *TerminatorEnd);
					}
				} else if(Owner == Relations.Parents.Records[Idx].Parent && HasOpenEnd[Owner]) {
					if(const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Owner)) {
						UnitEnds[Owner] = std::max(UnitEnds[Owner], Next->End);
					}
				}
			}
			if(!Owner && Node.GetStart() < BranchEnd) ++BranchErrors;
			AddUnit(Owner, Node.End);
		}
		Path.push_back(Node.Node);
	}
	if(Src.IssueOffset && !HasIssueError) {
		if(
			LocationOwner && Src.GetReading().HasPreprocMacros && Input.UnreadableOffsets.empty() &&
			!Relations.Parents.Records[LocationOwner].Parent
		) LocationOwner = 0;
		AddUnit(LocationOwner, *Src.IssueOffset + 1);
	}
	// 保護単位を後へ続く範囲の終わり迄広げる処理
	// 範囲の終わり迄に始まる後続の兄弟を同じ単位へ含め，範囲が親の終わりを越えるか親の閉じのトークンへ及ぶ時は，親を含む外側の単位から始める
	// 見出の部品は，後の本体へ及び得る範囲を含めれない
	const auto Extend = [&Src, &Relations, &Owners, &UnitEnds, &IsHeaderPart](uint32_t Owner, const uint32_t End) -> uint32_t {
		while(Owner && IsHeaderPart[Owner] && Src.GetNodeAt(Owner).End < End) Owner = Owners[Relations.Parents.Records[Owner].Parent];
		for(
			uint32_t Parent = Relations.Parents.Records[Owner].Parent;
			Owner && Parent && Src.GetNodeAt(Owner).End < End &&
			(Src.GetNodeAt(Parent).End < End || Src.GetNodeAt(Parent).End == End && !Src.GetChildrenAt(Parent).back().IsNamed);
			Parent = Relations.Parents.Records[Owner].Parent
		) Owner = Owners[Parent];
		if(Owner && End > Src.GetNodeAt(Owner).End) UnitEnds[Owner] = std::max(UnitEnds[Owner], End);
		// 範囲を含む保護単位の返戻
		return Owner;
	};
	for(const uint32_t Offset : Input.UnreadableOffsets) {
		uint32_t Owner = UnreadableOwners.at(GetAnchor(Offset));
		// 読取不能な文と後続の本体の境界を証明出来なければ，同じ外側の単位へ広げる
		if(IsFollowingBodyPart[Owner]) Owner = GetOuterOwner(Owner);
		// 終わりを確定出来ない最上位の単位（予約語を名前と読んだ定義）は，後の兄弟の終わり迄を単位とする
		if(HasOpenEnd[Owner] && !Relations.Parents.Records[Owner].Parent) {
			if(const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Owner)) {
				UnitEnds[Owner] = std::max(UnitEnds[Owner], Next->End);
			}
		}
		// 保護単位の終わりを越えて後続へ及ぶ範囲の終わり（無ければ０）
		const std::unordered_map<uint32_t, uint32_t>::const_iterator Span = SpanEnds.find(Offset);
		const uint32_t SpanEnd = Span == SpanEnds.end() ? 0 : GetCodeOffset(Src, Span->second);
		Owner = Extend(Owner, SpanEnd);
		// 条件コンパイルの始まりに在る理由は，見出其の物の誤読とする
		const bool IsInner = HeaderEnds.contains(Owner) && Src.OffsetInInput(Src.GetNodeAt(Owner).GetStart()) != Offset;
		AddUnit(Owner, IsInner ? std::max(SpanEnd, GetCodeOffset(Src, Offset) + 1) : 0);
	}
	// 保護単位の中で開く，行を跨げない閉じないリテラルは，其の行の残りをパーサーが単位の外の構文と読んでも，行の終わり迄を同じ単位へ含める（整形仕様 5.4，5.6）
	for(uint32_t &Owner : Initial) {
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::ranges::lower_bound(Input.UnclosedLines, Src.GetNodeAt(Owner).End, {}, &std::pair<uint32_t, uint32_t>::first);
		if(After == Input.UnclosedLines.begin() || std::prev(After)->first < Src.GetNodeAt(Owner).GetStart()) continue;
		Owner = Extend(Owner, std::prev(After)->second);
	}
	// 保護単位の中で始まる前処理の論理行が，単位の外の文・宣言へ続く時は，行の終わり迄を同じ単位へ含める（整形仕様 5.2，5.4）
	for(uint32_t &Owner : Initial) {
		const std::vector<DirectiveSpan>::const_iterator After =
		std::ranges::lower_bound(UnreadLines, Src.GetNodeAt(Owner).End, {}, &DirectiveSpan::Start);
		if(
			After != UnreadLines.begin() && std::prev(After)->Start >= Src.GetNodeAt(Owner).GetStart() &&
			std::prev(After)->StmtStart >= Src.GetNodeAt(Owner).End
		) Owner = Extend(Owner, std::prev(After)->End);
	}
	// インデントで本体を区切る文法も，其の範囲で境界を確定出来る読取不能な構文だけなら，最上位の単位の間へ広げない（整形仕様 5.1.1 の最小のノード）
	const bool IsOnlyLocalUnits = LocalRanges.empty() && !Initial.empty() && std::ranges::all_of(
		Initial,
		[&IsLocalUnit](const uint32_t Owner) -> bool {
			// 其の範囲で境界を確定出来る構文の単位かの返戻
			return IsLocalUnit[Owner];
		}
	);
	// 閉じない本文の末尾は，其の開きから原文の終わり迄を読取不能な範囲（閉じの無いコメント・終端の無い本文）が保護せず，解析した木に在る時だけ根から保護する（解析から除いた末尾は逐語のデータで木に無い）
	const uint32_t CodeSize = static_cast<uint32_t>(Src.GetCodeText().size());
	const bool HasOpenTreeTail = Input.UnclosedTail && *Input.UnclosedTail < CodeSize && std::ranges::none_of(
		Input.UnreadableSpans,
		[&Src, &Input, CodeSize](const UnreadableSpan &Span) -> bool {
			// 末尾を原文の終わり迄覆う範囲かの返戻
			return Span.Start <= Src.OffsetInInput(*Input.UnclosedTail) && Span.End >= Src.OffsetInInput(CodeSize);
		}
	);
	if(
		Initial.empty() && HeaderEnds.empty() && LocalRanges.empty() || HasOpenTreeTail ||
		Src.GetReading().HasIndentBlocks && !IsOnlyLocalUnits
	) Initial.push_back(0);
	// 根を保護する時は後続の兄弟を含む単位を表せない為の，其の単位の外側の所有者への拡大
	if(!UnitEnds.empty() && std::ranges::find(Initial, 0U) != Initial.end()) {
		for(uint32_t &Owner : Initial) if(UnitEnds.contains(Owner)) Owner = Owners[Relations.Parents.Records[Owner].Parent];
		UnitEnds.clear();
	}
	// 其の領域だけで保護出来るエラーは，後に続く読めない字を含む領域を単位とする（根を保護する時の最上位の物は，根の保護に属する）
	const bool HasRootUnit = std::ranges::find(Initial, 0U) != Initial.end();
	for(uint32_t Idx = 1, Reach = 0; Idx < Count; ++Idx) {
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		if(!HasLocalError[Idx] || HasLocalError[Parent] || Src.GetNodeAt(Idx).GetStart() < Reach || HasRootUnit && !Parent) continue;
		Reach = GetErrorEnd(Src, Idx);
		if(Reach == Src.GetNodeAt(Idx).End) continue;
		Initial.push_back(Idx);
		UnitEnds[Idx] = Reach;
	}
	// 最上位の並び自身が構文の境界を失ったか（開いた条件コンパイルの中だけの破損は，枝を終えるディレクティブの論理行で終わり，外の並びの境界を変えない，整形仕様 5.2，5.4）
	const bool IsTopLost = std::ranges::count(Initial, 0U) > BranchErrors;
	// 根の破損と，内部の境界を確定した保護単位の独立した選択
	std::vector<bool> IsSelected(Count);
	for(const uint32_t Owner : Initial) IsSelected[Owner] = true;
	// 見出より後にも理由を持つ条件コンパイルは，全体を単位とする
	std::erase_if(
		HeaderEnds,
		[&IsSelected](const std::pair<const uint32_t, uint32_t> &Header) -> bool {
			// 全体を単位に選んだ条件コンパイルかの返戻
			return IsSelected[Header.first];
		}
	);
	for(auto &[Owner, End] : HeaderEnds) {
		IsSelected[Owner] = true;
		// 見出の中で始まる単位は，其の単位が含む後続の兄弟の終わり迄を見出の単位へ含める
		for(const ParsedChild &Child : Src.GetChildrenAt(Owner)) if(Child.GetStart() < End) {
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Found = UnitEnds.find(Child.Relation);
			End = std::max({End, Child.End, Found == UnitEnds.end() ? 0 : Found->second});
		}
	}
	// 親の単位の本文に属するかの判定
	const auto IsInParentUnit = [&Src, &IsSelected, &HeaderEnds](const uint32_t Idx, const uint32_t Parent) -> bool {
		// 単位に選ばない親の返戻
		if(!Parent || !IsSelected[Parent]) return false;
		const std::unordered_map<uint32_t, uint32_t>::const_iterator Header = HeaderEnds.find(Parent);
		// 全体を単位とする親か，見出だけの単位の終わりより前に始まる事の返戻
		return Header == HeaderEnds.end() || Src.GetNodeAt(Idx).GetStart() < Header->second;
	};
	std::vector<std::pair<uint32_t, uint32_t>> Errors; // 保護するノードの記録番号と，後続の兄弟を含む終わり（含まなければ０）
	uint32_t UnitEnd = 0; // 後続の兄弟を含む直前の保護単位の終わり
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		// 根を保護する時に並びへ開くノードは，其の子を最上位の構文単位とする為に単位としない
		if(IsSelected[0] && IsOpened[Idx]) IsSelected[Idx] = false;
		// 前の保護単位が含む後続の兄弟と其の子孫の，其の単位の本文への所属（根の保護は，境界を確定した最上位の構文単位の内側へ及ばない）
		if(Parent != std::numeric_limits<uint32_t>::max() && (IsInParentUnit(Idx, Parent) || Src.GetNodeAt(Idx).GetStart() < UnitEnd)) {
			IsSelected[Idx] = true;
			HeaderEnds.erase(Idx);
			// 含めた後続の兄弟の本文の全体を，其の単位の本文の終わり迄に収める
			if(!Errors.empty() && Errors.back().second && Src.GetNodeAt(Idx).End > Errors.back().second) {
				Errors.back().second = Src.GetNodeAt(Idx).End;
				UnitEnd = std::max(UnitEnd, Errors.back().second);
			}
		} else if(IsSelected[Idx]) {
			if(Idx) Relations.Children[Relations.Parents.Records[Idx].Slot].IsProtectedError = true;
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Found = UnitEnds.find(Idx);
			Errors.emplace_back(Idx, Found == UnitEnds.end() ? 0 : Found->second);
			UnitEnd = std::max(UnitEnd, Errors.back().second);
		}
	}
	// 内側の保護単位に属さない破損を含むノードは，自身の境界も確定出来ない
	for(size_t Idx = Count; --Idx;) if(!IsSelected[Idx] && IsNodeUnsettled[Idx]) {
		IsNodeUnsettled[Relations.Parents.Records[Idx].Parent] = true;
	}
	// 後続の行へ及ぶ読取不能な範囲の原文の開始順の並びと，其処迄の範囲の終わりの最大
	std::vector<std::pair<uint32_t, uint32_t>> SpanReaches;
	SpanReaches.reserve(Input.UnreadableSpans.size());
	for(const UnreadableSpan &Span : Input.UnreadableSpans) SpanReaches.emplace_back(Span.Start, Span.End);
	std::ranges::sort(SpanReaches);
	for(size_t Idx = 1; Idx < SpanReaches.size(); ++Idx) {
		SpanReaches[Idx].second = std::max(SpanReaches[Idx].second, SpanReaches[Idx - 1].second);
	}
	// ノードが後続の行へ及ぶ読取不能な範囲と重なるか（重なる構文は其の範囲の保護に属し，最上位でも独立した単位としない，整形仕様 5.4）
	const auto IsInUnreadableSpan = [&Src, &SpanReaches](const ParsedChild &Node) -> bool {
		const uint32_t Start = Src.OffsetInInput(Node.GetStart()), End = Src.OffsetInInput(Node.End);
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::ranges::lower_bound(SpanReaches, End, {}, &std::pair<uint32_t, uint32_t>::first);
		// ノードの終わりより前に始まる範囲の何れかがノードの始まりより後へ及ぶかの返戻
		return After != SpanReaches.begin() && std::prev(After)->second > Start;
	};
	// ノードが前処理の論理行の途中から始まるか（見出・マクロの本体を文と誤読した断片を分けると，論理行が途中で終わる為，独立した単位としない，整形仕様 5.2，5.4）
	const auto IsInDirectiveLine = [&Src, &Input](const ParsedChild &Node) -> bool {
		const uint32_t Start = Src.OffsetInInput(Node.GetStart());
		const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
		std::ranges::lower_bound(std::as_const(Input.DirectiveLines), Start, {}, &std::pair<uint32_t, uint32_t>::first);
		// ノードより前に始まる最後の論理行が，ノードの始まりより後で終わるかの返戻
		return After != Input.DirectiveLines.begin() && std::prev(After)->second > Start;
	};
	// 部分木のエラーが，自身の境界を確定出来る構文（保護単位，同じ親の子で対を成す括弧の間，終端記号の子で終わる文）の外に在るか
	const auto HasUnboundedError = [&Src, &IsAt, &IsSelected](const uint32_t Root) -> bool {
		std::vector<uint32_t> Stack{Root};
		std::vector<std::pair<size_t, int>> Opens; // 子の並びの中で閉じを待つ開きの括弧の位置と種類
		std::vector<int> Depths; // 子毎の対を成す括弧のネストの深さの差分
		// 括弧のトークンの種類（開きは正，閉じは負，括弧でなければ０）
		const auto GetBracketKind = [&IsAt](const ParsedChild &Part) -> int {
			// パーサーが補った物を括弧としない事の返戻
			if(Part.IsMissing) return 0;
			// 開波括弧の返戻
			if(IsAt(Part, Core::Role::OpeningBraceToken)) return 1;
			// 開丸括弧の返戻
			if(IsAt(Part, Core::Role::OpeningParenToken)) return 2;
			// 開角括弧の返戻
			if(IsAt(Part, Core::Role::OpeningBracketToken)) return 3;
			// 補間の開きの返戻（閉じの種類を問わず，同じ親の次の閉じと対を成す）
			if(IsAt(Part, Core::Role::InterpolationOpenToken)) return 5;
			// 開き山括弧の返戻
			if(IsAt(Part, Core::Role::LessThanToken)) return 4;
			// 閉波括弧の返戻
			if(IsAt(Part, Core::Role::ClosingBraceToken)) return -1;
			// 閉丸括弧の返戻
			if(IsAt(Part, Core::Role::ClosingParenToken)) return -2;
			// 閉角括弧の返戻
			if(IsAt(Part, Core::Role::ClosingSquareToken)) return -3;
			// 閉じ山括弧の返戻
			if(IsAt(Part, Core::Role::GreaterThanToken)) return -4;
			// 補間の閉じと括弧でない物の返戻
			return IsAt(Part, Core::Role::InterpolationCloseToken) ? -5 : 0;
		};
		while(!Stack.empty()) {
			const uint32_t Relation = Stack.back();
			Stack.pop_back();
			const ParsedChild &Node = Src.GetNodeAt(Relation);
			// 境界を確定出来る構文の外のエラーが在る事の返戻
			if(Node.IsMissing || Src.IsError(Node.Node)) return true;
			const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Relation);
			if(Parts.empty() || !Parts.back().IsMissing && IsAt(Parts.back(), Core::Role::StmtTerminatorToken)) continue;
			Opens.clear();
			Depths.assign(Parts.size() + 1, 0);
			for(size_t Part = 0; Part < Parts.size(); ++Part) {
				const int Kind = GetBracketKind(Parts[Part]);
				if(Kind > 0) Opens.emplace_back(Part, Kind);
				else if(Kind && !Opens.empty() && (Opens.back().second == -Kind || Opens.back().second == 5)) {
					++Depths[Opens.back().first + 1];
					--Depths[Part];
					Opens.pop_back();
				}
			}
			int Depth = 0;
			for(size_t Part = 0; Part < Parts.size(); ++Part) {
				Depth += Depths[Part];
				if(!Depth && Parts[Part].HasError && !IsSelected[Parts[Part].Relation]) Stack.push_back(Parts[Part].Relation);
			}
		}
		// エラーが無いか，全て境界を確定出来る構文の内側に閉じる事の返戻
		return false;
	};
	// 並びの物が開いた括弧を並びの後のエラーが閉じる時の，開きを含む物の記録番号毎の閉じの終わり
	// 開きは，並びのエラーの子か，並びの物の右端でパーサーが閉じを補った構文の先頭の子
	std::unordered_map<uint32_t, uint32_t> SplitBracketEnds;
	std::vector<std::pair<uint32_t, bool>> SplitOpens; // 閉じを待つ開きを含む物の記録番号と，角括弧か
	std::vector<bool> IsInnerToken(Count); // 並びの物の両端以外の部分か
	uint32_t SeqHead = 0; // 走査中のノードを含む並びの物の記録番号
	for(uint32_t Idx = 1, Seq = 0; Idx < Count; ++Idx) {
		if(Seq < Sequence.size() && Sequence[Seq] == Idx) {
			SeqHead = Idx;
			++Seq;
		}
		const ParsedChild &Part = Src.GetNodeAt(Idx);
		IsInnerToken[Idx] = Src.GetNodeAt(SeqHead).GetStart() < Part.GetStart() && Part.End < Src.GetNodeAt(SeqHead).End;
		if(Part.IsNamed || Part.IsMissing) continue;
		const uint32_t Owner = Relations.Parents.Records[Idx].Parent;
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Owner);
		const bool IsInError = Owner == SeqHead && Src.IsError(Src.GetNodeAt(Owner).Node);
		const bool IsUnclosed =
		Owner && Parts.front().Relation == Idx && Parts.back().IsMissing && Src.GetNodeAt(Owner).End == Src.GetNodeAt(SeqHead).End;
		const bool IsSquare = IsAt(Part, Core::Role::OpeningBracketToken) || IsAt(Part, Core::Role::ClosingSquareToken);
		if(IsAt(Part, Core::Role::OpeningParenToken) || IsAt(Part, Core::Role::OpeningBracketToken)) {
			if(IsInError || IsUnclosed) SplitOpens.emplace_back(SeqHead, IsSquare);
		} else if(IsAt(Part, Core::Role::OpeningBraceToken)) {
			// 波括弧の対は原文順の対の表で決まる（文・宣言の並びの内側は，文・宣言が各々の境界を持つ為，独立した単位とする）
			if(
				IsUnclosed && BraceMatches[Idx] != std::numeric_limits<uint32_t>::max() && !IsAt(Src.GetNodeAt(Owner), Core::Role::DeclSeq)
			) {
				uint32_t &End = SplitBracketEnds[SeqHead];
				End = std::max(End, Src.GetNodeAt(BraceMatches[Idx]).End);
			}
		} else if(
			IsInError && (IsAt(Part, Core::Role::ClosingParenToken) || IsAt(Part, Core::Role::ClosingSquareToken)) && !SplitOpens.empty() &&
			SplitOpens.back().second == IsSquare
		) {
			uint32_t &End = SplitBracketEnds[SplitOpens.back().first];
			End = std::max(End, Part.End);
			SplitOpens.pop_back();
		}
	}
	uint32_t Scanned = 0, LineStart = 0, LastNamedEnd = 0;
	bool IsLineStart = true, HasIndent = false, HasUncertainPrefix = false, HasErrorPrefix = false, HasOpenErrorEnd = false;
	bool HasSettledEnd = true; // 直前のコメントでない名前付の構文が独立した単位か（最初の構文の前は真）
	uint32_t UncertainEnd = 0, EnclosedEnd = 0, SplitEnd = 0, BraceScanned = 0, ErrorReach = 0; // 終わりの境界を確定出来ない直前の構文が開いた括弧の対の終わり
	// 内側に境界を持たない１つのトークンだけの構文かの判定（トークン迄の深さに比例）
	const auto IsSingleToken = [&Src](uint32_t Relation) -> bool {
		while(Src.GetChildrenAt(Relation).size() == 1) Relation = Src.GetChildrenAt(Relation).front().Relation;
		// 子を持たないトークンに達したかの返戻
		return Src.GetChildrenAt(Relation).empty();
	};
	// コメントと誤読したコードと記法に無いコメント等の読取不能と確定したコメントを，通常コメントの隙間へ除外しない為の範囲の選択
	std::vector<ParsedTree::CommentSpan> ReadableComments;
	const bool HasUnreadable = !UnreadableOwners.empty();
	// エラーの先頭のコメントは，エラーの始まりと同じ位置に在っても読める（其の位置から読めない範囲が始まる物を除く）
	const std::unordered_set<uint32_t> ErrorStarts(Input.ErrorOffsets.begin(), Input.ErrorOffsets.end());
	if(HasUnreadable) for(const ParsedTree::CommentSpan &Span : Src.GetCommentSpans()) {
		const uint32_t Offset = Src.OffsetInInput(Span.Start);
		if(!UnreadableOwners.contains(Offset) || ErrorStarts.contains(Offset) && !SpanEnds.contains(Offset)) {
			ReadableComments.push_back(Span);
		}
	}
	const std::vector<ParsedTree::CommentSpan> &Comments = HasUnreadable ? ReadableComments : Src.GetCommentSpans();
	size_t Comment = 0;
	// 並びの中の位置と，原文順で最初の対の無い開波括弧の位置（其れより前で開いた対は，其の開きの有無で変わらない確定した対）
	std::vector<bool> IsInSequence(Count);
	for(const uint32_t Relation : Sequence) IsInSequence[Relation] = true;
	uint32_t FirstUnmatched = std::numeric_limits<uint32_t>::max();
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Brace = Src.GetNodeAt(Idx);
		if(
			!Brace.IsMissing && Src.GetChildrenAt(Idx).empty() && IsAt(Brace, Core::Role::OpeningBraceToken) &&
			BraceMatches[Idx] == std::numeric_limits<uint32_t>::max()
		) FirstUnmatched = std::min(FirstUnmatched, Brace.GetStart());
	}
	// 破損・並びの中で開いた波括弧・閉じを持たないエラーのタグの開きの対の内側・分れた括弧の内側のトークン・未閉の末尾・閉じないリテラルの行の残り・後続の行へ及ぶ読取不能な範囲・前処理の論理行の途中・問題の位置の構文と，エラーの中の文・宣言・ディレクティブ・インポート・タグ・地の文以外の構文を独立した単位としない（整形仕様 5.2, 5.4, 5.6）
	const auto IsDependent = [&](const ParsedChild &Child) -> bool {
		const uint32_t Parent = Relations.Parents.Records[Child.Relation].Parent;
		// 最上位の並びが境界を失わなければ，両端の境界を確定した保護の単位は，其の範囲を保護した独立した単位と為る（整形仕様 5.4）
		const bool IsUnsettled = IsSelected[Child.Relation] ? IsTopLost : IsNodeUnsettled[Child.Relation];
		// 独立した単位と出来ない構文かの返戻（中の波括弧の対が後の構文で閉じる物と，中の波括弧が閉じない条件コンパイルの枝を含む）
		return IsUnsettled || Child.GetStart() < EnclosedEnd || Child.GetStart() < SplitEnd && IsSingleToken(Child.Relation) ||
		PartnerEnds[Child.Relation] > Child.End &&
		(IsAt(Child, Core::Role::PreprocBranch) || PartnerEnds[Child.Relation] != std::numeric_limits<uint32_t>::max()) ||
		Input.UnclosedTail && Child.End > *Input.UnclosedTail || Input.IsInUnclosedLine(Child.GetStart()) ||
		IsInUnreadableSpan(Child) || IsInDirectiveLine(Child) ||
		!HasIssueError && Src.IssueOffset && Child.GetStart() <= *Src.IssueOffset && *Src.IssueOffset < Child.End ||
		Src.IsError(Src.GetNodeAt(Parent).Node) && !(
			(HasTailUnit && Parent == TailError ? IsTopUnit(Child) : IsStmtUnit(Child)) || IsAt(Child, Core::Role::MarkupElement) ||
			IsAt(Child, Core::Role::CodeOpener) || IsAt(Child, Core::Role::InlineText) ||
			Src.GetReading().HasIndentBlocks && IsAt(Child, Core::Role::Assignment)
		);
	};
	// 並びの物の中で開いた波括弧の対が，同じ並びの後の物で閉じるか（条件コンパイルの枝の中で開いて外で閉じる対は，枝を選ばなければ無い為，外の並びを囲まない）
	// 枝は，パーサーが内側の条件の `#endif` で閉じても，枝を始める指示と対を成す `#endif` 迄続く（整形仕様 5.2，5.4）
	const auto IsSplitPair = [&](const uint32_t Head, const uint32_t Brace) -> bool {
		const uint32_t End = Src.GetNodeAt(BraceMatches[Brace]).End;
		// 開きを含む物の中で閉じる対と，条件コンパイルの枝の中で開いた対の返戻
		if(End <= Src.GetNodeAt(Head).End || IsAt(Src.GetNodeAt(Head), Core::Role::PreprocBranch)) return false;
		const uint32_t Parent = Relations.Parents.Records[Head].Parent, Opener = Src.GetChildrenAt(Parent).front().Relation;
		const std::unordered_map<uint32_t, uint32_t>::const_iterator Close = BranchCloses.find(Opener);
		// 対の終わりが，開きを含む物の親か枝の内側に在るかの返戻
		return End <=
		std::max(Src.GetNodeAt(Parent).End, Close == BranchCloses.end() ? BracketEnds[Opener] : Src.GetNodeAt(Close->second).End);
	};
	// 条件コンパイルの枝を終えるディレクティブ（`#endif` と，次の枝を始める物）で始まる構文の，条件が構文の途中を選ぶか（其のディレクティブで始まらなければ無，ディレクティブは条件を開くディレクティブを対の始まりに持つ）
	// 条件を終える `#endif` が並びの物の途中に在るか，直後に本体の開きが続けば，条件は構文の途中を選び，其の枝の境界は構文の境界でない（整形仕様 5.4 の表の３行目）
	const auto IsSplitBranchEnd =
	[&Src, &IsAt, &BracketStarts, &BranchCloses, &IsInnerToken, Count](const ParsedChild &Child) -> std::optional<bool> {
		const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Child.Relation);
		const ParsedChild &Head = Parts.empty() ? Child : Parts.front();
		// 対の始まりを持つディレクティブでない事の返戻
		if(
			BracketStarts[Head.Relation] == std::numeric_limits<uint32_t>::max() ||
			!IsAt(Head, Core::Role::PreprocDirectiveOpen) && !IsAt(Head, Core::Role::PreprocDirectiveClose)
		) return std::nullopt;
		const std::unordered_map<uint32_t, uint32_t>::const_iterator Close = BranchCloses.find(Head.Relation);
		uint32_t Next = (Close == BranchCloses.end() ? Head.Relation : Close->second) + 1;
		while(Next < Count && (!Src.GetChildrenAt(Next).empty() || IsAt(Src.GetNodeAt(Next), Core::Role::Comment))) ++Next;
		// 条件の終わりが構文の途中に在るかの返戻
		return Close != BranchCloses.end() && IsInnerToken[Close->second] ||
		Next < Count && IsAt(Src.GetNodeAt(Next), Core::Role::OpeningBraceToken);
	};
	// 終端の無い名前・呼出だけの行を，解析用に終端を補って文と読んだか，後の構文の一部と読んで構文が途切れたかの判定（端のトークン迄の深さと，子と先頭の行のコメントの数に比例）
	const auto IsUnendedLine = [&Src, &Input, &IsAt, &BracketMatches, Count](const uint32_t Relation) -> bool {
		uint32_t End = Relation;
		while(!Src.GetChildrenAt(End).empty()) End = Src.GetChildrenAt(End).back().Relation;
		const ParsedChild &Last = Src.GetNodeAt(End);
		// 最後のトークンが原文の字を持たない終端で，閉じないリテラルの行の残りに続く物でない事の返戻
		if(
			!Last.IsMissing && IsAt(Last, Core::Role::StmtTerminatorToken) &&
			Src.OffsetInInput(Last.GetStart()) >= Src.OffsetInInput(Last.End, true)
		) return !Input.IsInUnclosedLine(Last.GetStart() - 1);
		// 部品のエラー・欠落に依って途切れない構文の返戻
		if(
			!Src.IsError(Src.GetNodeAt(Relation).Node) && std::ranges::none_of(
				Src.GetChildrenAt(Relation),
				[&Src](const ParsedChild &Part) -> bool {
					// エラーか欠落かの返戻
					return Part.IsMissing || Src.IsError(Part.Node);
				}
			)
		) return false;
		// 記録番号以後の最初の，原文の字を持つコメントでないトークンの記録番号（無ければノードの数）
		const auto GetToken = [&Src, &IsAt, Count](uint32_t Idx) -> uint32_t {
			while(
				Idx < Count && (
					!Src.GetChildrenAt(Idx).empty() || Src.GetNodeAt(Idx).GetStart() == Src.GetNodeAt(Idx).End ||
					IsAt(Src.GetNodeAt(Idx), Core::Role::Comment)
				)
			) ++Idx;
			// トークンの記録番号の返戻
			return Idx;
		};
		uint32_t Tail = GetToken(Relation);
		// 名前で始まらない構文の返戻
		if(Tail == Count || !IsAt(Src.GetNodeAt(Tail), Core::Role::Identifier) && !IsAt(Src.GetNodeAt(Tail), Core::Role::TypeName)) {
			return false;
		}
		uint32_t Next = GetToken(Tail + 1);
		if(
			Next < Count && IsAt(Src.GetNodeAt(Next), Core::Role::OpeningParenToken) &&
			BracketMatches[Next] != std::numeric_limits<uint32_t>::max()
		) {
			Tail = BracketMatches[Next];
			Next = GetToken(Tail + 1);
		}
		// 名前か呼出の直後の，コメントの外の改行の有無の返戻
		return Next < Count && Src.FindLineBreak(Src.GetNodeAt(Tail).End, Src.GetNodeAt(Next).GetStart()).has_value();
	};
	// 終端の無い名前・呼出のマクロは波括弧の開きへ展開され得る為，対の開きの無い閉じの相手は，同じ並びの前の其の様な文か，其の様な文を中に持つ構文の何れかに在り，何れかを決めれない
	// 其の文・構文の何れからも，次の対の開きの無い閉じ迄を独立した単位としない（整形仕様 5.4 の表の３行目）
	if(Src.GetReading().HasPreprocMacros && !ExtraClosers.empty()) {
		std::unordered_map<uint32_t, uint32_t> CloserEnds; // 並びの親毎の，次の対の開きの無い閉じの終わり
		std::vector<uint32_t>::const_iterator Closer = ExtraClosers.begin();
		uint32_t Inner = Count; // 並びの物の子孫の，未だ見ない物の終わり
		for(const uint32_t Relation : Sequence | std::views::reverse) {
			bool HasOpener = false;
			while(--Inner > Relation) {
				const ParsedChild &Node = Src.GetNodeAt(Inner);
				const uint32_t Owner = Relations.Parents.Records[Inner].Parent;
				// 原文の字を持たない終端で終わる中の文と，中の文の並びの直下のエラー
				HasOpener = HasOpener || (
					Src.IsError(Node.Node) ?
					IsAt(Src.GetNodeAt(Owner), Core::Role::StmtHost) && IsUnendedLine(Inner) :
					IsAt(Node, Core::Role::StmtTerminatorToken) && Src.OffsetInInput(Node.GetStart()) >= Src.OffsetInInput(Node.End, true) &&
					IsUnendedLine(Owner)
				);
			}
			const uint32_t Parent = Relations.Parents.Records[Relation].Parent, Owner = Parent == TailError ? 0 : Parent;
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Found = CloserEnds.find(Owner);
			if(Found != CloserEnds.end() && (HasOpener || IsUnendedLine(Relation))) {
				InnerEnds[Relation] = PartnerEnds[Relation] = Found->second;
			}
			// 並びの物の中の対の開きの無い閉じは，其の物より前で開いた波括弧を閉じる
			for(; Closer != ExtraClosers.end() && *Closer >= Relation; ++Closer) CloserEnds[Owner] = Src.GetNodeAt(*Closer).End;
		}
	}
	uint32_t Head = 0; // 直前に読んだ並びの物の記録番号
	for(const uint32_t Relation : Sequence) {
		const ParsedChild &Child = Src.GetNodeAt(Relation);
		const uint32_t Parent = Relations.Parents.Records[Relation].Parent;
		// 開かない条件コンパイルの中の構文は，並びに属さない
		if(Parent && !IsOpened[Parent]) {
			IsOpened[Relation] = false;
			continue;
		}
		// 前に開いた波括弧のトークンの原文順の対の終わり（対応する閉じが無ければ入力の終わり）
		// 対の無い開きより後で開いた対は，其の開きの閉じを取った物かも知れず確定しない
		// 原文の対の無い開きでも，パーサーが実在する閉じで閉じた構文（閉じを借りた構文）は其の構文の終わり迄とし，後続の構文の読みは其の構文の保護に委ねる
		for(; BraceScanned < Count && Src.GetNodeAt(BraceScanned).GetStart() < Child.GetStart(); ++BraceScanned) {
			const ParsedChild &Brace = Src.GetNodeAt(BraceScanned);
			// 閉じを持たないエラーのタグの開き，前で開いた波括弧を閉じる枝を始める指示と，波括弧を開き得るマクロの使用の後は，其の閉じ迄が内側に在る
			EnclosedEnd = std::max(EnclosedEnd, InnerEnds[BraceScanned]);
			if(Brace.IsMissing || !Src.GetChildrenAt(BraceScanned).empty() || !IsAt(Brace, Core::Role::OpeningBraceToken)) continue;
			const uint32_t Owner = Relations.Parents.Records[BraceScanned].Parent;
			const bool IsBorrowed =
			Owner != std::numeric_limits<uint32_t>::max() && Src.GetChildrenAt(Owner).front().Relation == BraceScanned &&
			IsCloserBorrowed[Owner];
			// 並びの外で開いた確定した対（其の対を閉じた構文の保護に委ねる）を除く
			// 並びの物に分れた対は，対を閉じた構文が無く，内側の構文は最上位の構文でない（整形仕様 5.4）
			if(
				!IsInSequence[BraceScanned] && BraceMatches[BraceScanned] != std::numeric_limits<uint32_t>::max() &&
				Brace.GetStart() < FirstUnmatched && !IsSplitPair(Head, BraceScanned)
			) continue;
			const bool IsBorrowedBody = BraceMatches[BraceScanned] == std::numeric_limits<uint32_t>::max() && IsBorrowed;
			EnclosedEnd = std::max(
				EnclosedEnd,
				IsBorrowedBody ? Src.GetNodeAt(Owner).End : BraceMatches[BraceScanned] == std::numeric_limits<uint32_t>::max() ?
				static_cast<uint32_t>(Src.GetCodeText().size()) :
				Src.GetNodeAt(BraceMatches[BraceScanned]).End
			);
		}
		Head = Relation;
		// 並びの物に分れた括弧の内側では，整形する境界を内側に持たない１つのトークンを，独立した単位とせず前後の区切と共に保護する（整形仕様 5.4）
		if(
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Split = SplitBracketEnds.find(Relation);
			Split != SplitBracketEnds.end()
		) SplitEnd = std::max(SplitEnd, Split->second);
		// 枝の中の構文は，其の括弧の対が枝の中で閉じれば，枝を終えるディレクティブの論理行迄で終わりの境界を確定する（整形仕様 5.2，5.4）
		if(IsSplitBranchEnd(Child) == false && ErrorReach <= Child.GetStart()) HasOpenErrorEnd = false;
		// 前の構文が終わりの境界を確定し，中のエラーと括弧の対の境界も全て其の中で確定した条件コンパイルは，子を並びへ開かず，全体を独立した単位とする（整形仕様 5.2，5.4）
		if(IsOpened[Relation] && IsAt(Child, Core::Role::PreprocBranch)) {
			IsOpened[Relation] = IsDependent(Child) || Child.GetStart() < SplitEnd || PartnerStarts[Relation] < Child.GetStart() ||
			BracketEnds[Relation] > Child.End || HasOpenErrorEnd;
		}
		Input.ProtectionSequence.push_back(Relation);
		Input.IsProtectionShell.push_back(IsOpened[Relation]);
		// 開いた条件コンパイル自身と其の見出の部品，開いた末尾のエラー自身は，保護本文の側に残す
		if(
			Relation == TailError && IsOpened[Relation] || Src.GetReading().HasPreprocMacros &&
			(IsOpened[Relation] || IsOpened[Parent] && Src.IsHeaderField(Src.GetNodeAt(Parent).Node, Child.Node))
		) {
			HasSettledEnd = false;
			continue;
		}
		// 最上位の並びが境界を失わなければ，最上位の構文は，エラーを持っても後の本体の見出でなければ，自身の境界を確定出来る（整形仕様 5.4 の表の２行目）
		const bool IsSettledTop = !IsTopLost && !Parent && !(HasBreakage[Relation] && IsFollowingBodyPart[Relation]);
		// ドキュメントの内容を含む，独立した単位の候補（整形仕様 5.3.2，5.4）
		const bool IsContent = Child.IsNamed && (Src.GetReading().HasCommentDocContent || !IsAt(Child, Core::Role::Comment));
		if(IsContent) {
			// 直前の単位も終わりの境界を確定した物で，間の境界を確かめずに独立した単位とする
			HasSettledEnd = HasSettledEnd && IsSettledTop && !IsDependent(Child);
			if(HasSettledEnd) {
				Units.push_back(Child.Node);
				HasUncertainPrefix = HasErrorPrefix = HasOpenErrorEnd = false;
				continue;
			}
			const std::string_view Gap = Src.GetCodeText().substr(UncertainEnd, Child.GetStart() - UncertainEnd);
			const bool IsContinuation = HasUncertainPrefix && Gap.find('\n') == std::string_view::npos &&
			(Src.GetReading().HasPreprocMacros || IsAt(Child, Core::Role::ExprStmt));
			const bool IsUncertain = HasBreakage[Child.Relation] || Src.IsError(Child.Node) ||
			!HasIssueError && Src.IssueOffset && Child.GetStart() <= *Src.IssueOffset && *Src.IssueOffset < Child.End;
			HasUncertainPrefix =
			(IsContinuation || IsUncertain) && (Child.End == Child.GetStart() || Src.GetCodeText()[Child.End - 1] != ';');
			UncertainEnd = Child.End;
			if(IsContinuation) continue;
		}
		if(!Src.GetReading().HasIndentBlocks && IsContent) {
			const bool IsAfterError = HasErrorPrefix, IsAfterOpenEnd = HasOpenErrorEnd;
			HasErrorPrefix = (
				HasBreakage[Child.Relation] || HasMissingTerminator[Child.Relation] ||
				UnreadableOwners.contains(Src.OffsetInInput(Child.GetStart()))
			) && (Child.End == Child.GetStart() || Src.GetCodeText()[Child.End - 1] != ';');
			// 対を成す閉波括弧と，枝を終えるディレクティブの何れでも終わらない物は，終わりの境界も確定出来ない
			uint32_t Last = Child.Relation;
			while(!Src.GetChildrenAt(Last).empty()) Last = Src.GetChildrenAt(Last).back().Relation;
			HasOpenErrorEnd = HasErrorPrefix && IsSplitBranchEnd(Src.GetNodeAt(Last)) != false && !(
				IsAt(Src.GetNodeAt(Last), Core::Role::ClosingBraceToken) && PartnerStarts[Last] != std::numeric_limits<uint32_t>::max() &&
				PartnerEnds[Last] != std::numeric_limits<uint32_t>::max()
			);
			ErrorReach = std::max(PartnerEnds[Child.Relation], BracketEnds[Child.Relation]);
			// 子又は其の先頭の子孫が本体・ラムダか（回復でエラーから離れた本体を先頭に持つ呼出等も其の本体で始まる）
			bool HasBodyHead = false;
			for(uint32_t At = Child.Relation; !HasBodyHead; At = Src.GetChildrenAt(At).front().Relation) {
				HasBodyHead = IsAt(Src.GetNodeAt(At), Core::Role::StmtHost) || IsAt(Src.GetNodeAt(At), Core::Role::LambdaLiteral);
				if(Src.GetChildrenAt(At).empty()) break;
			}
			// 終端を持たないエラーの直後の本体・ラムダで始まる構文と，終わりを確定出来ないエラーの直後の，境界を確定出来る構文の外にエラーを持つ構文の保護単位への統合（整形仕様 5.4 の表の３行目）
			if(IsAfterError && HasBodyHead || IsAfterOpenEnd && (IsSelected[Child.Relation] || HasUnboundedError(Child.Relation))) {
				// 見出を読めない本体は型の本体とも読め，同じ行に続く名前は其の宣言子とも読める為，本体の閉じで単位を終えない
				HasUncertainPrefix = Child.End > Child.GetStart() && Src.GetCodeText()[Child.End - 1] != ';';
				continue;
			}
		}
		if(!IsContent || Src.IsError(Child.Node) && !IsSettledTop) continue;
		const uint32_t PreviousEnd = std::exchange(LastNamedEnd, Child.End);
		// 回復で本体から根へ出た式を，最上位の独立した文と取り違えない
		if(Src.GetReading().HasIndentBlocks) {
			for(; Scanned < Child.GetStart(); ++Scanned) {
				if(const char Char = Src.GetCodeText()[Scanned]; Char == '\n') {
					LineStart = Scanned + 1;
					IsLineStart = true;
					HasIndent = false;
				} else if(IsLineStart) {
					if(Char == ' ' || Char == '\t') HasIndent = true;
					else if(Src.GetReading().IndentResetChars.find(Char) != std::string_view::npos) HasIndent = false;
					else IsLineStart = false;
				}
			}
			if(!IsLineStart || HasIndent) {
				if(Units.empty()) continue;
				const uint32_t End = Src.GetEnd(Units.back());
				if(End != PreviousEnd || End < LineStart || End > Child.GetStart()) continue;
				const std::string_view Gap = Src.GetCodeText().substr(End, Child.GetStart() - End);
				if(Gap.find(';') == std::string_view::npos || Gap.find_first_not_of(" \t;") != std::string_view::npos) continue;
			}
		}
		if(IsSplitBranchEnd(Child) == true || IsDependent(Child)) continue;
		if(Src.GetReading().HasIndentBlocks) {
			uint32_t Tail = Child.End;
			while(Tail < Src.GetCodeText().size() && std::string_view(" \t\r\f").find(Src.GetCodeText()[Tail]) != std::string_view::npos) {
				++Tail;
			}
			while(Comment < Comments.size() && Comments[Comment].End <= Tail) ++Comment;
			// 同じ行の未読トークンを残した式の断片を，完全な文として採らない
			if(
				Tail < Src.GetCodeText().size() && Src.GetCodeText()[Tail] != '\n' && Src.GetCodeText()[Tail] != ';' &&
				!(Comment < Comments.size() && Comments[Comment].Start == Tail)
			) continue;
		}
		Units.push_back(Child.Node);
		// 独立した単位は内側にエラーを持っても終わりの境界を確定した物で，同じ行の後続の構文は其の続きでない
		HasUncertainPrefix = false;
		HasSettledEnd = true;
	}
	// 最上位の境界が無い時は，独立した完全な単位の間を保護する
	Input.IndependentUnits.clear();
	Input.ProtectedErrors.clear();
	Input.ProtectedGaps.clear();
	Input.GapNoteEnds.clear();
	Input.ProtectedRanges.clear();
	if(IsSelected[0]) {
		// 本体の前の地の文は投影が逐語で保つ為，本体の始まりから保護する
		uint32_t From = GetOuterTextBounds(Src).first;
		size_t Comment = 0, Child = 0;
		const std::vector<uint32_t> &Children = Input.ProtectionSequence;
		// 位置から始まる，処理系も受理するトークンの間の空白の長さ（処理系が拒む垂直タブ・改ページと空白でない字は０）
		const auto GetBlankWidth = [&Src](const uint32_t Pos) -> size_t {
			const ReadingRules &Reading = Src.GetReading();
			const char Lead = Src.GetCodeText()[Pos];
			// 空白の長さの返戻
			return Lead == '\v' && Reading.CanAcceptVerticalTabSpace || Lead == '\f' && Reading.CanAcceptFormFeedSpace ?
			0 :
			TextEdit::IntertokenSpaceAt(Src.GetCodeText(), Reading, Pos);
		};
		std::unordered_map<uint32_t, uint32_t> NoteEnds; // 退避した行末コメントの，退避した位置毎の修復前の終わり
		for(const EscapedComment &Comment : Src.EscapedComments) if(Comment.Kind == CommentKind::Trailing && Comment.InputRange) {
			uint32_t &NoteEnd = NoteEnds[Comment.Pos];
			NoteEnd = std::max(NoteEnd, Comment.InputRange->second);
		}
		const auto AddGap = [&](const uint32_t Start, const uint32_t End) -> void {
			const std::string_view Text = Src.GetCodeText().substr(Start, End - Start);
			// コメントだけの間隙は通常の分離へ渡し，解析不能なコードだけを保護の起点にする（コメントがドキュメントの内容である文法では，コメントも内容として保護する）
			uint32_t FirstCode = End;
			for(uint32_t Pos = Start; Pos < End;) {
				while(Comment < Comments.size() && Comments[Comment].End <= Pos) ++Comment;
				if(!Src.GetReading().HasCommentDocContent && Comment < Comments.size() && Comments[Comment].Start <= Pos) {
					Pos = std::min(End, Comments[Comment].End);
				// 空白（改ページ等を含む）は，隣接する構文境界へ渡す
				} else if(const size_t Width = GetBlankWidth(Pos)) Pos += static_cast<uint32_t>(Width);
				else {
					FirstCode = Pos;
					break;
				}
			}
			if(FirstCode < End) {
				const size_t First = FirstCode - Start;
				const bool IsUnclosedTail = Input.UnclosedTail && End == Src.GetCodeText().size();
				// 最後のコードの行の後で始まるコメントは，後続の単位のコメントとして通常の分離へ渡す（コメントがドキュメントの内容である文法を除く）
				uint32_t Limit = End;
				if(!Src.GetReading().HasCommentDocContent && !IsUnclosedTail) {
					uint32_t CodeEnd = FirstCode + 1;
					for(size_t Scan = Comment, Pos = FirstCode; Pos < End;) {
						while(Scan < Comments.size() && Comments[Scan].End <= Pos) ++Scan;
						if(Scan < Comments.size() && Comments[Scan].Start <= Pos) Pos = std::min<size_t>(End, Comments[Scan].End);
						else if(const size_t Width = GetBlankWidth(static_cast<uint32_t>(Pos))) Pos += Width;
						else CodeEnd = static_cast<uint32_t>(++Pos);
					}
					CodeEnd = GetCoveredEnd(Src, Input, CodeEnd, End);
					const size_t Break = Src.GetCodeText().find('\n', CodeEnd);
					Limit = Break == std::string_view::npos ? End : std::min(End, static_cast<uint32_t>(Break));
					// 最後のコードの行で始まる複数行のコメントは，其の終わり迄を保護本文に含める
					for(size_t Idx = Comment; Idx < Comments.size() && Comments[Idx].Start < Limit; ++Idx) {
						if(Comments[Idx].Start >= Start && Comments[Idx].End > Limit) Limit = std::min(End, Comments[Idx].End);
					}
				}
				uint32_t Last = IsUnclosedTail ? End : GetProtectedEnd(Src, Input, Start, Limit);
				// コメント本文の末尾の空白を境界へ切り出さない
				while(Comment < Comments.size() && Comments[Comment].Start < End) {
					if(Comments[Comment].Start >= Start && Comments[Comment].End <= Limit) Last = std::max(Last, Comments[Comment].End);
					++Comment;
				}
				// 最後のコードの行で始まるコメントは，解析用の本文から退避した物も保護本文に含める（整形仕様 5.4）
				if(const std::unordered_map<uint32_t, uint32_t>::const_iterator Note = NoteEnds.find(Last); Note != NoteEnds.end()) {
					Input.GapNoteEnds.insert(*Note);
				}
				uint32_t Begin = Start + static_cast<uint32_t>(First);
				// インデント自体が不正な行では，行頭の空白も不透明な本文へ含める
				if(Src.GetReading().HasIndentBlocks) {
					const size_t Break = Text.substr(0, First).find_last_of('\n'), LineStart = Break == std::string_view::npos ? 0 : Break + 1;
					if(Text.substr(LineStart, First - LineStart).find_first_not_of(" \t\f") == std::string_view::npos) {
						Begin = Start + static_cast<uint32_t>(LineStart);
					}
				}
				// 保護本文の先頭に残る外側の構造種別を，原文順の子から確定する（始まりに空白を取り込んだ子は，本文の先頭の子とする）
				while(
					Child < Children.size() && Src.GetNodeAt(Children[Child]).GetStart() < Begin &&
					(Input.IsProtectionShell[Child] || Src.GetNodeAt(Children[Child]).End <= Begin)
				) ++Child;
				// 構造種別は本文の中で始まる最初のコメントでない子から決める（エラーの子は不明，開いた条件コンパイルの分岐・閉じの語で始まる本文は，其の条件コンパイルの構造種別）
				const bool IsLed = Child < Children.size() && Src.GetNodeAt(Children[Child]).GetStart() <= Begin;
				const TSSymbol Lead = IsLed ?
				Src.GetProtectedLeadSymbol(
					Src.GetNodeAt(Children[Child]).Node,
					Last,
					IsOpened[Relations.Parents.Records[Children[Child]].Parent]
				) :
				0;
				// 後の単位との空行は保護本文の末尾の宣言と比べる為，本文の中で始まる最後のコメントでない名前付の子の構造種別（エラーの子は不明）
				// 読取不能な範囲（ディレクティブの論理行等）は全体が１つの構文で，パーサーが其の中から読んだ後の子を別の宣言としない（整形仕様 5.3）
				// 終端の無い前の構文と同じ行で始まる閉じないリテラルは，解析用のリテラルだけが文と読まれた物で，独立した文でない（構造種別は不明）
				TSSymbol Trail = 0;
				uint32_t PartEnd = Begin, SpanEnd = 0; // 其処迄の子の終わりと，其処迄の子で始まる読取不能な範囲の入力での終わり
				for(size_t Idx = Child; Idx < Children.size() && Src.GetNodeAt(Children[Idx]).GetStart() < Last; ++Idx) {
					const ParsedChild &Part = Src.GetNodeAt(Children[Idx]);
					if(!Part.IsNamed || IsAt(Part, Core::Role::Comment) || Input.IsProtectionShell[Idx]) continue;
					if(!SpanEnds.empty()) {
						const uint32_t Offset = Src.OffsetInInput(Part.GetStart());
						if(Offset < SpanEnd) continue;
						const std::unordered_map<uint32_t, uint32_t>::const_iterator Span = SpanEnds.find(Offset);
						if(Span != SpanEnds.end()) SpanEnd = Span->second;
					}
					const bool IsJoinedLiteral = PartEnd > Begin && PartEnd <= Part.GetStart() && IsUnclosedLine(Part) &&
					Src.GetCodeText().substr(PartEnd - 1, Part.GetStart() - PartEnd + 1).find_first_of(";\n") == std::string_view::npos;
					Trail = Src.IsError(Part.Node) || IsJoinedLiteral ? 0 : Part.Symbol;
					PartEnd = Part.End;
				}
				Input.ProtectedGaps.push_back({{Begin, Last}, Lead, Trail});
			}
			// 境界の空白は隣接する構文境界へ渡す
			return;
		};
		size_t Seq = 0; // 単位の直後を調べる最上位の並びの位置
		for(const TSNode Child : Units) {
			// 末尾のデータ領域が持つマーカーは，前の保護本文に含めない
			const uint32_t Start = Src.Is(Child, Core::Role::TrailingDataSection) ? GetTrailingDataStart(Src, Child) : Src.GetStart(Child);
			const uint32_t End = Src.GetEnd(Child);
			AddGap(From, Start);
			Input.IndependentUnits.push_back(Child);
			From = End;
			// 単位と同じ行で続く，根又は開いた条件コンパイルの直下の終端の `;` は，間のコメントの有無に依らず其の単位を終える為，後続の保護本文から分けて単位と共に投影する
			// 独立した空の宣言を直接並べる親の `;` は，其れ自身が１つの宣言である為，単位との間の改行に依らず分ける
			while(
				Seq < Children.size() && (
					Src.GetNodeAt(Children[Seq]).GetStart() < End || Src.GetNodeAt(Children[Seq]).IsMissing ||
					IsAt(Src.GetNodeAt(Children[Seq]), Core::Role::Comment)
				)
			) ++Seq;
			if(Seq == Children.size()) continue;
			const ParsedChild &Part = Src.GetNodeAt(Children[Seq]);
			const uint32_t Parent = Relations.Parents.Records[Children[Seq]].Parent;
			if(
				IsAt(Part, Core::Role::StmtTerminatorToken) && (!Parent || !Src.IsError(Src.GetNodeAt(Parent).Node)) &&
				(IsAt(Src.GetNodeAt(Parent), Core::Role::EmptyStmtContainer) || !Src.FindLineBreak(End, Part.GetStart()))
			) {
				AddGap(End, Part.GetStart());
				Input.IndependentUnits.push_back(Part.Node);
				From = Part.End;
			}
		}
		AddGap(From, static_cast<uint32_t>(Src.GetCodeText().size()));
		if(Input.IndependentUnits.empty() || Input.ProtectedGaps.empty()) {
			Input.IndependentUnits.clear();
			Input.ProtectedGaps.clear();
			Input.GapNoteEnds.clear();
		}
	}
	size_t Unit = 0; // 保護するノードの始まり以後で終わる最初の独立した単位
	for(const auto &[Relation, SiblingEnd] : Errors) {
		const TSNode Node = Src.GetNodeAt(Relation).Node;
		// 独立した単位の外の保護するノードは，単位の間の保護本文に属する
		if(!Input.IndependentUnits.empty()) {
			while(Unit < Input.IndependentUnits.size() && Src.GetEnd(Input.IndependentUnits[Unit]) <= Src.GetStart(Node)) ++Unit;
			if(
				Unit == Input.IndependentUnits.size() || Src.GetStart(Node) < Src.GetStart(Input.IndependentUnits[Unit]) ||
				Src.GetEnd(Node) > Src.GetEnd(Input.IndependentUnits[Unit])
			) continue;
		}
		uint32_t End = std::max(Src.GetEnd(Node), SiblingEnd);
		// 暗黙に閉じる要素等が末尾に取り込んだ空白は，入力の末尾迄の未閉の複数行リテラルの物を除いて後続の境界へ渡す
		if(!Input.UnclosedTail || *Input.UnclosedTail < Src.GetStart(Node) || End < Src.GetCodeText().size()) {
			End = GetProtectedEnd(Src, Input, Src.GetStart(Node), End);
		}
		if(
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Header = HeaderEnds.find(Relation);
			Header != HeaderEnds.end()
		) End = Header->second;
		// ディレクティブを終える改行は，本文でなく外側の構文境界へ渡す
		if(Src.Is(Node, Core::Role::Preproc) && End > Src.GetStart(Node) && Src.GetCodeText()[End - 1] == '\n') --End;
		// 何れかの読みで行継続と読む改行（準備が詰めた行末の空白の後の物を含む）は論理行を終えない為，保護本文に残す（整形仕様 5.2，5.4）
		if(const std::string_view Code = Src.GetCodeText(), Text = Input.GetSrcText(); End < Code.size() && Code[End] == '\n') {
			const size_t Break = Src.OffsetInInput(End), Before = Break ? Text.rfind('\n', Break - 1) : std::string_view::npos;
			if(
				Break < Text.size() && EndsWithLineSplice(
					Text,
					Before == std::string_view::npos ? 0 : Before + 1,
					Break,
					Src.GetRules().Notation.LineSplices,
					Src.GetRules().Notation.CanSpliceAfterSpaces,
					false
				)
			) ++End;
		}
		// パーサーが前の境界に補った長さ０のトークンの後の空白は，末尾の空白と同じく前の構文境界へ渡す（インデントで本体を成す文法は行頭の空白を本文に残す）
		uint32_t Start = Src.GetStart(Node);
		for(
			uint32_t Pos = Start;
			Pos < End && std::string_view(" \t\r\n").find(Src.GetCodeText()[Pos]) != std::string_view::npos;
			++Pos
		) if(!Src.GetReading().HasIndentBlocks || Src.GetCodeText()[Pos] == '\n') Start = Pos + 1;
		Input.ProtectedErrors.push_back(
			{Node, {Start, End}, IsHeaderPart[Relation] && !Src.Is(Node, Core::Role::Block) && !Src.Is(Node, Core::Role::DeclSeq)}
		);
		Input.ProtectedRanges.emplace_back(Start, End);
	}
	if(!Input.IndependentUnits.empty()) {
		for(const ProtectedGap &Gap : Input.ProtectedGaps) Input.ProtectedRanges.push_back(Gap.Range);
		std::ranges::sort(Input.ProtectedRanges);
		// 独立した最上位の構文単位を残せる事の返戻
		return true;
	}
	// 広げた保護範囲とローカルのエラーの領域の始まりの順の並び
	std::vector<std::pair<uint32_t, uint32_t>> Ranges(Input.ProtectedRanges);
	Ranges.insert(Ranges.end(), LocalRanges.begin(), LocalRanges.end());
	std::ranges::sort(Ranges);
	// 保護領域の外にコードが残るかの返戻（保護領域が入力全体に及ぶ場合だけ見送る）
	return HasCodeOutside(Src, Ranges);
}

/**
 * トークン化前の Unicode エスケープを展開し，元のバイト境界を対応付ける関数
 * バックスラッシュ列の成立条件と繰り返した u を読み，生成したバックスラッシュは再展開しない
 * 本文長 B に対し O(B + 1)
 * @param Text トークン化前の本文
 * @return 展開後の値と元の境界（不正なエスケープは無い）
 * @throws std::bad_alloc 本文と境界のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は境界の要素数が上限を超える場合
 */
std::optional<LexemeReading> ParseAdapter::ReadUnicodeEscapes(const std::string_view Text) {
	// Unicode の読取状態の準備
	LexemeReading Reading;
	Reading.OriginalOffsets.push_back(0);
	size_t Slashes = 0;
	for(size_t Pos = 0; Pos < Text.size();) {
		const size_t Begin = Pos;
		std::optional<char32_t> Point;
		if(Text[Pos] == '\\' && !(Slashes % 2)) Point = ReadUnicodeEscape(Text, Pos);
		if(Point) {
			// 不正なエスケープの返戻
			if(*Point > 0X10FFFF) return std::nullopt; // Unicode の最大コードポイント
			if(*Point > 0XD7FF && *Point < 0XDC00) { // 上位サロゲートの範囲
				size_t Next = Pos;
				if(const std::optional<char32_t> Low = ReadUnicodeEscape(Text, Next); Low && *Low > 0XDBFF && *Low < 0XE000) { // 下位サロゲートの範囲
					*Point = (*Point << 10) + *Low - 0X35FDC00; // サロゲート対からコードポイントへの補正
					Pos = Next;
				}
			}
			const size_t Start = Reading.Text.size();
			// 単独のサロゲートはコメントの記号を作らず，綴りを保持する
			if(*Point > 0XD7FF && *Point < 0XE000) { // 単独のサロゲートの範囲
				Reading.Text.append(Text.substr(Begin, Pos - Begin));
				for(size_t At = Begin + 1; At <= Pos; ++At) Reading.OriginalOffsets.push_back(At);
			} else {
				TextEdit::EncodeUtf8(*Point, Reading.Text);
				for(size_t Idx = Start + 1; Idx < Reading.Text.size(); ++Idx) Reading.OriginalOffsets.push_back(Begin);
				Reading.OriginalOffsets.push_back(Pos);
			}
			Slashes = 0;
		} else {
			Pos = Begin + 1;
			Reading.Text.push_back(Text[Begin]);
			Reading.OriginalOffsets.push_back(Pos);
			Slashes = Text[Begin] == '\\' ? Slashes + 1 : 0;
		}
	}
	// 展開後の値と元の境界の返戻
	return Reading;
}

/**
 * コメントのトークン検査用の Unicode エスケープの展開関数
 * 原文の位置と出力本文は変えず，共有する翻訳段階の読取を使う
 * @param Text 検査するテキスト
 * @return トークン化前のエスケープを展開したテキスト（不正なエスケープは無い）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 */
std::optional<std::string> ParseAdapter::DecodeCommentEscapes(const std::string_view Text) {
	// コメント内のエスケープの読取
	std::optional<LexemeReading> Reading = ReadUnicodeEscapes(Text);
	// 不正なエスケープの返戻
	if(!Reading) return std::nullopt;
	// トークン検査用の展開済のテキストの返戻
	return std::move(Reading->Text);
}

/**
 * トークン化前に改行へ展開する Unicode のエスケープを持つかの判定関数
 * 連続したバックスラッシュの数が奇数の時だけ其の最後のバックスラッシュがエスケープを始める
 * テキストの長さ L に対し O(L)
 * @param Text テキスト
 * @return LF, CR へ展開するエスケープを持てば `true`
 */
bool ParseAdapter::HasEscapedLineBreak(const std::string_view Text) {
	// バックスラッシュの並びの走査
	for(size_t Pos = 0; Pos < Text.size();) {
		if(Text[Pos] != '\\') {
			++Pos;
			continue;
		}
		const size_t Begin = Pos;
		while(Pos < Text.size() && Text[Pos] == '\\') ++Pos;
		// 偶数本のバックスラッシュは互いにエスケープし合う
		if(!((Pos - Begin) % 2)) continue;
		size_t End = Pos - 1;
		// LF, CR へ展開するエスケープの返戻
		if(const std::optional<char32_t> Val = ReadUnicodeEscape(Text, End); Val == '\n' || Val == '\r') return true;
		// 読んだエスケープの後（エスケープでなければバックスラッシュの列の後）からの走査
		Pos = std::max(Pos, End);
	}
	// 改行へ展開するエスケープを持たない事の返戻
	return false;
}

/**
 * サーバー側のタグの中の範囲の取得関数（整形仕様 2.1，5.6）
 * 別の処理系がタグを先に綴りの儘読む為，閉じの前の最後の開きから其の閉じ迄を，中に要素の記法が在っても１つのタグとする
 * 生テキストとコメントの中の開きと閉じは読まない
 * ノード数 V，タグの種類の数 T，テキストの長さ B と範囲の数 R に対し O(V + TB + R log R)
 * @param Src 解析済のドキュメント
 * @return 開きの２字目から閉じの終わり迄の範囲（始まりの昇順）
 * @throws std::bad_alloc テキストのコピー又は範囲の列を確保出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::vector<std::pair<size_t, size_t>> ParseAdapter::GetServerTagRanges(const ParsedTree &Src) {
	std::vector<std::pair<size_t, size_t>> Ranges;
	const std::vector<std::pair<std::string_view, std::string_view>> &Tags = Src.GetReading().ServerTags;
	// タグの開きを持たないテキストの返戻
	if(
		std::ranges::none_of(
			Tags,
			[&Src](const std::pair<std::string_view, std::string_view> &Tag) -> bool {
				// タグの開きの有無の返戻
				return Src.find(Tag.first) != std::string::npos;
			}
		)
	) return Ranges;
	// 生テキストとコメントの字の除去
	std::string Readable(Src);
	WalkChildrenCursor(
		Src.GetRoot(),
		[&Src, &Readable](const TSNode Node) -> bool {
			// 開きと閉じを読むノードの内側へ降りる事の返戻
			if(!Src.Is(Node, Core::Role::RawTextNode) && !Src.Is(Node, Core::Role::CommentNode)) return true;
			const uint32_t Start = Src.GetStart(Node), Size = Src.GetEnd(Node) - Start;
			Readable.replace(Start, Size, Size, '\0');
			// 字を除いたノードの内側へ降りない事の返戻
			return false;
		}
	);
	for(const auto &[Open, Close] : Tags) for(size_t Pos = 0; Pos < Readable.size();) {
		const size_t End = Readable.find(Close, Pos);
		if(End == std::string::npos) break;
		const size_t Start = std::string_view(Readable).substr(Pos, End - Pos).rfind(Open);
		if(Start != std::string_view::npos) Ranges.push_back({Pos + Start + 1, End + Close.size()});
		Pos = End + Close.size();
	}
	std::ranges::sort(Ranges);
	// タグの中の範囲の返戻
	return Ranges;
}

/**
 * 改行を値其の物として保つ範囲の収集関数
 * リテラル・PHP の地の文・HTML の逐語内容とサーバー側のタグの範囲を原文順に集める
 * 保護範囲の確定に言語の走査が要る為，入力表現の正規化の為の試行解析を此処で行う（整形仕様 5.1，5.2）
 * 根から降り直す親と兄弟の照会は，原文の終わりで終わるリテラルのノード（高々１つ）だけで行う
 * 原文長 N，ノード数 V，範囲の数 R，試行解析と位置対応の総費用 Q に対し O(N + V + R log R + Q)
 * @param Profile 対象の文法
 * @param Src 原文
 * @param HasDataBoundary 入力で確定したデータ境界を末尾に持つ原文か
 * @param Trial 同じテキストの解析結果が在れば再利用する格納先
 * @param Preparation 同じ入力世代の準備の結果の格納先
 * @param Reason 解析の期限切又は初期化失敗で範囲を確定出来なかった理由の格納先
 * @return 改行候補を含む保護範囲（開始・終了のバイト位置）の並び（解析の未完了時は無い）
 * @throws FormatLimitExceeded 解析用の準備の試行解析が時間の上限を超えるか，パーサーを初期化出来ない場合
 * @throws std::bad_alloc 逐語範囲と試行解析のテキストの確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::optional<ParseAdapter::LiteralRangeList> ParseAdapter::LiteralRanges(
	const GrammarProfile &Profile,
	const std::string &Src,
	const bool HasDataBoundary,
	std::optional<ParsedTree> &Trial,
	std::shared_ptr<ParsePreparation> &Preparation,
	FailureReason &Reason
) {
	// 逐語保持する範囲列
	std::vector<std::pair<uint32_t, uint32_t>> Literals;
	// 方言で引用の読みが変わる生文字列は，其の境界を読む文法のリテラル境界も保ち，書換後に失った値を復元しない
	const ::Lang::ID LiteralLang = Profile.GetReading().UncertainRawStrLang;
	const GrammarProfile &LiteralProfile =
	LiteralLang == ::Lang::Unknown ? Profile : GrammarProfile::Resolve(::Lang::Get(LiteralLang));
	// トークン化前の展開で誤読を解き，保護範囲だけを原文の位置へ戻す
	std::optional<LexemeReading> Expanded;
	std::optional<ParsedTree> ExpandedTrial;
	if(Profile.GetRules().Notation.ShouldDecodeUnicodeEscapes && Src.find("\\u") != std::string::npos) {
		Expanded = ReadUnicodeEscapes(Src);
		if(!Expanded) {
			Reason = FailureReason::InputSyntaxError;
			// トークン化前の不正なエスケープの返戻
			return std::nullopt;
		}
		ExpandedTrial.emplace(Profile, Expanded->Text);
	}
	if(!ExpandedTrial && !Trial) {
		if(
			Preparation || Profile.GetRules().HasLineDirectives || Profile.GetReading().HasEmbeddedScripts ||
			Profile.GetReading().HasTemplateTags
		) {
			if(!Preparation) {
				Preparation = std::make_shared<ParsePreparation>();
				PrepareInput(Profile, Src, HasDataBoundary ? Src.size() : std::string::npos, *Preparation);
			}
			if(!Preparation->Text) {
				Reason = Preparation->Reason == FailureReason::None ? FailureReason::ParserUnreadable : Preparation->Reason;
				// 準備を終えずリテラル境界を確定出来ない事の返戻
				return std::nullopt;
			}
			Trial.emplace(LiteralProfile, Preparation->Text->empty() ? Src : *Preparation->Text);
			Trial->PreparationEdits = Preparation->Edits;
		} else Trial.emplace(LiteralProfile, Src);
	}
	const ParsedTree &Raw = ExpandedTrial ? *ExpandedTrial : *Trial;
	// 準備後の範囲を元の入力へ戻し，候補の改行は正規化前の本文で読む
	const auto InputPos = [&](const uint32_t Pos) -> uint32_t {
		return Preparation ? Raw.OffsetInInput(Pos) : Pos;
	};
	const std::string &Candidates = Preparation ? Src : static_cast<const std::string &>(Raw);
	// 試行解析を完了出来ず範囲を確定出来ない事の返戻
	if((Reason = GetTrialFailure(Raw)) != FailureReason::None) return std::nullopt;
	if(Raw.IsParsed()) {
		const std::pair<uint32_t, uint32_t> Body = GetOuterTextBounds(Raw);
		const ReadingRules &Reading = Profile.GetReading();
		if(Reading.HasOuterText && Body.first) Literals.emplace_back(0, Body.first);
		// 改行の正規化だけが使う範囲なので，CR 又は Unicode の区切の先頭バイトを含まない枝へ降りない
		// UTF-8 の同じ先頭バイトを持つ其の他の文字も含め，保護範囲の取漏しを防ぐ
		size_t Candidate = Candidates.find_first_of("\r\xC2\xE2");
		WalkChildrenCursor(
			Raw.GetRoot(),
			[&](const TSNode Node) -> bool {
				// 保護範囲の開始と終端の取得
				const uint32_t Start = InputPos(Raw.GetStart(Node)), End = InputPos(Raw.GetEnd(Node));
				while(Candidate < Start) Candidate = Candidates.find_first_of("\r\xC2\xE2", Candidate + 1);
				// 原文順のカーソルで，改行候補を持たない部分木を除く事の返戻
				if(Candidate >= End) return false;
				// ドキュメントに属するコメントと宣言のテキストは通常コメントと異なり逐語内容に為る
				if(Reading.HasCommentDocContent && (Raw.Is(Node, Core::Role::CommentNode) || Raw.Is(Node, Core::Role::MarkupDeclaration))) {
					Literals.emplace_back(Start, End);
					// 逐語内容の内側へ降りない事の返戻
					return false;
				}
				// 保持要素の開始・終了タグの間を１つの領域として保護し，子孫の空白も同じ契約で扱う
				if(Reading.HasCommentDocContent && Raw.Is(Node, Core::Role::MarkupElementNode)) {
					if(const TSNode Tag = Raw.GetFirstNamedChild(Node, Core::Role::StartTag); !ts_node_is_null(Tag)) {
						const TSNode Name = Raw.GetFirstNamedChild(Tag, Core::Role::TagNameNode);
						std::string Lower = ts_node_is_null(Name) ? std::string() : std::string(Raw.GetView(Name));
						ToLowerAscii(Lower);
						bool ShouldPreserve = GrammarProfile::GetMarkupTraits(Lower) & GrammarProfile::Preserve;
						ForEachNamedChild(
							Tag,
							[&](const TSNode Attribute) -> bool {
								// 名前と値を持つ属性でない子（タグ名等）を飛ばす事の返戻
								if(Raw.Is(Attribute, Core::Role::TagNameNode) || ts_node_named_child_count(Attribute) < 2) return true;
								std::string_view Val = Raw.GetView(ts_node_named_child(Attribute, 1));
								if(Val.size() > 1 && (Val.front() == '\'' || Val.front() == '"')) Val = Val.substr(1, Val.size() - 2);
								std::string AttributeName(Raw.GetView(ts_node_named_child(Attribute, 0)));
								ToLowerAscii(AttributeName);
								ShouldPreserve |= Profile.ReadMarkupAttributeFacts(Lower, AttributeName, Val).ShouldPreserveWhitespace;
								// 次の属性へ進む事の返戻
								return true;
							}
						);
						if(ShouldPreserve) {
							const TSNode Close = LastNamedChild(Node);
							if(
								const uint32_t End = !ts_node_is_null(Close) && Raw.Is(Close, Core::Role::MarkupClose) ? Raw.GetStart(Close) : Raw.GetEnd(Node);
								Raw.GetEnd(Tag) < End
							) Literals.emplace_back(Raw.GetEnd(Tag), End);
							// 保持要素の内側へ降りない事の返戻
							return false;
						}
					}
				}
				// PHP の地の文も出力其の物の為，リテラルと同じく改行を保つ
				// 行連結を持つ通常の引用の物理改行は値でなく，生文字列の内容は準備が記録した範囲で保つ
				// 改行を値とするリテラル以外の内側へ降りる事の返戻
				if(
					!Raw.Is(Node, Core::Role::InlineText) && !Raw.Is(Node, Core::Role::LiteralInterior) && !Raw.Is(Node, Core::Role::SrcLeaf) &&
					!Raw.Is(Node, Core::Role::RenderedText) || Raw.Is(Node, Core::Role::Comment) || !Profile.GetRules().Notation.LineSplices.empty()
				) return true;
				const uint32_t Count = ts_node_child_count(Node);
				// 登録の開きの直後から構文を成せずに原文の終わり迄続く内容（エラーのノードの中で後に閉じのノードの無い物）か
				const bool IsOpenBody = Raw.GetEnd(Node) == Raw.GetCodeText().size() && [&] -> bool {
					const TSNode Prev = ts_node_prev_sibling(Node);
					// エラーのノードの最後の子で，直前のノードが登録の開きで終わるかの返戻
					return Raw.IsError(ts_node_parent(Node)) && ts_node_is_null(ts_node_next_sibling(Node)) && !ts_node_is_null(Prev) &&
					Raw.GetEnd(Prev) == Raw.GetStart(Node) && std::ranges::any_of(
						Reading.Literals,
						[&Raw, Prev](const LiteralReading &Literal) -> bool {
							// 前のノードが登録の開きで終わるかの返戻
							return !Literal.Open.empty() && Raw.GetView(Prev).ends_with(Literal.Open);
						}
					);
				}();
				// 閉じの区切をパーサーが補ったか閉じの区切の無いリテラルは値でなく入力のエラーの内容であり，其の中の改行も其の言語の行境界とする事の返戻
				if(Count && Raw.IsMissing(ts_node_child(Node, Count - 1)) || IsOpenBody) return false;
				// 値でなくコードを持つ雛形の補間を除く，逐語範囲の記録
				uint32_t From = Start;
				ForEachNamedChild(
					Node,
					[&](const TSNode Child) -> void {
						// リテラルの本文の子の終了
						if(!Raw.Is(Child, Core::Role::TemplateInterpolation)) return;
						Literals.emplace_back(From, InputPos(Raw.GetStart(Child)));
						From = InputPos(Raw.GetEnd(Child));
						// 終了
						return;
					}
				);
				Literals.emplace_back(From, End);
				// 補間の中のリテラルを集める為に降りるかの返戻
				return From > Start;
			}
		);
		if(Reading.HasOuterText && Body.second < Raw.size()) Literals.emplace_back(Body.second, static_cast<uint32_t>(Raw.size()));
		// 別の処理系が綴りの儘読むタグは，中の言語の事実が無い為，改行も原文の儘保つ（整形仕様 5.6）
		if(Reading.HasCommentDocContent) for(const auto &[Start, End] : GetServerTagRanges(Raw)) {
			Literals.emplace_back(InputPos(static_cast<uint32_t>(Start)), InputPos(static_cast<uint32_t>(End)));
		}
		// テンプレートの地の文と区切も出力其の物の為，解析用の語へ置き換えた原文の範囲の改行を保つ
		if(Reading.HasTemplateTags && Preparation) {
			for(const LexemeRestoration &Restoration : Preparation->Restorations) if(Restoration.IsTemplateBoundary) {
				const uint32_t Start = InputPos(Restoration.Start);
				Literals.emplace_back(Start, Start + Restoration.TemplateSpan);
			}
		}
		std::ranges::sort(Literals);
	}
	if(ExpandedTrial) for(std::pair<uint32_t, uint32_t> &Range : Literals) {
		Range.first = static_cast<uint32_t>(Expanded->OriginalOffsets[Range.first]);
		Range.second = static_cast<uint32_t>(Expanded->OriginalOffsets[Range.second]);
	}
	const std::span<const LiteralRange> PreparedRanges =
	Preparation ? std::span<const LiteralRange>(Preparation->VerbatimRanges) : std::span<const LiteralRange>();
	// 原文順の範囲列を線形に併合し，準備した保護範囲が AST のリテラル範囲と重なる場合も１つに保つ
	if(!PreparedRanges.empty()) {
		LiteralRangeList Combined;
		if(PreparedRanges.size() > Combined.max_size() - Literals.size()) throw std::length_error("too many literal ranges");
		Combined.reserve(Literals.size() + PreparedRanges.size());
		std::merge(Literals.begin(), Literals.end(), PreparedRanges.begin(), PreparedRanges.end(), std::back_inserter(Combined));
		size_t Kept = 0;
		for(const LiteralRange &Range : Combined) {
			if(Kept && Range.first < Combined[Kept - 1].second) {
				Combined[Kept - 1].second = std::max(Combined[Kept - 1].second, Range.second);
			} else Combined[Kept++] = Range;
		}
		Combined.resize(Kept);
		Literals = std::move(Combined);
	}
	// 保つ範囲の並びの返戻
	return Literals;
}

/**
 * 解析用のマーカーの本来のトークンへのデコード関数（整形仕様 4.3，5.2，中核のトークン・幅の計数・最終テキストへマーカーを残さない）
 * 原文の連続した断片の中に全体が在る置換したトークンを原文のテキストへ戻し，マーカーを戻す
 * コメントを除いて不連続に為ったテキストは，断片毎に此の関数でデコードしてから繋ぐ（断片を跨いで位置を推定しない）
 * 断片の長さ N，中の置換数 R，記録数 M，座標の逆変換の総費用 Q に対し O(N + R + log(M + 1) + Q)
 * @param Src マーカーを置いた原文の解析結果
 * @param Text 解析用の本文の連続した断片のテキスト
 * @param Start 解析用の本文に於ける断片の始まり
 * @param IsCodeText 原文のコード行として比較し，解析用に挿した括弧を戻すか
 * @return 本来のトークンのテキスト
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string ParseAdapter::DecodeLexeme(const ParsedTree &Src, std::string Text, const uint32_t Start, const bool IsCodeText) {
	// 原表記へ戻すトークンデータの取得
	const std::vector<LexemeRestoration> &Restorations = Src.GetLexemeRestorations();
	const uint32_t End = Start + static_cast<uint32_t>(Text.size());
	const std::vector<LexemeRestoration>::const_iterator First =
	std::ranges::lower_bound(Restorations, Start, std::less<uint32_t>(), &LexemeRestoration::Start);
	const bool HasInsertedParens = IsCodeText &&
	(!Src.GetSyntheticGroups().empty() || !Src.GetReading().TrailingDataMarker.empty() && !Src.PreparationEdits.empty());
	// 復元するトークンと解析用の括弧の無い断片の返戻
	if((First == Restorations.end() || First->Start >= End) && !HasInsertedParens) return DecodeMarks(Src, std::move(Text));
	// 連続した断片を前進して合成し，多数の復元毎に同じ接尾部を移さない
	std::string Restored;
	Restored.reserve(Text.size());
	// 行比較だけでは，原文で幅を持たない解析用の括弧を除く（投影のトークンは保つ）
	const auto Append = [&](const uint32_t Begin, const uint32_t Limit) -> void {
		// 解析用の括弧を除いたテキストの追加
		if(!HasInsertedParens) Restored.append(Text, Begin - Start, Limit - Begin);
		else for(uint32_t At = Begin; At < Limit; ++At) {
			const char Token = Text[At - Start];
			if((Token == '(' || Token == ')') && Src.OffsetInInput(At) == Src.OffsetInInput(At + 1)) continue;
			Restored += Token;
		}
		// 終了
		return;
	};
	uint32_t Pos = Start;
	for(std::vector<LexemeRestoration>::const_iterator Cur = First; Cur != Restorations.end() && Cur->Start < End; ++Cur) {
		if(Cur->End > End) continue;
		Append(Pos, Cur->Start);
		Restored += Cur->Original;
		Pos = Cur->End;
	}
	Append(Pos, End);
	// マーカーを戻したトークンの返戻
	return DecodeMarks(Src, std::move(Restored));
}

/**
 * マクロの本体のトークンの範囲の取得関数（整形仕様 5.2，トークン間空白仕様 3.4）
 * 文字・文字列のリテラルとコメントの中の空白で分けず，其の外の空白の並びで分けたトークンの範囲を返す（空白の量は読まない）
 * 本体の長さ N に対し O(N)
 * @param Body マクロの本体のテキスト（連結後の１論理行）
 * @param IsHeaderName ヘッダー名を引数に取るディレクティブの引数か（`<` から `>` 迄も分けない）
 * @return トークンの始まりと終わりの並び（原文順）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::vector<std::pair<uint32_t, uint32_t>> ParseAdapter::MacroBodyTokens(const std::string_view Body, const bool IsHeaderName) {
	// トークンの区切とコメント記法の準備
	std::vector<std::pair<uint32_t, uint32_t>> Tokens;
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	// 文字参照を含む空白の判定
	const auto IsBlank = [](const unsigned char Char) -> bool {
		// トークンを区切る空白かの返戻
		return Char == ' ' || Char == '\t' || Char == '\r' || Char == '\n' || Char == '\f' || Char == '\v';
	};
	// 空白の外に在るトークンの範囲の収集
	for(size_t Pos = 0; Pos < Body.size();) {
		if(IsBlank(Body[Pos])) {
			++Pos;
			continue;
		}
		const size_t Start = Pos;
		while(Pos < Body.size() && !IsBlank(Body[Pos])) {
			if(const unsigned char Char = Body[Pos]; Char == '"' || Char == '\'' || IsHeaderName && Char == '<') {
				// リテラル・ヘッダー名の閉じ迄（リテラルのエスケープした字を飛ばす）
				const unsigned char Close = Char == '<' ? '>' : Char;
				for(++Pos; Pos < Body.size() && Body[Pos] != Close; ++Pos) if(Body[Pos] == '\\' && Close != '>') ++Pos;
				Pos = std::min(Pos + 1, Body.size());
			} else if(Body.substr(Pos).starts_with(BlockOpen)) {
				Pos = std::min(Body.find(BlockClose, Pos + BlockOpen.size()), Body.size() - BlockClose.size()) + BlockClose.size();
			} else if(Body.substr(Pos).starts_with(LineOpen)) Pos = Body.size();
			else ++Pos;
		}
		Tokens.emplace_back(static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos));
	}
	// トークンの範囲の返戻
	return Tokens;
}

/**
 * マーカーへ置き換えたリンケージ指定の波括弧のディレクティブかの判定関数
 * テキスト長 B に対し O(B)
 * @param Src マーカーを置いた原文の解析結果
 * @param Node プリプロセッサーディレクティブのノード
 * @return 解析の為に置いた `#pragma <マーカー>O<エンコードしたリテラル><マーカー>` / `#pragma <マーカー>C` なら `true`（トークンへ分けず１つの葉としてデコードする）
 */
bool ParseAdapter::IsLinkageGuard(const ParsedTree &Src, const TSNode Node) {
	// 対象テキストの取得
	const std::string_view Text = Src.GetView(Node);
	const unsigned char Marker = Src.GetAnalysisMark();
	const std::string_view Head = Src.GetReading().LinkageMarkerDirective;
	// マーカーのディレクティブかの返戻
	return Marker && !Head.empty() && Text.starts_with(Head) && Text.size() > Head.size() + 1 && Text[Head.size()] == Marker &&
	(Text[Head.size() + 1] == 'O' || Text[Head.size() + 1] == 'C');
}

/**
 * 埋込の終端の保持の判定関数
 * 親の文法で確定した開始・終了タグの間に中身を置き，HTML 仕様の本文のトークン化で辿る（整形仕様 5.6）
 * 中身の長さ N に対し O(N)
 * @param Src 解析した HTML
 * @param Embed 埋込
 * @param Body 開始・終了タグの間に置く中身（原文又は整形した結果）
 * @return 終了タグの位置で要素が閉じるなら `true`
 */
bool ParseAdapter::HasPreservedEmbeddedEnd(const ParsedTree &Src, const EmbeddedContent &Embed, const std::string_view Body) {
	// 親の文法で確定した開始・終了タグと，其の間のトークン化の終端の照合
	const TSNode Open = ts_node_named_child(Embed.Element, 0);
	const TSNode Close = Src.GetFirstNamedChild(Embed.Element, Core::Role::MarkupClose);
	// 欠落したタグ又は本文に吸われた終端を持ち，保持境界を確定出来ない事の返戻
	if(
		ts_node_is_null(Open) || !Src.Is(Open, Core::Role::StartTag) || ts_node_has_error(Open) || ts_node_is_null(Close) ||
		ts_node_has_error(Close) || ts_node_is_missing(Close)
	) return false;
	const ReadingRules &Rules = Src.GetReading();
	const bool IsScript = Src.Is(Embed.Element, Core::Role::EmbeddedScriptElement);
	const RawTextClose Found = FindRawTextClose(Rules, Body, IsScript ? Rules.RawTextEscapeElement : Rules.RawTextPlainElement);
	// 中身の途中で閉じず，後に続く終了タグで要素が閉じるかの返戻
	return Found.Pos == std::string_view::npos && !Found.IsDoubleEscaped;
}

/**
 * 親が要素の内容を字の儘読むか，マークアップとして読むかの取得関数（整形仕様 5.3.2，5.6）
 * 外来内容 (SVG, MathML) の要素と，XML の契約を持つ HTML の要素の内容では，`<!--` から `-->` 迄が親のコメントに為り，文字参照が字に為る
 * 祖先の数 D，祖先の開始タグの長さの和 B に対し O(D + B)
 * @param Src 解析済の HTML
 * @param Element 判定対象の要素
 * @return 内容の読方（XML の契約を持つ HTML の要素は，HTML の構文解析では字の儘読まれる）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
MarkupReading ParseAdapter::GetMarkupReading(const ParsedTree &Src, const TSNode Element) {
	const ReadingRules &Reading = Src.GetReading();
	// 要素から外側への開始タグ
	std::vector<TSNode> Tags;
	for(TSNode Up = Element; !ts_node_is_null(Up); Up = Src.GetParentOf(Up)) {
		// 開始タグは要素の最初の子で，要素でない根は持たない
		if(const TSNode Tag = ts_node_named_child(Up, 0); !ts_node_is_null(Tag) && Src.Is(Tag, Core::Role::StartTag)) {
			Tags.push_back(Tag);
		}
	}
	bool IsXml = false;
	GrammarProfile::MarkupContext Ctx = GrammarProfile::MarkupContext::Html;
	for(const TSNode Tag : Tags | std::views::reverse) {
		const TSNode Name = Src.GetFirstNamedChild(Tag, Core::Role::TagNameNode);
		std::string Lower = ts_node_is_null(Name) ? std::string() : std::string(Src.GetView(Name));
		ToLowerAscii(Lower);
		std::optional<std::string> Encoding;
		ForEachNamedChild(
			Tag,
			[&](const TSNode Attribute) -> bool {
				// 名前と値を持つ属性でない子（タグ名等）を飛ばす事の返戻
				if(!Src.Is(Attribute, Core::Role::Attribute) || ts_node_named_child_count(Attribute) < 2) return true;
				const std::string_view Key = Src.GetView(ts_node_named_child(Attribute, 0));
				std::string_view Val = Src.GetView(ts_node_named_child(Attribute, 1));
				if(Val.size() > 1 && (Val.front() == '\'' || Val.front() == '"')) Val = Val.substr(1, Val.size() - 2);
				const bool IsNamespace = Src.GetProfile().IsSpelling(Key, Core::Word::NamespaceAttribute);
				const bool IsEncoding = !Encoding && IsHtmlNameEqual(Key, Reading.MarkupEncodingAttribute);
				// 名前空間でもエンコーディングでもない属性を飛ばす事の返戻
				if(!IsNamespace && !IsEncoding) return true;
				// 属性の値は，文字参照を読んだ後の値で比べる
				std::string Decoded = GrammarProfile::DecodeMarkupAttribute(Val).value_or(std::string());
				IsXml = IsXml || IsNamespace && Decoded == Reading.NativeNamespaceVal;
				if(IsEncoding) Encoding = std::move(Decoded);
				// 次の属性へ進む事の返戻
				return true;
			}
		);
		Ctx = GrammarProfile::GetMarkupContext(Ctx, Lower);
		Ctx = GrammarProfile::GetMarkupChildContext(Ctx, Lower, Encoding.value_or(std::string()));
	}
	// 外来内容の読方の返戻
	if(Ctx != GrammarProfile::MarkupContext::Html) return MarkupReading::Markup;
	// HTML の要素の読方の返戻
	return IsXml ? MarkupReading::Shared : MarkupReading::Text;
}

/**
 * 親がマークアップとして読む埋込の中身の，実行される字への変換関数（整形仕様 2.1, 5.3.2, 5.6）
 * 外来内容は文字参照を字へ換える（タグを持つ中身と，区間・コメントと参照が混ざる中身と，親のコメントを読み分けない言語の，コメントを持つ中身は，字の列だけでは親の内容を表せない）
 * XML の契約を持つ HTML の要素の，XML として読める参照は，HTML の構文解析では字の儘，XML では表す字に読まれる為，両方の読みを解析して照らす
 * 片方の読みだけが構文を成せば其の読みに従い，トークンの列と文の境界が同じ中身は字の儘とし，異なる中身は本文を１つに定めれない
 * 中身の長さ N，試行解析の費用 P，ノード数 V と参照の数 R に対し平均 O(N + P + V log(R + 1))（参照の無い中身は O(N)）
 * @param Embed 埋込
 * @param Text 埋込の中身（換えた本文で上書きする）
 * @param HasSharedReferences 字の儘の中身が，XML の読みでは文字参照を持つかの格納先
 * @return 換えた参照の対応（換えない中身は空，親の内容を１つの字の列で表せない中身は無）
 * @throws FormatLimitExceeded 試行の解析が期限を超えた場合，又はパーサーの初期化に失敗した場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<MarkupReferences> ParseAdapter::ReadMarkupText(
	const EmbeddedContent &Embed,
	std::string &Text,
	bool &HasSharedReferences
) {
	MarkupReferences References;
	// 字の儘読む中身の返戻
	if(Embed.Reading == MarkupReading::Text) return References;
	const bool IsShared = Embed.Reading == MarkupReading::Shared;
	MarkupReferences::Content Found = MarkupReferences::Read(Text, IsShared);
	HasSharedReferences = IsShared && !Found.References.empty();
	// 参照の無い中身と，XML として読めない中身の返戻
	if(IsShared && (Found.References.empty() || Found.HasPlainMark)) return References;
	// 親がマークアップとして読む内容を，字の列だけでは表せないか
	const bool HasMarkup = Found.HasTag || Found.HasSection && (
		!Found.References.empty() ||
		!Embed.Lang.IsInMarkup && Text.contains(Core::CommentRepository::GetOpenerOf(CommentNotation::HtmlOpenLine))
	);
	// 字の列で表せない外来内容の返戻
	if(!IsShared && HasMarkup) return std::nullopt;
	// 参照の無い中身の返戻
	if(Found.References.empty()) return References;
	const GrammarProfile &Profile = GrammarProfile::Resolve(Embed.Lang);
	const std::vector<size_t> Spaces = PlaceSpaceReferences(Profile.GetReading(), Text, Found.References);
	if(IsShared || !Spaces.empty()) {
		// トークンの間の Unicode の空白をパーサーへ伝えた読み（整形仕様 5.2）
		const auto ReadSpaced = [](const ParsedTree &Trial, std::optional<ParsedTree> &Spaced) -> const ParsedTree & {
			if(!Trial.IsParsed()) throw FormatLimitExceeded("markup reference reading probe did not complete", GetTrialFailure(Trial).Val);
			// 換える空白が無ければ元の読み，在れば空白を換えた読みの返戻
			return CollectUnicodeSpaces(Trial, Spaced).empty() ? Trial : *Spaced;
		};
		const ParsedTree DecodedTrial(Profile, MarkupReferences().Decode(Text, Found));
		std::optional<ParsedTree> DecodedSpaced;
		const ParsedTree &Decoded = ReadSpaced(DecodedTrial, DecodedSpaced);
		if(IsShared) {
			const ParsedTree PlainTrial(Profile, Text);
			std::optional<ParsedTree> PlainSpaced;
			const ParsedTree &Plain = ReadSpaced(PlainTrial, PlainSpaced);
			const bool IsPlainReadable = IsReadable(Plain), HasSameValidity = IsPlainReadable == IsReadable(Decoded);
			// 字の儘の読みだけが構文を成す中身と，何方の読みでも同じトークンの列を持つ中身の返戻
			if(HasSameValidity ? HasSameTokens(Plain, Decoded, Found.References) : IsPlainReadable) return References;
			// 本文を１つに定めれない中身と，定まる本文を字の列で表せない中身の返戻
			if(HasSameValidity || HasMarkup) return std::nullopt;
		}
		KeepInnerSpaceReferences(Decoded, Spaces, Found.References);
	}
	Text = References.Decode(Text, Found);
	HasSharedReferences = false;
	// 換えた参照の対応の返戻
	return References;
}

/**
 * 空白・改行を表す文字参照を其の字で置く関数（整形仕様 5.2，5.6）
 * CR の参照は，後に続く改行と合わせて１つの改行を成すなら行末の空白，其の他は LF で読む
 * 参照の数 R に対し O(R)
 * @param Reading 埋込の文法の読取規則
 * @param Text 埋込の中身
 * @param References 同じ中身から収集した参照（字の儘置く参照を書き加える）
 * @return 字の儘置いた空白・改行の参照の番号（原文順）
 * @throws std::bad_alloc 番号の列を確保出来ない場合
 * @throws std::length_error 番号の列の要素数上限を超える場合
 */
std::vector<size_t> ParseAdapter::PlaceSpaceReferences(
	const ReadingRules &Reading,
	const std::string_view Text,
	std::vector<MarkupReferences::Reference> &References
) {
	std::vector<size_t> Spaces;
	for(size_t Idx = 0; Idx < References.size(); ++Idx) {
		MarkupReferences::Reference &Ref = References[Idx];
		// 何処でも字の儘置く参照と，１つの字を表さない参照の読飛し
		if(Ref.IsPlain || !Ref.Val) continue;
		std::string Char;
		TextEdit::EncodeUtf8(*Ref.Val, Char);
		// 埋込の文法が空白・改行と読まない字の読飛し
		if(!TextEdit::IntertokenSpaceAt(Char, Reading, 0)) continue;
		if(Ref.Val == '\r') {
			const bool HasBreak = Ref.End < Text.size() && (Text[Ref.End] == '\n' || Text[Ref.End] == '\r') ||
			Idx + 1 < References.size() && References[Idx + 1].Start == Ref.End && References[Idx + 1].Val == '\n';
			Ref.Val = HasBreak ? ' ' : '\n';
		}
		Ref.IsPlain = true;
		Spaces.push_back(Idx);
	}
	// 字の儘置いた参照の番号の返戻
	return Spaces;
}

/**
 * トークンの内側の空白を表す文字参照を，元の綴りへ戻す関数（整形仕様 5.2，5.6）
 * コメントの中の行の区切は，コメントの終わりと行の数を決める為，字の儘とする
 * ノード数 V，参照の数 R に対し O(V + R)
 * @param Read 空白・改行の参照を字の儘置いた本文の解析結果
 * @param Spaces 字の儘置いた空白・改行の参照の番号（原文順）
 * @param References 同じ中身から収集した参照（元の綴りで書く参照を書き加える）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::KeepInnerSpaceReferences(
	const ParsedTree &Read,
	const std::span<const size_t> Spaces,
	std::vector<MarkupReferences::Reference> &References
) {
	std::span<const size_t>::iterator Next = Spaces.begin();
	WalkChildrenCursor(
		Read.GetRoot(),
		[&Read, Spaces, &References, &Next](const TSNode Node) -> bool {
			// 子を持つノードの内側の走査の返戻
			if(ts_node_child_count(Node)) return true;
			while(Next != Spaces.end() && References[*Next].Pos < Read.GetStart(Node)) ++Next;
			const std::vector<std::string_view> &Breaks = Read.GetReading().CommentLineBreaks;
			for(; Next != Spaces.end() && References[*Next].Pos < Read.GetEnd(Node); ++Next) {
				MarkupReferences::Reference &Ref = References[*Next];
				std::string Char;
				TextEdit::EncodeUtf8(*Ref.Val, Char);
				Ref.IsPlain = Read.Is(Node, Core::Role::Comment) && std::ranges::find(Breaks, Char) != Breaks.end();
			}
			// 子の無いノードへ降りない事の返戻
			return false;
		}
	);
	// 終了
	return;
}

/**
 * 文字参照を字の儘読む本文と字へ換えて読む本文の，トークンの列と文の境界が同じかの判定関数（整形仕様 2.2，5.6）
 * 構文木のノードの種類と範囲を先行順に照らす
 * 文字列の本文は何方の読みでも元の綴りで書く為，補間だけを照らし，コメントは文の境界を決める行の区切の数も照らす
 * 両方の本文の長さ N，ノード数 V と参照の数 R に対し O(N + V log(R + 1))
 * @param Plain 字の儘読む本文の解析結果
 * @param Decoded 字へ換えて読む本文の解析結果
 * @param References 同じ中身から収集した参照（換えた本文での位置を持つ）
 * @return 全てのトークンが対応するなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::HasSameTokens(
	const ParsedTree &Plain,
	const ParsedTree &Decoded,
	const std::span<const MarkupReferences::Reference> References
) {
	// 照らすノード
	struct Part {
		TSSymbol Symbol; // 文法の記号
		size_t Start; // 換えた本文での始まり
		size_t End; // 換えた本文での終わり
		size_t BreakCount; // コメントの中の行の区切の数

		bool operator==(const Part &) const = default; // 全ての項目の比較関数
	};
	// 読んだ本文のノードの，換えた本文での範囲の収集関数
	const auto Collect =
	[&Decoded](const ParsedTree &Read, const std::span<const MarkupReferences::Reference> Found) -> std::vector<Part> {
		// 読んだ本文の位置の，換えた本文での位置
		const auto Locate = [&Decoded, &Read, Found](const size_t Pos) -> size_t {
			const std::span<const MarkupReferences::Reference>::iterator Next =
			std::ranges::lower_bound(Found, Pos, {}, &MarkupReferences::Reference::Start);
			// 参照の途中の位置の返戻
			if(Next != Found.begin() && std::prev(Next)->End > Pos) return std::string_view::npos;
			// 後に続く参照又は本文の終わりから測った位置の返戻
			return Next == Found.end() ? Decoded.size() - (Read.size() - Pos) : Next->Pos - (Next->Start - Pos);
		};
		std::vector<Part> Parts;
		WalkChildrenCursor(
			Read.GetRoot(),
			[&Read, &Locate, &Parts](const TSNode Node, const TSNode Parent) -> bool {
				// 文字列の本文を照らさない事の返戻
				if(Read.Is(Parent, Core::Role::StrLikeAll) && !Read.Is(Node, Core::Role::StrInterpolation)) return false;
				size_t BreakCount = 0;
				if(Read.Is(Node, Core::Role::Comment)) for(const std::string_view Break : Read.GetReading().CommentLineBreaks) {
					const std::string_view Text = Read.GetView(Node);
					for(size_t Pos = Text.find(Break); Pos != std::string_view::npos; Pos = Text.find(Break, Pos + 1)) ++BreakCount;
				}
				Parts.push_back({ts_node_symbol(Node), Locate(Read.GetStart(Node)), Locate(Read.GetEnd(Node)), BreakCount});
				// 子を照らす事の返戻
				return true;
			}
		);
		// 先行順のノードの返戻
		return Parts;
	};
	// 全てのノードの対応の返戻
	return Collect(Plain, References) == Collect(Decoded, {});
}

/**
 * ドキュメント順の埋込の中身の列挙関数（整形と配置が同じ順で埋込を数える，整形仕様 5.6）
 * `script` / `style` を，中身の無い物と言語を確定出来ない物も含めて集める
 * ノード数 N，埋込数 E，其の祖先の数 D と開始タグの長さの和 B に対し O(N + E(D + B))
 * @param Src 解析済の HTML
 * @return ドキュメント順の埋込の中身
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::vector<ParseAdapter::EmbeddedContent> ParseAdapter::EmbeddedContents(const ParsedTree &Src) {
	// 所有要素毎の埋込内容の収集準備
	std::vector<EmbeddedContent> Contents;
	WalkRecordedChildren(
		Src,
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// ドキュメント領域を除いたノードの走査
			// ドキュメントの内容である HTML のコメントの内側へ降りない事の返戻
			if(Src.Is(Node, Core::Role::CommentNode)) return false;
			// `script` / `style` 以外の子孫を走査し続ける事の返戻
			if(!Src.Is(Node, Core::Role::EmbeddedCodeElement)) return true;
			::Lang Lang = HtmlEmbeddedLang(Src, Node);
			const MarkupReading Reading = GetMarkupReading(Src, Node);
			Lang.IsInMarkup = Lang == Src.GetReading().EmbeddedScriptLang && Reading != MarkupReading::Text;
			Contents.push_back({Node, Src.GetFirstNamedChild(Node, Core::Role::RawTextNode), Lang, Reading});
			// `script` / `style` の内側へ降りない事の返戻
			return false;
		}
	);
	// 埋込の中身の返戻
	return Contents;
}

/**
 * 独立して整形した埋込の出力を置く所有領域の生成関数（整形仕様 5.6，親の原文へ書き戻さず投影が所有領域とする）
 * 最終テキストとコメントは渡さず，親の中核は子の変更不能なコードだけを取得する
 * O(1)
 * @param Code 子の確定したコード・断片・配置枠
 * @return 子のコードだけを持つ所有領域
 */
Core::OwnedRegion ParseAdapter::OwnEmbeddedOutput(std::shared_ptr<const LaidOutCode> Code) {
	// 子のコードだけを親へ渡す所有領域の返戻
	return {std::move(Code)};
}

/**
 * 空の実引数の括弧をパーサーがエラーと読んだかの判定関数
 * 直接の子数 C に対し O(C)
 * @param Src 判定対象を含む解析済のソース
 * @param Node 判定対象のエラーノード
 * @param Parent Node の直接の親
 * @return 空の実引数のインクルードに実在する丸括弧を持つ場合だけ `true`
 */
bool ParseAdapter::IsEmptyArgError(const ParsedTree &Src, const TSNode Node, const TSNode Parent) {
	// 空の引数を誤読する文法の照合
	if(!Src.GetReading().CanMisreadRuleArgs || ts_node_is_null(Parent) || !Src.Is(Parent, Core::Role::IncludeStmtNode)) {
		// 空括弧を誤読する文法のインクルード以外は許容しない事の返戻
		return false;
	}
	// 空括弧の実トークンの判定の返戻
	return HasEmptyArgTokens(Src, Node);
}

/**
 * 解析用の入力の適応関数（整形仕様 4.4 の `Adapt`，5.2）
 * テキストの段の可逆な保護・解析・トークン化前のエスケープの展開・パーサーの読違の修復・修復後の木の埋込内容の列挙を入力側で完結させる
 * 試行解析の結果は，確定した入力と文法が一致する限り後の工程が再利用する
 * 原文長 B と準備・解析の総費用 Q に対し O(B + Q)
 * @param Profile 入力で選んだ文法
 * @param Normalized 正規化したテキストと入力の指定
 * @param ChangedEnds 整形した結果を置くと中身の終わりが変わる埋込の要素の，正規化したテキストでの位置と中身の破損の区分（整形仕様 5.6）
 * @return 適応の結果
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
ParseInput ParseAdapter::Adapt(
	const GrammarProfile &Profile,
	InputNormalizer::NormalizedInput &Normalized,
	const std::unordered_map<uint32_t, ParseIssue> &ChangedEnds
) {
	// 工程の入口での中断の確認
	ParserAllocator::CheckInterruption();
	// ソースの読取と適応結果の取得
	ParseInput Input = Read(Profile, Normalized);
	// 受理する位置の外の不透明なバイトを含む最小のノードは，処理系が拒む入力として其のノードの範囲を保護する（整形仕様 5.1.1, 5.4, 11.3）
	if(Input.Decision == ParseDecision::Continue && !Normalized.OpaqueUnits.empty()) {
		for(const std::pair<uint32_t, uint32_t> &Unit : Normalized.OpaqueUnits) {
			Input.UnreadableOffsets.push_back(Unit.first);
			Input.LocalUnreadableExprs.push_back(Unit);
		}
		Input.Src->Issue = ParseIssue::InputSyntax;
	}
	// 読取を続けれた入力の修復
	if(Input.Decision == ParseDecision::Continue) {
		const bool HasSplit = Profile.GetReading().HasPreprocMacros && Normalized.OpaqueUnits.empty() && (
			!Input.Src->DirectiveLines.empty() && ts_node_has_error(Input.Src->GetRoot()) || std::ranges::any_of(
				Input.UnreadableSpans,
				[](const UnreadableSpan &Span) -> bool {
					// 最初の枝の後を覆った条件かの返戻
					return Span.CoveredStart;
				}
			)
		);
		if(!HasSplit || !ReadListBranches(Input)) CanRepair(Input);
	}
	// 修復で読み直した木が初めて行頭の閉じの無い開きをエラーの無い構文と読んだ時も，開きから後を逐語の末尾とする
	if(Input.Decision == ParseDecision::Continue) HaltMisreadOpener(Input);
	// 埋込内容は修復で木を差し替えた後に１度だけ列挙し，以後の保護の判定と整形が同じ世代の木の要素を使う
	if(Input.Decision == ParseDecision::Continue && Input.Src->GetReading().HasEmbeddedScripts) {
		Input.Embeds = EmbeddedContents(*Input.Src);
		// 親の文法で本文と前後の境界を確定出来ない埋込内容と，整形した結果を置くと終わりが変わる埋込内容は，子の処理を始めず，其の内容を含む要素から処理系の読みで要素を閉じる終了タグ迄（無ければ入力の終わり迄）を保護する（整形仕様 5.4，5.6）
		// 原文順に辿って直前に保護した範囲の内側で始まる要素を走査しない為，各走査の範囲は重ならない
		if(const ReadingRules &Reading = Input.Src->GetReading(); !Reading.RawTextEndOpen.empty()) {
			const std::string_view Text = Input.Src->GetCodeText();
			uint32_t ProtectedEnd = 0;
			for(const EmbeddedContent &Content : Input.Embeds) {
				const uint32_t Start = Input.Src->OffsetInInput(Input.Src->GetStart(Content.Element));
				const std::string_view Raw = ts_node_is_null(Content.RawText) ? std::string_view() : Input.Src->GetView(Content.RawText);
				if(
					Input.Src->GetStart(Content.Element) < ProtectedEnd ||
					!ChangedEnds.contains(Start) && HasPreservedEmbeddedEnd(*Input.Src, Content, Raw)
				) continue;
				const TSNode Open = ts_node_named_child(Content.Element, 0);
				const uint32_t Body = !ts_node_is_null(Content.RawText) ?
				Input.Src->GetStart(Content.RawText) :
				!ts_node_is_null(Open) && Input.Src->Is(Open, Core::Role::StartTag) ?
				Input.Src->GetEnd(Open) :
				Input.Src->GetStart(Content.Element);
				const bool IsScript = Input.Src->Is(Content.Element, Core::Role::EmbeddedScriptElement);
				const RawTextClose Found =
				FindRawTextClose(Reading, Text.substr(Body), IsScript ? Reading.RawTextEscapeElement : Reading.RawTextPlainElement);
				const size_t TagEnd = Found.Pos == std::string_view::npos ? std::string_view::npos : Text.find('>', Body + Found.Pos);
				ProtectedEnd = TagEnd == std::string_view::npos ? static_cast<uint32_t>(Text.size()) : static_cast<uint32_t>(TagEnd + 1);
				Input.UnreadableOffsets.push_back(Start);
				// 中身自身の破損も持つ要素は，終わりが変わる事だけに依る保護でない（整形仕様 11.3）
				const std::unordered_map<uint32_t, ParseIssue>::const_iterator Changed = ChangedEnds.find(Start);
				const bool IsChangedEnd =
				Changed != ChangedEnds.end() && (Changed->second == ParseIssue::None || Changed->second == ParseIssue::SplitReading);
				Input.UnreadableSpans.push_back({Start, Input.Src->OffsetInInput(ProtectedEnd), IsChangedEnd, IsChangedEnd});
				if(Changed != ChangedEnds.end() && !IsChangedEnd && Input.Src->Issue != ParseIssue::InputSyntax) {
					Input.Src->Issue = Changed->second;
				}
				// 要素を閉じる終了タグが無く入力の終わりで終わる本文は，HTML の文法への違反とする（整形仕様 11.3）
				if(Found.Pos == std::string_view::npos) {
					Input.Src->IssueOffset = Input.Src->GetStart(Content.Element);
					Input.Src->Issue = ParseIssue::InputSyntax;
				}
			}
		}
	}
	// 適応した入力の返戻
	return Input;
}

/**
 * 修復前の正規化したテキストの取得関数
 * O(1)
 * @return 入力の本文
 */
std::string_view ParseInput::GetSrcText() const {
	// 正規化した原文の返戻
	return SrcText;
}

/**
 * 保護する範囲の終わりに対応する修復前の位置の取得関数（整形仕様 5.4）
 * 位置の逆変換の費用 Q に対し平均 O(Q)
 * @param Tree 準備と修復の位置対応を持つ解析結果
 * @param End 解析用の範囲の終わり
 * @return 修復前の終わり（退避した行末コメントで終わる保護本文では，其のコメントの終わり）
 * @throws std::bad_alloc 位置対応のメモリーを確保出来ない場合
 * @throws std::length_error 位置表の要素数上限を超える場合
 */
uint32_t ParseInput::GetProtectedInputEnd(const ParsedTree &Tree, const uint32_t End) const {
	const std::unordered_map<uint32_t, uint32_t>::const_iterator Note = GapNoteEnds.find(End);
	// 修復前の位置の返戻
	return std::max(Tree.OffsetInInput(End), Note == GapNoteEnds.end() ? 0 : Note->second);
}

/**
 * 解析用の範囲に対応する修復前の保護本文の取得関数
 * 位置の逆変換の費用 Q に対し O(Q)
 * @param Tree 準備と修復の位置対応を持つ解析結果
 * @param Start 解析用の範囲の始まり
 * @param End 解析用の範囲の終わり
 * @return コメントと行継続を含む原文の連続範囲
 * @throws std::bad_alloc 位置対応のメモリーを確保出来ない場合
 * @throws std::length_error 位置表の要素数上限を超える場合
 * @throws std::out_of_range 原文の範囲外を参照した場合
 */
std::string_view ParseInput::GetProtectedText(const ParsedTree &Tree, const uint32_t Start, const uint32_t End) const {
	const std::string_view Text = GetSrcText();
	const uint32_t From = Tree.OffsetInInput(Start), To = GetProtectedInputEnd(Tree, End);
	// 修復が範囲の直後で除いた空白は，範囲の末尾の空白と同じく，本文でなく後続の境界に属する
	const uint32_t Kept = Tree.OffsetBeforePreparation(Tree.OffsetBeforeEdits(End, true));
	const bool HasRemovedBlank =
	From <= Kept && Kept < To && Text.substr(Kept, To - Kept).find_first_not_of(" \t\r\n\v\f") == std::string_view::npos;
	// 解析用の置換を含まない原文の返戻
	return Text.substr(From, (HasRemovedBlank ? Kept : To) - From);
}

/**
 * 保護する本文の，親の文字参照を元の綴りの儘書く本文の取得関数（整形仕様 5.4，5.6）
 * 本文の長さ L，控えた綴りの位置の数 K と位置の逆変換の費用 Q に対し O(L + log(K + 1) + Q)（文字参照を字へ換えて居ない入力は O(1)）
 * @param Tree 準備と修復の位置対応を持つ解析結果
 * @param Start 解析用の本文での始まり
 * @param Text 保護する本文
 * @return 元の綴りの儘書く本文（文字参照を字へ換えて居ない入力と，分離したコメントを除いて繋いだ本文は其の儘）
 * @throws std::bad_alloc 本文又は位置対応のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は位置表の長さの上限を超える場合
 * @throws std::out_of_range 原文の範囲外を参照した場合
 */
std::string ParseInput::GetOriginalSpelling(const ParsedTree &Tree, const uint32_t Start, std::string Text) const {
	// 文字参照を字へ換えて居ない入力の返戻
	if(!References) return Text;
	const uint32_t From = Tree.OffsetInInput(Start);
	// 元の綴りの儘書く本文の返戻
	return GetSrcText().substr(From).starts_with(Text) ? References->Restore(Text, From) : Text;
}

/**
 * 行を跨げない閉じないリテラルの開きの後の，同じ行の位置かの判定関数（整形仕様 5.4）
 * 行の残りはリテラルの内容で，其処で始まる構文は独立した構文でない
 * 閉じないリテラルの数 N に対し O(log N)
 * @param Pos 解析用の本文の位置
 * @return 開きの後の同じ行の位置なら `true`
 */
bool ParseInput::IsInUnclosedLine(const uint32_t Pos) const {
	const std::vector<std::pair<uint32_t, uint32_t>>::const_iterator After =
	std::ranges::lower_bound(UnclosedLines, Pos, {}, &std::pair<uint32_t, uint32_t>::first);
	// 直前の開きの行の中かの返戻
	return After != UnclosedLines.begin() && Pos < std::prev(After)->second;
}

/**
 * 同じ入力世代のコメント範囲の取得関数
 * 初回はコメント数 C と位置の対応の費用 Q に対し O(C log(C + 1) + Q)，以後は O(1)
 * @param Tree 投影する解析結果
 * @return 修復前の座標へ戻した原文順のコメント範囲
 * @throws std::bad_alloc コメント範囲のメモリーを確保出来ない場合
 * @throws std::length_error コメント範囲の要素数上限を超える場合
 */
const std::vector<std::pair<uint32_t, uint32_t>> &ParseInput::GetInputComments(const ParsedTree &Tree) const {
	// 解析・修復を終えた同じ入力から範囲を１度だけ収集する
	if(!InputComments) InputComments = Tree.CollectInputCommentRanges(static_cast<uint32_t>(Tree.size()));
	// 原文座標の範囲の返戻
	return *InputComments;
}
