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
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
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
	// ディレクティブマーカー後の水平空白読飛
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
		{
			static_cast<uint32_t>(Start),
			static_cast<uint32_t>(End),
			static_cast<uint32_t>(Start),
			static_cast<uint32_t>(Start + NewSize)
		}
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
	struct GuardComment {
		// 退避するコメントの範囲と本文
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
		Comments.push_back({ Pos, End, IsAtLineHead ? CommentKind::OwnLine : IsLine ? CommentKind::Trailing : CommentKind::Inline });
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
	[&Rules, &LiteralEnd, &RedefinedNames](const std::string_view Code, const std::string_view Head, const size_t Epoch)
	-> std::string {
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
	struct Guard {
		// リンケージ指定の位置と条件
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
			if(Head == Rules.DefDirective || Head == Rules.UndefinitionDirective.substr(1)) {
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
		Guards.push_back({ Start, Code.size(), IsOpen, std::move(Value), {}, Conditions.back() });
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
			Escaped.push_back({ static_cast<uint32_t>(Entry.Start), Text.substr(Begin, End - Begin), Placement, InputRange });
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
 * 行頭のデータのマーカーと，マーカーと誤読される通常の式の取得関数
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
	if(CanStopAtMarker) {
		// 正しく読めたデータは試行のコードにも渡さず，境界で解析を止める
		if(!Trial || static_cast<const std::string &>(*Trial) != Src) Trial.emplace(Profile, Src);
		// 構文の範囲を得れない場合の返戻
		if((Reason = GetTrialFailure(*Trial)) != FailureReason::None) return std::string::npos;
		size_t Confirmed = std::string::npos;
		WalkChildrenCursor(
			Trial->GetRoot(),
			[&](const TSNode Node) -> bool {
				// 境界を確定して降下を止める場合の返戻
				if(Confirmed != std::string::npos) return false;
				if(Trial->Is(Node, Core::Role::TrailingDataSection)) {
					if(const size_t End = Trial->GetStart(Node); End >= Marker.size() && IsBoundary(End - Marker.size(), End)) Confirmed = End;
				}
				// 境界を包んだエラーノードだけを開く事の返戻
				return ts_node_is_error(Node);
			}
		);
		// 正しく読めた境界の返戻
		if(Confirmed != std::string::npos) return Confirmed;
	}
	// 仮の名前は範囲照合だけに使い，誤読したデータ領域に後続のコードを隠させない
	std::string Probe = Src;
	for(size_t Pos = Probe.find(Marker); Pos != std::string::npos; Pos = Probe.find(Marker, Pos + Marker.size())) {
		Probe[Pos] = Probe[Pos] == 'a' ? 'b' : 'a';
	}
	Trial.emplace(Profile, std::move(Probe));
	const ParsedTree &Raw = *Trial;
	// 範囲照合用の解析を得れない場合の返戻
	if((Reason = GetTrialFailure(Raw)) != FailureReason::None) return std::string::npos;
	size_t DataStart = std::string::npos, NextLine = Src.find_first_of("\r\n"), FirstText = Src.find_first_not_of(" \t");
	WalkChildrenCursor(
		Raw.GetRoot(),
		[&](const TSNode Node, const std::span<const TSNode> Ancestors) -> bool {
			// 最初のデータ境界の後へ降りない事の返戻
			if(DataStart != std::string::npos) return false;
			// 名前以外の内側へ降りる事の返戻
			if(!Raw.Is(Node, Core::Role::Identifier)) return true;
			const uint32_t Begin = Raw.GetStart(Node), End = Raw.GetEnd(Node);
			// 原文のマーカーと同じトークンでない場合の返戻
			if(End - Begin != Marker.size() || std::string_view(Src).substr(Begin, End - Begin) != Marker) return false;
			// 名前はドキュメント順で訪れ，パーサーが行頭と読む CR，LF の後のテキストは１度だけ求める
			while(NextLine != std::string::npos && NextLine < Begin) {
				const size_t LineStart = NextLine + 1;
				NextLine = Src.find_first_of("\r\n", LineStart);
				FirstText = Src.find_first_not_of(" \t", LineStart);
			}
			// Ruby の処理系は行頭単独の `__END__` と LF, CRLF, EOF の組だけを認める
			if(CanStopAtMarker && IsBoundary(Begin, End)) {
				DataStart = End;
				// 処理系がデータ開始とするトークンの後へ降りない事の返戻
				return false;
			}
			// 行頭単独でない名前を通常の式として保つ場合の返戻
			if(FirstText != Begin) return false;
			TSNode Expr = Node;
			for(size_t Idx = Ancestors.size(); Idx--;) {
				const TSNode Parent = Ancestors[Idx];
				if(
					const bool IsSequence = Raw.Is(Parent, Core::Role::StmtHost) || Raw.Is(Parent, Core::Role::DelimitedStmtSeq);
					IsSequence || Raw.GetStart(Parent) != Begin
				) break;
				Expr = Parent;
			}
			Parens.emplace_back(Begin, Raw.GetEnd(Expr));
			// 通常の名前の内側へ降りない事の返戻
			return false;
		}
	);
	// 処理系の条件を満たした境界の返戻
	return DataStart;
}

/**
 * コードの後に続く逐語データの開始位置の取得関数
 * PHP の `__halt_compiler()` と Ruby の `__END__` の直後から，データを正規化・コードの解析から外す
 * 原文長 B と試行解析・照会の総費用 Q に対し O(B + Q)
 * @param Profile 対象の文法
 * @param Src 整形対象のソース（正規化前又は改行の正規化済）
 * @param Trial 同じテキストを解析済なら再利用する試行解析の結果
 * @param Reason 試行解析の期限切又は初期化失敗の格納先
 * @return 逐語データの開始位置（文法の境界を確定出来なければ `std::string::npos`）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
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
	if(!Rules.TrailingDataMarker.empty()) {
		std::vector<std::pair<uint32_t, uint32_t>> Parens;
		// マーカーの有無と処理系の境界を同じ読取で判定した結果の返戻
		return ReadTrailingDataMarker(Profile, Src, true, Trial, Parens, Reason);
	}
	if(
		const std::string_view HaltName = Rules.HaltCallName; std::search(
			Src.begin(),
			Src.end(),
			HaltName.begin(),
			HaltName.end(),
			[](const unsigned char Left, const unsigned char Right) -> bool {
				// 小文字へ揃えた一致の返戻
				return std::tolower(Left) == Right;
			}
		) == Src.end()
	// 実行停止の呼出名が無い事の返戻
	) return std::string::npos;
	if(!Trial) Trial.emplace(Profile, Src);
	const ParsedTree &Raw = *Trial;
	// 構文木を得れない場合の返戻
	if((Reason = GetTrialFailure(Raw)) != FailureReason::None) return std::string::npos;
	size_t DataStart = std::string::npos;
	// 呼出は最も外側の文に限られる為，根の直下だけを見る
	ForEachNamedChild(
		Raw.GetRoot(),
		[&](const TSNode Stmt) -> bool {
			// 他の文を飛ばす事の返戻
			if(!IsHaltCall(Raw, Stmt)) return true;
			// `;` で終えた文は其の直後，`?>` で終えた文は閉タグの直後からデータ
			if(Raw.Is(ts_node_child(Stmt, ts_node_child_count(Stmt) - 1), Core::Role::StmtTerminatorToken)) DataStart = Raw.GetEnd(Stmt);
			else if(const TSNode Next = ts_node_next_named_sibling(Stmt); !ts_node_is_null(Next)) {
				if(const TSNode Close = Raw.GetFirstNamedChild(Next, Core::Role::PhpEndTag); !ts_node_is_null(Close)) {
					DataStart = Raw.GetEnd(Close);
				}
			}
			// 実行が止まる以降の文を見ない事の返戻
			return false;
		}
	);
	// データの開始位置の返戻
	return DataStart;
}

/**
 * C / C++ の行継続とプリプロセッサーディレクティブの整理関数（構文解析より前に原文のテキストで行う）
 * 生文字列外の行継続を翻訳段階と同様に除去する関数
 * ブロックコメントの中はコメントの外の意味に関わらない為，テキストを保つ
 * プリプロセッサーディレクティブの本体は，tree-sitter-c が読み違えるコメントの開きの形を整える（本体のコメントを参照）
 * ソース長 L，連結数 S，コメント数 C，連結指定数 G，復元位置数 R，行継続の綴りの総長 P，マーカー選択の費用 Q に対し O(L + S + C(log(C + G + 1) + P) + R + Q)
 * @param Rules 入力の読取規則（プリプロセッサーディレクティブの名前）
 * @param Src 原文（改行の正規化前も含む）
 * @param LineSplices 出力側と共有する行継続の綴り
 * @param CanSpliceAfterSpaces 継続記法と改行の間に水平空白を挟む形を行継続と読むか
 * @param Marker 置き換えた制御文字の格納先（置き換えなければ '\0'）
 * @param UnreadableOffsets 原文の裸のバックスラッシュを保護する位置の格納先
 * @param UnreadableSpans 後続の行へ及ぶ保護の原文の範囲と理由の格納先
 * @param Escaped パーサーへ渡さずに退避したコメントの格納先（位置は整理後の原文の位置）
 * @param Batches 準備前へ戻す位置の対応（適用順）
 * @param Restorations 空のディレクティブとコメント内の改行を解析用のトークンから戻す位置とテキストの対応
 * @param DirectiveLines 論理トークン走査で確定した前処理の見出の範囲（準備後の位置）の格納先
 * @param UncertainLiterals 同じ走査で確定した，方言で引用の読みが変わるリテラルの範囲の格納先
 * @param VerbatimRanges 同じ走査で確定した生文字列の準備前の範囲の格納先
 * @return 整理後の原文（変更が無ければ空，マーカーが要るのに原文が候補の制御文字を全て含み選べない場合は無い）
 * @throws std::bad_alloc 本文又は位置の対応を確保出来ない場合
 * @throws std::length_error 本文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::PrepareCSrc(
	const ReadingRules &Rules,
	const std::string &Src,
	const std::span<const std::string_view> LineSplices,
	const bool CanSpliceAfterSpaces,
	unsigned char &Marker,
	std::vector<uint32_t> &UnreadableOffsets,
	std::vector<UnreadableSpan> &UnreadableSpans,
	std::vector<EscapedComment> &Escaped,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations,
	std::vector<std::pair<uint32_t, uint32_t>> &DirectiveLines,
	std::vector<std::pair<uint32_t, uint32_t>> &UncertainLiterals,
	std::vector<std::pair<uint32_t, uint32_t>> &VerbatimRanges
) {
	// 出力状態の初期化
	Marker = '\0';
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
		// 水平空白の読飛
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
		// 連続する行継続の読飛
		for(size_t Len; At < Size && (Len = ReadSpliceLen(At));) At += Len;
		// 次の字の位置の返戻
		return At;
	};
	// 位置から後が水平空白・行継続とコメントだけで論理行が終わるか（改行を含むブロックコメントも行を終える物とする，翻訳段階２，整形仕様 5.2）
	const auto HasLineEndAfter =
	[&Src, Size, &SkipHorizontal, &NextLogical, &IsLineBreak, BlockOpen, BlockClose, LineOpen](size_t At) -> bool {
		// 対象範囲の走査
		while(true) {
			// 水平空白と，次の物理行を同じ論理行へ繋ぐ行継続の読飛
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
	std::optional<std::pair<size_t, size_t>> CommentSplice;
	// 行（改行を除く）の末尾の継続記法が何れかの読みで次の行を繋ぐかの判定（`IsSplitOnly` なら読みが分かれる物だけ）
	const auto EndsWithSplice =
	[&Src, LineSplices, CanSpliceAfterSpaces](const std::string_view Line, const bool IsSplitOnly) -> bool {
		const size_t LineStart = static_cast<size_t>(Line.data() - Src.data());
		// 共有の行継続の規則での判定の返戻
		return EndsWithLineSplice(Src, LineStart, LineStart + Line.size(), LineSplices, CanSpliceAfterSpaces, IsSplitOnly);
	};
	std::string Output;
	Output.reserve(Size);
	UnreadableOffsets.clear();
	UnreadableSpans.clear();
	bool IsChanged = false, IsLineHead = true, IsInDirective = false, IsHeaderName = false, IsDefine = false, IsInParams = false;
	bool IsUnmarkable = false;
	// ディレクティブの生の本文（マクロの本体・`#pragma` の引数等，パーサーが中のコメントで本文を切る所）の始まり（`Output` 上，無ければ `npos`）
	// 現在のディレクティブの中で退避したコメントの開始インデックス
	size_t Pos = 0, LastToken = 0, DirectiveStart = 0, DirectiveTokens = 0, ParamDepth = 0, RawFrom = std::string::npos;
	size_t DirectiveEscapedStart = 0, DirectiveInputStart = 0, DirectiveNameEnd = 0;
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
		UnreadableOffsets.push_back(Start);
		UnreadableSpans.push_back({ Start, static_cast<uint32_t>(SpanEnd + 1), true });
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
			// 読みが分かれない行継続の読飛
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
	// 行継続の読飛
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
		if(const size_t After = SkipHorizontal(Next); Width && (After >= Size || IsLineBreak(Src[After]))) {
			if(PendingCommentBytes) CommentSplice.emplace(Target.size() - Width, Width);
			else {
				UnreadableOffsets.push_back(static_cast<uint32_t>(IsInDirective ? DirectiveInputStart : Pos - Width));
				if(!Marker && !IsUnmarkable && !(Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
				if(Marker) {
					// 連結後に残る継続記法を，新しい行継続として再解釈させない
					const uint32_t Start = static_cast<uint32_t>(Target.size() - Width);
					if(!IsInDirective) Restorations.push_back({ Start, Start + static_cast<uint32_t>(Width), Target.substr(Start), false });
					Target.replace(Start, Width, Width, static_cast<char>(Marker));
				}
			}
		}
		RecordPreparationEdit(Output.size() + PendingCommentBytes, Output.size() + PendingCommentBytes + Next - Pos, 0, Batches);
		Pos = Next;
		IsChanged = true;
		// 終了
		return;
	};
	std::optional<LexemeRestoration> DirectiveLineComment; // マクロ本文の行コメントの確定した範囲
	// 前処理リテラルの解析用のマーカー付
	const auto MaskLiteral = [&](const size_t From) -> void {
		// リテラル中に現れるブロックコメント開始記号の探索
		for(size_t Found = Output.find(BlockOpen, From); Found != std::string::npos; Found = Output.find(BlockOpen, Found + 1)) {
			if(!Marker && !(Marker = TextEdit::AbsentControlChar(Src))) {
				IsUnmarkable = true;
				// マーカーを選べない事の終了
				return;
			}
			// 開始記号を解析不能なマーカーへ置換
			Output[Found + 1] = Marker;
			IsChanged = true;
		}
		// 終了
		return;
	};
	// 後にディレクティブのコードが続くブロックコメント（文中コメント）の，パーサーが読める形への調整（行末の物は其の儘）
	const auto EndDirective = [&] -> void {
		// ディレクティブ状態の解除
		IsInDirective = false;
		// 原文順の退避範囲と，既存の退避コメントの境界
		std::vector<std::pair<size_t, size_t>> Removed;
		const size_t EscapedEnd = Escaped.size();
		size_t Delta = 0;
		for(const std::tuple<size_t, size_t, bool, bool, size_t, size_t> &Comment : Comments) {
			const size_t Begin = std::get<0>(Comment), End = std::get<1>(Comment);
			const bool IsStandalone = std::get<2>(Comment);
			// 行末の文中コメントは其の儘保持
			if(End > LastToken && !IsStandalone) continue;
			if(!IsStandalone && Begin >= DirectiveNameEnd) {
				const bool ShouldMask = Begin >= RawFrom;
				if(ShouldMask && !Marker && !(Marker = TextEdit::AbsentControlChar(Src))) {
					IsUnmarkable = true;
					continue;
				}
				if(ShouldMask || std::get<3>(Comment)) { // 第４要素は復元対象の行境界の有無
					// 翻訳段階３の空白として解析し，本文は逐語又はコメントの経路へ戻す
					Restorations.push_back(
						{ static_cast<uint32_t>(Begin - Delta), static_cast<uint32_t>(End - Delta), Output.substr(Begin, End - Begin), false }
					);
					for(size_t At = Begin; At < End; ++At) if(IsLineBreak(Output[At])) Output[At] = ' ';
					if(ShouldMask) Output[Begin + 1] = Marker;
					IsChanged = true;
				}
			} else {
				// １空白に置き換えるコメントのテキストと，累積差を引いた位置の記録
				Removed.emplace_back(Begin, End);
				// ディレクティブの外へ置く独立コメントは，物理行を繋いだ行継続の記法と其の前の水平空白を本文に残さない
				std::string Text = Output.substr(Begin, End - Begin);
				for(size_t Break = Text.find_first_of("\r\n"); Break != std::string::npos; Break = Text.find_first_of("\r\n", Break + 1)) {
					const size_t Width = GetEndingSpliceWidth(std::string_view(Text).substr(0, Break), LineSplices);
					if(!Width || Width > 1 && !CanReadSplitMarks) continue;
					size_t From = Break - Width;
					while(From && (Text[From - 1] == ' ' || Text[From - 1] == '\t')) --From;
					Text.erase(From, Break - From);
					Break = From;
				}
				Escaped.push_back(
					{
						static_cast<uint32_t>(Begin - Delta),
						std::move(Text),
						IsStandalone ? CommentKind::OwnLine : CommentKind::Inline,
						std::pair<uint32_t, uint32_t>{ static_cast<uint32_t>(std::get<4>(Comment)), static_cast<uint32_t>(std::get<5>(Comment)) } // 第５・第６要素は行境界の始端と終端
					}
				);
				Delta += End - Begin - 1;
				IsChanged = true;
			}
		}
		// 最後の行コメントも，先行する退避範囲を除いた位置へ移す
		if(DirectiveLineComment) {
			DirectiveLineComment->Start -= static_cast<uint32_t>(Delta);
			DirectiveLineComment->End -= static_cast<uint32_t>(Delta);
			Restorations.push_back(std::move(*DirectiveLineComment));
			DirectiveLineComment.reset();
		}
		// 先に退避した行コメントの位置も，昇順の範囲を１度だけ辿って補正
		size_t Range = 0;
		Delta = 0;
		for(size_t Idx = DirectiveEscapedStart; Idx < EscapedEnd; ++Idx) {
			while(Range < Removed.size() && Removed[Range].first < Escaped[Idx].Pos) {
				Delta += Removed[Range].second - Removed[Range].first - 1;
				++Range;
			}
			Escaped[Idx].Pos -= static_cast<uint32_t>(Delta);
		}
		// 対応位置の編集と退避順は後ろから前へ
		for(size_t Idx = Removed.size(); Idx--;) RecordPreparationEdit(Removed[Idx].first, Removed[Idx].second, 1, Batches);
		std::reverse(Escaped.begin() + EscapedEnd, Escaped.end());
		// 残す断片を前へ詰め，末尾を１度だけ移動
		if(!Removed.empty()) {
			size_t Read = Removed.front().first, Write = Read;
			for(const std::pair<size_t, size_t> &Range : Removed) {
				const size_t Len = Range.first - Read;
				std::memmove(Output.data() + Write, Output.data() + Read, Len);
				Write += Len;
				Output[Write++] = ' ';
				Read = Range.second;
			}
			const size_t Len = Output.size() - Read;
			std::memmove(Output.data() + Write, Output.data() + Read, Len);
			Output.resize(Write + Len);
		}
		Comments.clear();
		// 行末の水平空白の除去（本体が空白で終わるディレクティブは tree-sitter-c が次の行を本体へ取り込む為，畳んだ跡とコメントの跡を詰める）
		// 水平空白しか無い時の `npos` の折返で出力の全体を捨てない様に，見付かった時だけ詰める
		if(const size_t Last = Output.find_last_not_of(" \t"); Last != std::string::npos && Last + 1 < Output.size()) {
			RecordPreparationEdit(Last + 1, Output.size(), 0, Batches);
			Output.resize(Last + 1);
			IsChanged = true;
			// 詰めて行末に立つバックスラッシュは，原文に無い行継続としてパーサーが次の行を本体へ取り込む為，解析用のマーカーへ置き換える（ディレクティブは裸のバックスラッシュとして原文の儘保護する）
			if(Output.back() == '\\' && !Marker && !IsUnmarkable && !(Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
			if(Output.back() == '\\' && Marker) Output.back() = static_cast<char>(Marker);
		}
		// コメントを退避する前の論理トークンから，ディレクティブ名・本文の無いディレクティブを確定する
		if(DirectiveTokens == 1) {
			// パーサーが `ERROR` へ纏める裸の `#` を，１つのディレクティブとして読めるトークンへ可逆に置き換える
			const size_t Start = LastToken - 1;
			const std::string_view Placeholder = Rules.NullDirectivePlaceholder;
			const uint32_t Added = static_cast<uint32_t>(Placeholder.size() - 1);
			for(size_t Idx = DirectiveEscapedStart; Idx < Escaped.size(); ++Idx) Escaped[Idx].Pos += Added;
			RecordPreparationEdit(Start, Start + 1, Placeholder.size(), Batches);
			Output.replace(Start, 1, Placeholder);
			Restorations.push_back({ static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Placeholder.size()), "#", false });
			if(Pos == Size) {
				// ソース末尾でも空のディレクティブの論理行終端をパーサーへ伝える
				RecordPreparationEdit(Output.size(), Output.size(), 1, Batches);
				Output += '\n';
			}
			IsChanged = true;
		}
		// 最後のトークンの後で退避した独立コメントは，詰めた水平空白の位置でなく次の構文の境界へ渡す
		const size_t ContentEnd = Output.size() - static_cast<size_t>(DirectiveTokens == 1 && Pos == Size);
		for(size_t Idx = DirectiveEscapedStart; Idx < Escaped.size(); ++Idx) {
			if(Escaped[Idx].Kind == CommentKind::OwnLine && Escaped[Idx].Pos >= ContentEnd) {
				Escaped[Idx].Pos = static_cast<uint32_t>(Output.size() + static_cast<size_t>(Pos < Size));
			}
		}
		// コメント・リテラル内の改行では終えなかった見出の範囲の共有
		DirectiveLines.emplace_back(static_cast<uint32_t>(DirectiveStart), static_cast<uint32_t>(Output.size()));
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
		) UnreadableOffsets.push_back(static_cast<uint32_t>(IsInDirective ? DirectiveInputStart : Pos));
		if(IsLineBreak(Char)) {
			// 論理行終端の確定
			if(IsInDirective) EndDirective();
			const size_t End = Pos + 1 + static_cast<size_t>(Char == '\r' && Pos + 1 < Size && Src[Pos + 1] == '\n');
			RecordPreparationEdit(Output.size(), Output.size() + End - Pos, 1, Batches);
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
		// コメント開始記号候補の次の論理字位置取得
		const size_t Second = Char == '/' || Char == '.' ? NextLogical(Pos + 1) : Size;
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
				RecordPreparationEdit(Output.size() + 1, Output.size() + Second - Pos, 0, Batches);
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
							RecordPreparationEdit(Output.size() + 1, Output.size() + Slash - Pos, 0, Batches);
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
					SourceComments.push_back({ static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos) });
				}
			}
			// ディレクティブ内で閉じたコメント範囲の記録
			if(IsInDirective && IsClosed) {
				Comments.emplace_back(CommentStart, Output.size(), IsCommentLineHead(Start) && IsCommentLineEnd(Pos), HasLineBreak, Start, Pos);
			}
			// 行頭コメント後の # のディレクティブ開始扱と，改行を含むコメントの後の論理行の頭の解除
			IsLineHead = (IsAtLineHead || HasLineBreak) && !IsInDirective;
			if(HasLineBreak && !IsInDirective) LineHead = std::string::npos;
			continue;
		}
		// 行コメント開始の検出
		if(Second < Size && Src[Second] == '/' && Char == '/') {
			const size_t CommentStart = Output.size(), Start = Pos;
			// ディレクティブの継続行の行頭の行コメント（行の末尾迄続く独立コメント）は，ディレクティブが１行に繋がって独立で居れない為にパーサーへ渡さずに退避する（置けるかはコメント経路が決める，整形仕様 8.5）
			const bool IsEscaped = IsInDirective && IsCommentLineHead(Pos);
			// 行コメント：行継続の除去と次の行の本文への結合
			if(Second != Pos + 1 || IsEscaped) IsChanged = true;
			RecordPreparationEdit(Output.size() + 1, Output.size() + Second - Pos, 0, Batches);
			std::string Comment(LineOpen);
			CommentSplice.reset();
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
				SourceComments.push_back({ static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos) });
			}
			// 此の読取規則の行継続は上の走査で読み，原文の行末に残る読みが分かれる継続記法は，次の行をコメントへ繋ぐかが対象のバージョン・処理系で分かれる為，コメントと其れに続き得る行を保護する（整形仕様 5.4）
			if(EndsWithSplice(std::string_view(Src).substr(Second + 1, Pos - Second - 1), true)) ProtectContinuedLines(Start, Pos);
			// 開始記号を三連字の行継続で繋いだ行コメントも，三連字を読まない読みではコメントでない為，其の終わりの行迄を保護する（整形仕様 5.4）
			else if(const size_t Break = FindSplitSplice(Start + 1, Second); Break != std::string::npos) {
				ProtectCommentThrough(Start, Break, Pos);
			}
			const bool NeedsSpliceMask = CommentSplice && !IsEscaped;
			if(IsInDirective && !IsEscaped && (Output.size() >= RawFrom || NeedsSpliceMask)) {
				// 指示の終端で除く水平空白は，コメントの復元にも含めない
				const size_t CommentEnd = Comment.find_last_not_of(" \t") + 1;
				DirectiveLineComment = LexemeRestoration{
					static_cast<uint32_t>(Output.size()),
					static_cast<uint32_t>(Output.size() + CommentEnd),
					NeedsSpliceMask ? Src.substr(Start, Pos - Start) : Comment.substr(0, CommentEnd),
					false
				};
			}
			if(NeedsSpliceMask) {
				if(!Marker && !IsUnmarkable && !(Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
				if(Marker) {
					// コメント全体の復元は既存の経路へ渡し，後続のコードを再びコメントへ取り込ませない
					if(!IsInDirective) {
						Restorations.push_back(
							{ static_cast<uint32_t>(CommentStart), static_cast<uint32_t>(CommentStart + Comment.size()), Comment, false }
						);
					}
					Comment.replace(CommentSplice->first, CommentSplice->second, CommentSplice->second, static_cast<char>(Marker));
				}
			}
			if(IsEscaped) RecordPreparationEdit(Output.size(), Output.size() + Comment.size(), 0, Batches);
			if(IsEscaped) {
				Escaped.push_back(
					{
						static_cast<uint32_t>(Output.size()),
						std::move(Comment),
						CommentKind::OwnLine,
						std::pair<uint32_t, uint32_t>{ static_cast<uint32_t>(Start), static_cast<uint32_t>(Pos) }
					}
				);
			} else Output += Comment;
			continue;
		}
		// 通常トークンの出力開始位置記録
		const size_t TokenStart = Output.size();
		if(LineHead == std::string::npos) LineHead = Pos;
		// 論理行の先頭でプリプロセッサーディレクティブの状態を初期化
		if(IsAtLineHead && Char == '#') {
			IsInDirective = true;
			DirectiveStart = TokenStart;
			DirectiveInputStart = Pos;
			DirectiveNameEnd = 0;
			DirectiveTokens = ParamDepth = 0;
			DirectiveEscapedStart = Escaped.size();
			IsHeaderName = IsDefine = IsInParams = false;
			RawFrom = std::string::npos;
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
			if(IsInDirective) MaskLiteral(TokenStart);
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
				if(End != std::string::npos) VerbatimRanges.emplace_back(static_cast<uint32_t>(InputStart), static_cast<uint32_t>(Stop));
				if(!IsInDirective && !Rules.UncertainRawStrPrefixes.empty()) {
					UncertainLiterals.emplace_back(static_cast<uint32_t>(TokenStart), static_cast<uint32_t>(Output.size() + Stop - Pos));
				}
				Output.append(Src, Pos, Stop - Pos);
				// 改行を含む生文字列の後のトークンは，ブロックコメントの後と同じく論理行の頭とする
				if(!IsInDirective && Src.find_first_of("\r\n", Pos) < Stop) LineHead = std::string::npos;
				Pos = Stop;
				if(IsInDirective) {
					// 生文字列の終端迄を同じ論理行として読ませ，ディレクティブの開始から原文の儘保護
					const size_t Break = Output.find_first_of("\r\n", TokenStart);
					if(Break != std::string::npos) {
						UnreadableOffsets.push_back(static_cast<uint32_t>(DirectiveInputStart));
						if(!Marker && !(Marker = TextEdit::AbsentControlChar(Src))) IsUnmarkable = true;
						if(Marker) for(size_t At = Break; At < Output.size(); ++At) if(IsLineBreak(Output[At])) Output[At] = Marker;
						IsChanged = true;
					}
					MaskLiteral(TokenStart);
				}
			}
			// ディレクティブ名から次の山括弧をヘッダー名として読むかと，引数を解析しないディレクティブの名前の後の生の本文の始まりの決定
			if(IsInDirective && DirectiveTokens == 1) {
				DirectiveNameEnd = Output.size();
				IsHeaderName = std::ranges::find(Rules.HeaderNameDirectives, Identifier) != Rules.HeaderNameDirectives.end();
				IsDefine = Identifier == Rules.DefDirective;
				if(!IsDefine && std::ranges::find(Rules.ParsedDirectives, Identifier) == Rules.ParsedDirectives.end()) RawFrom = Output.size();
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
					RecordPreparationEdit(Output.size() + 1, Output.size() + After - Pos, 0, Batches);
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
		if(!IsInDirective) continue;
		// `#` 後のディレクティブ名と次トークン迄のヘッダー名候補
		if(DirectiveTokens++ > 1) IsHeaderName = false;
		LastToken = Output.size();
	}
	// 末尾の改行が無いディレクティブも確定
	if(IsInDirective) EndDirective();
	// 連結指定保護の適用
	const size_t GuardBatchStart = Batches.size();
	const std::optional<bool> IsGuarded =
	MaskLinkageGuards(Rules, Src, Output, SourceComments, Marker, Escaped, Batches, Restorations);
	// マーカーを選べず誤読を修復出来ない事の返戻
	if(!IsGuarded || IsUnmarkable) return std::nullopt;
	// 連結指定の置換に含まれる範囲を除き，其の後の範囲を準備後の位置へ移す
	for(LiteralRangeList *const Ranges : { &DirectiveLines, &UncertainLiterals }) {
		size_t EditIdx = Batches.size(), Kept = 0;
		int64_t Offset = 0;
		for(LiteralRange Range : *Ranges) {
			while(EditIdx > GuardBatchStart && Batches[EditIdx - 1].End < Range.first + 1) {
				const AppliedEdit &Edit = Batches[--EditIdx];
				Offset += static_cast<int64_t>(Edit.NewEnd) - Edit.End;
			}
			if(EditIdx > GuardBatchStart && Batches[EditIdx - 1].Start < Range.second) continue;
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
 * 引用とコメントを保護して値の補間の終端を読む関数
 * 補間の長さ B に対し O(B)
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 補間の開始位置
 * @return 閉じの直後の位置（閉じが無ければ `npos`）
 */
size_t ParseAdapter::FindValueInterpolationEnd(const ReadingRules &Reading, const std::string_view Text, size_t Pos) {
	// 補間とコメントの区切の準備
	const std::string_view Open = Reading.ValueInterpolationOpen, Close = Reading.ValueInterpolationClose;
	const std::string_view BlockOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::Block);
	const std::string_view BlockClose = Core::CommentRepository::GetCloserOf(CommentNotation::Block);
	const std::string_view LineOpen = Core::CommentRepository::GetOpenerOf(CommentNotation::SlashLine);
	size_t Depth = 1;
	Pos += Open.size();
	while(Pos < Text.size()) {
		if(Text[Pos] == '\\') Pos = std::min(Pos + 2, Text.size());
		else if(Text[Pos] == '\'' || Text[Pos] == '"') {
			const char Quote = Text[Pos++];
			while(Pos < Text.size() && Text[Pos] != Quote) Pos = std::min(Pos + static_cast<size_t>(Text[Pos] == '\\') + 1, Text.size());
			if(Pos < Text.size()) ++Pos;
		} else if(Text.substr(Pos).starts_with(BlockOpen)) {
			const size_t End = Text.find(BlockClose, Pos + BlockOpen.size());
			Pos = End == std::string_view::npos ? Text.size() : End + BlockClose.size();
		} else if(Text.substr(Pos).starts_with(LineOpen)) Pos = std::min(Text.find('\n', Pos + LineOpen.size()), Text.size());
		else if(Text.substr(Pos).starts_with(Close)) {
			Pos += Close.size();
			// 対応する閉じの後の位置の返戻
			if(!--Depth) return Pos;
		} else {
			if(Text[Pos] == Open.back()) ++Depth;
			++Pos;
		}
	}
	// 閉じの無い補間の返戻
	return std::string_view::npos;
}

/**
 * 引用符の無い値の関数の本文の終端の取得関数
 * エスケープ・補間の内部の閉括弧と，本文の斜線を外側の境界と読まない
 * 本文長 B と固定の開始記号長 H に対し O(B + H)
 * @param Reading 対象の文法の読取規則
 * @param Text テキスト
 * @param Pos 開始記号の候補の位置
 * @param Interpolations 補間の範囲の格納先（要らなければ無い，未閉じの終端は `std::string_view::npos`）
 * @return 閉じの後の位置（引用符の無い値の関数でなければ無い）
 * @throws std::bad_alloc 補間の範囲のメモリーを確保出来ない場合
 * @throws std::length_error 補間の範囲の要素数上限を超える場合
 */
std::optional<size_t> ParseAdapter::FindUnquotedUrlEnd(
	const ReadingRules &Reading,
	const std::string_view Text,
	const size_t Pos,
	std::vector<std::pair<size_t, size_t>> *const Interpolations
) {
	// 引用符を持たない値の開始の照合
	const std::string_view Head = Reading.UrlFunctionHead;
	// 引用符の無い値の開始記号でない位置の返戻
	if(
		Head.empty() || Pos >= Text.size() || (static_cast<unsigned char>(Text[Pos]) | 0X20) != Head.front() || // ASCII の大小を区別しない照合
		Pos + Head.size() > Text.size() || Pos && (IsIdentifierChar(Text[Pos - 1]) || Text[Pos - 1] == '-') || !std::equal(
			Text.begin() + Pos + 1,
			Text.begin() + Pos + Head.size(),
			Head.begin() + 1,
			[](const unsigned char Byte, const char Expected) -> bool {
				// 名前の大小文字を問わない一致の返戻
				return std::tolower(Byte) == Expected;
			}
		)
	) return std::nullopt;
	size_t End = Text.find_first_not_of(AsciiWhitespace, Pos + Head.size());
	// 引用符の無い本文を持たない関数の返戻
	if(End == std::string_view::npos || Text[End] == '"' || Text[End] == '\'') return std::nullopt;
	while(End < Text.size() && Text[End] != ')') {
		if(!Reading.ValueInterpolationOpen.empty() && Text.substr(End).starts_with(Reading.ValueInterpolationOpen)) {
			const size_t Next = FindValueInterpolationEnd(Reading, Text, End);
			if(Interpolations) Interpolations->emplace_back(End, Next);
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
 * 入力長 L，タグの数 T，試行解析の費用 Q と空のコメントタグを残す判定の繰返の回数 I に対し O(I(L + T) + T log T + Q)
 * @param Profile 対象の文法
 * @param Src 原文
 * @param Escaped 退避したコメントタグの格納先（位置は準備した本文の位置）
 * @param Batches 準備前へ戻す位置の対応の格納先
 * @param Restorations 本来の本文と種類の格納先
 * @param UnreadableOffsets 何れの読みでも読めない入力で，構文のエラーの始まりを内容に持ち，逐語として保護したタグの原文の位置の格納先
 * @return 準備した本文（逐語としたタグを除いても構文の分かれる入力は無く，素の Ruby として読まずに見送る）
 * @throws FormatLimitExceeded 試行解析が上限を超える場合
 * @throws std::bad_alloc 本文又は作業列を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<std::string> ParseAdapter::PrepareTemplateSrc(
	const GrammarProfile &Profile,
	const std::string &Src,
	std::vector<EscapedComment> &Escaped,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations,
	std::vector<uint32_t> &UnreadableOffsets
) {
	enum class TagKind : uint8_t { Code, Output, Comment, LineCode }; // タグの種類
	enum class LineTrim : uint8_t { None, TagEnd, TagLine }; // 地の文の改行を除く `trim_mode` の規則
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
		std::vector<uint8_t> Emits; // コメントタグでないタグの前と最後のタグの後の地の文の各々が出力の文に為るか
		std::vector<uint8_t> IsTrimmedAfter; // 各タグの終了の区切の直後の改行を除くか（変換は除いた改行の位置でプログラムの行を改める）
		std::vector<uint8_t> IsAfterText; // 各コメントタグの前（前のコードのタグの後）の地の文が出力の文に為るか
		std::vector<uint8_t> IsSeparatingComment; // 各コメントタグの変換が置く空の文が，構文木の文の並びの空の文でなく構文木を変えるか（読めない読みではエラーの領域の中の物を含む）
		bool IsTagLineTrim = false; // タグで始まる行の終了の区切の後の改行を除く読みか（`<>` と `%<>`）
		Scanning Mode; // 読方
	};
	// 原文
	const std::string_view Text = Src;
	// 試行解析の完了の確認
	const auto RequireParsed = [](const ParsedTree &Probe) -> void {
		// 完了しない試行解析の中止
		if(!Probe.IsParsed()) throw FormatLimitExceeded("template reading probe did not complete", GetTrialFailure(Probe).Val);
		// 終了
		return;
	};
	// 読方に従うタグの列の取得
	const auto Scan = [](const std::string_view Text, const Scanning Mode) -> std::vector<Tag> {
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
			Tag Found { TagKind::Code, static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 2), 0, 0 };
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
			// 終了の区切の無いタグは，処理系が其の内容を地の文として出す為，タグとしない
			if(!Found.Close) break;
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
	[&](const std::string_view Text, const std::vector<Tag> &Tags, const Scanning Mode) -> std::vector<uint8_t> {
		// 除く字の表と行末の状態
		std::vector<uint8_t> Removed(Text.size());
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
				if(HasNewlineAfter) std::fill(Removed.begin() + Found.Close, Removed.begin() + NewlineEnd, uint8_t{ 1 });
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
					std::fill(Removed.begin() + Head, Removed.begin() + Found.Open, uint8_t{ 1 });
					std::fill(Removed.begin() + Found.Close, Removed.begin() + Tail + 1, uint8_t{ 1 });
				}
				continue;
			}
			const bool IsTrimClose = Mode.IsTrim && Found.BodyEnd + 2 < Found.Close;
			if(Mode.IsTrim && Found.Body - Found.Open == 3 && Text[Found.Open + 2] == '-') {
				// `%` の無い読みは入力の全体を走査し，行頭に加え前のタグの直後も行の始まりと読む（標準ライブラリーの `ExplicitScanner`）
				const size_t Head =
				Mode.IsPercent || !Idx ? LineStartAt(Found.Open) : std::max(LineStartAt(Found.Open), size_t{ Tags[Idx - 1].Close });
				if(IsBlank(Text, Head, Found.Open)) std::fill(Removed.begin() + Head, Removed.begin() + Found.Open, uint8_t{ 1 });
			}
			if(!HasNewlineAfter) continue;
			const size_t Head = LineStartAt(Found.Close - 1);
			const bool IsTagLine = Text.substr(Head).starts_with("<%") && !Text.substr(Head).starts_with("<%%");
			if(IsTrimClose || Mode.Trim == LineTrim::TagEnd || Mode.Trim == LineTrim::TagLine && IsTagLine) {
				std::fill(Removed.begin() + Found.Close, Removed.begin() + NewlineEnd, uint8_t{ 1 });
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
					) std::fill(Removed.begin() + At + 2, Removed.begin() + NewlineEnd, uint8_t{ 1 });
					At += 2;
				}
			}
		}
		// `%` の読みは，タグの外の `%%` で始まる行の最初の `%` を除く
		if(Mode.IsPercent) for(size_t LineStart = 0, Next = 0; LineStart < Text.size();) {
			while(Next < Tags.size() && Tags[Next].Close <= LineStart) ++Next;
			if((Next == Tags.size() || Tags[Next].Open >= LineStart) && Text.substr(LineStart).starts_with("%%")) Removed[LineStart] = 1;
			const size_t Newline = Text.find('\n', LineStart);
			LineStart = Newline == std::string_view::npos ? Text.size() : Newline + 1;
		}
		// 除く字の返戻
		return Removed;
	};
	// タグの後の次の改行迄の字が全て除かれ，変換が其処でプログラムの行を改めるか
	// `%` の無い `-` の読み（標準ライブラリーの `ExplicitScanner`）は，入力の終わりで閉じる `-%>` の後でも行を改める
	const auto IsLineRemoved =
	[](const std::string_view Text, const std::vector<uint8_t> &Removed, const Tag &Found, const Scanning Mode) -> bool {
		if(Mode.IsTrim && !Mode.IsPercent && !Mode.IsActionView && Found.BodyEnd + 2 < Found.Close && Found.Close == Text.size()) {
			// 入力の終わりの `-%>` の返戻
			return true;
		}
		size_t At = Found.Close;
		while(At < Text.size() && Removed[At] && Text[At] != '\n') ++At;
		// 除いた改行で終わるかの返戻
		return At < Text.size() && Removed[At] && Text[At] == '\n';
	};
	// 各タグの前の地の文が処理系の変換で出力の文に為るか（除く字を除いた字の有無）
	const auto CollectEmits =
	[&](const std::vector<Tag> &Tags, const Scanning Mode, std::vector<uint8_t> &IsTrimmedAfter, std::vector<uint8_t> &IsAfterText)
	-> std::vector<uint8_t> {
		const std::vector<uint8_t> Removed = CollectRemoved(Text, Tags, Mode);
		// 各タグの直後の改行の除去の有無
		IsTrimmedAfter.assign(Tags.size(), 0);
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) IsTrimmedAfter[Idx] = IsLineRemoved(Text, Removed, Tags[Idx], Mode);
		// 地の文の範囲毎の出力の有無
		std::vector<uint8_t> Emits;
		size_t From = 0;
		bool HasText = false;
		const auto AddText = [&](const size_t End) -> void {
			// 除かない字の有無の追加
			for(size_t At = From; At < End && !HasText; ++At) HasText = !Removed[At];
			// 終了
			return;
		};
		IsAfterText.assign(Tags.size(), 0);
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			AddText(Tags[Idx].Open);
			From = Tags[Idx].Close;
			IsAfterText[Idx] = HasText;
			if(Tags[Idx].Kind == TagKind::Comment) continue;
			Emits.push_back(HasText);
			HasText = false;
		}
		AddText(Text.size());
		Emits.push_back(HasText);
		// 出力の有無の返戻
		return Emits;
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
	// 標準ライブラリーの変換と同じプログラムと，各タグの内容の其の始まりと終わり（コメントタグは其の改行の始まりと終わり）
	// 変換は文を行毎に区切 `; ` で繋ぎ，除いた改行と改行で終わるコードのタグの内容の位置で行を改め，出力する地の文の改行は文字列の文の後に置く
	const auto Convert = [&](const Reading &Candidate) -> std::pair<std::string, std::vector<std::pair<uint32_t, uint32_t>>> {
		// 除く字の表・変換したプログラム・内容の範囲
		const std::vector<uint8_t> Removed = CollectRemoved(Text, Candidate.Tags, Candidate.Mode);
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
				if(Removed[At]) {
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
				Spans[Idx] = { static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Lines) };
				continue;
			}
			if(Found.Kind == TagKind::Output) {
				const size_t Start = Push("_erbout.<<((" + Body + ").to_s)") + 12;
				Spans[Idx] = { static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Body.size()) };
				continue;
			}
			// 改行で終わるコードのタグの内容は，其の改行を除いて行を改める
			const bool IsBroken = Found.Kind == TagKind::Code && Body.ends_with('\n');
			if(IsBroken) Body.resize(Body.size() - (Body.ends_with("\r\n") ? 2 : 1));
			const size_t Start = Push(Body);
			Spans[Idx] = { static_cast<uint32_t>(Start), static_cast<uint32_t>(Start + Body.size()) };
			if(IsBroken) Break();
		}
		AddText(Prev, Text.size());
		AddString();
		// 入力の終わりで閉じる `-%>` の後も行を改める
		if(!Candidate.Tags.empty() && Candidate.Tags.back().Close == Text.size() && Candidate.IsTrimmedAfter.back()) Break();
		Push("_erbout");
		// プログラムと内容の位置の返戻
		return std::pair{ std::move(Program), std::move(Spans) };
	};
	// 変換したプログラムを本体とする試行のメソッドの始まり
	constexpr std::string_view MethodHead = "def t\n";
	// 処理系の変換と同じ文境界を持つ試行用のプログラムが読めるか
	const auto IsReadable = [&](Reading &Candidate, const bool IsActionView) -> bool {
		// 変換したプログラムはメソッドの本体とする
		std::string Program(MethodHead);
		size_t Prev = 0, Boundary = 0;
		bool HasEmptyStatement = false; // 出力の文に為る地の文の後にコメントタグが在るか
		// コメントタグの空の文のプログラムの位置と，其の文を置くコメントタグ
		std::vector<std::pair<size_t, size_t>> EmptyStatements;
		std::vector<size_t> Waiting;
		const auto AddText = [&](const size_t Begin, const size_t End) -> void {
			// 地の文の出力の文と改行の追加（標準ライブラリーの変換の出力の文は引数を括弧で囲まないメソッドの呼出で，式の被演算子に為らない）
			const size_t Lines = static_cast<size_t>(std::ranges::count(Text.substr(Begin, End - Begin), '\n'));
			const bool IsEmitted = Candidate.Emits[Boundary++];
			if(IsEmitted) Program += std::string(IsActionView ? "t" : "t.<< 0") + (Lines ? "" : ";");
			Program.append(Lines, '\n');
			// 標準ライブラリーの変換は，出力する改行を持つ文字列の文の後の文も同じ文の並びとして区切 `; ` で繋ぐ
			if(!IsActionView && IsEmitted && Lines) Program += ';';
			if(HasEmptyStatement) {
				for(const size_t Comment : Waiting) EmptyStatements.push_back({ Program.size(), Comment });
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
					EmptyStatements.push_back({ Program.size(), Idx });
					Program += ';';
				}
				continue;
			}
			AddText(Prev, Found.Open);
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
		AddText(Prev, Text.size());
		// 標準ライブラリーの変換は出力の値を最後の文と同じ行に区切で繋ぎ（最後の行の行コメントは其の値も取り込む），Action View の変換は次の行に置く
		Program += IsActionView ? "\nt\nend\n" : "t\nend\n";
		// 試行用のプログラムの解析
		const ParsedTree Probe(Profile, std::move(Program));
		RequireParsed(Probe);
		// エラーの無い構文木で文の並びの空の文と為るコメントタグの空の文は，除いても文の並びの空の文が減るだけで構文木は変わらない（整形仕様 1.1，8.3）
		// 其の他（式の続きを断つ `;`，ブロックの引数・文字列の中の `;`）は構文木を変え，エラーを持つ構文木はエラーからの回復が後の字に依り除いても変わらない事を定めれない為，何れも変えるとする
		const bool HasError = ts_node_has_error(Probe.GetRoot());
		Candidate.IsSeparatingComment.assign(Candidate.Tags.size(), 0);
		for(const auto &[Pos, Comment] : EmptyStatements) {
			TSNode Node = ts_node_descendant_for_byte_range(Probe.GetRoot(), static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 1));
			if(!ts_node_is_named(Node)) Node = ts_node_parent(Node);
			Candidate.IsSeparatingComment[Comment] = HasError || ts_node_is_null(Node) ||
			!Profile.GetKindOf(ts_node_symbol(Node)).Roles.test(static_cast<size_t>(Core::Role::EmptyStmt));
		}
		// 構文として読め，途中でメソッドを閉じない（最上位の文がメソッドの定義だけで，其の最初の語が `def` の物）かの返戻
		return !HasError && ts_node_named_child_count(Probe.GetRoot()) == 1 &&
		!ts_node_is_named(ts_node_child(ts_node_named_child(Probe.GetRoot(), 0), 0));
	};
	// 標準ライブラリーの `trim_mode` の各値の読み (`nil`, `-`, `%`, `<>`, `>`, `%-`, `%<>`, `%>`)
	static constexpr std::array<Scanning, 8> TrimModes {
		Scanning{},
		Scanning{ .IsTrim = true },
		Scanning{ .IsPercent = true },
		Scanning{ .Trim = LineTrim::TagLine },
		Scanning{ .Trim = LineTrim::TagEnd },
		Scanning{ .IsTrim = true, .IsPercent = true },
		Scanning{ .IsPercent = true, .Trim = LineTrim::TagLine },
		Scanning{ .IsPercent = true, .Trim = LineTrim::TagEnd }
	};
	// 読みの候補の作成
	const auto MakeReading = [&](const Scanning Mode) -> Reading {
		Reading Candidate;
		Candidate.Tags = Scan(Text, Mode);
		Candidate.Emits = CollectEmits(Candidate.Tags, Mode, Candidate.IsTrimmedAfter, Candidate.IsAfterText);
		Candidate.IsTagLineTrim = Mode.Trim == LineTrim::TagLine;
		Candidate.Mode = Mode;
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
		for(const bool IsTrimmedLine : { true, false }) {
			if(
				Reading Candidate = MakeReading(Scanning{ .IsActionView = true, .IsTrimmedLine = IsTrimmedLine });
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
	// 最初の読みのタグ
	std::vector<Tag> Tags = Readings.front().Tags;
	// 同じ開始の位置のタグの取得
	const auto FindTag = [](const std::vector<Tag> &Candidates, const uint32_t Open) -> std::vector<Tag>::const_iterator {
		const std::vector<Tag>::const_iterator Found = std::ranges::lower_bound(Candidates, Open, std::less<uint32_t>(), &Tag::Open);
		// 同じ位置のタグ（無ければ終端）の返戻
		return Found != Candidates.end() && Found->Open == Open ? Found : Candidates.end();
	};
	// 地の文と共に逐語とするタグ（読める読みの間で区切の分かれるタグと，其の範囲に始まる最初の読みのタグ，整形仕様 3.1，5.6）
	// タグの中の改行の有無を原文の儘とするタグ（改行の有無が出力本文か，何れかの読みの文の区切を変える物）
	std::vector<uint8_t> IsVerbatimTag(Tags.size()), IsLineFixed(Tags.size());
	// 原文の範囲に始まる最初の読みのタグの逐語への指定
	const auto MarkVerbatim = [&Tags, &IsVerbatimTag](const uint32_t Begin, const uint32_t End) -> void {
		const size_t First =
		static_cast<size_t>(std::ranges::lower_bound(Tags, Begin, std::less<uint32_t>(), &Tag::Open) - Tags.begin());
		for(size_t Idx = First; Idx < Tags.size() && Tags[Idx].Open < End; ++Idx) IsVerbatimTag[Idx] = 1;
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
			IsMarkerOnly && !IsUnreadable && !IsBreakAdded &&
			!(LeastBody < Body && Body < BodyEnd && std::isdigit(static_cast<unsigned char>(Text[Body])))
		) {
			const std::vector<Tag>::iterator Own = Tags.begin() + (FindTag(Tags, Found.Open) - Tags.cbegin());
			Own->Body = Body;
			Own->BodyEnd = BodyEnd;
			// `-%>` の `-` を内容とする読みの在る其の他のタグは，中の改行の有無を原文の儘とする
			// 空白・改行だけの地の文を挟んで続く，内容がコメントと空白だけのコードのタグ（コメントは式を終えず，内容の終わりの改行の有無で文の区切が変わる）も逐語とする
			if(BodyEnd < MostBodyEnd) {
				IsLineFixed[static_cast<size_t>(Own - Tags.begin())] = 1;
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
	std::vector<uint8_t> Emits = Readings.front().Emits;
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
			Emits[Boundary] =
			Emits[Boundary] || Same == Other.Tags.end() || Other.Emits[OtherBoundaries[static_cast<size_t>(Same - Other.Tags.begin())]];
			++Boundary;
		}
	}
	// 空のコメントタグ（終了の区切が `-%>` の物を除く）
	std::vector<uint8_t> IsBlankComment(Tags.size());
	for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
		const Tag &Found = Tags[Idx];
		IsBlankComment[Idx] = Found.Kind == TagKind::Comment && Found.BodyEnd + 2 == Found.Close &&
		Text.substr(Found.Body, Found.BodyEnd - Found.Body).find_first_not_of(" \t\r\n") == std::string_view::npos;
	}
	// 除くと何れかの読みの構文木が変わる空のコメントタグ（変換が置く空の文が構文木を変える物で，同じ位置の何れかの読みのコメントタグで判定する，整形仕様 1.1，8.3）
	std::vector<uint8_t> IsPinned(Tags.size());
	for(const Reading &Candidate : Readings) {
		for(size_t Idx = 0; Idx < Candidate.Tags.size(); ++Idx) {
			if(Candidate.IsSeparatingComment[Idx]) {
				if(
					const std::vector<Tag>::const_iterator Same = FindTag(Tags, Candidate.Tags[Idx].Open);
					Same != Tags.end() && IsBlankComment[static_cast<size_t>(Same - Tags.begin())]
				) IsPinned[static_cast<size_t>(Same - Tags.begin())] = 1;
			}
		}
	}
	// 除く空のコメントタグ（除いても何れの読みでも構文木と処理系の変換の其の他の要素が変わらない物，整形仕様 1.1，5.2，8.3）
	std::vector<uint8_t> IsDropped(Tags.size());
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
		const std::vector<uint8_t> Removed = CollectRemoved(Source, Found, Mode);
		std::vector<std::string> Pieces(1);
		size_t Prev = 0;
		const auto AddText = [&](const size_t End) -> void {
			// 除かない字の追加
			for(size_t At = Prev; At < End; ++At) if(!Removed[At]) Pieces.back() += Source[At];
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
				(IsLineRemoved(Source, Removed, Each, Mode) ? '\n' : ';')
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
			std::vector<uint8_t> IsAffected((Before.size() >> 1) + 1, uint8_t{ Before.size() != After.size() });
			if(Before.size() == After.size()) for(size_t Piece = 0; Piece < Before.size(); ++Piece) if(Before[Piece] != After[Piece]) {
				IsAffected[Piece >> 1] = 1;
				IsAffected[Piece + 1 >> 1] = 1;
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
				IsDropped[Own] = 0;
				IsChanged = true;
			}
		}
		// 変わる区間に除くコメントタグが無ければ全てを残す
		if(IsDifferent && !IsChanged) std::ranges::fill(IsDropped, uint8_t{ 0 });
	}
	// 残した空のコメントタグは，其の行（跨ぐタグの行を含む）の範囲の変換で前から順に除けるかを判定し，除いても何れの読みの変換も変わらない物を除く（整形仕様 1.2，8.3）
	// 行の始まりから行の終わり迄の範囲は，コメントタグの除去が変え得る行の始まりの判定・改行の除去・区切の結合を全て含む
	if(std::ranges::any_of(IsBlankComment, std::identity())) {
		const std::vector<uint8_t> Coarse = IsDropped;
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
					for(size_t Ordinal = First; Ordinal < First + Good; ++Ordinal) IsDropped[Group[Ordinal]] = 1;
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
		) IsDropped = Coarse;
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
					return IsCommentless ? Tags[At].Kind == TagKind::Comment : static_cast<bool>(IsDropped[At]);
				};
				while(First < Idx && IsRemoved(First) && Tags[First].Close == Tags[First + 1].Open) ++First;
				// 行の始まりが地の文の並びの終了
				if(IsRemoved(First)) return;
				std::fill(
					IsLineFixed.begin() + static_cast<std::ptrdiff_t>(First),
					IsLineFixed.begin() + static_cast<std::ptrdiff_t>(Idx) + 1,
					uint8_t{ 1 }
				);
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
			IsLineFixed[Idx - 1] = 1;
		}
	}
	// 地の文と両側の区切を語又は文の区切へ，タグの終わりを文の区切へ置き換えた本文の構築（出力の文の無い境界を文の区切で表すか）
	const size_t EscapedBase = Escaped.size();
	// コメントタグでないタグの内容の準備した本文の始まりと終わり
	std::vector<uint32_t> BodyAt(Tags.size()), BodyEndAt(Tags.size());
	// 内容の最後の行のコメントが何れの読みでも終了の区切の直後の改行で終わるコードのタグ（変換と同じく文の区切の前で行を改める）
	// 出力の文の無い境界を文の区切で表す境界と，境界の語の準備した本文の位置
	std::vector<uint8_t> IsLineEnded(Tags.size()), IsSilentBoundary(Emits.size());
	std::vector<uint32_t> WordAt(Emits.size(), UINT32_MAX);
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
		std::ranges::fill(WordAt, UINT32_MAX);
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
			Restorations.push_back({ Start, Start + 1, std::string() });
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
			const size_t Lines = static_cast<size_t>(std::ranges::count(Kept, '\n'));
			// コードのタグを開く語は地の文の改行の後に置き，タグの開始の区切と同じ行とする（開始の区切の行のコメントは区切に続く行末の物，整形仕様 8.1.1）
			const bool IsOpenerLine = !IsSilent && !IsOpenless && End < Text.size() && Lines;
			if(IsOpenerLine) {
				Output.append(Lines, '\n');
				RecordPreparationEdit(Start, Start, Lines, Batches);
			}
			const uint32_t WordStart = static_cast<uint32_t>(Output.size());
			if(!IsSilent && Boundary < WordAt.size() && WordAt[Boundary] == UINT32_MAX) WordAt[Boundary] = WordStart;
			Output += IsSilent ? ';' : 'z';
			Restorations.push_back({ WordStart, WordStart + 1, std::move(Kept), false });
			Restorations.back().IsTemplateBoundary = true;
			Restorations.back().HasBrokenTemplateCode = HasBrokenCode;
			Restorations.back().IsTemplateLineFixed = IsFixed;
			Restorations.back().IsTemplateOpenless = IsOpenless;
			Restorations.back().TemplateSpan = static_cast<uint32_t>(End - BoundaryStart);
			if(!IsOpenerLine) Output.append(Lines, '\n');
			// 改行の続かない語は区切で次の文と分ける
			if(!IsSilent && (IsOpenerLine || !Lines)) {
				Output += ';';
				Restorations.push_back({ WordStart + 1, WordStart + 2, std::string() });
			}
			RecordPreparationEdit(WordStart, WordStart + (End - BoundaryStart), Output.size() - WordStart, Batches);
			// 終了
			return;
		};
		// 今の境界を文の区切で表すか
		const auto CanBeSilent = [&] -> bool {
			// 出力の文の無い境界を文の区切で表すかの返戻
			return IsSilentBoundary[Boundary] && (IsAfterCode || IsSplitSilent) && !Emits[Boundary] && !HasVerbatimCode;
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
						std::pair<uint32_t, uint32_t>{ Found.Open, Found.Close },
						true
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
			// タグの内容（`%%>` は `%>` と読む）
			for(size_t At = Found.Body; At < Found.BodyEnd;) {
				const size_t Escape = IsActionView ? std::string_view::npos : Text.substr(At, Found.BodyEnd - At).find("%%>");
				if(Escape == std::string_view::npos) {
					Output.append(Text, At, Found.BodyEnd - At);
					break;
				}
				Output.append(Text, At, Escape);
				const uint32_t Start = static_cast<uint32_t>(Output.size());
				Output += "%>";
				Restorations.push_back({ Start, Start + 2, "%%>", false });
				RecordPreparationEdit(Start, Start + 3, 2, Batches);
				At += Escape + 3;
			}
			BodyEndAt[Idx] = static_cast<uint32_t>(Output.size());
			IsAfterCode = Found.Kind != TagKind::LineCode;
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
	std::vector<uint8_t> IsErrorTag(Tags.size());
	// 何れの読みでも読めない入力の，各読みの変換（エラーを持たなければメソッドの本体として読む物）の最外のエラーの領域に掛かり，保護するタグ（整形仕様 3.1，5.4）
	// 何れかの読みで其の領域が全てのタグの内容を覆う入力は，保護領域が入力全体に及ぶ為，変えない
	std::vector<size_t> ReadingErrorTags;
	if(IsUnreadable) for(const Reading &Each : Readings) {
		const auto [Converted, Spans] = Convert(Each);
		std::optional<ParsedTree> Probe(std::in_place, Profile, Converted);
		RequireParsed(*Probe);
		uint32_t Shift = 0;
		if(!ts_node_has_error(Probe->GetRoot())) {
			Probe.emplace(Profile, std::string(MethodHead) + Converted + "\nend\n");
			RequireParsed(*Probe);
			Shift = static_cast<uint32_t>(MethodHead.size());
		}
		// 最外のエラーの領域（欠落した語は其れを要する構文の範囲）の変換の始まりと終わり
		std::vector<std::pair<uint32_t, uint32_t>> Areas;
		// 根がエラーの節なら其の全体が最外のエラーの領域
		if(ts_node_is_error(Probe->GetRoot())) Areas.push_back({ 0, static_cast<uint32_t>(Converted.size()) });
		else {
			WalkChildrenCursor(
				Probe->GetRoot(),
				[&](const TSNode Node, const TSNode Parent) -> bool {
					// エラーを含まないノードの読飛と，エラーを含むノードの子への走査の継続の返戻
					if(!ts_node_is_error(Node) && !ts_node_is_missing(Node)) return ts_node_has_error(Node);
					const TSNode Area = ts_node_is_missing(Node) ? Parent : Node;
					Areas.push_back({ std::max(ts_node_start_byte(Area), Shift) - Shift, std::max(ts_node_end_byte(Area), Shift) - Shift });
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
			for(size_t Idx = 0; Idx < Each.Tags.size(); ++Idx) {
				const auto &[BodyBegin, BodyEnd] = Spans[Idx];
				const bool IsComment = Each.Tags[Idx].Kind == TagKind::Comment;
				// コメントタグは其の位置が領域の内側に在る物を対象とする
				if(IsComment ? BodyBegin <= Begin || End <= BodyBegin : BodyBegin >= BodyEnd || BodyEnd <= Begin || End <= BodyBegin) continue;
				// 領域に掛かるタグと原文の範囲の重なるタグ（コメントタグは領域の内側のコメントタグと重なる物だけ）
				for(size_t Own = 0; Own < Tags.size() && Tags[Own].Open < Each.Tags[Idx].Close; ++Own) {
					if(Tags[Own].Close > Each.Tags[Idx].Open && (IsComment || Tags[Own].Kind != TagKind::Comment)) ReadingErrorTags.push_back(Own);
				}
			}
		}
	}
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
		const ParsedTree Plain(Profile, Output);
		RequireParsed(Plain);
		// 何れの読みでも読めない入力で，準備した本文がエラーを持たない物（メソッドの本体だけで拒む構文を持つ物）は，読みの判定と同じくメソッドの本体として読み，エラーの領域を得る（整形仕様 3.1）
		std::optional<ParsedTree> Wrapped;
		const std::string_view WrapHead = IsUnreadable && !ts_node_has_error(Plain.GetRoot()) ? MethodHead : "";
		if(!WrapHead.empty()) {
			Wrapped.emplace(Profile, std::string(WrapHead) + Output + "\nend\n");
			RequireParsed(*Wrapped);
		}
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
		// 内容を準備した本文へ置いたコードのタグ（内容の始まりの昇順）と，其の内容のコメントと空白でない字の数
		std::vector<size_t> Built;
		std::vector<uint32_t> CodeLeft(Tags.size());
		for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
			if(Tags[Idx].Kind == TagKind::Comment || IsVerbatimTag[Idx]) continue;
			Built.push_back(Idx);
			for(uint32_t At = BodyAt[Idx]; At < BodyEndAt[Idx]; ++At) {
				CodeLeft[Idx] += !std::isspace(static_cast<unsigned char>(Output[At]));
			}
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
					// コメントでないノードの読飛
					if(!Probe.Is(Node, Core::Role::Comment)) return;
					const uint32_t Begin = OutputAt(Probe.GetStart(Node)), End = OutputAt(Probe.GetEnd(Node));
					// コメントを持つタグ（内容が始まりの前に在る最後の逐語でないコードのタグ）
					const std::vector<size_t>::const_iterator Next = BuiltAfter(Begin);
					// コードのタグの外のコメントの読飛
					if(Next == Built.begin()) return;
					const size_t Owner = *std::prev(Next);
					const std::span<const LexemeRestoration>::iterator Found =
					std::ranges::lower_bound(Added, Begin, std::less<uint32_t>(), &LexemeRestoration::Start);
					// 区切を越えないコメントの字は，内容のコードの字に数えない
					if(Found == Added.end() || Found->Start >= End) {
						for(uint32_t At = Begin; At < End && At < BodyEndAt[Owner]; ++At) {
							CodeLeft[Owner] -= !std::isspace(static_cast<unsigned char>(Output[At]));
						}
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
								const std::vector<Tag>::const_iterator Same = FindTag(Each.Tags, Tags[Owner].Open);
								// 同じタグの直後の改行を除くかの返戻
								return Same != Each.Tags.end() && Each.IsTrimmedAfter[static_cast<size_t>(Same - Each.Tags.begin())];
							}
						)
					) {
						IsLineEnded[Owner] = 1;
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
		// 内容がコメントと空白だけで改行を持つタグは，行の終わりを要するコメントを其の内容の行へ置く為，改行の配置を開始の区切の後と終了の区切の前の改行とする（コメントの有無で配置を変えない，整形仕様 7.2.2，8.1.1）
		if(!IsChanged) for(const size_t Idx : Built) {
			if(CodeLeft[Idx] || IsLineFixed[Idx] || Output.find('\n', BodyAt[Idx]) >= BodyEndAt[Idx]) continue;
			IsLineFixed[Idx] = 1;
			IsChanged = true;
		}
		// 構文のエラー（入力のエラーと，出力の文を置くと構文の分かれる `case` と `when` の間等の境界）は，最外のエラーの領域毎に，其の領域に内容が掛かるタグを保護して逐語とし，タグの内容に掛からない領域の出力の文の無い境界は文の区切で表す（整形仕様 3.1，5.4）
		if(!IsChanged && HasError) {
			// エラーの領域（始まりと終わり）を，其の領域に内容が掛かるタグの保護か，出力の文の無い境界の文の区切で表す
			const auto ProtectArea = [&](const uint32_t Begin, const uint32_t End) -> void {
				// 領域に内容が掛かるタグ（内容が始まりの前に在る最後のタグと，領域の中で内容が始まるタグ）
				const std::vector<size_t>::const_iterator Next = BuiltAfter(Begin);
				std::vector<size_t> Owners;
				if(Next != Built.begin() && Begin < BodyEndAt[*std::prev(Next)]) Owners.push_back(*std::prev(Next));
				for(std::vector<size_t>::const_iterator At = Next; At != Built.end() && BodyAt[*At] < End; ++At) Owners.push_back(*At);
				if(Owners.empty()) {
					// 内容の掛からない領域の境界の語は，出力の文の無い物を文の区切とする
					for(size_t Boundary = 0; Boundary < WordAt.size(); ++Boundary) {
						if(Emits[Boundary] || IsSilentBoundary[Boundary] || WordAt[Boundary] < Begin || WordAt[Boundary] >= End) continue;
						IsSilentBoundary[Boundary] = 1;
						ErrorSilent.push_back(Boundary);
						IsChanged = true;
					}
					// 文の区切で表せない領域は，其の前の最後のタグ（無ければ最初のタグ）を保護する
					if(!IsChanged && !Built.empty()) Owners.push_back(Next != Built.begin() ? *std::prev(Next) : Built.front());
				}
				for(const size_t Owner : Owners) {
					MarkVerbatimTag(Tags[Owner], Tags[Owner].Body, Tags[Owner].BodyEnd);
					IsErrorTag[Owner] = 1;
					IsChanged = true;
				}
				if(!Owners.empty()) {
					for(const size_t Boundary : ErrorSilent) IsSilentBoundary[Boundary] = 0;
					ErrorSilent.clear();
				}
				// 終了
				return;
			};
			// 終端を持たないヒアドキュメントは，パーサーが入力の終わりを終端と読み，エラーの領域を持たない為，其の開始から終端の位置迄をエラーの領域とする（整形仕様 5.4）
			if(Missing) ProtectArea(OutputAt(Missing->first), OutputAt(Missing->second));
			// エラーの領域を扱った親（同じ親の後のエラーの領域は最初のエラーからの回復の跡で，其の範囲は回復の仕方と改行の有無で変わる為，最初のエラーを保護した後の解析で判定する，整形仕様 2.3）
			std::unordered_set<const void *> HandledParents;
			WalkChildrenCursor(
				Probe.GetRoot(),
				[&](const TSNode Node, const TSNode Parent) -> bool {
					// エラーを含まないノードの読飛と，エラーを含むノードの子への走査の継続の返戻
					if(!ts_node_is_error(Node) && !ts_node_is_missing(Node)) return ts_node_has_error(Node);
					// 同じ親で前にエラーの領域を扱ったエラーの読飛
					if(!HandledParents.insert(Parent.id).second) return false;
					// 欠落した語は其れを要する構文の範囲をエラーの領域とする
					TSNode Area = ts_node_is_missing(Node) ? Parent : Node;
					// エラーの領域が畳めなかった前の語の後に読み飛ばした語のエラーの領域を持つ時は，読飛の始まり（解析の止まった所）からをエラーの領域とする
					// 畳めなかった前の語の範囲は回復の跡で，タグの中の改行の数で変わる為（整形仕様 2.3）
					for(bool IsNested = !ts_node_is_missing(Node); IsNested;) {
						IsNested = false;
						for(uint32_t Child = 0, Count = ts_node_child_count(Area); Child < Count; ++Child) {
							const TSNode Inner = ts_node_child(Area, Child);
							if(!ts_node_is_error(Inner)) {
								if(ts_node_has_error(Inner)) break;
								continue;
							}
							Area = Inner;
							IsNested = true;
							break;
						}
					}
					// 何れの読みでも読めない入力（エラーが入力のエラー）で，エラーの後の語を回復がエラーの前の構文のフィールドへ取り込んだ時は，其の構文をエラーの領域とする（エラーを越える束縛を証明に使わない，整形仕様 5.4）
					// 取り込んだ語が出力の文の無い境界の語（変換に無い語）なら，変換で其の位置に来る次のタグの最初の語迄をエラーの領域とする
					uint32_t AreaEnd = OutputAt(Probe.GetEnd(Area));
					const TSNode Outer = IsUnreadable && ts_node_is_error(Area) ? ts_node_parent(Area) : TSNode{};
					if(!ts_node_is_null(Outer)) for(uint32_t Child = 0, Count = ts_node_child_count(Outer); Child < Count; ++Child) {
						const TSNode Bound = ts_node_child(Outer, Child);
						if(ts_node_start_byte(Bound) < ts_node_end_byte(Area) || !ts_node_field_name_for_child(Outer, Child)) continue;
						const uint32_t BoundAt = OutputAt(Probe.GetStart(Bound));
						Area = Outer;
						AreaEnd = OutputAt(Probe.GetEnd(Area));
						const std::vector<uint32_t>::const_iterator Word = std::ranges::find(WordAt, BoundAt);
						const std::vector<size_t>::const_iterator After = BuiltAfter(BoundAt);
						if(Word != WordAt.end() && !Emits[static_cast<size_t>(Word - WordAt.begin())] && After != Built.end()) {
							AreaEnd = std::max(AreaEnd, BodyAt[*After] + 1);
						}
						break;
					}
					ProtectArea(OutputAt(Probe.GetStart(Area)), AreaEnd);
					// エラーの領域の子へ降りない事の返戻
					return false;
				}
			);
		}
		// 準備した本文のエラーを扱い終えた後，各読みの最外のエラーの領域に掛かるタグを保護する
		if(!IsChanged) for(const size_t Own : ReadingErrorTags) {
			if(Tags[Own].Kind != TagKind::Comment) IsErrorTag[Own] = 1;
			if(IsVerbatimTag[Own]) continue;
			if(Tags[Own].Kind == TagKind::Comment) MarkVerbatim(Tags[Own].Open, Tags[Own].Close);
			else MarkVerbatimTag(Tags[Own], Tags[Own].Body, Tags[Own].BodyEnd);
			IsChanged = true;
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
	// 読める読みが在る入力は其の読みで構文が定まり入力のエラーを持たない為，組立が表せない内容のタグを逐語とし，完全整形とする（整形仕様 3.1）
	if(IsUnreadable) for(size_t Idx = 0; Idx < Tags.size(); ++Idx) if(IsErrorTag[Idx]) UnreadableOffsets.push_back(Tags[Idx].Open);
	// 組立のプログラムがエラーを持たない読めない入力は，エラーが逐語としたタグの中に在る為，逐語としたコードのタグを保護の位置とする（整形仕様 5.4）
	if(IsUnreadable && UnreadableOffsets.empty()) for(size_t Idx = 0; Idx < Tags.size(); ++Idx) {
		if(IsVerbatimTag[Idx] && Tags[Idx].Kind != TagKind::Comment) UnreadableOffsets.push_back(Tags[Idx].Open);
	}
	// 準備した本文の返戻
	return Output;
}

/**
 * CSS 系の行コメントの行境界と文字列のバックスラッシュを解析前に準備する関数
 * 行境界は LF に揃え，エスケープしたバックスラッシュの２字目は原文に無い制御文字へ置き換えて出力時に戻す
 * 引用文字列・ブロックコメント・引用符の無い `url` の本文の行境界は変えない
 * ソースの長さ L，制御文字の選択の費用 Q に対し O(L + Q)
 * @param Profile 対象の文法
 * @param Src 原文（改行は LF へ正規化済）
 * @param Marker 置き換えた制御文字の格納先（置き換えなければ '\0'）
 * @return 準備した原文（変更が無ければ空，マーカーを選べなければ無い）
 * @throws std::bad_alloc 原文のコピーを確保出来ない場合
 * @throws std::length_error 原文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::PrepareCssSrc(
	const GrammarProfile &Profile,
	const std::string &Src,
	unsigned char &Marker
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
		!(Reading.ShouldNormalizeLineCommentBreaks && Core::CommentRepository::HasLineCommentBreak(Notation, Src))
	) return std::string();
	std::string Output;
	const size_t Size = Src.size();
	for(size_t Pos = 0; Pos < Size;) {
		const unsigned char Char = Src[Pos];
		// ブロックコメントの本文の読飛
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
		// 引用文字列の補間とエスケープの読取
		++Pos;
		while(Pos < Size && Src[Pos] != Char && Src[Pos] != '\n') {
			if(!Reading.ValueInterpolationOpen.empty() && std::string_view(Src).substr(Pos).starts_with(Reading.ValueInterpolationOpen)) {
				Pos = std::min(FindValueInterpolationEnd(Reading, Src, Pos), Size);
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
	// 重ねた u の読飛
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
 * @param Marker 置き換えた制御文字の格納先（置き換えなければ '\0'）
 * @param UnreadableOffsets 原文の裸のバックスラッシュを保護する位置の格納先 (C / C++)
 * @param UnreadableSpans 後続の行へ及ぶ保護の原文の範囲と理由の格納先 (C / C++)
 * @param Escaped パーサーへ渡さずに退避したコメントの格納先 (C / C++)
 * @param Batches 準備前へ戻す位置の対応（適用順）
 * @param Restorations 空のディレクティブとコメント内の改行を解析用のトークンから戻す位置とテキストの対応
 * @param DirectiveLines 論理トークン走査で確定した前処理の見出の範囲（準備後の位置）の格納先
 * @param UncertainLiterals 同じ走査で確定した，方言で引用の読みが変わるリテラルの範囲の格納先
 * @param VerbatimRanges 同じ走査で確定した生文字列の準備前の範囲の格納先
 * @param Reason 試行解析の期限切又は初期化失敗の格納先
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
	unsigned char &Marker,
	std::vector<uint32_t> &UnreadableOffsets,
	std::vector<UnreadableSpan> &UnreadableSpans,
	std::vector<EscapedComment> &Escaped,
	std::vector<AppliedEdit> &Batches,
	std::vector<LexemeRestoration> &Restorations,
	std::vector<std::pair<uint32_t, uint32_t>> &DirectiveLines,
	std::vector<std::pair<uint32_t, uint32_t>> &UncertainLiterals,
	std::vector<std::pair<uint32_t, uint32_t>> &VerbatimRanges,
	FailureReason &Reason
) {
	// テキストの段の解析用の入力の準備関数（整形仕様 5.2，解析の前に原文のテキストで行う可逆な保護）
	Marker = '\0';
	UnreadableOffsets.clear();
	UnreadableSpans.clear();
	const Core::SyntaxRules &Rules = Profile.GetRules();
	const ReadingRules &Reading = Profile.GetReading();
	// テンプレートの準備した原文の返戻
	if(Reading.HasTemplateTags) return PrepareTemplateSrc(Profile, Src, Escaped, Batches, Restorations, UnreadableOffsets);
	if(Rules.HasLineDirectives) {
		// C / C++ の準備した原文の返戻
		return PrepareCSrc(
			Reading,
			Src,
			Rules.Notation.LineSplices,
			Rules.Notation.CanSpliceAfterSpaces,
			Marker,
			UnreadableOffsets,
			UnreadableSpans,
			Escaped,
			Batches,
			Restorations,
			DirectiveLines,
			UncertainLiterals,
			VerbatimRanges
		);
	}
	if(!Reading.TrailingDataMarker.empty()) {
		std::optional<ParsedTree> Trial;
		std::vector<std::pair<uint32_t, uint32_t>> Parens;
		ReadTrailingDataMarker(Profile, Src, HasDataBoundary, Trial, Parens, Reason);
		// 試行解析を完了出来なかった場合の返戻
		if(Reason != FailureReason::None) return std::nullopt;
		// 括弧はトークンの間にだけ挟み，原文の名前・リテラル・コメントは変更しない
		std::vector<std::pair<uint32_t, char>> Insertions;
		for(const auto &[Begin, End] : Parens) {
			Insertions.emplace_back(Begin, '(');
			Insertions.emplace_back(End, ')');
		}
		std::ranges::sort(Insertions);
		// 誤読される通常の式が無い場合の返戻
		if(Insertions.empty()) return std::string();
		std::string Prepared;
		Prepared.reserve(Src.size() + Insertions.size());
		size_t Copied = 0;
		for(const auto &[Pos, Token] : Insertions) {
			Prepared.append(Src, Copied, Pos - Copied);
			const size_t At = Prepared.size();
			Prepared += Token;
			RecordPreparationEdit(At, At, 1, Batches);
			Copied = Pos;
		}
		Prepared.append(Src, Copied, std::string::npos);
		// トークンの位置を保護した原文の返戻
		return Prepared;
	}
	// CSS の準備した原文か，置き換えない原文の返戻
	std::optional<std::string> Prepared = Reading.ShouldMaskEscapedBackslashes || Reading.ShouldNormalizeLineCommentBreaks ?
	PrepareCssSrc(Profile, Src, Marker) :
	std::optional<std::string>(std::string());
	// 解析前の準備が完了出来ない場合の返戻
	if(!Prepared) return std::nullopt;
	if(!Reading.ValueInterpolationOpen.empty()) {
		if(
			std::string Protected = PrepareValueInterpolations(Profile, Prepared->empty() ? Src : *Prepared, Batches, Restorations);
			!Protected.empty()
		) *Prepared = std::move(Protected);
	}
	// 初回解析へ渡す本文の返戻
	return Prepared;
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
 * 古典スクリプトとして読むソースかの判定関数（整形仕様 3.1，11.3）
 * モジュールの読みは入力側で１度だけ確定した物を共有する
 * モジュールの読みの確定の費用 Q に対し O(1 + Q)
 * @param Src 解析結果
 * @return 古典スクリプトが HTML 風コメントを認める文法で，古典スクリプトとして読むソースなら `true`
 * @throws std::bad_alloc 走査又は試行解析のメモリーを確保出来ない場合
 * @throws std::length_error 作業列又は本文の長さが上限を超える場合
 * @throws std::out_of_range 記録済の子列が表の範囲外の場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
bool ParseAdapter::IsClassicScript(const ParsedTree &Src) {
	// 古典スクリプトで HTML 風コメントを認める文法で，モジュールとして読まないソースかの返戻
	return Src.GetReading().CanScriptAcceptMarkupComments && !IsModuleReading(Src);
}

/**
 * パーサーが最長一致に反して分けた演算子のトークンの位置の収集関数（整形仕様 5.3，5.4）
 * 二項式の演算子と，其の右の被演算子を成す単項式の先頭の演算子が原文で密着し，綴りの組が言語のトークンの最長一致では１つの演算子のトークンに為る場合（トークン間空白仕様 1.2 の融合と同じ事実），パーサーが文脈でトークンを分けた入力の文法違反とする（`foo ++x` を `foo + +x` と読む等）
 * 型引数の閉じ・省略可能の記号等の文法が文脈で字毎に読む記号は，二項と単項の演算子の組を成さない為に数えない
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
	std::array<bool, 256> OperatorChars {};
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
	TSNode Prev {}, PrevParent {};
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
				// 二項式の直接の子の演算子と，其の右の被演算子の単項式の先頭の演算子の組かの判定
				const auto IsOperatorPair = [&] -> bool {
					// 祖父母を同じくする二項式と単項式の無名の子の組の返戻
					const TSNode Unary = Ancestors.back();
					return Ancestors.size() > 1 && !ts_node_is_named(Prev) && !ts_node_is_named(Node) &&
					Src.Is(Unary, Core::Role::UnaryOperation) && Src.GetStart(Unary) == Src.GetStart(Node) &&
					Src.Is(PrevParent, Core::Role::BinaryOperation) && ts_node_eq(PrevParent, Ancestors[Ancestors.size() - 2]);
				};
				if(!Left.empty() && Src.GetEnd(Prev) == Src.GetStart(Node) && std::ranges::all_of(Left, IsOperatorChar)) {
					std::string Joined(Left);
					for(size_t Size = 0; Size < Right.size() && IsOperatorChar(Right[Size]); ++Size) {
						Joined.push_back(Right[Size]);
						if(!Rules.GetTokenDef(Joined)) continue;
						if(IsOperatorPair()) Unreadable.push_back(Src.OffsetInInput(Src.GetStart(Node)));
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
 * HTML 風コメントの位置と，パーサーが演算子と読んだ HTML 風コメントの範囲の収集関数（古典スクリプトの言語仕様の附属書 B の読み）
 * パーサーが HTML 風コメントと読んだノードの位置を記録し，古典スクリプトでは行中の開きを，パーサーが比較の演算子のトークンとして読んだ位置で見付け，其のコメントが続く行の終わり迄を範囲とする
 * 何方のノードも開き又は閉じの綴りの位置に接する為，其の位置に接しない部分木へ降りない１回の走査で集める（先行順の訪問は開始位置の昇順）
 * 行頭の閉じは文法の拡張がコメントとして読む為，範囲の収集では扱わない
 * ソースの長さ N と，開き又は閉じの綴りの位置を含むノード数 V に対し O(N + V)（位置表の引きを O(1) と看做し，同じ行の後の開きは先の範囲の中として読み直さない）
 * @param Src 解析結果
 * @param IsScript 古典スクリプトとして読むソースか
 * @param Offsets HTML 風コメントの入力での位置の格納先（原文順）
 * @param Spans 解析用の本文での開始と行の終わりの格納先（開始の順，古典スクリプトでなければ空）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::CollectMarkupComments(
	const ParsedTree &Src,
	const bool IsScript,
	std::vector<uint32_t> &Offsets,
	std::vector<std::pair<uint32_t, uint32_t>> &Spans
) {
	const ReadingRules &Rules = Src.GetReading();
	const std::string_view Text = Src.GetCodeText(), Whole = Src;
	// 開き又は閉じの綴りの位置（原文順）
	std::vector<uint32_t> Markers;
	for(const std::string_view Marker : { Rules.MarkupCommentOpen, Rules.MarkupCommentClose }) {
		for(size_t At = Whole.find(Marker); At != std::string_view::npos; At = Whole.find(Marker, At + 1)) {
			Markers.push_back(static_cast<uint32_t>(At));
		}
	}
	std::ranges::sort(Markers);
	// HTML 風コメントの位置の記録
	const auto RecordComment = [&Src, &Offsets](const TSNode Node) -> void {
		// HTML 風コメントのノードの位置の記録
		if(Src.Is(Node, Core::Role::UnsupportedComment)) Offsets.push_back(Src.OffsetInInput(ts_node_start_byte(Node)));
		// 終了
		return;
	};
	RecordComment(Src.GetRoot());
	// 演算子と読まれたトークン位置の収集
	std::unordered_set<uint32_t> OpenTokens;
	size_t NextMarker = 0;
	WalkChildrenCursor(
		Src.GetRoot(),
		[&](const TSNode Node) -> bool {
			// ノードの始まり以後で最初の開き又は閉じの綴りの位置
			const uint32_t Start = Src.GetStart(Node);
			while(NextMarker < Markers.size() && Markers[NextMarker] < Start) ++NextMarker;
			// 開き又は閉じの綴りの位置に接しない部分木へ降りない事の返戻
			if(NextMarker == Markers.size() || Markers[NextMarker] > Src.GetEnd(Node)) return false;
			RecordComment(Node);
			// コメントの内側を走査しない事の返戻
			if(Src.Is(Node, Core::Role::Comment)) return false;
			// 子に覆われない演算子トークンの記録
			if(IsScript && Src.Is(Node, Core::Role::LessThanToken)) {
				bool HasCoveringChild = false;
				HeldCursor Cursor(Node);
				if(ts_tree_cursor_goto_first_child(&Cursor)) {
					do {
						const TSNode Child = ts_tree_cursor_current_node(&Cursor);
						HasCoveringChild = ts_node_start_byte(Child) <= Start && ts_node_end_byte(Child) > Start;
					} while(!HasCoveringChild && ts_tree_cursor_goto_next_sibling(&Cursor));
				}
				if(!HasCoveringChild) OpenTokens.insert(Start);
			}
			// トークンの子の走査を続ける事の返戻
			return true;
		}
	);
	// 古典スクリプトでないソースの終了
	if(!IsScript) return;
	// 比較の演算子と読んだ行中の開きから其の行の終わり迄の範囲（同じ行の後の開きは先の範囲の中に在る為に読み直さない）
	size_t LastEnd = 0;
	for(
		size_t At = Text.find(Rules.MarkupCommentOpen);
		At != std::string_view::npos;
		At = Text.find(Rules.MarkupCommentOpen, At + 1)
	) {
		if(At < LastEnd || !OpenTokens.contains(static_cast<uint32_t>(At))) continue;
		size_t End = At;
		for(size_t Next = End; End < Text.size(); End = Next) {
			char32_t Point = 0;
			if(!TextEdit::IsUtf8Decoded(Text, Next, Point)) Next = End + 1;
			else if(Point == '\n' || Point == '\r' || Point == 0X2028 || Point == 0X2029) break;
		}
		Spans.emplace_back(static_cast<uint32_t>(At), static_cast<uint32_t>(End));
		LastEnd = End;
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
		Escapes.push_back({ .Start = Start, .End = Pos, .Expanded = 0, .Val = Val });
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
	// 各エスケープの走査
	for(size_t Idx = 0; Idx < Escapes.size(); ++Idx) {
		const Escape &Sequence = Escapes[Idx];
		if(IsBenign(After[Idx], Sequence.Val)) {
			// パーサーはリテラルの中の u を重ねたエスケープをエスケープと読まない為，u を１個に揃える（値は変わらない）
			if(
				After[Idx] != Core::Role::EscapeLiteralHost ||
				std::string_view(Src).substr(Sequence.Start, Sequence.End - Sequence.Start).find("uu") == std::string_view::npos
			) continue;
			Output.append(Src, Copied, Sequence.Start - Copied);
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
		Output.append(Src, Copied, Sequence.Start - Copied);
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
	if(Copied) Output.append(Src, Copied, std::string::npos);
	// 保持するリテラル等で本文が異なる場合だけ，確定後に新しく解析する
	if(Output != static_cast<const std::string &>(*Trial)) Trial.reset();
	// トークンエラーが無かった事の返戻
	return true;
}

/**
 * Ruby の埋込ドキュメントの誤読の回避関数
 * Ruby とパーサーで異なる埋込ドキュメントの終端判定を補正する
 * 早く閉じると残りの本文をコードと読み，整形で構文を壊す為，本文中の `=end` の `=` の直後へ原文に無い制御文字を挟んで解析し直す
 * 挟んだ文字はコメントの分離で本文から除く (`SourceProjector::Project`)
 * ソースの長さ L，ノード数 N，行頭語の判定・制御文字の選択の費用 Q に対し O(L + N + Q)
 * @param LocalSrc 逐語データを切り分けた解析済の原文
 * @param Marker 挟んだ制御文字の格納先（挟まない場合は '\0'）
 * @param Preparation 挿入前へ戻す位置の対応
 * @return マーカーを挟んだ原文（挟む箇所が無い場合は空，コードが候補の制御文字を全て含みマーカーを選べない場合は無い）
 * @throws std::bad_alloc 本文又は位置の対応を確保出来ない場合
 * @throws std::length_error 本文が文字列の最大長を超える場合
 */
std::optional<std::string> ParseAdapter::EscapeRubyEmbeddedDoc(
	const ParsedTree &LocalSrc,
	unsigned char &Marker,
	std::vector<AppliedEdit> &Preparation
) {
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
					Escapes.push_back(Head + Pos + 1);
				}
			}
			// 閉じの無い埋込ドキュメント（Ruby の構文エラー）は挟まない為，控えを取り消す
			Escapes.resize(Found);
			// コメントの内側へ降りない事の返戻
			return false;
		}
	);
	// マーカーを挟んだ再解析用原文
	std::string Escaped;
	// 挟む箇所が無い場合の空の返戻
	if(Escapes.empty()) return Escaped;
	// マーカーはコードに無い制御文字から選び，本文へ戻す時にコードのテキストと取り違えない様にする
	Marker = TextEdit::AbsentControlChar(Src);
	// マーカーを選べず誤読を修復出来ない事の返戻
	if(!Marker) return std::nullopt;
	// マーカーの数を含む領域確保
	Escaped.reserve(LocalSrc.size() + Escapes.size());
	// 誤読する終端の直後へのマーカーの挿入
	size_t Copied = 0;
	for(const size_t Pos : Escapes) {
		Escaped.append(Src, Copied, Pos - Copied);
		const size_t InsertAt = Escaped.size();
		Escaped += Marker;
		RecordPreparationEdit(InsertAt, InsertAt, 1, Preparation);
		Copied = Pos;
	}
	// 逐語データも末尾へ其の儘コピーし，データ内の制御文字はマーカーとして扱わない
	Escaped.append(LocalSrc, Copied, std::string::npos);
	// マーカーを挟んだ原文の返戻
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
		Combined.push_back({ Start, End, Text.substr(Start, End - Start), false, false, true });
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
	Prepared.Text = PrepareSrc(
		Profile,
		DataStart == std::string::npos ? Src : Code,
		DataStart != std::string::npos,
		Prepared.Marker,
		Prepared.UnreadableOffsets,
		Prepared.UnreadableSpans,
		Prepared.Escaped,
		Prepared.Edits,
		Prepared.Restorations,
		Prepared.DirectiveLines,
		Prepared.UncertainLiterals,
		Prepared.VerbatimRanges,
		Prepared.Reason
	);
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
	const ParsedTree Trial(Profile, Masked);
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
				for(size_t Pos = Base.find('\0', Start); Pos < End; Pos = Base.find('\0', Pos + 1)) {
					Prepared.Restorations.push_back({ static_cast<uint32_t>(Pos), static_cast<uint32_t>(Pos + 1), std::string(1, '\0'), false });
				}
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
 * @return 準備した本文の試行解析（準備で本文が変わらないか，何れの読みでも読めない入力は無）
 * @throws std::bad_alloc 本文と対応表の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws FormatLimitExceeded 準備の試行解析を完了出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::optional<ParsedTree> ParseAdapter::ParseTemplateTrial(const GrammarProfile &Profile, const std::string &Src) {
	// テンプレートの準備
	std::vector<EscapedComment> Escaped;
	std::vector<AppliedEdit> Edits;
	std::vector<LexemeRestoration> Restorations;
	std::vector<uint32_t> UnreadableOffsets;
	std::optional<std::string> Prepared = PrepareTemplateSrc(Profile, Src, Escaped, Edits, Restorations, UnreadableOffsets);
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
 * @param Prepared 同じ入力世代の準備の結果の格納先
 * @throws std::bad_alloc 本文と対応表の確保に失敗した場合
 * @throws FormatLimitExceeded 準備又は試行解析を完了出来ない場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
void ParseAdapter::PrepareTextNuls(const GrammarProfile &Profile, const std::string &Src, ParsePreparation &Prepared) {
	// 同じ入力世代の既存の準備と地の文・文字列・コメントの NUL の保護
	PrepareInput(Profile, Src, std::string::npos, Prepared);
	ProtectTextNuls(Profile, Src, Prepared);
	// 終了
	return;
}

/**
 * 行頭の閉じの無いコメントの開きをパーサーがエラーの無い構文と読んだ時に，開きから後を逐語の末尾とする関数（整形仕様 5.4，9.1）
 * 処理系は其の開きから後の原文を全てコメントと読む為，開きの前だけを構文として読み直す
 * 原文長 B，ノード数 N，木の深さ D と解析費用 P に対し O(B + N + D + P)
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
	// 開きの字の葉と其の祖先にコメントの節もエラーの節も無い（パーサーが開きをエラーの無い構文と読んだ）かの判定
	bool IsMisread = true;
	for(
		TSNode Node = ts_node_descendant_for_byte_range(Input.Src->GetRoot(), *Open, *Open + 1);
		IsMisread && !ts_node_is_null(Node);
		Node = ts_node_parent(Node)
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
	ParseInput Input { .Profile = &Profile, .HasFilePreamble = HasFilePreamble };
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
	std::vector<std::pair<uint32_t, uint32_t>> &DirectiveLines = PreparationResult.DirectiveLines,
	&UncertainLiterals = PreparationResult.UncertainLiterals;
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
		PreparationRestorations.push_back(
			{ static_cast<uint32_t>(First), static_cast<uint32_t>(End), Src.substr(First, End - First), false }
		);
	} else if(
		const ReadingRules &Reading = Profile.GetReading();
		HasFilePreamble && Reading.WideBom == WideBomReading::Opaque && !Reading.HasTemplateTags && Src.starts_with("\xEF\xBB\xBF")
	) {
		// 処理系が地の文の内容と読む先頭の BOM を，パーサーが読み飛ばさない地の文の字で保護する（整形仕様 5.1.1，5.2）
		if(Prepared->empty()) *Prepared = DataStart == std::string::npos ? Src : Src.substr(0, DataStart);
		Prepared->replace(0, 3, 3, 'a');
		PreparationRestorations.insert(PreparationRestorations.begin(), { 0, 3, Src.substr(0, 3), false });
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
						Input.UnreadableSpans.push_back({ Start, Input.Src->OffsetInInput(static_cast<uint32_t>(Break)), false });
						// 共通の保護単位の判定へ渡す範囲の記録の終了
						return;
					}
				}
				// コメントでないノードの読飛
				if(!Input.Src->Is(Node, Core::Role::Comment)) return;
				// 原文でのコメントの始まりと，解析用の本文での終わり
				const uint32_t Start = Input.Src->OffsetInInput(Input.Src->GetStart(Node)), End = Input.Src->GetEnd(Node);
				if(HasNul && End < CodeText.size() && CodeText[End] == '\0') {
					// NUL で終えたコメントは，其の行の終わり迄の後続の兄弟を含めて保護する
					const size_t Break = std::min(CodeText.find('\n', End), CodeText.size());
					Input.UnreadableOffsets.push_back(Start);
					Input.UnreadableSpans.push_back({ Start, Input.Src->OffsetInInput(static_cast<uint32_t>(Break)), false });
					// 共通の保護単位の判定へ渡す範囲の記録の終了
					return;
				}
				// コメントの終端が処理系と一致するトークンの読飛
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
	// 開いた要素の名前をパーサーが失い読み違えた HTML の見送（整形仕様 5.5・附属書 A.1）
	if(Input.Src->GetReading().HasLimitedElementNameSerialization) {
		if(const std::optional<uint32_t> LostAt = LostHtmlElementMisreadAt(*Input.Src)) {
			Input.IssueOffset = LostAt;
			Input.Failure = FailureReason::ParserNestingExceeded;
			// パーサーのリソース上限で読めないソースの返戻
			return Stop(ParseDecision::Skip);
		}
	}
	// 使用を終えた別文法・別世代の試行解析の解放
	if(Trial) Trial->reset();
	// HTML 風コメント（言語仕様の附属書 B）は整形仕様 4.2 の記法で表せず投影出来ない為，其のコメントを含む構文単位を保護領域とする（整形仕様 5.3，5.4）
	// 古典スクリプトでは正当な構文の未識別，文法が認めないモジュール等では入力エラーとし，綴りの無い本文では木を辿らない
	if(
		const ReadingRules &Reading = Input.Src->GetReading();
		Reading.HasUnsupportedMarkupComments && (
			std::string_view(*Input.Src).find(Reading.MarkupCommentOpen) != std::string_view::npos ||
			std::string_view(*Input.Src).find(Reading.MarkupCommentClose) != std::string_view::npos
		)
	) {
		const size_t Count = Input.UnreadableOffsets.size();
		const bool IsScript = IsClassicScript(*Input.Src);
		// 記法で表せないコメントの位置と，演算子と読んだコメントの範囲（其のコメントが続く行の終わり迄の後続の兄弟を含めて保護する）
		std::vector<std::pair<uint32_t, uint32_t>> Spans;
		CollectMarkupComments(*Input.Src, IsScript, Input.UnreadableOffsets, Spans);
		for(const std::pair<uint32_t, uint32_t> &Span : Spans) {
			const uint32_t Start = Input.Src->OffsetInInput(Span.first);
			Input.UnreadableOffsets.push_back(Start);
			Input.UnreadableSpans.push_back({ Start, Input.Src->OffsetInInput(Span.second), false });
		}
		if(Input.UnreadableOffsets.size() > Count) {
			Input.IssueOffset = *std::min_element(Input.UnreadableOffsets.begin() + Count, Input.UnreadableOffsets.end());
			Input.Src->Issue = IsScript ? ParseIssue::UnrecognizedSyntax : ParseIssue::InputSyntax;
		}
	}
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
		std::vector<AppliedEdit> EmbeddedEdits;
		std::optional<std::string> Escaped = ParseAdapter::EscapeRubyEmbeddedDoc(*Input.Src, Marker, EmbeddedEdits);
		if(!Escaped) {
			Input.Failure = FailureReason::ParserUnreadable;
			// マーカーを選べず埋込ドキュメントの誤読を修復出来ないソースの返戻（整形仕様 5.2）
			return Stop(ParseDecision::Skip);
		}
		if(!Escaped->empty()) {
			std::vector<AppliedEdit> Prev = std::move(Input.Src->PreparationEdits);
			const size_t TailStart = Input.Src->GetHaltedDataStart();
			const size_t EscapedDataStart = TailStart == std::string::npos ? TailStart : Escaped->size() - (Input.Src->size() - TailStart);
			Input.Src.emplace(*Input.Profile, std::move(*Escaped), EscapedDataStart);
			Prev.insert(Prev.end(), std::make_move_iterator(EmbeddedEdits.begin()), std::make_move_iterator(EmbeddedEdits.end()));
			Input.Src->PreparationEdits = std::move(Prev);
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
	// 行頭の式を囲む解析用の括弧は，内側の式だけを投影する
	if(!LocalSrc.GetReading().TrailingDataMarker.empty() && !LocalSrc.PreparationEdits.empty()) {
		WalkChildrenCursor(
			LocalSrc.GetRoot(),
			[&LocalSrc](const TSNode Node) -> bool {
				// 単一の式を囲むノード以外へ降りる事の返戻
				if(!LocalSrc.Is(Node, Core::Role::GroupingParen) || ts_node_named_child_count(Node) != 1) return true;
				const uint32_t Begin = LocalSrc.GetStart(Node), End = LocalSrc.GetEnd(Node);
				// 原文に在る括弧又は欠落した括弧を解析用の囲みとしない事の返戻
				if(
					End <= Begin + 1 || LocalSrc[Begin] != '(' || LocalSrc[End - 1] != ')' ||
					LocalSrc.OffsetBeforePreparation(Begin) != LocalSrc.OffsetBeforePreparation(Begin + 1) ||
					LocalSrc.OffsetBeforePreparation(End - 1) != LocalSrc.OffsetBeforePreparation(End)
				) return true;
				// 単独の `__END__` をデータ開始へ変えない括弧は出力にも保持する
				if(
					const TSNode Inner = ts_node_named_child(Node, 0);
					!LocalSrc.Is(Inner, Core::Role::Identifier) || LocalSrc.GetView(Inner) != LocalSrc.GetReading().TrailingDataMarker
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
		uint32_t FirstBroken = 0;
		if(SyntaxParser::CountBrokenNodes(LocalSrc, LocalSrc.GetRoot(), &FirstBroken)) {
			Input.FirstBroken = static_cast<uint32_t>(LocalSrc.OffsetBeforePreparation(FirstBroken));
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
	TSNode Prefix {};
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
 * 最後の閉タグの後に開始タグが戻らない範囲は，パーサーが `//` 等をコメントと読んでも地の文とする
 * 根の直接子数 C，先頭の役割を持つ子の取得費用の費用 Q に対し O(C + Q)
 * @param Src 解析済のソース
 * @return 本体の始まりと終わり（其の外のテキストは投影が逐語の地の文として保つ，PHP 以外と外に地の文の無いソースはソース全体）
 */
std::pair<uint32_t, uint32_t> ParseAdapter::GetOuterTextBounds(const ParsedTree &Src) {
	// 対象とする本文の長さの取得
	const uint32_t Size =
	static_cast<uint32_t>(Src.GetHaltedDataStart() == std::string::npos ? Src.size() : Src.GetHaltedDataStart());
	// 地の文を持たない言語と解析して居ないソースの返戻
	if(!Src.GetReading().HasOuterText || !Src.IsParsed()) return { 0, Size };
	// 構文木範囲の取得
	const TSNode Root = Src.GetRoot();
	const uint32_t RootCount = ts_node_named_child_count(Root);
	// 地の文で終わる本体は末尾空白を覆う根でなく最後のトークンで閉鎖（`?>` 直後の空白も地の文，開始タグ無は全体が地の文）
	bool IsTextTail = true;
	uint32_t BodyEnd = Src.GetEnd(Root);
	if(RootCount) {
		// 最終名前付子からの後続断片の切離
		const TSNode Last = ts_node_named_child(Root, RootCount - 1);
		IsTextTail = Src.Is(Last, Core::Role::InlineText) && ts_node_is_null(Src.GetFirstNamedChild(Last, Core::Role::CodeOpeningTag));
		BodyEnd = Src.GetEnd(Last);
		// `?>` の後に `<?php` が戻らない範囲は地の文だが，`//` で始まるとパーサーが之をコメントと読む
		// 其の儘だと地の文が通常コメントの規則で消える為，終了タグの領域の後を地の文とする
		for(uint32_t Idx = RootCount - 1; !IsTextTail && Idx;) {
			// 終了タグを含む領域の候補
			const TSNode Child = ts_node_named_child(Root, --Idx);
			// コメント以外のノードに達したら地の文でない事の打切
			if(!Src.Is(Child, Core::Role::Comment) && !Src.Is(Child, Core::Role::InlineText)) break;
			if(
				!ts_node_is_null(Src.GetFirstNamedChild(Child, Core::Role::PhpEndTag)) &&
				ts_node_is_null(Src.GetFirstNamedChild(Child, Core::Role::CodeOpeningTag))
			) {
				IsTextTail = true;
				BodyEnd = Src.GetEnd(Child);
				break;
			}
		}
	}
	const uint32_t BodyStart = std::min(Src.GetStart(Root), Size), End = IsTextTail ? std::max(BodyStart, BodyEnd) : Size;
	// 閉タグの直後の改行１個を処理系が読み捨てる為，其れを超えるテキストが在る時だけ地の文とした範囲の返戻
	return { BodyStart, End + 1 == Size && (Src[End] == '\n' || Src[End] == '\r') ? Size : End };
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
 * 逐語要素を閉じる終了タグの位置の取得関数（HTML 仕様の `script` / `style` の本文のトークン化の状態を辿る）
 * `script` の本文は `<!--` でエスケープ状態に入り，其の中の `<script` で二重のエスケープ状態に入り，二重のエスケープの中の `</script` は要素を閉じない
 * 本文の長さ N に対し O(N)
 * @param Rules 入力の読取規則
 * @param Text 要素の本文から始まるテキスト
 * @param IsScript `script` の本文か（偽は `style` の本文で，エスケープ状態を持たない）
 * @return 要素を閉じる終了タグの開始の位置（無ければ `npos`）と，閉じが無い場合のテキストの終わりで二重のエスケープ状態か
 */
ParseAdapter::RawTextClose ParseAdapter::FindRawTextClose(
	const ReadingRules &Rules,
	const std::string_view Text,
	const bool IsScript
) {
	// 対象名の取得
	const std::string_view Name = IsScript ? Rules.RawTextEscapeElement : Rules.RawTextPlainElement;
	// 位置からタグ名が始まり，其の後に名前の区切（空白・`/`・`>`）が続くか
	const auto IsTagAt = [Text, Name, &Rules](const size_t At) -> bool {
		// テキストの終わりは後に続く終了タグの `<` で区切でない事を含めた一致の返戻
		return Text.size() - At > Name.size() && IsHtmlNameEqual(Text.substr(At, Name.size()), Name) &&
		Rules.RawTextNameTerminators.find(Text[At + Name.size()]) != std::string_view::npos;
	};
	enum class ScriptState : uint8_t { Data, DoubleEscaped, Escaped }; // `script` 本文を読む状態（初期の `Data` を先頭に保持）
	ScriptState State = ScriptState::Data;
	size_t Dashes = 0;
	for(size_t Pos = 0; Pos < Text.size(); ++Pos) {
		const unsigned char Char = Text[Pos];
		const bool IsClosingTag = Text.substr(Pos).starts_with(Rules.RawTextEndOpen) && IsTagAt(Pos + Rules.RawTextEndOpen.size());
		// 要素を閉じる終了タグの位置の返戻
		if(IsClosingTag && State != ScriptState::DoubleEscaped) return { .Pos = Pos };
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
	return { .IsDoubleEscaped = State == ScriptState::DoubleEscaped };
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
 * @return 開波括弧に対応する閉波括弧の番号（対応無は `UINT32_MAX`，親子表と同じ世代の間だけ有効）
 * @throws std::bad_alloc 対応表又は未閉の列のメモリーを確保出来ない場合
 * @throws std::length_error 対応表又は未閉の列の要素数上限を超える場合
 */
const std::vector<uint32_t> &ParseAdapter::MatchBraces(const ParsedTree &Src) {
	ParsedTree::NodeRelations &Relations = *Src.Syntax.Relations;
	// 同じ世代で収集済の対応の返戻
	if(Relations.BraceMatches) return *Relations.BraceMatches;
	const GrammarProfile &Profile = Src.GetProfile();
	const size_t Count = Relations.Parents.Records.size();
	std::vector<uint32_t> Matches(Count, UINT32_MAX), Open;
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(Node.IsMissing || !Src.GetChildrenAt(Idx).empty()) continue;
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
	if(Matches[First.Relation] != UINT32_MAX) return Matches[First.Relation] != Last.Relation;
	// 閉じを持たない開きと，内側の開きが対応を取った実在する最後の閉じの返戻
	return !First.IsMissing && Src.Is(First.Node, Core::Role::OpeningBraceToken) && !Last.IsMissing &&
	Src.Is(Last.Node, Core::Role::ClosingBraceToken);
}

/**
 * 本体の閉じを内部へ取り込んだノードの始まりの取得関数
 * 実在する波括弧の対応が構文の両端と食い違うノードは，エラーの回復が借りた閉じで終わり，其の境界を確定出来ない（整形仕様 5.4）
 * ノード数 N に対し O(N)
 * @param Src 解析結果
 * @return エラー領域の外で本体の閉じを内部へ取り込んだノードの始まり（原文順）
 * @throws std::bad_alloc 対応表・未閉の列又は結果のメモリーを確保出来ない場合
 * @throws std::length_error 対応表・未閉の列又は結果の要素数上限を超える場合
 */
std::vector<uint32_t> ParseAdapter::GetBorrowedCloserStarts(const ParsedTree &Src) {
	Src.RecordNodeRelations();
	const std::vector<uint32_t> &Matches = MatchBraces(Src);
	std::vector<uint32_t> Starts;
	std::vector<uint8_t> InError(Matches.size()); // エラー領域の内側か（エラー領域として既に保護される）
	for(uint32_t Idx = 0; Idx < Matches.size(); ++Idx) {
		const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
		InError[Idx] = Parent != UINT32_MAX && (InError[Parent] || Src.IsError(Src.GetNodeAt(Parent).Node));
		if(!InError[Idx] && HasBorrowedCloser(Src, Idx, Matches)) Starts.push_back(Src.GetNodeAt(Idx).GetStart());
	}
	// 閉じを借りたノードの始まりの返戻
	return Starts;
}

/**
 * CSS の１つのトークンの読飛関数
 * ブロックコメント・引用文字列・エスケープした文字は其の全体を，其の他は１バイトを読み飛ばす
 * 読み飛ばす長さ L に対し O(L)
 * @param Text 解析用の本文
 * @param Pos トークンの始まり（本文の長さ未満）
 * @return トークンの終わり（閉じの無いブロックコメントは本文の終わり，改行で終わる不正な文字列は其の改行の前）
 */
size_t ParseAdapter::SkipCssToken(const std::string_view Text, const size_t Pos) {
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
		// 引用文字列の終わりの返戻
		return std::min(Text.size(), End < Text.size() && Text[End] == Char ? End + 1 : End);
	}
	// エスケープした文字又は１バイトの終わりの返戻
	return std::min(Text.size(), Pos + (Char == '\\' ? 2 : 1));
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
 * 走査する長さ L に対し O(L)
 * @param Text 解析用の本文
 * @param Start 不正な構文の始まり
 * @param IsNested 本体の中の構文か（偽なら最上位の構文）
 * @return 不正な構文の終わり（終わりが無ければ本文の最後のトークンの後）
 * @throws std::bad_alloc ブロックの列のメモリーを確保出来ない場合
 * @throws std::length_error ブロックの列の要素数上限を超える場合
 */
size_t ParseAdapter::GetCssConstructEnd(const std::string_view Text, const size_t Start, const bool IsNested) {
	std::string Closers; // 構文の中で開いて居るブロックの閉じの文字の列
	size_t LastEnd = Start; // 構文の最後の空白でないトークンの終わり
	for(size_t Pos = Start, Next = Start; Pos < Text.size(); Pos = Next) {
		const char Char = Text[Pos];
		Next = SkipCssToken(Text, Pos);
		// 宣言の終わりの後又は本体の閉じの前の最後のトークンの後の返戻
		if(IsNested && Closers.empty() && (Char == '}' || Char == ';')) return Char == ';' ? Pos + 1 : LastEnd;
		// 始めた波括弧の対の後の返戻
		if(StepCssBlock(Char, Closers) == '}' && Closers.empty()) return Pos + 1;
		if(!IsCssWhitespace(Char)) LastEnd = Next;
	}
	// 本文の終わりで閉じない構文の最後のトークンの後の返戻
	return LastEnd;
}

/**
 * CSS の読みと食い違う不正な規則・宣言の読直関数
 * 素の CSS がコメントと認めない斜線（最上位と本体の並びの物）と最上位で余った閉波括弧は不正な規則・宣言の始まりで，CSS のトークンとして読んだ其の構文の終わり迄を１つのブロックコメントへ置き換えて読み直す（整形仕様 5.3，5.4）
 * 共有する文法も読めない補間（補間の開きで始まるエラー）は，其れを含む規則・宣言の始まりから同じ終わり迄を置き換える
 * 置き換えた範囲の始まりを保護する位置として保護工程へ渡し，解析用の本文から原文へ戻す復元データを残す
 * 本文長 B，ノード数 N，編集と再解析の費用 Q に対し O(B + N + Q)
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
	const std::string Mask = std::string(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) +
	std::string(Core::CommentRepository::GetCloserOf(CommentNotation::Block));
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
	std::vector<TextEdit> Edits;
	std::vector<std::string> Originals; // 置き換えた範囲の解析用の本文
	std::vector<std::pair<uint32_t, uint32_t>> Masked; // 置き換えた範囲の修復前の始まりと終わり
	std::string Closers; // CSS の読みで開いて居るブロックの閉じの文字の列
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
					const size_t After = SkipCssToken(Text, At);
					if(StepCssBlock(Text[At], Inner) == '}' && Inner.empty()) From = After;
					At = After;
				}
			}
			const size_t End = GetCssConstructEnd(Text, From, static_cast<bool>(Depth));
			Masked.emplace_back(Src.OffsetInInput(static_cast<uint32_t>(Start)), Src.OffsetInInput(static_cast<uint32_t>(End)));
			if(!IsSlash || Start < Pos) Offsets.push_back(Masked.back().first);
			Originals.emplace_back(Text.substr(Start, End - Start));
			TextEdit::Push(static_cast<uint32_t>(Start), static_cast<uint32_t>(End), Mask, Edits);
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
		Pos = SkipCssToken(Text, Pos);
	}
	// 置き換える構文の無い入力の返戻
	if(Edits.empty()) return;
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
		Added.push_back({ Edit.NewStart, Edit.NewEnd, std::move(Originals[Idx++]), false });
	}
	MergeLexemeRestorations(Src, Added);
	// 終了
	return;
}

/**
 * 宣言の未知の接頭部と列挙内容の保護境界の確定関数
 * 行を跨いで吸収した宣言と型名の実引数を解析用に分離し，未知の本文は原文で保護する
 * ノード数 N，対象の間隙長 B，編集と再解析の費用 Q に対し O(N + B + Q)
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
	std::vector<uint8_t> UncertainBodies;
	if(ts_node_has_error(Src.GetRoot())) {
		Matches = MatchBraces(Src);
		UncertainBodies.resize(Matches.size());
	}
	for(uint32_t Idx = 1; Idx < Src.Syntax.Relations->Parents.Records.size(); ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Src.Syntax.Relations->Parents.Records[Idx].Parent;
		const TSNode ParentNode = Src.GetNodeAt(Parent).Node;
		// 本体の閉じが内部へ取り込まれた範囲を，終端の補完で別の所属へ読み替えない
		if(!UncertainBodies.empty()) {
			UncertainBodies[Idx] = UncertainBodies[Parent] || HasBorrowedCloser(Src, Idx, Matches);
			if(UncertainBodies[Idx]) continue;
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
		const std::string_view Gap = Src.GetCodeText().substr(Name.End, Next.GetStart() - Name.End);
		if(Gap.find('\n') == std::string_view::npos) continue;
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
		const bool IsAccess = Src.GetRules().HasAccessSections && (
			Profile.IsSpelling(Text, Core::Word::PrivateAccess) || Profile.IsSpelling(Text, Core::Word::ProtectedAccess) ||
			Profile.IsSpelling(Text, Core::Word::PublicAccess)
		);
		// 組込型の語は名前に為らない為，エラーと読まれても宣言子の名前と読まれても後続の宣言の始まりとする
		if(!IsAccess && !GrammarProfile::IsBuiltinCastType(Text)) continue;
		Offsets.push_back(Src.OffsetInInput(Node.GetStart()));
		TextEdit::Push(Name.End, Name.End, ";", Edits);
	}
	TextEdit::Apply(Src, Edits);
	// 終了
	return;
}

/**
 * コメントの開きを演算子と読んだ位置の収集関数
 * コメントの開きはトークンの途中でもコメントを始め，利用者定義の演算子に含まれ得ない為，其の様に読んだ演算子はパーサーの読違として保護工程へ渡す（整形仕様 5.3，5.4）
 * 字句解析の規則で求めたコメント・文字列のリテラルの範囲と，木のコメント・文字列のリテラルの範囲を突き合わせ，対応しない範囲（何方か一方だけが其の範囲のコメント又は文字列と読む物）も，後続の兄弟へ及び得る範囲として同じく保護工程へ渡す
 * 木が１つのトークンと読む行毎のディレクティブ・正規表現のリテラルの中に収まる字句解析の範囲は，木が中を分けない為に突き合わせから除く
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
	// 木が１つのトークンと読む行毎のディレクティブ・正規表現のリテラルの範囲（先行順の走査の為原文順）
	std::vector<std::pair<uint32_t, uint32_t>> Tokens;
	// 木の１度の走査で，本文にコメントの開きを含む演算子を集め，木のコメント・文字列のリテラルとトークンの範囲を控える
	const auto Collect = [&Src, &Offsets, &Parsed, &Tokens](const TSNode Node) -> bool {
		if(Src.Is(Node, Core::Role::HardLineDirective) || Src.Is(Node, Core::Role::RegexLiteralNode)) {
			Tokens.emplace_back(Src.GetStart(Node), Src.GetEnd(Node));
		}
		if(Src.Is(Node, Core::Role::Comment)) Parsed.emplace_back(Src.GetStart(Node), Src.GetEnd(Node), true);
		else if(Src.Is(Node, Core::Role::OpaqueLiteral) && !Src.Is(Node, Core::Role::RegexLiteralNode)) {
			Parsed.emplace_back(Src.GetStart(Node), Src.GetEnd(Node), false);
		} else if(Src.Is(Node, Core::Role::UserDefinedOperator)) {
			const std::string_view Text = Src.GetView(Node);
			for(const CommentNotation Kind : { CommentNotation::Block, CommentNotation::SlashLine }) {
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
	// トークンの中に収まる字句解析の範囲の除外
	Compared.reserve(Lexed.size());
	for(size_t Next = 0; const Lexeme &Range : Lexed) {
		const auto &[Start, End, IsComment] = Range;
		while(Next < Tokens.size() && Tokens[Next].second <= Start) ++Next;
		if(Next < Tokens.size() && Tokens[Next].first <= Start && End <= Tokens[Next].second) continue;
		Compared.push_back(Range);
	}
	// 字句解析と木の何方か一方だけに在る範囲の，後続の兄弟へ及び得る範囲としての保護
	std::ranges::set_symmetric_difference(Compared, Parsed, std::back_inserter(Mismatched));
	for(const auto &[Start, End, IsComment] : Mismatched) {
		Offsets.push_back(Src.OffsetInInput(Start));
		Spans.push_back({ Src.OffsetInInput(Start), Src.OffsetInInput(End), false });
	}
	// 終了
	return;
}

/**
 * パーサーの読違の修復関数（整形仕様 4.4 の `Adapt` の後段，5.2）
 * コメントを紐付ける前にパーサーの読違を修復し，投影の前提を揃える
 * 有効な修復の総費用 R，直接の宣言収集の費用 D，JSX の境界処理の費用 J に対し O(R + D + J)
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
		// 見出へ吸った次の論理行の境界を，外側で保護する位置として控える
		if(const std::optional<uint32_t> End = GetMisreadDirectiveEnd(Src, Input.UnreadableOffsets)) {
			Input.IssueOffset = Src.OffsetInInput(*End);
		}
		// 準備時の位置は修復前に１度だけ消費する
		Src.DirectiveLines.clear();
	}
	if(Src.IsParsed() && Src.GetReading().CanMisreadCssLineComments) RepairMisreadCssRules(Src, Input.UnreadableOffsets);
	if(Src.IsParsed()) RepairDeclarationBoundaries(Src, Input.UnreadableOffsets);
	// パーサーが文脈で分けた演算子のトークンは，言語の最長一致では１つのトークンに為る入力の文法違反として保護する
	if(Src.IsParsed() && CollectSplitTokens(Src, Input.UnreadableOffsets)) Src.Issue = ParseIssue::InputSyntax;
	if(Src.IsParsed() && Src.GetReading().HasPreprocMacros) RepairDeclarationMacros(Src, Input.UnreadableOffsets);
	if(Src.IsParsed()) if(const FailureReason Reason = RepairBeforeProjection(Src); Reason.Val != FailureReason::None) {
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
		RepairValDecls(Src);
	}
	PassUnwrapped();
	// 修復を終えた世代の親子表は受理の判定が必ず収集する為，以後の木の走査もカーソルでなく同じ表で行う
	if(Src.IsParsed()) Src.RecordNodeRelations();
	if(Src.GetProfile().FindSymbolWithRole(Core::Role::UserDefinedOperator)) {
		CollectCommentOperators(Src, Input.UnreadableOffsets, Input.UnreadableSpans);
	}
	// 修復を完了した事の返戻
	return true;
}

/**
 * 終端を欠く条件コンパイルに対応する，後続の独立した `#endif` の終わりを返す関数
 * 間に在る終端を欠く条件コンパイルと，エラーと読んだ条件の開きのネストを数え，完結した条件コンパイルは其の子の終端で閉じる為に数えない
 * 後続のノード数 N に対し O(N)
 * @param Src 親子表を記録済の解析結果
 * @param Branch 終端を欠く条件コンパイル又はエラーと読んだ条件の開きの記録番号
 * @return 対応する `#endif` の終わり（無ければ無効値）
 */
std::optional<uint32_t> ParseAdapter::GetStrayEndifEnd(const ParsedTree &Src, const uint32_t Branch) {
	// ネストの深さと探索の開始位置
	const uint32_t From = Src.GetNodeAt(Branch).End;
	const size_t Count = Src.Syntax.Relations->Parents.Records.size();
	size_t Depth = 1;
	for(uint32_t Idx = Branch + 1; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		if(Node.GetStart() < From) continue;
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		if(
			Src.Is(Node.Node, Core::Role::PreprocBranch) && !Children.empty() && Children.back().IsMissing ||
			Src.IsError(Node.Node) && !Children.empty() && Src.Is(Children.front().Node, Core::Role::PreprocDirectiveOpen) &&
			std::ranges::find(Src.GetReading().CondDirectives, ReadDirectiveName(Src.GetView(Children.front().Node))) !=
			Src.GetReading().CondDirectives.end()
		) {
			++Depth;
			continue;
		}
		if(!Src.Is(Node.Node, Core::Role::PreprocCall)) continue;
		// 指示の名前の前の空白を除いた名前の照合
		std::string_view Text = Src.GetCodeText().substr(Node.GetStart(), Node.End - Node.GetStart());
		Text.remove_prefix(std::min(Text.size(), Text.find_first_not_of("# \t")));
		if(!Text.starts_with("endif") || Text.size() > 5 && IsIdentifierChar(static_cast<unsigned char>(Text[5]))) continue;
		// 対応する `#endif` の終わりの返戻
		if(!--Depth) return Node.End;
	}
	// 対応する `#endif` が無い場合の無効値の返戻
	return std::nullopt;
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
 * 保護本文の末尾の空白を除いた終わりの取得関数
 * 改行を含む末尾の空白は隣接する構文境界へ渡し，行継続の成否に関わる行末の水平空白と，独立した単位の間の水平空白は保護本文に残す
 * 範囲の長さ N に対し O(N)
 * @param Text 解析用のテキスト
 * @param Start 保護する範囲の始まり
 * @param End 保護する範囲の終わり（含まず）
 * @param IsUnitGap 独立した単位の間の間隙か（偽ならノードが取り込んだ後続のトークンとの間の水平空白も境界へ渡す）
 * @return 末尾の空白を除いた終わり（空白だけの範囲は始まり）
 */
uint32_t ParseAdapter::GetProtectedEnd(
	const std::string_view Text,
	const uint32_t Start,
	const uint32_t End,
	const bool IsUnitGap
) {
	// 最後の空白でない字の後
	const size_t Last = Text.substr(Start, End - Start).find_last_not_of(" \t\r\n");
	// 行末の水平空白は行継続の成否に関わる為，保護本文から切り出さない（ノードが取り込んだ後続のトークンとの間の空白は境界へ渡す）
	uint32_t Result = Last == std::string_view::npos ? Start : Start + static_cast<uint32_t>(Last + 1), Run = Result;
	while(Run < End && (Text[Run] == ' ' || Text[Run] == '\t')) ++Run;
	// 保護本文の終わりの返戻
	return IsUnitGap || Run == Text.size() || Text[Run] == '\n' || Text[Run] == '\r' ? Run : Result;
}

/**
 * 境界を確定出来ないエラーを外側の構文単位へ広げる関数
 * 親から最小の完全な単位を引き継ぎ，最上位では前後の独立した単位を残す
 * 構文のノード数 N，本文長 B，後続の行へ及ぶ読取不能な範囲の数 S に対し O(N log(S + 1) + S log(S + B + 1) + B)
 * @param Src 受理判定を済ませた解析結果
 * @param Input 保護するノードの格納先
 * @return 入力全体以外を保護出来た場合 `true`
 * @throws std::bad_alloc 保護範囲のメモリーを確保出来ない場合
 * @throws std::length_error ノードの表が上限を超える場合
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
	for(const uint32_t Offset : Input.UnreadableOffsets) UnreadableOwners.emplace(Offset, 0);
	for(const UnreadableSpan &Span : Input.UnreadableSpans) SpanEnds.emplace(Span.Start, Span.End);
	// 其の構文の範囲で境界を確定出来る読取不能な構文の範囲と，其の構文が保護の単位かのマーカー
	std::unordered_set<uint64_t> LocalExprs;
	for(const std::pair<uint32_t, uint32_t> &Expr : Input.LocalUnreadableExprs) {
		LocalExprs.insert(static_cast<uint64_t>(Expr.first) << 32 | Expr.second);
	}
	std::vector<uint8_t> LocalUnits(Count);
	const bool CanMisreadComments = Src.GetReading().CanMisreadCssLineComments;
	std::vector<uint8_t> LeftBroken(Count), RightBroken(Count), BrokenEdges(Count), Broken(Count), Unsettled(Count);
	std::vector<uint8_t> Borrowed(Count), Locked(Count), MissingTerminators(Count), FollowingBodies(Count), LocalErrors(Count);
	// 部分木の波括弧の原文の対の相手の最も前の始まりと最も後の終わり（対の無い波括弧は入力の全体に及ぶ）
	std::vector<uint32_t> Owners(Count), PartnerStarts(Count, UINT32_MAX), PartnerEnds(Count);
	for(uint32_t Idx = 0; Idx < Count; ++Idx) if(const uint32_t Match = BraceMatches[Idx]; Match != UINT32_MAX) {
		PartnerStarts[Idx] = Src.GetNodeAt(Match).GetStart();
		PartnerEnds[Idx] = Src.GetNodeAt(Match).End;
		PartnerStarts[Match] = Src.GetNodeAt(Idx).GetStart();
		PartnerEnds[Match] = Src.GetNodeAt(Idx).End;
	}
	// 山括弧のタグで内容を区切る並びの中で，タグの開きで始まり閉じを持たないエラーの開きは，次のタグの開きのエラー迄の後の兄弟の最後の閉じのトークンと対を成す（整形仕様 5.4）
	// 其の間の閉じのトークンは何れも本文の `>` と区別出来ず，手前の物を閉じとすると其の後の閉じ迄の本文を独立した単位と読む
	// 後に閉じの無い開きは，パーサーが開きの名前を読めなければ並びの終わり迄を対とし，名前を読めれば本文の `<` と区別出来ず其のエラーの領域だけを保護する
	// タグの開きの `<` の直後が ASCII の英字でない開始タグは，HTML の字句解析の規則では開始タグでなく本文の `<` で，パーサーだけがエラーの回復で開始タグと読んだ物（WHATWG HTML の tag open state）
	// 其の開始タグがエラーを含み，後に子を持ち閉タグを持たない要素は後続の子を取り込んだ物で，其の開始タグから最初の完全な子要素（エラーが無く閉タグで閉じる物）の前迄をエラーの領域とする（整形仕様 5.3，5.4）
	// 字句解析の規則でも開始タグに為る物は，エラーを含んでも実在する要素で，其の子を取り込んだ物と読まない
	std::vector<uint32_t> TagCloserEnds(Count); // タグの開き毎の其の開きの内側に在る範囲の終わり（対の閉じ又は誤読した開始タグの領域の終わり，無ければ０）
	std::vector<uint8_t> MisreadOpens(Count); // 閉じない開始タグに誤読した要素
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		if(!IsAt(Src.GetNodeAt(Idx), Core::Role::MarkupContainer)) continue;
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		if(
			Children.size() > 1 && Children.front().HasError && IsAt(Children.front(), Core::Role::MarkupOpen) &&
			!IsAt(Children.back(), Core::Role::MarkupClose) && (
				Children.front().GetStart() + 1 >= Src.GetCodeText().size() ||
				!std::isalpha(static_cast<unsigned char>(Src.GetCodeText()[Children.front().GetStart() + 1]))
			)
		) {
			MisreadOpens[Idx] = 1;
			TagCloserEnds[Children.front().Relation] = Src.GetNodeAt(Idx).End;
			for(const ParsedChild &Child : Children.subspan(1)) {
				const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Child.Relation);
				if(
					!Child.HasError && IsAt(Child, Core::Role::MarkupContainer) && !Parts.empty() && IsAt(Parts.back(), Core::Role::MarkupClose)
				) {
					TagCloserEnds[Children.front().Relation] = Child.GetStart();
					break;
				}
			}
		}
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
					if(!CloserEnd && Parts.size() > 1 && Src.IsError(Parts[1].Node)) CloserStart = CloserEnd = Src.GetNodeAt(Idx).End;
					if(CloserEnd) {
						TagCloserEnds[Parts.front().Relation] = CloserEnd;
						PartnerStarts[Parts.front().Relation] = CloserStart;
						PartnerEnds[Parts.front().Relation] = CloserEnd;
					}
				}
				CloserStart = CloserEnd = 0;
			}
		}
	}
	for(size_t Idx = Count; --Idx;) {
		const ParsedChild &Brace = Src.GetNodeAt(Idx);
		// 対の無い波括弧のトークンと，パーサーがトークンを読まずにエラーとした波括弧（文法の定義で其の綴りのトークンが持つ囲みの役割で決める）
		if(
			PartnerStarts[Idx] == UINT32_MAX && !Brace.IsMissing && Src.GetChildrenAt(Idx).empty() && (
				IsAt(Brace, Core::Role::OpeningBraceToken) || IsAt(Brace, Core::Role::ClosingBraceToken) || Src.IsError(Brace.Node) && (
					Src.IsTokenSpelling(Brace.Node, Core::Role::OpeningBraceToken) || Src.IsTokenSpelling(Brace.Node, Core::Role::ClosingBraceToken)
				)
			)
		) {
			PartnerStarts[Idx] = 0;
			PartnerEnds[Idx] = UINT32_MAX;
		}
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		PartnerStarts[Parent] = std::min(PartnerStarts[Parent], PartnerStarts[Idx]);
		PartnerEnds[Parent] = std::max(PartnerEnds[Parent], PartnerEnds[Idx]);
	}
	// 祖先から引き継ぐ境界の固定，後続の本体と，其のエラー自身の範囲で保護出来るエラーの判定（他の領域のエラーに依らないローカルの事実，整形仕様 5.4）
	std::vector<TSNode> Ancestors; // 判定するノードの祖先の経路
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		while(!Ancestors.empty() && (Parent == UINT32_MAX || Ancestors.back().id != Src.GetNodeAt(Parent).Node.id)) {
			Ancestors.pop_back();
		}
		Borrowed[Idx] = HasBorrowedCloser(Src, Idx, BraceMatches);
		Locked[Idx] = Borrowed[Idx];
		if(Parent != UINT32_MAX) {
			const ParsedChild &ParentRecord = Src.GetNodeAt(Parent);
			Locked[Idx] |= Locked[Parent] || Src.IsError(ParentRecord.Node) || IsAt(ParentRecord, Core::Role::IndentedBody) ||
			Src.GetReading().HasKeywordClosedBlocks && IsAt(ParentRecord, Core::Role::KeywordBlock);
		}
		// 回復で落ちたトークンを含む所有者の内側では，見掛の文境界を採用しない
		if(Src.GetReading().CanDropTokensOnRecovery) {
			uint32_t End = Node.GetStart();
			for(const ParsedChild &Child : Children) {
				const uint32_t Start = Child.GetStart();
				if(End < Start) {
					Locked[Idx] |= Src.GetCodeText().substr(End, Start - End).find_first_not_of(" \t\r\n;") != std::string_view::npos;
				}
				End = Child.End;
			}
		}
		bool IsFollowingBody = false;
		for(const ParsedChild &Child : Children | std::views::reverse) {
			FollowingBodies[Child.Relation] = IsFollowingBody;
			if(!IsAt(Child, Core::Role::Comment)) IsFollowingBody = IsAt(Child, Core::Role::StmtHost);
		}
		// 其のエラー自身の範囲だけで保護出来るエラー（波括弧の対を跨ぐエラーは，其の範囲で対を閉じれない）と，実在する宣言の区切で範囲を限定出来る初期値の欠落
		// 其の様なエラーの内側は，自身の境界を確定出来ないエラーを除き，最外のエラーの領域が保護する
		// 根のエラーは最上位の並びを失った物で，前後の確定出来る最上位の構文単位の間を保護する為に除く（整形仕様 5.4 の表の３行目）
		LocalErrors[Idx] = Parent != UINT32_MAX && (
			LocalErrors[Parent] && (Idx >= Input.WideErrors.size() || !Input.WideErrors[Idx]) || !Locked[Idx] && (
				!Node.IsMissing && Src.IsError(Node.Node) && (Idx >= Input.WideErrors.size() || !Input.WideErrors[Idx]) &&
				(PartnerStarts[Idx] == UINT32_MAX || PartnerStarts[Idx] >= Node.GetStart() && PartnerEnds[Idx] <= Node.End) ||
				Node.IsMissing && SyntaxParser::IsLocalMissingValue(Src, Node.Node, Ancestors)
			)
		);
		Ancestors.push_back(Node.Node);
	}
	for(size_t Idx = Count; Idx;) {
		--Idx;
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		const bool IsBroken = Borrowed[Idx] || Node.IsMissing || Src.IsError(Node.Node) ||
		Src.HasEmptyBlock() && IsAt(Node, Core::Role::IndentedBody) && Node.GetStart() == Node.End;
		// パーサーが補った終端の `;` の前の兄弟は，其の `;` で閉じる文・宣言の途中で終わり，右端を確定出来ない
		for(size_t Child = 1, Prev = SIZE_MAX; Child < Children.size(); ++Child) {
			if(!IsAt(Children[Child - 1], Core::Role::Comment)) Prev = Child - 1;
			if(Children[Child].IsMissing && IsAt(Children[Child], Core::Role::StmtTerminatorToken) && Prev != SIZE_MAX) {
				const uint32_t Relation = Children[Prev].Relation;
				Broken[Relation] = Unsettled[Relation] = RightBroken[Relation] = BrokenEdges[Relation] = 1;
			}
		}
		// 其の領域だけで保護出来るエラーは，含む構文の境界を変えない
		const bool IsUnreadable = UnreadableOwners.contains(Src.OffsetInInput(Node.GetStart()));
		Broken[Idx] = IsBroken || IsUnreadable;
		Unsettled[Idx] = IsBroken && !LocalErrors[Idx] || IsUnreadable;
		for(const ParsedChild &Child : Children) {
			Broken[Idx] |= Broken[Child.Relation];
			Unsettled[Idx] |= Unsettled[Child.Relation];
		}
		// 終端の欠落の直後の本体と，最初の枝が本体で始まる条件コンパイル（左端の境界も確定出来ない）は，直前の文との境界を確定出来ない
		for(size_t Child = 0, Prev = SIZE_MAX; Child < Children.size(); ++Child) {
			if(IsAt(Children[Child], Core::Role::Comment)) continue;
			if(Prev != SIZE_MAX && RightBroken[Children[Prev].Relation]) {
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
					Broken[Relation] = Unsettled[Relation] = 1;
					if(Lead != Relation) LeftBroken[Relation] = BrokenEdges[Relation] = 1;
				}
			}
			Prev = Child;
		}
		// 端の子の同じ側の端だけが其のノードの境界を成す（内側の欠落は実在する両端の間に閉じる）
		LeftBroken[Idx] = IsBroken || !Children.empty() && LeftBroken[Children.front().Relation];
		// 本体も確定出来ないエラー（受理検査のマーカー）を持つ最上位でない構文は，右端を確定出来ない（最上位の物は後の兄弟迄を単位とする）
		RightBroken[Idx] = IsBroken || !Children.empty() && RightBroken[Children.back().Relation] ||
		Relations.Parents.Records[Idx].Parent && std::ranges::any_of(
			Children,
			[&Input](const ParsedChild &Child) -> bool {
				// 終わりを確定出来ないマーカーのエラーの子かの返戻
				return Child.Relation < Input.WideErrors.size() && Input.WideErrors[Child.Relation] & 2;
			}
		);
		BrokenEdges[Idx] = LeftBroken[Idx] || RightBroken[Idx];
		MissingTerminators[Idx] = Node.IsMissing && IsAt(Node, Core::Role::StmtTerminatorToken) ||
		!Children.empty() && MissingTerminators[Children.back().Relation];
	}
	// 終端を欠く条件コンパイルは，対応する `#endif` を含む構文迄右端を確定出来ない（整形仕様 5.4）
	if(Src.GetReading().HasPreprocMacros) for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		if(!IsAt(Src.GetNodeAt(Idx), Core::Role::PreprocBranch) || Children.empty() || !Children.back().IsMissing) continue;
		const std::optional<uint32_t> TerminatorEnd = GetStrayEndifEnd(Src, Idx);
		if(!TerminatorEnd) continue;
		for(uint32_t Ancestor = Relations.Parents.Records[Idx].Parent; Ancestor != UINT32_MAX;) {
			if(Src.GetNodeAt(Ancestor).End >= *TerminatorEnd) break;
			Broken[Ancestor] = Unsettled[Ancestor] = RightBroken[Ancestor] = BrokenEdges[Ancestor] = 1;
			Ancestor = Relations.Parents.Records[Ancestor].Parent;
		}
	}
	// 本体の中で始まりの境界を確定出来るエラーの，本体の終わり迄の後の兄弟を含む保護単位の終わり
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
	// 其の開きで始まる最小の名前付の節（前順で最後の物）と，其の節が単位に為った時の其の節（無ければ０）
	// 開きより前に始まる節は，開きの前を其の節の読みで読んだ範囲を含み，範囲が其の節の始まりを定めない為に含めない
	uint32_t OpenTailHead = 0, SpanHead = 0;
	if(OpenTailReach) for(uint32_t Idx = 1; Idx < Count; ++Idx) {
		if(Src.GetNodeAt(Idx).IsNamed && Src.OffsetInInput(Src.GetNodeAt(Idx).GetStart()) == OpenTail) OpenTailHead = Idx;
	}
	// 祖先の最小単位を各ノードへ１度だけ伝播
	for(uint32_t Idx = 1; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		const ParsedChild &ParentRecord = Src.GetNodeAt(Parent);
		const std::span<const ParsedChild> Children = Src.GetChildrenAt(Idx);
		Owners[Idx] = Owners[Parent];
		// 原文の終わり迄及ぶ範囲の開きより後で其の範囲の中に始まる節は，処理系がコメント・本文と読む字をパーサーが読んだ構文で，其の開きで始まる節の単位に属する（整形仕様 5.4，9.1）
		if(SpanHead && Src.OffsetInInput(Node.GetStart()) > OpenTail && Src.OffsetInInput(Node.GetStart()) < OpenTailReach) {
			Owners[Idx] = SpanHead;
			continue;
		}
		// 両端がトークンの対を成す波括弧の文・宣言・メンバーの並びの本体（関数・制御の本体のブロックを含む）と，単一のルート値の文法の値は，内側のエラーに依らず境界を確定出来る
		// 文・宣言を持つ文法の式の波括弧（オブジェクトのリテラル等）は，其の式を含む文・宣言を単位とする
		const bool IsBraceUnit = Children.size() > 1 && BraceMatches[Children.front().Relation] == Children.back().Relation &&
		(IsAt(Node, Core::Role::DeclSeq) || IsAt(Node, Core::Role::Block) || Src.GetReading().HasSingleRootVal);
		// 宣言の並び又は最上位でコメントと誤読し，不正な宣言・規則の全体としてトークンの範囲を確定したコードと，後続の行へ及ぶ読取不能なコメントの判定
		// 後続の行へ及ぶコメントは，両端の波括弧で境界を確定出来るメンバーの並びの中でも其のコメントを単位とする（整形仕様 5.4）
		const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Parent);
		const bool IsInBracePair = Siblings.size() > 1 && BraceMatches[Siblings.front().Relation] == Siblings.back().Relation;
		const bool IsMisreadComment = (CanMisreadComments || !SpanEnds.empty()) && IsAt(Node, Core::Role::Comment) && (
			(!Parent || IsAt(ParentRecord, Core::Role::Block)) && CanMisreadComments &&
			UnreadableOwners.contains(Src.OffsetInInput(Node.GetStart())) ||
			(!Parent || IsAt(ParentRecord, Core::Role::Block) || IsInBracePair) && SpanEnds.contains(Src.OffsetInInput(Node.GetStart()))
		);
		// 閉じない本文の開きから原文の終わり迄の読取不能な範囲は，処理系が其の開きから後を全て１つのトークンと読み，範囲が単位の始まりと終わりを定める為，其の開きで始まる最小の名前付の節は，節の種類と破損に依らず其の単位とする（整形仕様 5.4，9.1）
		const bool IsOpenTailStart = Idx == OpenTailHead;
		LocalUnits[Idx] = !LocalExprs.empty() &&
		LocalExprs.contains(static_cast<uint64_t>(Src.OffsetInInput(Node.GetStart())) << 32 | Src.OffsetInInput(Node.End));
		// 破損の無い名前付のノードと閉じない本文の開きで始まる最小の名前付の節は，最上位・列挙の並び又は境界を確定出来る親の下で其のノードだけを保護の単位とする
		// 境界を確定出来る外側の単位の無い誤読した開始タグの要素は，取り込んだ子を最上位の並びへ開く為に単位としない
		if(
			Node.IsNamed && (
				IsOpenTailStart || !Src.IsError(Node.Node) && !BrokenEdges[Idx] &&
				(!IsAt(Node, Core::Role::Comment) || IsAt(Node, Core::Role::UnsupportedComment) || IsMisreadComment)
			) && (!MisreadOpens[Idx] || Owners[Parent]) && !Node.IsMissing && (
				!Parent || IsAt(Node, Core::Role::EnumeratorSeq) || !Locked[Idx] && (
					IsBraceUnit || LocalUnits[Idx] || IsAt(ParentRecord, Core::Role::DeclSeq) || IsAt(ParentRecord, Core::Role::StmtHost) ||
					!Node.HasError && (IsAt(Node, Core::Role::NumLiteral) || IsAt(Node, Core::Role::QuotedStr)) ||
					IsAt(ParentRecord, Core::Role::PreprocBranch) && !Src.IsHeaderField(ParentRecord.Node, Node.Node) ||
					IsAt(ParentRecord, Core::Role::MarkupContainer) &&
					(IsAt(Node, Core::Role::MarkupContainer) || IsAt(Node, Core::Role::MarkupText))
				)
			)
		) {
			Owners[Idx] = Idx;
			// 閉じない本文の開きで始まる節の単位の記録
			if(IsOpenTailStart) SpanHead = Idx;
		} else if(Src.IsError(Node.Node) && !Node.IsMissing && Idx < Input.WideErrors.size() && Input.WideErrors[Idx] == 4) {
			// エラーを閉じる対を成す波括弧の本体は，エラーの親か，親が其の本体の唯一の名前付の子の文の並びの時は其の本体
			const uint32_t Outer = Relations.Parents.Records[Parent].Parent;
			const bool IsInBodySeq =
			!IsAt(ParentRecord, Core::Role::Block) && IsAt(ParentRecord, Core::Role::StmtHost) && Outer != UINT32_MAX &&
			IsAt(Src.GetNodeAt(Outer), Core::Role::Block) && std::ranges::count_if(
				Src.GetChildrenAt(Outer),
				[](const ParsedChild &Child) -> bool {
					// 名前付の子かの返戻
					return Child.IsNamed;
				}
			) == 1;
			const uint32_t Body = IsInBodySeq ? Outer : Parent;
			if(
				Owners[Body] != Body || !IsAt(Src.GetNodeAt(Body), Core::Role::Block) ||
				PartnerStarts[Idx] != UINT32_MAX && (PartnerStarts[Idx] < Node.GetStart() || PartnerEnds[Idx] > Src.GetNodeAt(Body).End)
			) continue;
			// 本体の文の並びの中のエラーの，前のコメント・文の終端でない兄弟と，本体の閉じの前の最後の兄弟
			const std::span<const ParsedChild> Siblings = Src.GetChildrenAt(Parent);
			size_t Position = 0;
			while(Siblings[Position].Relation != Idx) ++Position;
			size_t Before = Position;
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
			Prev->IsNamed && !Prev->IsMissing && !Broken[Prev->Relation] && !RightBroken[Prev->Relation] :
			IsInBodySeq;
			// 始まりの境界を確定出来るエラーは，其のエラーから本体の閉じの前迄を保護の単位とし，前の完結した文を単位の外に残す（整形仕様 5.4 の最小の単位）
			if(IsPrevSettled) {
				Owners[Idx] = Idx;
				const ParsedChild &Last =
				!IsInBodySeq && Siblings.size() > 1 && !Siblings.back().IsNamed ? Siblings[Siblings.size() - 2] : Siblings.back();
				if(Last.Relation != Idx) BodyTailEnds[Idx] = Last.End;
			}
		}
	}
	// 最外のエラーと，パーサーが欠落と報告しない空の本体の所有者の選択
	std::unordered_map<uint32_t, uint32_t> UnitEnds(BodyTailEnds); // 後続の兄弟を含む保護単位の終わり
	std::vector<std::pair<uint32_t, uint32_t>> LocalRanges; // 投影が保護する最外のローカルのエラーの原文順の範囲
	std::vector<TSNode> Path;
	uint32_t LocationOwner = 0;
	bool HasIssueError = false;
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Node = Src.GetNodeAt(Idx);
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		while(!Path.empty() && (Parent == UINT32_MAX || Path.back().id != Src.GetNodeAt(Parent).Node.id)) Path.pop_back();
		// 問題の位置を含むノード（幅０のノードは其の位置に在る物だけ）
		const bool HasIssue = Src.IssueOffset && Node.GetStart() <= *Src.IssueOffset &&
		(*Src.IssueOffset < Node.End || Node.GetStart() == Node.End && Node.GetStart() == *Src.IssueOffset);
		if(HasIssue) LocationOwner = Owners[Idx];
		// 同じ位置で始まる祖先と子孫の内，其の範囲で境界を確定出来る構文を単位とした後は，其の内側で単位を替えない
		if(
			const std::unordered_map<uint32_t, uint32_t>::iterator Found = UnreadableOwners.find(Src.OffsetInInput(Node.GetStart()));
			Found != UnreadableOwners.end() && !LocalUnits[Found->second]
		) Found->second = Owners[Idx];
		if(
			const bool IsEmptyBody = Src.HasEmptyBlock() && IsAt(Node, Core::Role::IndentedBody) && Node.GetStart() == Node.End;
			IsEmptyBody || SyntaxParser::IsBrokenNode(Src, Node.Node, Path)
		) {
			HasIssueError = HasIssueError || HasIssue;
			// 其の領域だけで保護出来るエラーは，広げた保護単位を持たず，投影が其のエラーの領域だけを保護する
			if(LocalErrors[Idx]) {
				if(Parent == UINT32_MAX || !LocalErrors[Parent]) LocalRanges.emplace_back(Node.GetStart(), Node.End);
				Path.push_back(Node.Node);
				continue;
			}
			uint32_t Owner = Owners[Idx];
			if(MissingTerminators[Owner] && FollowingBodies[Owner]) {
				if(const uint32_t Outer = Relations.Parents.Records[Owner].Parent; Outer != UINT32_MAX) Owner = Owners[Outer];
			}
			// 本体と同じ記号で始まる後の兄弟を本体と読める最上位の関数と，見出の中で開いた条件コンパイルの枝で本体を選ぶ最上位の関数（受理検査のマーカー）は，終わりを其の兄弟又は対応する `#endif` の終わり迄広げた単位とし，前後の確定出来る最上位の構文単位の間を保護する（整形仕様 5.4）
			if(Idx < Input.WideErrors.size() && Input.WideErrors[Idx] & 2 && Owner && !Relations.Parents.Records[Owner].Parent) {
				const std::span<const ParsedChild> Parts = Src.GetChildrenAt(Idx);
				if(!Parts.empty() && IsAt(Parts.front(), Core::Role::PreprocDirectiveOpen)) {
					if(const std::optional<uint32_t> TerminatorEnd = GetStrayEndifEnd(Src, Idx)) {
						UnitEnds[Owner] = std::max(UnitEnds[Owner], *TerminatorEnd);
					}
				} else if(Owner == Relations.Parents.Records[Idx].Parent) {
					if(const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Owner)) {
						UnitEnds[Owner] = std::max(UnitEnds[Owner], Next->End);
					}
				}
			}
			Initial.push_back(Owner);
		}
		Path.push_back(Node.Node);
	}
	if(Src.IssueOffset && !HasIssueError) {
		if(
			LocationOwner && Src.GetReading().HasPreprocMacros && Input.UnreadableOffsets.empty() &&
			!Relations.Parents.Records[LocationOwner].Parent
		) LocationOwner = 0;
		Initial.push_back(LocationOwner);
	}
	for(const uint32_t Offset : Input.UnreadableOffsets) {
		uint32_t Owner = UnreadableOwners.at(Offset);
		// 読取不能な文と後続の本体の境界を証明出来なければ，同じ外側の単位へ広げる
		if(FollowingBodies[Owner]) if(const uint32_t Parent = Relations.Parents.Records[Owner].Parent; Parent != UINT32_MAX) {
			Owner = Owners[Parent];
		}
		// 終わりを確定出来ないマーカーの子を持つ最上位の単位（予約語を名前と読んだ定義）は，後の兄弟の終わり迄を単位とする
		if(
			Owner && !Relations.Parents.Records[Owner].Parent && std::ranges::any_of(
				Src.GetChildrenAt(Owner),
				[&Input](const ParsedChild &Child) -> bool {
					// 終わりを確定出来ないマーカーの子かの返戻
					return Child.Relation < Input.WideErrors.size() && Input.WideErrors[Child.Relation] & 2;
				}
			)
		) if(const ParsedChild *const Next = SyntaxParser::GetNextCodeSibling(Src, Owner)) {
			UnitEnds[Owner] = std::max(UnitEnds[Owner], Next->End);
		}
		uint32_t SpanEnd = 0; // 保護単位の終わりを越えて後続へ及ぶ範囲の終わり（無ければ０）
		if(const std::unordered_map<uint32_t, uint32_t>::const_iterator Span = SpanEnds.find(Offset); Span != SpanEnds.end()) {
			uint32_t End = static_cast<uint32_t>(Src.GetCodeText().size());
			while(SpanEnd < End) {
				const uint32_t Middle = SpanEnd + (End - SpanEnd >> 1);
				if(Src.OffsetInInput(Middle) < Span->second) SpanEnd = Middle + 1;
				else End = Middle;
			}
		}
		// 保護単位の後へ続く範囲は，其の終わり迄に始まる後続の兄弟を同じ単位へ含め，親の終わりを越える範囲は親を含む外側の単位から始める
		if(SpanEnd) {
			for(uint32_t Parent = Relations.Parents.Records[Owner].Parent; Owner && Parent && Src.GetNodeAt(Parent).End < SpanEnd;) {
				Owner = Owners[Parent];
				Parent = Relations.Parents.Records[Owner].Parent;
			}
			if(Owner && SpanEnd > Src.GetNodeAt(Owner).End) UnitEnds[Owner] = std::max(UnitEnds[Owner], SpanEnd);
		}
		Initial.push_back(Owner);
	}
	// インデントで本体を区切る文法も，其の範囲で境界を確定出来る読取不能な構文だけなら，最上位の単位の間へ広げない（整形仕様 5.1.1 の最小のノード）
	const bool IsOnlyLocalUnits = LocalRanges.empty() && !Initial.empty() && std::ranges::all_of(
		Initial,
		[&LocalUnits](const uint32_t Owner) -> bool {
			// 其の範囲で境界を確定出来る構文の単位かの返戻
			return LocalUnits[Owner];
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
	if(Initial.empty() && LocalRanges.empty() || HasOpenTreeTail || Src.GetReading().HasIndentBlocks && !IsOnlyLocalUnits) {
		Initial.push_back(0);
	}
	// 根を保護する時は後続の兄弟を含む単位を表せない為の，其の単位の外側の所有者への拡大
	if(!UnitEnds.empty() && std::ranges::find(Initial, 0U) != Initial.end()) {
		for(uint32_t &Owner : Initial) if(UnitEnds.contains(Owner)) Owner = Owners[Relations.Parents.Records[Owner].Parent];
		UnitEnds.clear();
	}
	// 根の破損と，内部の境界を確定した保護単位の独立した選択
	std::vector<uint8_t> Selected(Count);
	for(const uint32_t Owner : Initial) Selected[Owner] = 1;
	const bool CanKeepRootOwners = Src.GetRules().IsWhitespaceSemantic;
	Input.ProtectedErrors.clear();
	std::vector<uint32_t> ErrorEnds; // 保護するノード毎の後続の兄弟を含む終わり（含まなければ０）
	uint32_t UnitEnd = 0; // 後続の兄弟を含む直前の保護単位の終わり
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const uint32_t Parent = Relations.Parents.Records[Idx].Parent;
		// 前の保護単位が含む後続の兄弟と其の子孫の，其の単位の本文への所属
		if(Parent != UINT32_MAX && ((Parent || !CanKeepRootOwners) && Selected[Parent] || Src.GetNodeAt(Idx).GetStart() < UnitEnd)) {
			Selected[Idx] = 1;
			// 含めた後続の兄弟の本文の全体を，其の単位の本文の終わり迄に収める
			if(!ErrorEnds.empty() && ErrorEnds.back() && Src.GetNodeAt(Idx).End > ErrorEnds.back()) {
				ErrorEnds.back() = Src.GetNodeAt(Idx).End;
				UnitEnd = std::max(UnitEnd, ErrorEnds.back());
			}
		} else if(Selected[Idx]) {
			Input.ProtectedErrors.push_back(Src.GetNodeAt(Idx).Node);
			if(Idx && (!Selected[0] || CanKeepRootOwners)) Relations.Children[Relations.Parents.Records[Idx].Slot].IsProtectedError = true;
			const std::unordered_map<uint32_t, uint32_t>::const_iterator Found = UnitEnds.find(Idx);
			ErrorEnds.push_back(Found == UnitEnds.end() ? 0 : Found->second);
			UnitEnd = std::max(UnitEnd, ErrorEnds.back());
		}
	}
	// 最上位のエラー（インデントでブロックを成す文法），誤読した開始タグの要素と，見出が実在するエラーを含む条件コンパイルだけを開き，式・関数・本体の内部は其の所有者に残す
	// 条件コンパイルの本体の宣言は翻訳単位の最上位の宣言で，分岐の境界はディレクティブの論理行で確定する（整形仕様 5.2）
	std::vector<uint32_t> Pending;
	std::vector<uint8_t> Opened(Count); // 子を並びへ開いたノード
	for(const ParsedChild &Child : Src.GetChildrenAt(0) | std::views::reverse) Pending.push_back(Child.Relation);
	// 最上位の並び全体を覆う根の直下のエラー（コメントの他に兄弟を持たない物）は，根自身のエラーと同じく最上位の並びを失った物として開く（整形仕様 5.4）
	// 最上位の並びの後続を子に取り込んだ誤読した開始タグの要素も開き，其の子を親の階層の兄弟とする（整形仕様 5.3）
	uint32_t WholeError = UINT32_MAX;
	for(const ParsedChild &Child : Src.GetChildrenAt(0)) {
		if(!Child.IsNamed || IsAt(Child, Core::Role::Comment)) continue;
		WholeError = WholeError == UINT32_MAX && Src.IsError(Child.Node) ? Child.Relation : UINT32_MAX - 1;
	}
	while(!Pending.empty()) {
		const uint32_t Relation = Pending.back();
		Pending.pop_back();
		const TSNode Node = Src.GetNodeAt(Relation).Node;
		Opened[Relation] =
		(Src.GetReading().HasIndentBlocks || Relation == WholeError) && Src.IsError(Node) || MisreadOpens[Relation] ||
		Src.GetReading().HasPreprocMacros && Broken[Relation] && !LeftBroken[Relation] && Src.Is(Node, Core::Role::PreprocBranch);
		Input.ProtectionSequence.push_back(Relation);
		Input.ProtectionShells.push_back(Opened[Relation]);
		if(!Opened[Relation]) continue;
		for(const ParsedChild &Child : Src.GetChildrenAt(Relation) | std::views::reverse) Pending.push_back(Child.Relation);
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
	// 部分木のエラーが，自身の境界を確定出来る構文（同じ親の子で対を成す括弧の間，終端記号の子で終わる文）の外に在るか
	const auto HasUnboundedError = [&Src, &IsAt](const uint32_t Root) -> bool {
		std::vector<uint32_t> Stack { Root };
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
				if(!Depth && Parts[Part].HasError) Stack.push_back(Parts[Part].Relation);
			}
		}
		// エラーが無いか，全て境界を確定出来る構文の内側に閉じる事の返戻
		return false;
	};
	uint32_t Scanned = 0, LineStart = 0, LastNamedEnd = 0;
	bool IsLineStart = true, HasIndent = false, HasUncertainPrefix = false, HasErrorPrefix = false, HasOpenErrorEnd = false;
	uint32_t UncertainEnd = 0, EnclosedEnd = 0, BraceScanned = 0;
	// コメントと誤読したコードと記法に無いコメント等の読取不能と確定したコメントを，通常コメントの隙間へ除外しない為の範囲の選択
	std::vector<ParsedTree::CommentSpan> ReadableComments;
	const bool HasUnreadable = !UnreadableOwners.empty();
	if(HasUnreadable) for(const ParsedTree::CommentSpan &Span : Src.GetCommentSpans()) {
		if(!UnreadableOwners.contains(Src.OffsetInInput(Span.Start))) ReadableComments.push_back(Span);
	}
	const std::vector<ParsedTree::CommentSpan> &Comments = HasUnreadable ? ReadableComments : Src.GetCommentSpans();
	size_t Comment = 0;
	// 並びの中の位置と，原文順で最初の対の無い開波括弧の位置（其れより前で開いた対は，其の開きの有無で変わらない確定した対）
	std::vector<uint8_t> InSequence(Count);
	for(const uint32_t Relation : Input.ProtectionSequence) InSequence[Relation] = 1;
	uint32_t FirstUnmatched = UINT32_MAX;
	for(uint32_t Idx = 0; Idx < Count; ++Idx) {
		const ParsedChild &Brace = Src.GetNodeAt(Idx);
		if(
			!Brace.IsMissing && Src.GetChildrenAt(Idx).empty() && IsAt(Brace, Core::Role::OpeningBraceToken) &&
			BraceMatches[Idx] == UINT32_MAX
		) FirstUnmatched = std::min(FirstUnmatched, Brace.GetStart());
	}
	for(const uint32_t Relation : Input.ProtectionSequence) {
		const ParsedChild &Child = Src.GetNodeAt(Relation);
		const uint32_t Parent = Relations.Parents.Records[Relation].Parent;
		// 前に開いた波括弧のトークンの原文順の対の終わり（対応する閉じが無ければ入力の終わり）
		// 対の無い開きより後で開いた対は，其の開きの閉じを取った物かも知れず確定しない
		// 原文の対の無い開きでも，パーサーが実在する閉じで閉じた構文（閉じを借りた構文）は其の構文の終わり迄とし，後続の構文の読みは其の構文の保護に委ねる
		for(; BraceScanned < Count && Src.GetNodeAt(BraceScanned).GetStart() < Child.GetStart(); ++BraceScanned) {
			const ParsedChild &Brace = Src.GetNodeAt(BraceScanned);
			// 閉じを持たないエラーのタグの開き・誤読した開始タグの後は，其の開きの内側に在る範囲の終わり迄が其の内側に在る
			EnclosedEnd = std::max(EnclosedEnd, TagCloserEnds[BraceScanned]);
			if(Brace.IsMissing || !Src.GetChildrenAt(BraceScanned).empty() || !IsAt(Brace, Core::Role::OpeningBraceToken)) continue;
			const uint32_t Owner = Relations.Parents.Records[BraceScanned].Parent;
			const bool IsBorrowed = Owner != UINT32_MAX && Src.GetChildrenAt(Owner).front().Relation == BraceScanned && Borrowed[Owner];
			// 並びの外で開いた確定した対（其の対を閉じた構文の保護に委ねる）を除く
			if(!InSequence[BraceScanned] && BraceMatches[BraceScanned] != UINT32_MAX && Brace.GetStart() < FirstUnmatched) continue;
			const bool IsBorrowedBody = BraceMatches[BraceScanned] == UINT32_MAX && IsBorrowed;
			EnclosedEnd = std::max(
				EnclosedEnd,
				IsBorrowedBody ? Src.GetNodeAt(Owner).End : BraceMatches[BraceScanned] == UINT32_MAX ?
				static_cast<uint32_t>(Src.GetCodeText().size()) :
				Src.GetNodeAt(BraceMatches[BraceScanned]).End
			);
		}
		// 開いた条件コンパイル自身と其の見出の部品は，保護本文の側に残す
		if(
			Src.GetReading().HasPreprocMacros &&
			(Opened[Relation] || Opened[Parent] && Src.IsHeaderField(Src.GetNodeAt(Parent).Node, Child.Node))
		) continue;
		if(Child.IsNamed && !IsAt(Child, Core::Role::Comment)) {
			const std::string_view Gap = Src.GetCodeText().substr(UncertainEnd, Child.GetStart() - UncertainEnd);
			const bool IsContinuation = HasUncertainPrefix && Gap.find('\n') == std::string_view::npos &&
			(Src.GetReading().HasPreprocMacros || IsAt(Child, Core::Role::ExprStmt));
			const bool IsUncertain = Broken[Child.Relation] || Src.IsError(Child.Node) ||
			!HasIssueError && Src.IssueOffset && Child.GetStart() <= *Src.IssueOffset && *Src.IssueOffset < Child.End;
			HasUncertainPrefix =
			(IsContinuation || IsUncertain) && (Child.End == Child.GetStart() || Src.GetCodeText()[Child.End - 1] != ';');
			UncertainEnd = Child.End;
			if(IsContinuation) continue;
		}
		if(!Src.GetReading().HasIndentBlocks && Child.IsNamed && !IsAt(Child, Core::Role::Comment)) {
			const bool IsAfterError = HasErrorPrefix, IsAfterOpenEnd = HasOpenErrorEnd;
			HasErrorPrefix = (
				Broken[Child.Relation] || MissingTerminators[Child.Relation] || UnreadableOwners.contains(Src.OffsetInInput(Child.GetStart()))
			) && (Child.End == Child.GetStart() || Src.GetCodeText()[Child.End - 1] != ';');
			// 対を成す閉波括弧で終わらない物は，終わりの境界も確定出来ない
			uint32_t Last = Child.Relation;
			while(!Src.GetChildrenAt(Last).empty()) Last = Src.GetChildrenAt(Last).back().Relation;
			HasOpenErrorEnd = HasErrorPrefix && !(
				IsAt(Src.GetNodeAt(Last), Core::Role::ClosingBraceToken) && PartnerStarts[Last] != UINT32_MAX && PartnerEnds[Last] != UINT32_MAX
			);
			// 子又は其の先頭の子孫が本体・ラムダか（回復でエラーから離れた本体を先頭に持つ呼出等も其の本体で始まる）
			bool HasBodyHead = false;
			for(uint32_t At = Child.Relation; !HasBodyHead; At = Src.GetChildrenAt(At).front().Relation) {
				HasBodyHead = IsAt(Src.GetNodeAt(At), Core::Role::StmtHost) || IsAt(Src.GetNodeAt(At), Core::Role::LambdaLiteral);
				if(Src.GetChildrenAt(At).empty()) break;
			}
			// 終端を持たないエラーの直後の本体・ラムダで始まる構文と，終わりを確定出来ないエラーの直後の，境界を確定出来る構文の外にエラーを持つ構文の保護単位への統合（整形仕様 5.4 の表の３行目）
			if(IsAfterError && HasBodyHead || IsAfterOpenEnd && HasUnboundedError(Child.Relation)) continue;
		}
		if(!Child.IsNamed || IsAt(Child, Core::Role::Comment) || Src.IsError(Child.Node)) continue;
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
		// 破損・並びの中で開いた波括弧・閉じを持たないエラーのタグの開きの対の内側・未閉の末尾・閉じないリテラルの行の残り・後続の行へ及ぶ読取不能な範囲・問題の位置の構文と，エラーの中の文・宣言・ディレクティブ・インポート以外の構文を独立した単位としない（整形仕様 5.2，5.4）
		if(
			(CanKeepRootOwners ? Selected[Child.Relation] || BrokenEdges[Child.Relation] : Unsettled[Child.Relation]) ||
			Child.GetStart() < EnclosedEnd || Input.UnclosedTail && Child.End > *Input.UnclosedTail ||
			Input.IsInUnclosedLine(Child.GetStart()) || IsInUnreadableSpan(Child) ||
			!HasIssueError && Src.IssueOffset && Child.GetStart() <= *Src.IssueOffset && *Src.IssueOffset < Child.End ||
			Src.IsError(Src.GetNodeAt(Relations.Parents.Records[Child.Relation].Parent).Node) && !(
				IsAt(Child, Core::Role::Decl) || IsAt(Child, Core::Role::ExprStmt) || IsAt(Child, Core::Role::FunctionDef) ||
				IsAt(Child, Core::Role::MarkupElement) || IsAt(Child, Core::Role::StmtOnly) || IsAt(Child, Core::Role::TerminatedStmt) ||
				IsAt(Child, Core::Role::Preproc) || IsAt(Child, Core::Role::ImportedPathBinding) ||
				IsAt(Child, Core::Role::NonValDecl) && !IsAt(Child, Core::Role::EmptyStmt) ||
				Src.GetReading().HasIndentBlocks && IsAt(Child, Core::Role::Assignment)
			)
		) continue;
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
	}
	// 最上位の境界が無い時は，独立した完全な単位の間を保護する
	Input.IndependentUnits.clear();
	Input.ProtectedRanges.clear();
	Input.ProtectedSymbols.clear();
	Input.ProtectedTrailSymbols.clear();
	if(Selected[0]) {
		uint32_t From = 0;
		size_t Comment = 0, Child = 0;
		const std::vector<uint32_t> &Children = Input.ProtectionSequence;
		const auto AddGap = [&](const uint32_t Start, const uint32_t End) -> void {
			const std::string_view Text = Src.GetCodeText().substr(Start, End - Start);
			// コメントだけの間隙は通常の分離へ渡し，解析不能なコードだけを保護の起点にする（コメントがドキュメントの内容である文法では，コメントも内容として保護する）
			uint32_t FirstCode = End;
			for(uint32_t Pos = Start; Pos < End;) {
				while(Comment < Comments.size() && Comments[Comment].End <= Pos) ++Comment;
				if(!Src.GetReading().HasCommentDocContent && Comment < Comments.size() && Comments[Comment].Start <= Pos) {
					Pos = std::min(End, Comments[Comment].End);
				} else if(std::string_view(" \t\r\n").find(Src.GetCodeText()[Pos]) != std::string_view::npos) ++Pos;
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
						else {
							if(std::string_view(" \t\r\n").find(Src.GetCodeText()[Pos]) == std::string_view::npos) CodeEnd = static_cast<uint32_t>(Pos + 1);
							++Pos;
						}
					}
					const size_t Break = Src.GetCodeText().find('\n', CodeEnd);
					Limit = Break == std::string_view::npos ? End : std::min(End, static_cast<uint32_t>(Break));
					// 最後のコードの行で始まる複数行のコメントは，其の終わり迄を保護本文に含める
					for(size_t Idx = Comment; Idx < Comments.size() && Comments[Idx].Start < Limit; ++Idx) {
						if(Comments[Idx].Start >= Start && Comments[Idx].End > Limit) Limit = std::min(End, Comments[Idx].End);
					}
				}
				uint32_t Last = IsUnclosedTail ? End : GetProtectedEnd(Src.GetCodeText(), Start, Limit, true);
				// コメント本文の末尾の空白を境界へ切り出さない
				while(Comment < Comments.size() && Comments[Comment].Start < End) {
					if(Comments[Comment].Start >= Start && Comments[Comment].End <= Limit) Last = std::max(Last, Comments[Comment].End);
					++Comment;
				}
				uint32_t Begin = Start + static_cast<uint32_t>(First);
				// インデント自体が不正な行では，行頭の空白も不透明な本文へ含める
				if(Src.GetReading().HasIndentBlocks) {
					const size_t Break = Text.substr(0, First).find_last_of('\n'), LineStart = Break == std::string_view::npos ? 0 : Break + 1;
					if(Text.substr(LineStart, First - LineStart).find_first_not_of(" \t") == std::string_view::npos) {
						Begin = Start + static_cast<uint32_t>(LineStart);
					}
				}
				Input.ProtectedRanges.emplace_back(Begin, Last);
				// 保護本文の先頭に残る外側の構造種別を，原文順の子から確定する
				while(Child < Children.size() && Src.GetNodeAt(Children[Child]).GetStart() < Begin) ++Child;
				// 構造種別は本文の中で始まる最初のコメントでない子から決める（エラーの子は不明，開いた条件コンパイルの分岐・閉じの語で始まる本文は，其の条件コンパイルの構造種別）
				const bool IsLed = Child < Children.size() && Src.GetNodeAt(Children[Child]).GetStart() == Begin;
				Input.ProtectedSymbols.push_back(
					IsLed ?
					Src.GetProtectedLeadSymbol(
						Src.GetNodeAt(Children[Child]).Node,
						Last,
						Opened[Relations.Parents.Records[Children[Child]].Parent]
					) :
					0
				);
				// 後の単位との空行は保護本文の末尾の宣言と比べる為，本文の中で始まる最後のコメントでない名前付の子の構造種別（エラーの子は不明）
				TSSymbol Trail = 0;
				for(size_t Idx = Child; Idx < Children.size() && Src.GetNodeAt(Children[Idx]).GetStart() < Last; ++Idx) {
					const ParsedChild &Part = Src.GetNodeAt(Children[Idx]);
					if(Part.IsNamed && !IsAt(Part, Core::Role::Comment) && !Input.ProtectionShells[Idx]) {
						Trail = Src.IsError(Part.Node) ? 0 : Part.Symbol;
					}
				}
				Input.ProtectedTrailSymbols.push_back(Trail);
			}
			// 境界の空白は隣接する構文境界へ渡す
			return;
		};
		size_t Seq = 0; // 単位の直後を調べる最上位の並びの位置
		for(const TSNode Child : Units) {
			const uint32_t Start = Src.GetStart(Child), End = Src.GetEnd(Child);
			AddGap(From, Start);
			Input.IndependentUnits.push_back(Child);
			From = End;
			// 単位と同じ行で続く根の直下の終端の `;` は其の単位を終える為，後続の保護本文から分けて単位と共に投影する
			uint32_t Next = End;
			while(Next < Src.GetCodeText().size() && (Src.GetCodeText()[Next] == ' ' || Src.GetCodeText()[Next] == '\t')) ++Next;
			while(Seq < Children.size() && Src.GetNodeAt(Children[Seq]).GetStart() < Next) ++Seq;
			if(Seq == Children.size()) continue;
			const ParsedChild &Part = Src.GetNodeAt(Children[Seq]);
			if(
				Part.GetStart() == Next && Part.End > Next && !Part.IsMissing && !Relations.Parents.Records[Children[Seq]].Parent &&
				IsAt(Part, Core::Role::StmtTerminatorToken)
			) {
				Input.IndependentUnits.push_back(Part.Node);
				From = Part.End;
			}
		}
		AddGap(From, static_cast<uint32_t>(Src.GetCodeText().size()));
		if(!Input.IndependentUnits.empty() && !Input.ProtectedRanges.empty()) {
			Input.ProtectedErrors.clear();
			// 独立した最上位の構文単位を残せる事の返戻
			return true;
		}
		Input.IndependentUnits.clear();
		Input.ProtectedRanges.clear();
	}
	for(size_t Idx = 0; Idx < Input.ProtectedErrors.size(); ++Idx) {
		const TSNode Node = Input.ProtectedErrors[Idx];
		uint32_t End = std::max(Src.GetEnd(Node), ErrorEnds[Idx]);
		// 暗黙に閉じる要素等が末尾に取り込んだ空白は，入力の末尾迄の未閉の複数行リテラルの物を除いて後続の境界へ渡す
		if(!Input.UnclosedTail || *Input.UnclosedTail < Src.GetStart(Node) || End < Src.GetCodeText().size()) {
			End = GetProtectedEnd(Src.GetCodeText(), Src.GetStart(Node), End, false);
		}
		if(Src.Is(Node, Core::Role::PreprocBranch) && UnreadableOwners.contains(Src.OffsetInInput(Src.GetStart(Node)))) {
			// 論理行を越えて誤読した見出と，後続の完全な本体の文を分ける
			uint32_t HeaderEnd = Src.GetStart(Node);
			for(const ParsedChild &Child : Src.GetChildrenOf(Node)) if(Src.IsHeaderField(Node, Child.Node)) {
				HeaderEnd = std::max(HeaderEnd, Child.End);
			}
			if(HeaderEnd > Src.GetStart(Node)) End = HeaderEnd;
		}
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
		Input.ProtectedRanges.emplace_back(Start, End);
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
 * 改行を値其の物として保つ範囲の収集関数
 * リテラル・PHP の地の文・HTML の逐語内容の範囲を原文順に集める
 * 保護範囲の確定に言語の走査が要る為，入力表現の正規化の為の試行解析を此処で行う（整形仕様 5.1，5.2）
 * 原文長 N，ノード数 V，試行解析と位置対応の総費用 Q に対し O(N + V + Q)
 * @param Profile 対象の文法
 * @param Src 原文
 * @param ShouldIncludeBlockComments ブロックコメントも保つ範囲に含めるか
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
	const bool ShouldIncludeBlockComments,
	std::optional<ParsedTree> &Trial,
	std::shared_ptr<ParsePreparation> &Preparation,
	FailureReason &Reason
) {
	// 逐語保持する範囲列
	std::vector<std::pair<uint32_t, uint32_t>> Literals;
	// 方言で引用の読みが変わる生文字列は，生文字列を読む C++ の文法のリテラル境界も保ち，書換後に失った値を復元しない
	const GrammarProfile &LiteralProfile =
	Profile.GetReading().UncertainRawStrPrefixes.empty() ? Profile : GrammarProfile::Resolve(::Lang::Get(::Lang::Cpp));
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
				PrepareInput(Profile, Src, std::string::npos, *Preparation);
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
		// 閉じの無いコメントは処理系がコメントと読まない入力のエラーの内容であり，其の中の改行も其の言語の行境界とする
		const std::optional<uint32_t> OpenComment = ShouldIncludeBlockComments ? SyntaxParser::UnclosedCommentAt(Raw) : std::nullopt;
		WalkChildrenCursor(
			Raw.GetRoot(),
			[&](const TSNode Node) -> bool {
				// 保護範囲の開始と終端の取得
				const uint32_t Start = InputPos(Raw.GetStart(Node)), End = InputPos(Raw.GetEnd(Node));
				while(Candidate < Start) Candidate = Candidates.find_first_of("\r\xC2\xE2", Candidate + 1);
				// 原文順のカーソルで，改行候補を持たない部分木を除く事の返戻
				if(Candidate >= End) return false;
				// 不透明領域のコメント種別の取得
				const bool IsComment = Raw.Is(Node, Core::Role::Comment);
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
						bool ShouldPreserve = GrammarProfile::GetMarkupTraits(GrammarProfile::MarkupContext::Html, Lower) & GrammarProfile::Preserve;
						ForEachNamedChild(
							Tag,
							[&](const TSNode Attribute) -> bool {
								// 名前と値を持つ属性でない子（タグ名等）を飛ばす事の返戻
								if(Raw.Is(Attribute, Core::Role::TagNameNode) || ts_node_named_child_count(Attribute) < 2) return true;
								std::string_view Val = Raw.GetView(ts_node_named_child(Attribute, 1));
								if(Val.size() > 1 && (Val.front() == '\'' || Val.front() == '"')) Val = Val.substr(1, Val.size() - 2);
								ShouldPreserve |= Profile.ShouldPreserveMarkupWhitespace(Raw.GetView(ts_node_named_child(Attribute, 0)), Val);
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
				// リテラル以外の内側へ降りる事の返戻
				if(
					const bool IsBlock = ShouldIncludeBlockComments && IsComment &&
					Raw.GetView(Node).starts_with(Core::CommentRepository::GetOpenerOf(CommentNotation::Block)) &&
					Raw.GetStart(Node) != OpenComment;
					!IsBlock && (
						!Raw.Is(Node, Core::Role::InlineText) && !Raw.Is(Node, Core::Role::LiteralInterior) && !Raw.Is(Node, Core::Role::SrcLeaf) &&
						!Raw.Is(Node, Core::Role::RenderedText) || IsComment
					)
				) return true;
				// 行連結を持つ通常の引用の物理改行は値でなく，生文字列の内容は準備が記録した範囲で保つ
				if(!IsComment && !Profile.GetRules().Notation.LineSplices.empty()) return true;
				const uint32_t Count = ts_node_child_count(Node);
				const TSNode Prev = ts_node_prev_sibling(Node);
				// 登録の開きの直後から構文を成せずに原文の終わり迄続く内容（エラーの節の中で後に閉じの節の無い物）か
				const bool IsOpenBody = Raw.IsError(ts_node_parent(Node)) && ts_node_is_null(ts_node_next_sibling(Node)) &&
				Raw.GetEnd(Node) == Raw.GetCodeText().size() && !ts_node_is_null(Prev) && Raw.GetEnd(Prev) == Raw.GetStart(Node) &&
				std::ranges::any_of(
					Reading.Literals,
					[&Raw, Prev](const LiteralReading &Literal) -> bool {
						// 前の節が登録の開きで終わるかの返戻
						return !Literal.Open.empty() && Raw.GetView(Prev).ends_with(Literal.Open);
					}
				);
				// 閉じの区切をパーサーが補ったか閉じの区切の無いリテラルは値でなく入力のエラーの内容であり，其の中の改行も其の言語の行境界とする事の返戻
				if(Count && Raw.IsMissing(ts_node_child(Node, Count - 1)) || IsOpenBody) return false;
				// 逐語範囲の記録
				Literals.emplace_back(Start, End);
				// リテラルの内側へ降りない事の返戻
				return false;
			}
		);
		if(Reading.HasOuterText && Body.second < Raw.size()) Literals.emplace_back(Body.second, static_cast<uint32_t>(Raw.size()));
		// テンプレートの地の文と区切も出力其の物の為，解析用の語へ置き換えた原文の範囲の改行を保つ
		if(Reading.HasTemplateTags && Preparation) {
			for(const LexemeRestoration &Restoration : Preparation->Restorations) if(Restoration.IsTemplateBoundary) {
				const uint32_t Start = InputPos(Restoration.Start);
				Literals.emplace_back(Start, Start + Restoration.TemplateSpan);
			}
			std::ranges::sort(Literals);
		}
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
 * 論理トークンから確定した空のプリプロセッサーディレクティブかの判定関数
 * デコードデータの数 R とディレクティブの子の数 C に対し O(log(R + 1) + C)
 * @param Src 空のディレクティブのトークンのデコードデータを持つ解析結果
 * @param Node 判定対象のノード
 * @return 空のディレクティブを解析用のトークンへ置き換えたノードなら `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool ParseAdapter::IsNullDirective(const ParsedTree &Src, const TSNode Node) {
	// 空のディレクティブの投影先でない事の返戻
	if(!Src.Is(Node, Core::Role::PreprocCall)) return false;
	// ディレクティブの語に対応する確定済のデコードデータ
	const TSNode Directive = Src.GetFieldChild(Node, Core::ChildRole::DirectiveField);
	const std::vector<LexemeRestoration> &Restorations = Src.GetLexemeRestorations();
	const std::vector<LexemeRestoration>::const_iterator Found =
	std::ranges::lower_bound(Restorations, Src.GetStart(Directive), std::less<uint32_t>(), &LexemeRestoration::Start);
	// トークンの種別を保ち，テキストだけを # へ戻す対応の有無の返戻
	return Found != Restorations.end() && Found->Start == Src.GetStart(Directive) && Found->End == Src.GetEnd(Directive) &&
	!Found->HasKindRestoration && Found->Original == "#";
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
 * 親の文法で確定した開始・終了タグの間を HTML 仕様の本文のトークン化で辿り，偽なら入力側が其の要素を保護領域とする（整形仕様 5.6）
 * 中身の長さ N に対し O(N)
 * @param Src 解析した HTML
 * @param Embed 埋込
 * @return 終了タグの位置で要素が閉じるなら `true`
 */
bool ParseAdapter::HasPreservedEmbeddedEnd(const ParsedTree &Src, const EmbeddedContent &Embed) {
	// 親の文法で確定した開始・終了タグと，其の間のトークン化の終端の照合
	const TSNode Open = ts_node_named_child(Embed.Element, 0);
	const TSNode Close = Src.GetFirstNamedChild(Embed.Element, Core::Role::MarkupClose);
	// 欠落したタグ又は本文に吸われた終端を持ち，保持境界を確定出来ない事の返戻
	if(
		ts_node_is_null(Open) || !Src.Is(Open, Core::Role::StartTag) || ts_node_has_error(Open) || ts_node_is_null(Close) ||
		ts_node_has_error(Close) || ts_node_is_missing(Close)
	) return false;
	// 中身の無い要素の返戻
	if(ts_node_is_null(Embed.RawText)) return true;
	const RawTextClose Found =
	FindRawTextClose(Src.GetReading(), Src.GetView(Embed.RawText), Src.Is(Embed.Element, Core::Role::EmbeddedScriptElement));
	// 中身の途中で閉じず，後に続く終了タグで要素が閉じるかの返戻
	return Found.Pos == std::string_view::npos && !Found.IsDoubleEscaped;
}

/**
 * ドキュメント順の埋込の中身の列挙関数（整形と配置が同じ順で埋込を数える，整形仕様 5.6）
 * `script` / `style` を，中身の無い物と言語を確定出来ない物も含めて集める
 * ノード数 N に対し O(N)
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
			Contents.push_back({ Node, Src.GetFirstNamedChild(Node, Core::Role::RawTextNode), HtmlEmbeddedLang(Src, Node) });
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
	return { std::move(Code) };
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
 * @return 適応の結果
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
ParseInput ParseAdapter::Adapt(const GrammarProfile &Profile, InputNormalizer::NormalizedInput &Normalized) {
	// 工程の入口での中断の確認
	ParserAllocator::CheckInterruption();
	// ソースの読取と適応結果の取得
	ParseInput Input = Read(Profile, Normalized);
	Input.SrcText = Normalized.Text;
	// 受理する位置の外の不透明なバイトを含む最小のノードは，処理系が拒む入力として其のノードの範囲を保護する（整形仕様 5.1.1, 5.4, 11.3）
	if(Input.Decision == ParseDecision::Continue && !Normalized.OpaqueUnits.empty()) {
		for(const std::pair<uint32_t, uint32_t> &Unit : Normalized.OpaqueUnits) {
			Input.UnreadableOffsets.push_back(Unit.first);
			Input.LocalUnreadableExprs.push_back(Unit);
		}
		Input.Src->Issue = ParseIssue::InputSyntax;
	}
	// 読取を続けれた入力の修復
	if(Input.Decision == ParseDecision::Continue) CanRepair(Input);
	// 修復で読み直した木が初めて行頭の閉じの無い開きをエラーの無い構文と読んだ時も，開きから後を逐語の末尾とする
	if(Input.Decision == ParseDecision::Continue) HaltMisreadOpener(Input);
	// 埋込内容は修復で木を差し替えた後に１度だけ列挙し，以後の保護の判定と整形が同じ世代の木の要素を使う
	if(Input.Decision == ParseDecision::Continue && Input.Src->GetReading().HasEmbeddedScripts) {
		Input.Embeds = EmbeddedContents(*Input.Src);
		// 親の文法で本文と前後の境界を確定出来ない埋込内容は，子の処理を始めず，其の内容を含む要素から処理系の読みで要素を閉じる終了タグ迄（無ければ入力の終わり迄）を保護する（整形仕様 5.4，5.6）
		// 原文順に辿って直前に保護した範囲の内側で始まる要素を走査しない為，各走査の範囲は重ならない
		if(const ReadingRules &Reading = Input.Src->GetReading(); !Reading.RawTextEndOpen.empty()) {
			const std::string_view Text = Input.Src->GetCodeText();
			uint32_t ProtectedEnd = 0;
			for(const EmbeddedContent &Content : Input.Embeds) {
				if(Input.Src->GetStart(Content.Element) < ProtectedEnd || HasPreservedEmbeddedEnd(*Input.Src, Content)) continue;
				const TSNode Open = ts_node_named_child(Content.Element, 0);
				const uint32_t Body = !ts_node_is_null(Content.RawText) ?
				Input.Src->GetStart(Content.RawText) :
				!ts_node_is_null(Open) && Input.Src->Is(Open, Core::Role::StartTag) ?
				Input.Src->GetEnd(Open) :
				Input.Src->GetStart(Content.Element);
				const RawTextClose Found =
				FindRawTextClose(Reading, Text.substr(Body), Input.Src->Is(Content.Element, Core::Role::EmbeddedScriptElement));
				const size_t TagEnd = Found.Pos == std::string_view::npos ? std::string_view::npos : Text.find('>', Body + Found.Pos);
				ProtectedEnd = TagEnd == std::string_view::npos ? static_cast<uint32_t>(Text.size()) : static_cast<uint32_t>(TagEnd + 1);
				const uint32_t Start = Input.Src->OffsetInInput(Input.Src->GetStart(Content.Element));
				Input.UnreadableOffsets.push_back(Start);
				Input.UnreadableSpans.push_back({ Start, Input.Src->OffsetInInput(ProtectedEnd), false });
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
	const uint32_t From = Tree.OffsetInInput(Start), To = Tree.OffsetInInput(End);
	// 解析用の置換を含まない原文の返戻
	return GetSrcText().substr(From, To - From);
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
