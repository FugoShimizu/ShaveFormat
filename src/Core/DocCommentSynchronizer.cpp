#include "DocCommentSynchronizer.hpp"
#include "CommentRepository.hpp"
#include "ControlFlow.hpp"
#include "SignatureExtractor.hpp"
#include "SyntaxModel.hpp"
#include "SyntaxRole.hpp"
#include "../Util/CommentNormalizer.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/StableOrder.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Core {
	/**
	 * 同義のタグの規約の綴りへの統一関数（整形仕様 8.4，8.5）
	 * ドキュメント形式が同義と定めるタグと照合で同じ物と為る綴りのうち，採用するドキュメント形式が綴りを定める項目の物だけを採用する綴りへ揃える
	 * Doxygen の同義のタグ：`\param` / `\return` / `@result`
	 * JSDoc の同義のタグ：`@arg` / `@returns` / `@Param`
	 * Javadoc, KDoc の同義のタグ：`@exception` 等
	 * Swift の一覧の語・Markdown の見出：`- returns:` / `# arguments`
	 * タグの同義語数と項目の綴りの数の和 S，行の長さ L に対し O(S L)
	 * @param Rules 投影済の記法
	 * @param Line 項目の最初の論理行（破壊的に書き換えられる）
	 * @throws std::bad_alloc タグの置換先のメモリーを確保出来ない場合
	 * @throws std::length_error タグの置換先が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::NormalizeTagSynonym(const NotationRules &Rules, std::string &Line) {
		// 先頭のタグの同義語の探索
		const size_t Start = std::min(Line.find_first_not_of(" \t"), Line.size());
		for(const DocTagSynonym &Synonym : Rules.DocTagSynonyms) {
			const std::string_view From = Synonym.From;
			if(!DocTagWordLength(Rules, std::string_view(Line).substr(Start), From)) continue;
			// 採用するドキュメント形式が綴りを定めない項目の綴りを保った終了
			if(!Synonym.IsUnified) return;
			Line.replace(Start, From.size(), Synonym.To);
			// 揃えた後の終了
			return;
		}
		// 一覧の語・見出の題の表の綴りへの統一
		if(const std::optional<DocItemWordSpelling> Found = FindDocItemWordSpelling(Rules, Line)) {
			Line.replace(Found->Offset, Found->Length, Found->Spelling);
		}
		// 終了
		return;
	}

	/**
	 * 項目の最初の論理行の同義の記法の統一関数（整形仕様 8.5）
	 * 名前で始めるネストした行（Swift の `- Parameters:` の下の行）は記法の綴りを持たない為に保つ
	 * `NormalizeTagSynonym` の費用 S と行の長さ L に対し O(S + L)
	 * @param Rules 投影済の記法
	 * @param Item 統一する項目
	 * @param Head 項目の最初の内容の有る論理行（破壊的に書き換えられる）
	 * @throws std::bad_alloc タグの置換先のメモリーを確保出来ない場合
	 * @throws std::length_error タグの置換先が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::NormalizeItemHead(const NotationRules &Rules, const DocItem &Item, std::string &Head) {
		const DocItemForm OtherForm = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form;
		// 記法の綴りを持たない形式の終了
		if(OtherForm != DocItemForm::Tag && OtherForm != DocItemForm::List && OtherForm != DocItemForm::Heading) return;
		std::string_view Rest;
		// 行頭の空白の後の箇条の語が仮引数名のネストした行の終了
		if(
			Item.Kind == DocItemKind::Param &&
			Callout(std::string_view(Head).substr(std::min(Head.find_first_not_of(" \t"), Head.size())), Rest) == Item.Name
		) return;
		NormalizeTagSynonym(Rules, Head);
		// 終了
		return;
	}

	/**
	 * 纏めないドキュメントの同義の記法の統一関数（整形仕様 8.5）
	 * 纏めるドキュメントと同じく項目の最初の論理行の同義の記法を揃え，其の他の本文と項目の順は変えない
	 * 論理行の長さの和 B と項目の読取費用 Q に対し O(B + Q)
	 * @param Indices １つのドキュメントを成す記録の位置（原文の順）
	 * @param Records 記録（項目の最初の論理行を持つ記録の出力の本文を書き換える）
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 本文又は項目のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::NormalizeLoneDoc(const std::span<const size_t> Indices, CommentRecordList &Records) {
		const NotationRules &Rules = CommentRepository::GetRulesOf(Records[Indices.front()]);
		// 論理行と，其の論理行を持つ記録と出力の本文の中の開始
		std::vector<std::string> Lines;
		std::vector<std::pair<size_t, size_t>> Origins;
		for(const size_t Idx : Indices) {
			const std::string_view Text = CommentRepository::GetOutputTextOf(Records[Idx]), Logical = GetLogicalText(Records[Idx]);
			for(size_t Cursor = 0;;) {
				const size_t End = std::min(Logical.find('\n', Cursor), Logical.size());
				Lines.emplace_back(Logical.substr(Cursor, End - Cursor));
				Origins.emplace_back(Idx, static_cast<size_t>(Logical.data() - Text.data()) + Cursor);
				if(End == Logical.size()) break;
				Cursor = End + 1;
			}
		}
		DocParamIdx ParamIdx;
		const std::optional<DocumentFormId> Form = Rules.GetDocFormOf(CommentRepository::GetOutputNotationOf(Records[Indices.front()]));
		const std::optional<std::vector<DocItem>> Items =
		ParseItems(Rules, Lines, Signature(), CodeLineStarts(Rules, Form, Lines), ParamIdx);
		// 項目へ読めないドキュメントの終了
		if(!Items) return;
		// 項目の変更を原文順に転写し，同じ記録の後続本文の移動を繰り返さない
		size_t Current = Records.size(), From = 0;
		std::string Output;
		const auto Flush = [&] -> void {
			// 転写する変更の無い場合の終了
			if(Current == Records.size()) return;
			CommentRecord &Record = Records[Current];
			std::string &Text = Record.Output && Record.Output->Text ? *Record.Output->Text : Record.Text;
			Output.append(Text, From, std::string::npos);
			Text = std::move(Output);
			Record.StructureIndex.reset();
			// 終了
			return;
		};
		for(const DocItem &Item : *Items) {
			if(Item.Begin >= Item.End) continue;
			const std::string_view Line = GetLineOf(Item, Lines, Item.Begin);
			std::string Head(Line);
			NormalizeItemHead(Rules, Item, Head);
			if(Head == Line) continue;
			const auto [Idx, Begin] = Origins[Item.Begin];
			if(Current != Idx) {
				Flush();
				Current = Idx;
				From = 0;
				Output.clear();
			}
			const size_t At = Begin + static_cast<size_t>(Line.data() - Lines[Item.Begin].data());
			Output.append(CommentRepository::GetOutputTextOf(Records[Idx]).substr(From, At - From));
			Output.append(Head);
			From = At + Line.size();
		}
		Flush();
		// 終了
		return;
	}

	/**
	 * 同期した内容の有る論理行だけの本文と，其の本文で分割で頭を作った論理行の番号の格納関数（整形仕様 8.3）
	 * 空の論理行を除いた本文と番号を同じ走査で求める
	 * 論理行の長さの和 N と論理行の数 L に対し O(N + L)
	 * @param Lines 同期した論理行
	 * @param SplitHeads 論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空）
	 * @param Record 本文と番号の格納先
	 * @throws std::bad_alloc 本文又は番号の列のメモリーを確保出来ない場合
	 * @throws std::length_error 本文又は番号の列の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::AssignDocBody(
		const std::vector<std::string> &Lines,
		const std::span<const uint8_t> SplitHeads,
		CommentRecord &Record
	) {
		// 格納先の本文と番号の初期化
		Record.Text.clear();
		Record.SplitLines.clear();
		// 空でない論理行の本文への連結と，本文での番号の記録
		uint32_t Line = 0;
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) if(!Lines[Idx].empty()) {
			if(Line) Record.Text.push_back('\n');
			Record.Text.append(Lines[Idx]);
			if(Idx < SplitHeads.size() && SplitHeads[Idx]) Record.SplitLines.push_back(Line);
			++Line;
		}
		// 終了
		return;
	}

	/**
	 * 仮引数の新しい項目の論理行の生成関数
	 * 仮引数名と項目記号のバイト数の和 N に対し O(N + 1)
	 * @param Rules `Profile` が登録した記法と語彙
	 * @param Name 仮引数名
	 * @return 説明を持たない項目の論理行
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::string DocCommentSynchronizer::NewParamLine(const NotationRules &Rules, const std::string_view Name) {
		// 仮引数の項目の語彙の取得
		const DocVocabularyEntry &Entry = VocabularyOf(Rules.Vocabulary, DocDescription::Param);
		if(Entry.Form == DocItemForm::List || Entry.Form == DocItemForm::HeadingList) {
			// 単独の仮引数の説明項目の返戻
			return std::string(Entry.Prefix) + std::string(Name) + std::string(Entry.Suffix);
		}
		const DocVocabularyEntry &Form =
		Entry.Form == DocItemForm::XmlElement ? Entry : VocabularyOf(Rules.TagVocabulary, DocDescription::Param);
		// 書式の語彙で囲んだ仮引数の返戻
		return std::string(Form.Prefix) + std::string(Name) + std::string(Form.Suffix);
	}

	/**
	 * 戻値の新しい項目の論理行の取得関数
	 * @param Rules `Profile` が登録した記法と語彙
	 * @return 説明を持たない項目の論理行（採用するタグの綴り）
	 */
	std::string_view DocCommentSynchronizer::GetNewReturnLine(const NotationRules &Rules) {
		// 戻値の項目の骨組の取得
		const std::string_view Skeleton = VocabularyOf(Rules.Vocabulary, DocDescription::Return).Skeleton;
		// 形式が骨格を持たない時にタグ形式の語彙を使った骨格の返戻
		return Skeleton.empty() ? VocabularyOf(Rules.TagVocabulary, DocDescription::Return).Skeleton : Skeleton;
	}

	/**
	 * 通常コメントの本文の論理行を加える関数
	 * 積んだ記号を論理行の区切として読み，各論理行の本文を変えずに加える
	 * 本文長 N と区切数 S に対し O(N + S + 1)
	 * @param Record 統合する通常コメント
	 * @param Starts 同じ対応の単位で求めた積んだ記号の位置（昇順）
	 * @param Lines 説明の論理行の追加先
	 * @throws std::bad_alloc 本文のメモリーを確保出来ない場合
	 * @throws std::length_error 本文の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::AppendTextLines(
		const CommentRecord &Record,
		const std::span<const size_t> Starts,
		std::vector<std::string> &Lines
	) {
		// 積んだ記号を持たない本文の追加
		if(Starts.empty()) {
			AppendLogicalLines(Record, Lines);
			// 終了
			return;
		}
		const size_t MarkerSize = CommentRepository::GetOpenerOf(Record.Notation).size() + 1;
		const std::string_view Text = CommentRepository::GetOutputTextOf(Record);
		// 物理行と積んだ記号の区切だけで本文を分ける
		size_t Stack = 0;
		for(size_t LineBegin = 0;;) {
			const size_t LineEnd = std::min(Text.find('\n', LineBegin), Text.size());
			size_t Begin = LineBegin;
			while(Stack < Starts.size() && Starts[Stack] < LineEnd) {
				size_t End = Starts[Stack];
				while(End > Begin && (Text[End - 1] == ' ' || Text[End - 1] == '\t')) --End;
				Lines.emplace_back(Text.substr(Begin, End - Begin));
				Begin = Starts[Stack++] + MarkerSize;
			}
			Lines.emplace_back(Text.substr(Begin, LineEnd - Begin));
			if(LineEnd == Text.size()) break;
			LineBegin = LineEnd + 1;
		}
		// 終了
		return;
	}

	/**
	 * 通常コメントの論理行を説明の統合先へ加える関数
	 * 積んだ記号を論理行の区切として読み，各論理行の本文を変えずに加える
	 * 入力の記号を保つ記法（ディレクティブ記法等）の本文は，其の記号を含めて原文の字の儘加える（原文で記号と本文の間に区切空白の無い行は空白を挟まない，整形仕様 8.4.4）
	 * 本文長 N と区切数 S に対し O(N + S + 1)
	 * @param Record 統合する通常コメント
	 * @param Starts 同じ対応の単位で求めた積んだ記号の位置（昇順）
	 * @param Lines 説明の論理行の追加先
	 * @throws FormatLimitExceeded 記録に記法の定義が無い場合
	 * @throws std::bad_alloc 本文のメモリーを確保出来ない場合
	 * @throws std::length_error 本文の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::AppendDescriptionLines(
		const CommentRecord &Record,
		const std::span<const size_t> Starts,
		std::vector<std::string> &Lines
	) {
		// 本文の論理行の追加
		const size_t First = Lines.size();
		AppendTextLines(Record, Starts, Lines);
		// 記号を保つ記法の各論理行への其の記号の付与
		if(CommentRepository::IsKeptNotation(CommentRepository::GetRulesOf(Record), Record.Notation)) {
			const std::string_view Opener = CommentRepository::GetOpenerOf(Record.Notation);
			const std::vector<uint32_t> &Unseparated = Record.Format.UnseparatedLines;
			for(size_t Idx = First; Idx < Lines.size(); ++Idx) {
				std::string &Line = Lines[Idx];
				Line.erase(0, std::min(Line.find_first_not_of(" \t"), Line.size()));
				// 積んだ記号で分けない論理行は原文の論理行と同じ番号で，原文の区切空白の有無を保つ
				const bool IsUnseparated = Starts.empty() && std::ranges::binary_search(Unseparated, static_cast<uint32_t>(Idx - First));
				Line.insert(0, Line.empty() || IsUnseparated ? std::string(Opener) : std::string(Opener) + ' ');
			}
		}
		// 終了
		return;
	}

	/**
	 * 定義の直前の通常コメントのドキュメントの説明への統合関数（整形仕様 8.4）
	 * ドキュメントの無い定義の直前の物は説明へ，ドキュメントと定義の間の物は説明の末尾へ置き，概要を要素で表す形式では概要の要素の内容とする
	 * 置く位置は統合前のドキュメントの構造で決め，統合した本文がタグの様に読める事で順を変えない
	 * 論理行の長さの和 N に対し O(N)
	 * @param Rules 投影済の記法
	 * @param Items 統合前の本文世代の項目
	 * @param Before ドキュメントの無い定義の直前の通常コメントの論理行
	 * @param After ドキュメントより後の通常コメントの論理行
	 * @param Lines ドキュメントの論理行列（記号除去済，ドキュメントが無ければ空，統合した行を加える）
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（統合した行数に従い移す）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::MergeDescription(
		const NotationRules &Rules,
		const std::optional<std::vector<DocItem>> &Items,
		const std::vector<std::string> &Before,
		const std::vector<std::string> &After,
		std::vector<std::string> &Lines,
		std::vector<size_t> &GroupStarts
	) {
		// 元のドキュメントの先頭標識の共有
		std::vector<uint8_t> IsGroupHead(Lines.size() + 1, 0);
		for(const size_t Start : GroupStarts) IsGroupHead[Start] = 1;
		// 統合する通常コメントの本文は字を変えずに加える（整形仕様 8.4）
		const std::vector<std::string> &HeadDescription = Before, &TailDescription = After;
		// 論理行の置換と，其の後に在る原文のドキュメント境界の移動
		const auto Replace =
		[&Lines, &GroupStarts](const size_t At, const size_t End, const std::vector<std::string> &Content) -> void {
			// 置換に追従するグループ開始位置の更新
			for(size_t &Start : GroupStarts) if(Start && Start >= End && (Start > At || At == End)) {
				Start = Start + At + Content.size() - End;
			}
			Lines.erase(Lines.begin() + static_cast<std::ptrdiff_t>(At), Lines.begin() + static_cast<std::ptrdiff_t>(End));
			Lines.insert(Lines.begin() + static_cast<std::ptrdiff_t>(At), Content.begin(), Content.end());
			// 終了
			return;
		};
		// ドキュメント形式の概要の語彙の取得
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		// 通常の概要への前後の説明の統合（後の説明は最後の概要へ所属させる）
		// 後の元のドキュメントの空の概要は直前の項目の説明に続く位置で，置いた説明が其の項目の説明に為る為に選ばない
		// 説明は，最初の概要でない項目より前の概要と，纏める後のドキュメントの最初の概要を繋げた物とする（整形仕様 8.4）
		if(Summary.Form != DocItemForm::XmlElement) {
			size_t End = Lines.size(), FirstOther = Lines.size();
			if(Items) for(const DocItem &Tag : *Items) if(Tag.Kind != DocItemKind::Summary) {
				FirstOther = Tag.Begin;
				break;
			}
			End = FirstOther;
			if(Items) {
				for(const DocItem &Tag : *Items) {
					if(
						Tag.Kind == DocItemKind::Summary && (Tag.Begin < FirstOther || IsGroupHead[Tag.Begin]) &&
						(Tag.Begin != Tag.End || &Tag == &Items->front())
					) End = Tag.End;
				}
			}
			if(!TailDescription.empty()) Replace(End, End, TailDescription);
			if(!HeadDescription.empty()) Replace(0, 0, HeadDescription);
			// 通常の概要への統合の終了
			return;
		}
		// 説明を置く最初の開始・終了の対の概要の要素の選択（行内の複数の要素も，項目の開始位置で区別する，整形仕様 8.4）
		const DocItem *First = nullptr;
		if(Items) for(const DocItem &Tag : *Items) {
			if(Tag.Kind != DocItemKind::Summary || Tag.Begin == Tag.End || Tag.IsSelfClosing || Tag.OpenLine == std::string_view::npos) {
				continue;
			}
			First = &Tag;
			break;
		}
		// 開始・終了の対の概要の要素の内容へ説明を加え，既存の属性と同じ行の他の要素を保つ
		const auto Merge =
		[&Lines, &Replace](const DocItem &Tag, const std::vector<std::string> &HeadLines, const std::vector<std::string> &TailLines)
		-> void {
			// 閉位置を持たない項目は変更しない事の返戻
			if(Tag.CloseLine == std::string_view::npos) return;
			// 項目の読取で確定した開始タグの終端と閉じを共有し，CDATA や XML コメント内の綴りを探し直さない
			const size_t OpenLine = Tag.OpenLine, Open = Tag.OpenOffset, CloseLine = Tag.CloseLine, Close = Tag.CloseOffset;
			const std::string Head = Lines[OpenLine].substr(0, Open + 1), Tail = Lines[CloseLine].substr(Close);
			std::vector<std::string> Content = HeadLines;
			for(size_t Idx = OpenLine; Idx <= CloseLine; ++Idx) {
				const size_t From = Idx == OpenLine ? Open + 1 : 0;
				std::string Part = Lines[Idx].substr(From, (Idx == CloseLine ? Close : Lines[Idx].size()) - From);
				if((Idx == OpenLine || Idx == CloseLine) && Part.find_first_not_of(" \t") == std::string::npos) continue;
				Content.push_back(std::move(Part));
			}
			Content.insert(Content.end(), TailLines.begin(), TailLines.end());
			Content.front().insert(0, Head);
			Content.back() += Tail;
			Replace(OpenLine, CloseLine + 1, Content);
			// 終了
			return;
		};
		if(First) Merge(*First, HeadDescription, TailDescription);
		else {
			// 対の概要の要素の無いドキュメントへ，説明の概要の要素を先頭へ補う（整形仕様 8.4.2）
			std::vector<std::string> Content = HeadDescription;
			Content.insert(Content.end(), TailDescription.begin(), TailDescription.end());
			Content.front().insert(0, Summary.Prefix);
			Content.back() += Summary.Suffix;
			Replace(0, 0, Content);
		}
		// 終了
		return;
	}

	/**
	 * 既存ドキュメント論理行とシグネチャからの論理行整合関数（実シグネチャと照合し不足の仮引数・戻値の項目を補正）
	 * シグネチャに対応しない既存の項目は削除せず静的解析へ委ねる
	 * ドキュメントの項目数 I，型を含むシグネチャの仮引数数 P，論理行と名前の長さの和 L に対し平均 O(I + P + L)
	 * @param Rules 投影済の記法
	 * @param Existing 既存ドキュメントの論理行列（記号除去済）
	 * @param FunctionSig 実シグネチャ（引数名列・戻値有無）
	 * @param Items 同じ本文世代の項目
	 * @param Completion 他の配置位置にも無い補完対象（無ければ実シグネチャ全体）
	 * @param GroupStarts 纏めた原文のドキュメント毎の最初の論理行（纏めて居なければ空）
	 * @param SplitHeads 既存の論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空）
	 * @param ResultHeads 補正後の論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空，無ければ記録しない）
	 * @param IsOutsideBody 其の形式でドキュメントの本文に入らない論理行（記号を保つ記法の行の儘置く物）の判定（無ければ全て本文）
	 * @return 補正後の論理行列（説明・寄せの順の種類・其の順に無い種類の順）
	 * @throws std::bad_alloc 論理行又はインデックスの領域を確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> DocCommentSynchronizer::ReconcileLogicalLines(
		const NotationRules &Rules,
		const std::vector<std::string> &Existing,
		const Signature &FunctionSig,
		const std::optional<std::vector<DocItem>> &Items,
		const Signature *const Completion,
		const std::span<const size_t> GroupStarts,
		const std::span<const uint8_t> SplitHeads,
		std::vector<uint8_t> *const ResultHeads,
		const std::function<bool(std::string_view)> &IsOutsideBody
	) {
		// 元のドキュメントの先頭標識の共有
		std::vector<uint8_t> IsGroupHead(Existing.size() + 1, 0);
		for(const size_t Start : GroupStarts) IsGroupHead[Start] = 1;
		// ドキュメントの項目の書式と概要の語彙
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		if(!Items) {
			if(ResultHeads) ResultHeads->assign(SplitHeads.begin(), SplitHeads.end());
			// 同期出来ないドキュメントを保つ事の返戻
			return Existing;
		}
		const DocItemForm OtherForm = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form;
		// 寄せの順の種類毎の項目と，其の順に無い種類の項目
		const std::span<const DocItemOrderEntry> Order = Rules.DocItemOrder;
		const DocItem *ParamList = nullptr;
		std::vector<const DocItem *> Params, Other;
		std::vector<std::vector<const DocItem *>> Ordered(Order.size());
		// 項目の種類の寄せの順の位置を求めるローカル関数（其の順に無い種類は順の長さ，其の他の項目はタグ又は要素名の綴り（同義の記法を含む）で種類を決める）
		const auto OrderOf = [&Rules, &Existing, Order, OtherForm](const DocItem &Item, const DocDescription Description) -> size_t {
			std::string_view Line;
			if(Description == DocDescription::Other) {
				Line = GetLineOf(Item, Existing, Item.Begin);
				Line.remove_prefix(std::min(Line.find_first_not_of(" \t"), Line.size()));
			}
			for(size_t Idx = 0; Idx < Order.size(); ++Idx) {
				// 其の他の項目は綴りの有る種類と照らす（名前を読めない仮引数・型仮引数の項目と，失敗条件のタグを持たない C の送出例外の項目も其の種類の位置に置く）
				if(Description == DocDescription::Other ? Order[Idx].Spelling.empty() : Order[Idx].Item != Description) continue;
				// 綴りで決めない種類の位置の返戻
				if(Description != DocDescription::Other) return Idx;
				// 綴りの一致する種類の位置の返戻
				if(
					const std::string_view Spelling = Order[Idx].Spelling;
					OtherForm == DocItemForm::XmlElement ?
					Line.starts_with('<') && IsSameDocWord(Rules, GetLeadingName(Line.substr(1)), Spelling) :
					OtherForm == DocItemForm::Tag && DocTagLength(Rules, Line, Spelling)
				) return Idx;
			}
			// 寄せの順に無い種類の返戻
			return Order.size();
		};
		// 本文の正規化で除く区切子だけの行は概要の本文に数えない（整形仕様 8.3.2，8.4）
		// 概要・説明の本文を示すタグ（`@brief` 等）の語は説明に数えない（整形仕様 8.4 の「説明」）
		const bool HasSummary = std::ranges::any_of(
			*Items,
			[&Rules, &Existing, &IsOutsideBody, OtherForm](const DocItem &Item) -> bool {
				// 概要でない項目の返戻
				if(Item.Kind != DocItemKind::Summary) return false;
				// 概要の各論理行の本文の照合（其の形式で本文に入らない論理行は数えない，整形仕様 8.4.6）
				for(size_t Idx = Item.Begin; Idx < Item.End; ++Idx) {
					std::string_view Line = GetLineOf(Item, Existing, Idx);
					if(IsOutsideBody && IsOutsideBody(Line) || DocCommentReader::IsGroupCommandLine(Rules, Line)) continue;
					if(Idx == Item.Begin && OtherForm == DocItemForm::Tag) ConsumeDocItemTag(Rules, DocDescription::Summary, Line);
					// 区切子だけでない本文を持つ概要の返戻
					if(!CommentNormalizer::IsSeparatorsOnly(Line)) return true;
				}
				// 区切子だけの概要の返戻
				return false;
			}
		);
		// 補正後の論理行と，文毎の分割で頭を作った行かの組（行とマーカーを同じ要素で動かす）
		struct LogicalLine {
			std::string Text; // 論理行
			bool IsSplitHead = false; // 文毎の分割で頭を作った行か
		};
		std::vector<LogicalLine> Result;
		// 元の説明行と不足の項目を１度で収めれる容量の確保
		Result.reserve(Existing.size() + FunctionSig.Params.size() + 4); // 概要・戻値等の項目用の余裕
		// 原文を共有し，採用する項目の転写先でだけタグの同義語を統一するローカル関数
		const auto AppendLines =
		[&Rules, &Existing, SplitHeads](const DocItem &Item, const size_t End, std::vector<LogicalLine> &Output) -> void {
			// 同じ本文世代の行内範囲に従う転写（分割で頭を作った行は，其の頭から転写する時だけ其の事実を移す）
			const size_t Begin = Output.size();
			for(size_t Idx = Item.Begin; Idx < End; ++Idx) {
				if(const std::string_view Line = GetLineOf(Item, Existing, Idx); Line.find_first_not_of(" \t\r") != std::string_view::npos) {
					Output.push_back(
						{ .Text = std::string(Line), .IsSplitHead = Idx < SplitHeads.size() && SplitHeads[Idx] && Line.data() == Existing[Idx].data() }
					);
				}
			}
			if(Begin < Output.size()) NormalizeItemHead(Rules, Item, Output[Begin].Text);
			// 終了
			return;
		};
		// 既存項目の全論理行を転写するローカル関数
		const auto Append = [&Result, &AppendLines](const DocItem &Item) -> void {
			// 既存項目の論理行の追加
			AppendLines(Item, Item.End, Result);
			// 終了
			return;
		};
		// 項目の指定の論理行から後に本文を持つ行が在るか
		const auto HasTextFrom = [&Existing](const DocItem &Item, const size_t From) -> bool {
			// 本文を持つ論理行の有無の返戻
			for(size_t Idx = From; Idx < Item.End; ++Idx) {
				if(GetLineOf(Item, Existing, Idx).find_first_not_of(" \t\r") != std::string_view::npos) return true;
			}
			// 本文を持つ論理行が無い事の返戻
			return false;
		};
		// 項目を種類毎に原文の順で分ける（整形仕様 8.4.9）
		// １つのドキュメントの中の項目の後の説明は其の項目の後に保ち，纏めた後のドキュメントの説明は説明へ繋げる
		// 最後の概要でない項目を置いた列（説明の中なら無い）
		std::vector<const DocItem *> *Tail = nullptr;
		for(const DocItem &Item : *Items) {
			// 寄せの順の位置（其の順に無い種類は順の長さ）
			size_t Position = Order.size();
			switch(Item.Kind) {
			case DocItemKind::Summary:
				// 概要を要素で表す形式は要素毎に読む為，概要の要素を先頭へ纏める
				if(Summary.Form == DocItemForm::XmlElement || !HasTextFrom(Item, Item.Begin)) {
					Append(Item);
					break;
				}
				// 纏めた後のドキュメントの最初の説明（整形仕様 8.4 の「ドキュメントの構造」）
				if(!Tail || Item.Begin && IsGroupHead[Item.Begin]) Append(Item);
				else Tail->push_back(&Item);
				break;
			case DocItemKind::Inline:
				// 其の形式で項目を始めない最上位の要素は，説明の中なら説明の中の，項目の後なら其の項目の後の原文の位置に置く
				if(Tail && !(Item.Begin && IsGroupHead[Item.Begin])) Tail->push_back(&Item);
				else Append(Item);
				break;
			case DocItemKind::Param:
			case DocItemKind::TypeParam:
				Params.push_back(&Item);
				break;
			case DocItemKind::Return:
				Position = OrderOf(Item, DocDescription::Return);
				break;
			case DocItemKind::Failure:
				Position = OrderOf(Item, DocDescription::Failure);
				break;
			case DocItemKind::ParamList:
				if(!ParamList) ParamList = &Item;
				else Other.push_back(&Item);
				break;
			case DocItemKind::NestedSig:
				Other.push_back(&Item);
				break;
			case DocItemKind::Other:
				Position = OrderOf(Item, DocDescription::Other);
				break;
			}
			// 名前を読めない仮引数・型仮引数の項目は，シグネチャに対応しない仮引数・型仮引数の項目と共に原文の順で置く（整形仕様 8.4.2，8.4.9）
			const bool IsUnnamedParam =
			Position < Order.size() && (Order[Position].Item == DocDescription::Param || Order[Position].Item == DocDescription::TypeParam);
			if(IsUnnamedParam) Params.push_back(&Item);
			// 戻値・失敗条件・其の他の項目は寄せの順の種類毎に，其の順に無い種類は其れ等の後へ原文の順で置く（整形仕様 8.4.9）
			const bool IsSorted =
			!IsUnnamedParam && (Item.Kind == DocItemKind::Return || Item.Kind == DocItemKind::Failure || Item.Kind == DocItemKind::Other);
			if(IsSorted) (Position < Order.size() ? Ordered[Position] : Other).push_back(&Item);
			// 仮引数・戻値の項目の後の説明は原文の順で寄せの順に無い種類の項目と共に置き，失敗条件・其の他の項目の後の説明は其の項目と共に置く
			if(IsSorted && Item.Kind != DocItemKind::Return) Tail = Position < Order.size() ? &Ordered[Position] : &Other;
			else if(Item.Kind != DocItemKind::Summary && Item.Kind != DocItemKind::Inline) Tail = &Other;
		}
		// 同期する定義の説明（区切子だけでない概要）の無いドキュメントは，タグの引数の有無に依らず，概要の位置へ空の論理行を１つ置く（整形仕様 8.3 の空のコメント行の例外）
		const bool NeedsSummary = Summary.Form != DocItemForm::XmlElement && !HasSummary;
		// 項目を加える形式（タグ・XML の要素・Swift の一覧の語で仮引数・戻値の項目を表す形式，整形仕様 8.4）
		const DocVocabularyEntry &ParamEntry = VocabularyOf(Rules.Vocabulary, DocDescription::Param);
		const DocItemForm ParamForm = ParamEntry.Form;
		const bool CanAddItems =
		ParamForm == DocItemForm::Tag || ParamForm == DocItemForm::XmlElement || ParamForm == DocItemForm::List;
		// Swift の `- Parameters:` のネストした行は，並べた後に採用形式の仮引数毎の項目の綴りへ揃え，本文を持たない見出を除く（整形仕様 8.4，8.5 の表のドキュメントの行）
		const bool ShouldRelabelParams = ParamList && ParamForm == DocItemForm::List;
		if(ShouldRelabelParams) {
			std::string_view Rest;
			Callout(Existing[ParamList->Begin], Rest);
			if(ParamList->End == ParamList->Begin + 1 && Rest.find_first_not_of(" \t:") == std::string_view::npos) ParamList = nullptr;
		}
		// 仮引数の項目の並びと，型仮引数の項目の並び（其々寄せの順の種類の位置へ置く，整形仕様 8.4.9）
		std::vector<LogicalLine> ParamLines, TypeParamLines;
		std::vector<bool> IsPlaced(Params.size(), false);
		// 型仮引数の項目か（名前を読めない物は綴りの種類で決める）を求めるローカル関数
		const auto IsTypeParamItem = [&Order, &OrderOf](const DocItem &Item) -> bool {
			// 読取済の型仮引数の項目か，型仮引数の種類の綴りの其の他の項目かの返戻
			return Item.Kind == DocItemKind::TypeParam ||
			Item.Kind == DocItemKind::Other && Order[OrderOf(Item, DocDescription::Other)].Item == DocDescription::TypeParam;
		};
		// 仮引数・型仮引数の項目を原文の行順に転写するローカル関数
		const auto AppendParam = [&](const size_t Idx) -> void {
			// 仮引数の項目の取得
			const DocItem &Item = *Params[Idx];
			std::vector<LogicalLine> &Output = IsTypeParamItem(Item) ? TypeParamLines : ParamLines;
			const size_t Begin = Output.size();
			AppendLines(Item, Item.End, Output);
			// ネストした行の名前の前への採用形式の綴りの付与
			if(std::string_view Rest; ShouldRelabelParams && Begin < Output.size() && Callout(Existing[Item.Begin], Rest) == Item.Name) {
				std::string_view Body = std::string_view(Existing[Item.Begin]).substr(2);
				SkipSpace(Body);
				Output[Begin].Text = std::string(ParamEntry.Prefix) + std::string(Body);
			}
			IsPlaced[Idx] = true;
			// 終了
			return;
		};
		// シグネチャの名前毎に項目列を引く為の項目名の１度のインデックス化
		using ParamItems = std::unordered_map<std::string_view, std::vector<size_t>>;
		ParamItems CoveredItems, MemberItems, TypeItems, CompletionItems;
		// 本文の説明名と仮引数全体の対応から，導入名毎の照合先を１度だけ定める
		std::unordered_map<uint32_t, std::string_view> WholeParams;
		for(const DocItem *const Item : Params) if(Item->ParamOrdinal) WholeParams.try_emplace(Item->ParamOrdinal, Item->Name);
		std::unordered_map<std::string_view, std::string_view> ParamAliases;
		if(!WholeParams.empty()) for(size_t Idx = 0; Idx < FunctionSig.ParamShapes.size(); ++Idx) {
			const ParamShape &Shape = FunctionSig.ParamShapes[Idx];
			const std::unordered_map<uint32_t, std::string_view>::const_iterator Whole = WholeParams.find(Shape.Ordinal);
			if(Whole == WholeParams.end()) continue;
			const size_t End =
			Idx + 1 < FunctionSig.ParamShapes.size() ? FunctionSig.ParamShapes[Idx + 1].NameBegin : FunctionSig.Params.size();
			for(size_t Name = Shape.NameBegin; Name < End; ++Name) ParamAliases.emplace(FunctionSig.Params[Name], Whole->second);
		}
		for(const std::string &Name : FunctionSig.Params) {
			const std::unordered_map<std::string_view, std::string_view>::const_iterator Alias = ParamAliases.find(Name);
			CoveredItems.try_emplace(Alias == ParamAliases.end() ? std::string_view(Name) : Alias->second);
		}
		for(const std::string &Name : FunctionSig.TypeParams) TypeItems.try_emplace(Name);
		if(Completion) for(const std::string &Name : Completion->Params) CompletionItems.try_emplace(Name);
		for(size_t Idx = 0; Idx < Params.size(); ++Idx) {
			if(Params[Idx]->Kind == DocItemKind::Param) {
				for(const std::string_view Part : Params[Idx]->Names) {
					if(const ParamItems::iterator Covered = CoveredItems.find(Part); Covered != CoveredItems.end()) Covered->second.push_back(Idx);
				}
				if(!Params[Idx]->Parent.empty()) MemberItems[Params[Idx]->Parent].push_back(Idx);
			}
			// `<名前>` と裸の名前を同じ型仮引数へ対応付け，同名項目の原文順を保存
			for(std::string_view TypeName : Params[Idx]->Names) {
				const bool IsBracketed = TypeName.starts_with('<') && TypeName.ends_with('>');
				if(IsBracketed) TypeName = TypeName.substr(1, TypeName.size() - 2);
				// 通常の仮引数と同名の裸のタグは値の説明を優先
				if(Params[Idx]->Kind != DocItemKind::TypeParam && !IsBracketed && CoveredItems.contains(TypeName)) continue;
				if(const ParamItems::iterator Type = TypeItems.find(TypeName); Type != TypeItems.end()) Type->second.push_back(Idx);
			}
		}
		// シグネチャ順の型仮引数の項目（説明を持つ同名項目も其の対象へ纏める）
		for(const std::string &Name : FunctionSig.TypeParams) for(const size_t Idx : TypeItems.at(Name)) if(!IsPlaced[Idx]) {
			AppendParam(Idx);
		}
		// シグネチャと対応しない囲んだ名前の項目は，既存の扱いと原文順を保持
		for(size_t Idx = 0; Idx < Params.size(); ++Idx) {
			if(!IsPlaced[Idx] && (Params[Idx]->Name.starts_with('<') || IsTypeParamItem(*Params[Idx]))) AppendParam(Idx);
		}
		// シグネチャ順の仮引数の項目（重複する名前は出現毎に対応し，メンバーの項目は親の後）
		std::unordered_set<std::string_view> PlacedWholeParams;
		std::unordered_map<std::string_view, size_t> RemainingParams, ParamPositions;
		for(const std::string &Name : FunctionSig.Params) ++RemainingParams[Name];
		for(const std::string &Name : FunctionSig.Params) {
			const std::unordered_map<std::string_view, std::string_view>::const_iterator Alias = ParamAliases.find(Name);
			const std::string_view DocName = Alias == ParamAliases.end() ? std::string_view(Name) : Alias->second;
			if(Alias != ParamAliases.end() && !PlacedWholeParams.insert(DocName).second) continue;
			const std::vector<size_t> &Covered = CoveredItems.at(DocName);
			const ParamItems::const_iterator Members = MemberItems.find(DocName);
			const size_t Remaining = --RemainingParams[Name];
			size_t &Next = ParamPositions[DocName];
			while(Next < Covered.size()) {
				const size_t Idx = Covered[Next++];
				if(IsPlaced[Idx]) continue;
				AppendParam(Idx);
				if(Remaining) break;
			}
			if(CanAddItems && Covered.empty() && (!Completion || CompletionItems.contains(Name))) {
				ParamLines.push_back({ .Text = NewParamLine(Rules, Name) });
			}
			if(Members != MemberItems.end()) {
				for(const size_t Idx : Members->second) if(!IsPlaced[Idx]) AppendParam(Idx);
				MemberItems.erase(Members);
			}
		}
		// シグネチャに対応しない既存の項目は除かず，其の順に置く（整形仕様 8.4）
		for(size_t Idx = 0; Idx < Params.size(); ++Idx) if(!IsPlaced[Idx]) AppendParam(Idx);
		// 寄せの順の種類の転写
		for(size_t Idx = 0; Idx < Order.size(); ++Idx) {
			switch(Order[Idx].Item) {
			case DocDescription::Param:
				// 既存の仮引数の項目の見出（除かない），又は新しい項目を並べる見出と項目
				if(ParamList) Append(*ParamList);
				else if(
					const std::string_view Header = VocabularyOf(Rules.Vocabulary, DocDescription::ParamList).Skeleton;
					!ParamLines.empty() && !Header.empty()
				) Result.push_back({ .Text = std::string(Header) });
				for(LogicalLine &Line : ParamLines) Result.push_back(std::move(Line));
				break;
			case DocDescription::TypeParam:
				// シグネチャの順に並べた型仮引数の項目
				for(LogicalLine &Line : TypeParamLines) Result.push_back(std::move(Line));
				break;
			case DocDescription::Return:
				// 既存の戻値の項目が無く，結果を持つ場合だけ雛形を補う（呼出結果が未確定なら加えない）
				if(CanAddItems && Ordered[Idx].empty() && FunctionSig.HasReturn && (!Completion || Completion->HasReturn)) {
					Result.push_back({ .Text = std::string(GetNewReturnLine(Rules)) });
				}
				break;
			default:
				break;
			}
			// 其の種類の既存の項目（戻値・失敗条件と其の他の種類）
			for(const DocItem *const Item : Ordered[Idx]) Append(*Item);
		}
		if(NeedsSummary) Result.emplace(Result.begin());
		// 寄せの順に無い種類の項目の転写
		for(const DocItem *const Item : Other) Append(*Item);
		// 論理行と分割の頭のマーカーの分離（分けて居なければマーカーを記録しない）
		std::vector<std::string> Lines;
		Lines.reserve(Result.size());
		if(ResultHeads) ResultHeads->clear();
		const bool HasHeads = ResultHeads && !SplitHeads.empty();
		for(LogicalLine &Line : Result) {
			Lines.push_back(std::move(Line.Text));
			if(HasHeads) ResultHeads->push_back(Line.IsSplitHead);
		}
		// 補正後の論理行列の返戻
		return Lines;
	}

	/**
	 * 既存項目の補完済の対象の記録関数
	 * 仮引数名の総バイト数 B と項目数 I に対し，ハッシュ操作の期待値で O(B + I)
	 * @param Items 同期で読んだ既存項目
	 * @param Coverage 区間間で共有する補完済の対象（名前を所有し，項目の寿命に依存しない）
	 * @throws std::bad_alloc 仮引数名と集合のメモリーを確保出来ない場合
	 * @throws std::length_error 名前と集合の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::CoverItems(const std::optional<std::vector<DocItem>> &Items, DocCoverage &Coverage) {
		// シグネチャの整合に使う項目から補完済の対象を共有
		if(Items) for(const DocItem &Item : *Items) {
			if(Item.Kind == DocItemKind::Return) Coverage.HasReturn = true;
			if(Item.Kind == DocItemKind::Param) for(const std::string_view Name : Item.Names) Coverage.Names.emplace(Name);
		}
		// 終了
		return;
	}

	/**
	 * 論理行の文毎の分割関数（整形仕様 8.3，8.4）
	 * 統合と纏めを済ませたドキュメントの論理行を，コード例・保護範囲の外の独立した後続文の開始位置で分ける
	 * 本文を字の参照で展開する論理行は分けず，正規化の段に委ねる
	 * 論理行の長さの和 N，行数 L とドキュメントの区間の数 G に対し O(N + L G)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param Lines ドキュメントの論理行（分けた行で置き換える）
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（分けた行数に従い移す）
	 * @param SplitHeads 分けた後の論理行毎の，分割で頭を作った行か（分けなければ変えない）
	 * @return 論理行を分けたら `true`
	 * @throws std::bad_alloc 論理行と位置のメモリーを確保出来ない場合
	 * @throws std::length_error 論理行又は位置の要素数が格納先の上限を超える場合
	 */
	bool DocCommentSynchronizer::SplitSentenceLines(
		const NotationRules &Rules,
		const std::optional<DocumentFormId> Form,
		const CommentStructure *const Previous,
		std::vector<std::string> &Lines,
		std::vector<size_t> &GroupStarts,
		std::vector<uint8_t> &SplitHeads
	) {
		const std::optional<DocReading> Reading = CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts);
		// 読めない本文と字の参照を展開する本文の返戻
		if(!Reading || Reading->Lines) return false;
		// 論理行を繋いだ本文で，括弧・クォートの対応を行を跨いで読み，ドキュメントの本文として文境界を求める（コード例の行は保護する）
		std::string Text;
		std::vector<unsigned char> Protected;
		std::vector<size_t> LineStarts;
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			if(Idx) {
				Text.push_back('\n');
				Protected.push_back(0);
			}
			LineStarts.push_back(Text.size());
			Text += Lines[Idx];
			const size_t Begin = Protected.size();
			if(Reading->Code[Idx]) Protected.insert(Protected.end(), Lines[Idx].size(), 1);
			else Protected.insert(Protected.end(), Reading->Protected[Idx].begin(), Reading->Protected[Idx].end());
			Protected.resize(Begin + Lines[Idx].size(), 0);
		}
		// 説明と各項目と元のドキュメントを夫々１つの本文として括弧・クォートの対応を決める（整形仕様 8.3）
		std::vector<size_t> BodyStarts { 0 };
		for(const std::pair<size_t, size_t> &Start : GetBodyStarts(Rules, Lines, Reading, GroupStarts)) {
			BodyStarts.push_back(LineStarts[Start.first] + Start.second);
		}
		// 論理行毎の後続文の開始位置（項目の読取が参照する論理行は，分けない時に変えない）
		std::vector<std::vector<size_t>> Positions(Lines.size());
		bool HasSplit = false;
		size_t Line = 0;
		for(const size_t Start : CommentNormalizer::GetSentenceStarts(Text, Protected, &Rules, BodyStarts)) {
			while(Line + 1 < LineStarts.size() && LineStarts[Line + 1] <= Start) ++Line;
			if(Reading->Code[Line] || Start == LineStarts[Line]) continue;
			Positions[Line].push_back(Start - LineStarts[Line]);
			HasSplit = true;
		}
		// 分ける位置の無い本文の返戻
		if(!HasSplit) return false;
		std::vector<std::string> Result;
		Result.reserve(Lines.size());
		// 分けた後の行の頭は原文の行頭でない為，正規化の段が列挙番号として読まない様に記録する（整形仕様 8.3）
		std::vector<uint8_t> Heads;
		Heads.reserve(Lines.size());
		std::vector<size_t> Starts(GroupStarts.size());
		size_t Group = 0;
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			while(Group < GroupStarts.size() && GroupStarts[Group] == Idx) Starts[Group++] = Result.size();
			size_t From = 0;
			// 分けた論理行は頭の区切子の除去の後の形で項目を読む（整形仕様 8.3.2）
			const auto AppendPart = [&](const size_t End) -> void {
				std::string_view Part = std::string_view(Lines[Idx]).substr(From, End - From);
				while(End < Lines[Idx].size() && !Part.empty() && (Part.back() == ' ' || Part.back() == '\t')) Part.remove_suffix(1);
				std::string &Added = Result.emplace_back(Part);
				if(From) {
					if(
						const std::pair<size_t, size_t> Range = CommentNormalizer::GetLeadingSeparators(
							Rules,
							Added,
							std::span<const unsigned char>(Protected).subspan(LineStarts[Idx] + From, Added.size()),
							{},
							false
						);
						Range.second < Added.size()
					) Added.erase(Range.first, Range.second - Range.first);
				}
				Heads.push_back(static_cast<bool>(From));
				// 終了
				return;
			};
			for(const size_t Pos : Positions[Idx]) {
				AppendPart(Pos);
				From = Pos;
			}
			AppendPart(Lines[Idx].size());
		}
		Lines = std::move(Result);
		SplitHeads = std::move(Heads);
		GroupStarts = std::move(Starts);
		// 分けた事の返戻
		return true;
	}

	/**
	 * 本文世代毎の項目を共有する説明の統合・整合関数
	 * 本文長 B，構造判定費用 I，項目整合費用 R に対し O(B + I + R)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param FunctionSig 実シグネチャ
	 * @param Lines 統合前のドキュメントの論理行
	 * @param Before ドキュメントの無い定義の直前の説明
	 * @param After ドキュメントより後の説明
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行（統合した行数に従い移す）
	 * @param SplitHeads 統合・整合後の論理行毎の，文毎の分割で頭を作った行か（分けなければ空）
	 * @param Completion 他の配置位置にも無い補完対象（無ければ実シグネチャ全体）
	 * @param Coverage 区間間で共有する補完済の対象（無ければ記録しない）
	 * @param IsOutsideBody 統合した論理行の内，其の形式でドキュメントの本文に入らない物（記号を保つ記法の行の儘置く物）の判定（無ければ全て本文）
	 * @return 統合・整合後の論理行
	 * @throws std::bad_alloc 本文と項目のメモリーを確保出来ない場合
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> DocCommentSynchronizer::SynchronizeLines(
		const NotationRules &Rules,
		const std::optional<DocumentFormId> Form,
		const CommentStructure *const Previous,
		const Signature &FunctionSig,
		std::vector<std::string> &&Lines,
		const std::vector<std::string> &Before,
		const std::vector<std::string> &After,
		std::vector<size_t> GroupStarts,
		std::vector<uint8_t> &SplitHeads,
		const Signature *const Completion,
		DocCoverage *const Coverage,
		const std::function<bool(std::string_view)> &IsOutsideBody
	) {
		// 宣言名で始めるドキュメント形式は項目を読まず，新しいドキュメントの概要を宣言名とする（整形仕様 8.4）
		if(VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Policy == DocStylePolicy::NameSummary) {
			// 正規化で内容の無い行に為る論理行（空白と区切子だけの物）かの判定（整形仕様 8.3.2）
			const auto IsBlank = [](const std::string &Line) -> bool {
				// 正規化で内容の無い行に為る論理行かの返戻
				return CommentNormalizer::IsSeparatorsOnly(Line);
			};
			// 説明の内容に為らない論理行（正規化で内容の無い行に為る物と，其の形式で本文に入らない物）かの判定（整形仕様 8.4.6 の「ドキュメント形式に従って読む」）
			const auto IsNotDescription = [&IsBlank, &IsOutsideBody](const std::string &Line) -> bool {
				// 説明の内容に為らない論理行かの返戻
				return IsBlank(Line) || IsOutsideBody && IsOutsideBody(Line);
			};
			// 説明の内容の無いドキュメント（新しい物を含む）は宣言名の概要で始め，統合する説明と本文に入らない論理行を其の後へ原文の順で置く
			const bool HasDescription = !std::ranges::all_of(Lines, IsNotDescription);
			Lines.insert(Lines.begin(), Before.begin(), Before.end());
			Lines.insert(Lines.end(), After.begin(), After.end());
			if(!HasDescription) {
				std::erase_if(Lines, IsBlank);
				Lines.insert(Lines.begin(), FunctionSig.Name);
			}
			// 統合した論理行の返戻
			return Lines;
		}
		// 本文の統合に依らず，同じシグネチャのインデックスを共有する
		DocParamIdx ParamIdx;
		std::optional<std::vector<DocItem>> Items =
		ParseItems(Rules, Lines, FunctionSig, CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts), ParamIdx, GroupStarts);
		if(!Before.empty() || !After.empty()) MergeDescription(Rules, Items, Before, After, Lines, GroupStarts);
		// 統合と纏めを済ませた本文を文毎の論理行へ分け（整形仕様 8.3），分けた後の本文で項目を読む（整形仕様 8.4）
		std::vector<uint8_t> Heads;
		if(SplitSentenceLines(Rules, Form, Previous, Lines, GroupStarts, Heads) || !Before.empty() || !After.empty()) {
			Items = ParseItems(Rules, Lines, FunctionSig, CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts), ParamIdx, GroupStarts);
		}
		// 開始・終了の対の概要の要素かの判定
		const auto IsSummaryPair = [](const DocItem &Item) -> bool {
			// 開始・終了の対の概要の要素かの返戻
			return Item.Kind == DocItemKind::Summary && Item.OpenLine != std::string_view::npos && !Item.IsSelfClosing &&
			Item.CloseLine != std::string_view::npos;
		};
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		// 概要を要素で表す形式で開始・終了の対の概要の要素が無いドキュメントは，説明の無い概要の要素を先頭へ加える（整形仕様 8.4.2）
		if(Items && Summary.Form == DocItemForm::XmlElement && std::ranges::none_of(*Items, IsSummaryPair)) {
			Lines.emplace(Lines.begin(), Summary.Skeleton);
			for(size_t &Start : GroupStarts) if(Start) ++Start;
			if(!Heads.empty()) Heads.insert(Heads.begin(), 0);
			Items = ParseItems(Rules, Lines, FunctionSig, CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts), ParamIdx, GroupStarts);
		}
		// 概要を要素で表す形式の最初の開始・終了の対の概要の要素が，正規化の後に内容を持たず別の論理行に跨る時は，其の対を１つの論理行とし内容の位置を空とする（整形仕様 2.3，8.3）
		if(Items && Summary.Form == DocItemForm::XmlElement) if(
			const std::vector<DocItem>::const_iterator Pair = std::ranges::find_if(*Items, IsSummaryPair);
			Pair != Items->end() && Pair->OpenLine < Pair->CloseLine
		) {
			const size_t OpenLine = Pair->OpenLine, CloseLine = Pair->CloseLine, OpenEnd = Pair->OpenOffset + 1;
			const size_t CloseStart = Pair->CloseOffset;
			// 内容の各論理行の部分が，空白と正規化で除く区切子だけか
			bool IsEmpty = std::ranges::none_of(
				GroupStarts,
				[OpenLine, CloseLine](const size_t Start) -> bool {
					// 対の中で始まる別のドキュメントの有無の返戻
					return Start > OpenLine && Start <= CloseLine;
				}
			);
			for(size_t Idx = OpenLine; IsEmpty && Idx <= CloseLine; ++Idx) {
				std::string_view Part = Lines[Idx];
				if(Idx == CloseLine) Part = Part.substr(0, CloseStart);
				if(Idx == OpenLine) Part = Part.substr(std::min(OpenEnd, Part.size()));
				const size_t First = Part.find_first_not_of(" \t\r"), Last = Part.find_last_not_of(" \t\r");
				IsEmpty = First == std::string_view::npos || CommentNormalizer::IsSeparatorsOnly(Part.substr(First, Last + 1 - First));
			}
			if(IsEmpty) {
				Lines[OpenLine] = Lines[OpenLine].substr(0, OpenEnd) + Lines[CloseLine].substr(CloseStart);
				Lines.erase(
					Lines.begin() + static_cast<std::ptrdiff_t>(OpenLine + 1),
					Lines.begin() + static_cast<std::ptrdiff_t>(CloseLine + 1)
				);
				if(!Heads.empty()) {
					Heads.erase(
						Heads.begin() + static_cast<std::ptrdiff_t>(OpenLine + 1),
						Heads.begin() + static_cast<std::ptrdiff_t>(CloseLine + 1)
					);
				}
				for(size_t &Start : GroupStarts) if(Start > CloseLine) Start -= CloseLine - OpenLine;
				Items = ParseItems(Rules, Lines, FunctionSig, CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts), ParamIdx, GroupStarts);
			}
		}
		// 整合で使う同じ項目の，区間間の補完判定への共有
		if(Coverage) CoverItems(Items, *Coverage);
		// 同じ項目を使った整合結果の返戻
		return ReconcileLogicalLines(Rules, Lines, FunctionSig, Items, Completion, GroupStarts, Heads, &SplitHeads, IsOutsideBody);
	}

	/**
	 * 同期しないドキュメントの同義の記法の統一関数
	 * 各ドキュメントを元の位置と項目の順で保ち，行形式の同じ入力のグループだけを１つのドキュメントとして読む
	 * 記録数 C，論理行の長さの和 B，所属判定の費用 T と項目の読取費用 Q に対し O(C + B + T + Q)
	 * @param Syntax 読取専用の正規化後の構文
	 * @param Comments 確定した説明対象と配置の位置を持つコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 記録又は本文のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::NormalizeTargetDocs(const SyntaxModel &Syntax, CommentRepository &Comments) {
		// 説明対象の所属の控えの無い構文の終了
		if(!Comments.TargetTables) return;
		TargetTables &Tables = *Comments.TargetTables;
		CommentRecordList &Records = Comments.Records;
		// 定義へ所属しない独立したドキュメントの記録の番号と，振分の作業列
		std::vector<size_t> Indices, Scratch;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			const CommentRecord &Record = Records[Idx];
			if(Record.Kind != CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before || Record.IsEmbeddedEdge) continue;
			const NodeId Target = Comments.DocTargets[Idx], Place = Comments.PlacementTargets[Idx];
			if(Place == NoNode || GetFactsOf(Syntax, Target, Tables).IsDef || Syntax.Is(Target, Role::Error)) continue;
			// 包む宣言を含めて定義へ所属するドキュメント（同期の段が扱う）と，エラーを持つ定義の全てのドキュメント（記法を保つ）の読飛
			if(const NodeId Def = GetDefOf(Syntax, Target, Tables); Def != NoNode) {
				if(Syntax.Is(Def, Role::Error) || Syntax.GetNode(Def).Facts.Has(ConstraintKind::ContainsError)) continue;
				NodeId Head = Def;
				for(
					NodeId Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Head);
					Head != Target && Wrapper != NoNode;
					Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Head)
				) Head = Wrapper;
				if(Head == Target) continue;
			}
			Indices.push_back(Idx);
		}
		// 既存の順を保てる列は共有し，其の他は固定幅の番号を下位の桁から安定して振分
		const auto Distribute = [&Indices, &Scratch]<typename Key>(const Key &KeyOf) -> void {
			// 既に目的の順に並ぶ列の保持
			if(std::ranges::is_sorted(Indices, std::less(), KeyOf)) return;
			Scratch.resize(Indices.size());
			for(size_t Shift = 0; Shift < static_cast<size_t>(std::numeric_limits<decltype(KeyOf(size_t()))>::digits); Shift += 8) {
				std::array<size_t, 256> Starts {};
				for(const size_t Idx : Indices) ++Starts[KeyOf(Idx) >> Shift & 0XFF];
				size_t Offset = 0;
				for(size_t &Start : Starts) {
					const size_t Count = Start;
					Start = Offset;
					Offset += Count;
				}
				for(const size_t Idx : Indices) Scratch[Starts[KeyOf(Idx) >> Shift & 0XFF]++] = Idx;
				Indices.swap(Scratch);
			}
			// 終了
			return;
		};
		Distribute(
			[&Records](const size_t Idx) -> size_t {
				// 原文での順の返戻
				return Records[Idx].OriginalOrder;
			}
		);
		Distribute(
			[&Comments](const size_t Idx) -> NodeId {
				// 配置先の返戻
				return Comments.PlacementTargets[Idx];
			}
		);
		Distribute(
			[&Comments](const size_t Idx) -> NodeId {
				// 説明対象の返戻
				return Comments.DocTargets[Idx];
			}
		);
		for(size_t PlaceBegin = 0; PlaceBegin < Indices.size();) {
			size_t PlaceEnd = PlaceBegin + 1;
			while(
				PlaceEnd < Indices.size() && Comments.DocTargets[Indices[PlaceEnd]] == Comments.DocTargets[Indices[PlaceBegin]] &&
				Comments.PlacementTargets[Indices[PlaceEnd]] == Comments.PlacementTargets[Indices[PlaceBegin]]
			) ++PlaceEnd;
			// １つのドキュメントを成す記録だけを同時に読む
			for(size_t Begin = PlaceBegin; Begin < PlaceEnd;) {
				size_t End = Begin + 1;
				const CommentRecord &First = Records[Indices[Begin]];
				if(!CommentRepository::IsBlockNotation(First.Notation) && First.Format.InputGroup != NoCommentGroup) while(End < PlaceEnd) {
					const CommentRecord &Next = Records[Indices[End]];
					if(CommentRepository::IsBlockNotation(Next.Notation) || Next.Format.InputGroup != First.Format.InputGroup) break;
					++End;
				}
				NormalizeLoneDoc(std::span<const size_t>(Indices).subspan(Begin, End - Begin), Records);
				Begin = End;
			}
			PlaceBegin = PlaceEnd;
		}
		// 終了
		return;
	}

	/**
	 * 埋込ドキュメントの記法を要する後続文の所属の分離関数
	 * 読取専用の文境界と共有するコード判定から分離し，句点・読点・空白の正規化はグループ確定後の段へ残す
	 * 処理系が宣言を読む頭部に置かれ得る記録の，行記法へ変えるとエンコーディング宣言の形に為る文はドキュメントへ取り込まず，前の説明文とは別の記録にする
	 * 記録数 C，対象本文長 N，文境界の収集費用 Q と固定した登録定義の照合費用 R に対し O(C + N + Q + R)
	 * @param Comments 分解した本文と其の共有構造を持つ記録
	 * @throws std::bad_alloc 記録・テキスト又は共有構造のメモリーを確保出来ない場合
	 * @throws std::length_error 記録・テキスト又は共有構造が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 */
	void DocCommentSynchronizer::SplitEmbedded(CommentRepository &Comments) {
		// 分離する記録と文境界の位置
		struct Partitions {
			size_t Record; // 分ける元の記録
			std::vector<size_t> Starts; // 後続文の開始位置
		};
		std::vector<Partitions> Selected;
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			const CommentRecord &Record = Comments.Records[Idx];
			const std::string &Text = Record.Text;
			if(
				Record.Notation != CommentNotation::RubyEmbeddedDocument || !Record.Format.CanBeEncodingHeader ||
				Text.find('\n') < Text.size() || Comments.GetOutputStructure().HasUnclosedCode(Idx)
			) continue;
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			const std::vector<size_t> Boundaries =
			CommentNormalizer::GetSentenceStarts(Text, Comments.GetOutputStructure().GetCodeMask(Idx));
			// 採用する `# ` の行記法は登録形だけを照合し，文毎の末尾の合成を省く
			if(
				std::vector<size_t> Starts = CommentRepository::GetRegisteredSentenceStarts(Rules.OutputForms.Conditions, Text, Boundaries);
				!Starts.empty()
			) Selected.push_back({ Idx, std::move(Starts) });
		}
		// 分離が不要な場合の終了
		if(Selected.empty()) return;
		CommentRecordList Split;
		Split.reserve(Comments.Records.size());
		for(size_t Idx = 0, Selection = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(Selection == Selected.size() || Selected[Selection].Record != Idx) {
				Split.push_back(std::move(Record));
				continue;
			}
			std::vector<size_t> &Starts = Selected[Selection++].Starts;
			Starts.push_back(Record.Text.size());
			// 元の本文と出力本文を分離片毎にコピーせず，確定した区間だけを複写する
			const std::string Text = std::move(Record.Text);
			Record.Text.clear();
			Record.Output.reset();
			size_t Begin = 0;
			for(const size_t End : Starts) {
				CommentRecord &Part = Split.emplace_back(Record);
				Part.Text = std::string_view(Text).substr(Begin, End - Begin);
				CommentRepository::ResolveOutput(Part);
				Begin = End;
			}
		}
		Comments.AnchorIdx.clear();
		Comments.Records = std::move(Split);
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>()), Comments.GetStructure())
		);
		// 終了
		return;
	}

	/**
	 * 確定済のコード行に依るドキュメントの種別と後続境界の確定関数（整形仕様 8.2，8.4）
	 * 何処にも所属しない前のメンバーのドキュメント（定義の本体の中の通常の文に付いた物，空に畳む本体の中の物と，項目の無いファイル・囲みの中の物）は，通常コメントへ変える
	 * 説明対象（前置の属性を含む）が確定済のコード行の途中から始まる独立したドキュメントは，通常の独立コメントへ変える
	 * 境界トークンがコード行の途中に為った独立した通常コメントは，其のコード行の先頭のトークンを後続境界とアンカーにする
	 * 見出の中かを置換の前のアンカーで判定する為，定義の見出の中から其の定義の頭へ移る物は置き換えず，本体の中から移る物は見出の中の物とする
	 * 記録数 C，ノード数 N，コードの断片数 A，説明対象・ラッパー・本体の判定費用 T，通常コメントへ変える記録の本文長の和 B に対し，ハッシュ操作の期待値で O(C + N + A + T + B)
	 * @param Syntax 読取専用の正規化後の構文
	 * @param Code 確定済のコード配置
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void DocCommentSynchronizer::SettleLineBoundaries(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		CommentRepository &Comments
	) {
		// 記録の無い場合の終了
		if(Comments.Records.empty()) return;
		Comments.Reindex();
		if(!Comments.TargetTables) Comments.TargetTables = TablesOf(Syntax, Comments.GetDocumentationSites());
		// 何処にも所属しない前のメンバーのドキュメント（定義の本体の中の通常の文に付いた物，空に畳む本体の中の物と，項目の無いファイル・囲みの中の物）の記法は，通常コメントへ変える（保護領域・型のメンバー・最上位の宣言の物は記法を保つ）
		for(CommentRecord &Record : Comments.Records) {
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			if(
				!CommentRepository::IsMemberDoc(Rules, Record) || !Record.Placement.IsEmptyBody && !Record.IsFromBody && (
					Record.Anchor != Syntax.GetRoot() && Record.Placement.Side != CommentPlacement::Inside ||
					Syntax.GetNamedChild(Record.Anchor, 0) != NoNode
				) && (
					!GetFactsOf(Syntax, Record.Anchor, *Comments.TargetTables).IsInDefBody ||
					GetDocTargetOf(Syntax, Record.Anchor, *Comments.TargetTables) != NoNode
				)
			) continue;
			CommentRepository::ConvertMemberDoc(Rules, Record);
			CommentRepository::ResolveOutput(Record);
		}
		const std::vector<NodeId> Targets = GetDocTargets(Syntax, Comments, &Comments.TargetTables);
		const std::vector<NodeId> Placed = PlacedTargets(Syntax, Code, Comments.GetRecords(), Targets);
		// 説明対象が行の途中から始まる独立したドキュメントの通常の独立コメントへの変更
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(Targets[Idx] == NoNode || Placed[Idx] != NoNode || Record.Kind != CommentKind::OwnLine || !IsDoc(Record)) continue;
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
			// ソース側に保持するドキュメントの形式は記法を変えない（整形仕様 5.6，8.4）
			if(!Plain || Rules.IsDocSrcOwned) continue;
			Record.Notation = Plain->Notation;
			Record.Format.InputDocument.reset();
			CommentRepository::ResolveOutput(Record);
		}
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		// 行頭のドキュメント化対象の定義の頭の直前に在る文中のドキュメントは，定義の開始を独立したコード行へ置く為，独立したドキュメントへ変える（整形仕様 2.2, 7.2.1, 8.1.2）
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(
				Targets[Idx] == NoNode || Record.Kind != CommentKind::Inline || Record.Placement.Side != CommentPlacement::Before ||
				Record.Placement.TokensBefore || !IsDoc(Record) || Record.Anchor >= Anchors.Nodes.size() ||
				!IsAtLineStart(Code, Record.Anchor) || !Syntax.Is(Targets[Idx], Role::DocumentedDef) ||
				!GetFactsOf(Syntax, Targets[Idx], *Comments.TargetTables).IsDef
			) continue;
			if(
				const NodeId Lead = SignatureExtractor::GetLeadOf(Syntax, Targets[Idx]);
				Lead >= Anchors.Nodes.size() || !Anchors.Nodes[Lead].IsPlaced || Anchors.Nodes[Lead].Start != Anchors.Nodes[Record.Anchor].Start
			) continue;
			Record.Kind = CommentKind::OwnLine;
		}
		// 境界を置き換える候補だけを集め，候補が無ければノードを走査しない
		std::vector<size_t> Candidates;
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			const CommentRecord &Record = Comments.Records[Idx];
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			if(
				Record.Kind != CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before || Record.IsEmbeddedEdge ||
				Record.Anchor >= Anchors.Nodes.size() || IsAtLineStart(Code, Record.Anchor) || IsDoc(Record) ||
				Rules.IsInnerDoc(Record.Notation)
			) continue;
			Candidates.push_back(Idx);
		}
		// 候補の無い場合の終了
		if(Candidates.empty()) return;
		// 確定済のコード行毎の先頭のトークン
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		std::vector<NodeId> LineHeads(Fragments.size(), NoNode);
		for(NodeId Node = 0; Node < Anchors.Nodes.size(); ++Node) {
			const NodeSpan &Span = Anchors.Nodes[Node];
			if(
				!Span.IsPlaced || Span.StartFragment >= Fragments.size() || Syntax.GetChildCount(Node) ||
				LineHeads[Span.StartFragment] != NoNode
			) continue;
			if(Span.Start == Fragments[Span.StartFragment].Start + Anchors.FragmentTabs[Span.StartFragment]) {
				LineHeads[Span.StartFragment] = Node;
			}
		}
		// 行毎に共有する，先頭のトークンから始まる最も外側の構文
		for(NodeId &Head : LineHeads) {
			if(Head == NoNode) continue;
			const uint32_t LineStart = Anchors.Nodes[Head].Start;
			for(NodeId Up = Syntax.GetParentOf(Head); Up != NoNode && Up < Anchors.Nodes.size(); Up = Syntax.GetParentOf(Up)) {
				if(!Anchors.Nodes[Up].IsPlaced || Anchors.Nodes[Up].Start != LineStart || Syntax.GetParentOf(Up) == NoNode) break;
				Head = Up;
			}
		}
		// 定義毎に共有する，包む宣言と前置の属性を含む頭の位置
		TargetTables &Tables = *Comments.TargetTables;
		using DefStarts = std::pair<uint32_t, uint32_t>; // 前置の属性と最外の宣言の開始位置（無は最大値）
		const uint32_t NoStart = std::numeric_limits<uint32_t>::max();
		std::unordered_map<NodeId, DefStarts> DefinitionStarts;
		const auto StartsOf = [&Syntax, &Anchors, &DefinitionStarts, NoStart](NodeId Def) -> DefStarts {
			// 定義の無い場合の返戻
			if(Def == NoNode) return { NoStart, NoStart };
			std::vector<NodeId> Path;
			DefStarts Starts { NoStart, NoStart };
			while(true) {
				if(
					const std::unordered_map<NodeId, DefStarts>::const_iterator Found = DefinitionStarts.find(Def);
					Found != DefinitionStarts.end()
				) {
					Starts = Found->second;
					break;
				}
				Path.push_back(Def);
				if(const NodeId Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Def); Wrapper != NoNode) {
					Def = Wrapper;
					continue;
				}
				if(const NodeId Lead = SignatureExtractor::GetLeadOf(Syntax, Def); Lead < Anchors.Nodes.size()) {
					Starts.first = Anchors.Nodes[Lead].Start;
				}
				if(Def < Anchors.Nodes.size()) Starts.second = Anchors.Nodes[Def].Start;
				break;
			}
			for(const NodeId Part : Path) DefinitionStarts.emplace(Part, Starts);
			// 同じラッパーの連鎖で共有する開始位置の返戻
			return Starts;
		};
		// 元のアンカー毎に共有する見出・本体への所属
		struct LinePosition {
			bool IsInHeader = false; // 行頭の定義の見出の中か
			bool IsInBody = false; // 行頭の定義の本体の中か
		};
		std::unordered_map<NodeId, LinePosition> Positions;
		for(const size_t Idx : Candidates) Positions.try_emplace(Comments.Records[Idx].Anchor);
		// 行頭の位置毎に，現在の祖先に在る最も内側の定義の所属を共有するスタック
		std::unordered_map<uint32_t, std::vector<bool>> Scopes;
		struct LineFrame {
			NodeId Node; // 訪れて居るノード
			uint32_t NextChild = 0; // 次に訪れる子の位置
			DefStarts Starts; // 此のノードが定義なら其の開始位置（其の他は最大値）
		};
		const auto Enter = [&Syntax, &Anchors, &LineHeads, &Tables, &StartsOf, &Positions, &Scopes, NoStart](
			const NodeId Node,
			const DefStarts ParentStarts
		) -> LineFrame {
			// 定義の直接の子から，其の部分木で共有する本体への所属を確定
			if(ParentStarts.first != NoStart || ParentStarts.second != NoStart) {
				const bool IsInBody = SignatureExtractor::IsDefBodyChild(Syntax, Node);
				if(ParentStarts.first != NoStart) Scopes[ParentStarts.first].back() = IsInBody;
				if(ParentStarts.second != NoStart && ParentStarts.second != ParentStarts.first) Scopes[ParentStarts.second].back() = IsInBody;
			}
			const DefStarts Starts =
			Syntax.Is(Node, Role::DocumentedDef) && GetFactsOf(Syntax, Node, Tables).IsDef ? StartsOf(Node) : DefStarts(NoStart, NoStart);
			if(Starts.first != NoStart) Scopes[Starts.first].push_back(false);
			if(Starts.second != NoStart && Starts.second != Starts.first) Scopes[Starts.second].push_back(false);
			if(const std::unordered_map<NodeId, LinePosition>::iterator Found = Positions.find(Node); Found != Positions.end()) {
				const NodeId Head = LineHeads[Anchors.Nodes[Node].StartFragment];
				if(Head != NoNode) {
					const uint32_t LineStart = Anchors.Nodes[Head].Start;
					const DefStarts HeaderStarts = StartsOf(GetDefOf(Syntax, Node, Tables));
					Found->second.IsInHeader = HeaderStarts.first == LineStart || HeaderStarts.second == LineStart;
					if(
						const std::unordered_map<uint32_t, std::vector<bool>>::const_iterator Scope = Scopes.find(LineStart);
						!Found->second.IsInHeader && Scope != Scopes.end() && !Scope->second.empty()
					) {
						Found->second.IsInBody = Scope->second.back();
						Found->second.IsInHeader = !Found->second.IsInBody;
					}
				}
			}
			// 子の走査で保持する位置の返戻
			return { Node, 0, Starts };
		};
		std::vector<LineFrame> Stack { Enter(Syntax.GetRoot(), DefStarts(NoStart, NoStart)) };
		while(!Stack.empty()) {
			LineFrame &Frame = Stack.back();
			if(Frame.NextChild < Syntax.GetChildCount(Frame.Node)) {
				const NodeId Child = Syntax.GetChild(Frame.Node, Frame.NextChild++);
				Stack.push_back(Enter(Child, Frame.Starts));
				continue;
			}
			if(Frame.Starts.first != NoStart) Scopes[Frame.Starts.first].pop_back();
			if(Frame.Starts.second != NoStart && Frame.Starts.second != Frame.Starts.first) Scopes[Frame.Starts.second].pop_back();
			Stack.pop_back();
		}
		// 確定した行頭と所属を各コメントへ適用
		for(const size_t Idx : Candidates) {
			CommentRecord &Record = Comments.Records[Idx];
			const NodeId Head = LineHeads[Anchors.Nodes[Record.Anchor].StartFragment];
			const LinePosition Position = Positions.at(Record.Anchor);
			if(Head == NoNode || Position.IsInHeader) continue;
			Record.Anchor = Head;
			Record.Placement.TokensBefore = 0;
			Record.IsFromBody = Position.IsInBody;
		}
		// 終了
		return;
	}

	/**
	 * 同期の後の記録毎の種別の判定関数（整形仕様 8.4，8.5）
	 * 記録を変えずに，既存ドキュメントとして認識する記録の説明対象と，確定した配置でドキュメントとして置く位置を記録毎に求める（置く位置の無い記録は通常コメント）
	 * 所属の確定が，同期の後の記録に対する同じ１回の判定を使う
	 * アンカーを移した記録も同じアンカーのインデックスで読む
	 * 記録数 C，`GetDocTargets` と `PlacedTargets` の費用の和 T に対し O(C + T)
	 * @param Syntax 読取専用の正規化後の構文
	 * @param Code 変更不能なコードの出力
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void DocCommentSynchronizer::RecognizeDocs(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments) {
		// アンカーを移した記録も読むアンカーのインデックスの再構築
		Comments.Reindex();
		// 説明対象と配置対象は，此の判定だけで値として記録（所属の控えは同じ構文の同期・静的解析も共有する）
		Comments.DocTargets = GetDocTargets(Syntax, Comments, &Comments.TargetTables);
		Comments.PlacementTargets = PlacedTargets(Syntax, Code, Comments.GetRecords(), Comments.DocTargets);
		// 終了
		return;
	}

	/**
	 * ドキュメントコメントの同期関数（整形仕様 4.4, 8.4, 8.5）
	 * シグネチャとの対応付で記録を同期し，確定済のコード配置に従ってドキュメントの位置と所属を確定する
	 * 構文正規化で除いたノードの記録数 R，記録の同期の費用 S と所属の確定の費用 G に対し平均 O(R + S + G)
	 * @param Syntax 正規化後の構文
	 * @param Code 変更不能なコードの出力
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 記録又はドキュメントのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	void DocCommentSynchronizer::Synchronize(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments) {
		// 工程の入口での中断の確認
		ParserAllocator::CheckInterruption();
		// 同期・説明対象の取得・所属の記録が共有する，構文正規化で除いた無名トークンの数
		Comments.CountRemovedTokens(Syntax);
		// 空の本体の閉じを含む行が定義の先頭なら，行前へ置く説明を同じ同期へ渡す
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		std::unordered_map<uint32_t, NodeId> LineDefs;
		for(const DocumentationSite &Site : Comments.GetDocumentationSites()) {
			const NodeId Lead = SignatureExtractor::GetLeadOf(Syntax, Site.Anchor);
			if(Lead < Anchors.Nodes.size() && Anchors.Nodes[Lead].IsPlaced && IsAtLineStart(Code, Lead)) {
				LineDefs.emplace(Anchors.Nodes[Lead].StartFragment, Lead);
			}
		}
		for(CommentRecord &Record : Comments.Records) {
			if(
				Record.Kind != CommentKind::OwnLine || !Record.Placement.IsEmptyBody || Record.Placement.Side != CommentPlacement::Before ||
				Record.Anchor >= Anchors.Nodes.size() || !Anchors.Nodes[Record.Anchor].IsPlaced ||
				CommentRepository::GetRulesOf(Record).IsInnerDoc(Record.Notation)
			) continue;
			const std::unordered_map<uint32_t, NodeId>::const_iterator Found = LineDefs.find(Anchors.Nodes[Record.Anchor].StartFragment);
			if(Found == LineDefs.end()) continue;
			Record.Anchor = Found->second;
			Record.Placement.IsEmptyBody = false;
			Record.Placement.TokensBefore = 0;
			Record.IsFromBody = true;
		}
		// 行の途中から始まる説明対象のドキュメントの通常コメントへの変更と，行の途中に為った後続境界の置換（統合・纏めの対象を決める前）
		SettleLineBoundaries(Syntax, Code, Comments);
		// シグネチャとの対応付
		SynchronizeRecords(Syntax, Code, Comments);
		// 同期の後の種別の判定を所属の確定が共有する
		RecognizeDocs(Syntax, Code, Comments);
		ConfirmGroups(Syntax, Comments);
		// 配置の段が構文を読まずに引く記録のアンカーの所属
		Comments.RecordMembership(Syntax);
		// 終了
		return;
	}

	/**
	 * ドキュメントコメントの生成と補正関数（整形仕様 8.4）
	 * 関数のシグネチャと既存のドキュメントを突合し，不足の仮引数・戻値の項目を補い余分を除く（説明文は保持する）
	 * 定義の直前の通常コメントはドキュメントの説明へ統合する
	 * D はシグネチャ抽出，記録の安定分割・所属判定，本文構造判定，項目統合・整合，本文の描画・コピーの費用を表す
	 * D には見出からコピーして再処理する記録の費用も含む
	 * 所属の取得費用 F，アンカー・見出の延照合数 A，原文の記録数 C，見出の開きとの比較で遡るトークン・祖先の延数 W，触れた記録の総数 K とドキュメント毎の処理費用の和 D に対し，ハッシュ操作の期待値で O(F + C + A + W + K log(K + 1) + D)
	 * @param Syntax 正規化後の構文
	 * @param Code 確定済のコード配置
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 記録又はドキュメントのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void DocCommentSynchronizer::SynchronizeRecords(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		CommentRepository &Comments
	) {
		// 投影で確定したアンカーのインデックスを共有する，初回の本文構造の確定
		if(!Comments.GetStructure()) {
			Comments.SetStructure(CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>())));
		}
		// 項目・コード例を読む前の，入力の論理行の頭の区切子の除去と行頭に出るコード例の開きの確定（整形仕様 8.3.2）
		CommentNormalizer::SettleLineHeads(Comments);
		// 記録の分離・差替に入る時点でアンカーのインデックスを無効化する
		Comments.AnchorIdx.clear();
		// 記録も同期する定義も無い場合の終了
		if(Comments.GetRecords().empty() && Comments.GetDocumentationSites().empty()) return;
		const ControlFlow Flow(Syntax);
		SplitEmbedded(Comments);
		// 組み直すドキュメントのグループ番号も，同じ記録の訪問で確定
		CommentGroupId NextGroup = 0;
		for(const CommentRecord &Record : Comments.Records) if(Record.Format.Group != NoCommentGroup) {
			NextGroup = std::max(NextGroup, Record.Format.Group + 1);
		}
		// ドキュメントの記法と項目書式の取得
		const NotationRules &Rules = Syntax.GetRules().Notation;
		// アンカー毎の作業中の先行の記録と最後に戻した順（最初に触れた時にリポジトリーから読む）
		struct LeadingRecords {
			std::vector<CommentRecord> Records; // 先行の記録
			size_t Added = 0; // 最後に戻した順（戻して居なければ０）
		};
		using LeadingMap = std::unordered_map<NodeId, LeadingRecords>; // アンカーから先行の記録への対応
		LeadingMap LeadingOf;
		std::vector<LeadingRecords *> Encountered;
		size_t AddCount = 0;
		// アンカーの作業中の先行の記録
		const auto LeadingAt = [&LeadingOf, &Encountered](const NodeId Anchor) -> LeadingRecords & {
			// 先行記録の格納先とアンカーの登録
			const std::pair<LeadingMap::iterator, bool> Inserted = LeadingOf.try_emplace(Anchor);
			if(Inserted.second) Encountered.push_back(&Inserted.first->second);
			// アンカーの先行の記録の返戻
			return Inserted.first->second;
		};
		// アンカーの先行の記録の取出
		const auto TakeLeading = [&LeadingOf](const NodeId Anchor) -> std::vector<CommentRecord> {
			// 先行記録の格納先の探索
			const LeadingMap::iterator Found = LeadingOf.find(Anchor);
			// 取り出した記録（記録の無いアンカーなら空）の返戻
			return Found == LeadingOf.end() ? std::vector<CommentRecord>() : std::exchange(Found->second.Records, {});
		};
		// アンカーへの先行の記録の追加（後の取出の対象にもする）
		const auto AddLeading = [&LeadingAt, &AddCount](const NodeId Anchor, std::vector<CommentRecord> &&Added) -> void {
			// 記録を戻さない場合の終了
			if(Added.empty()) return;
			LeadingRecords &Target = LeadingAt(Anchor);
			for(CommentRecord &Record : Added) {
				if(Record.Kind == CommentKind::OwnLine) Record.Anchor = Anchor;
				Record.Placement.Side = CommentPlacement::Before;
				Target.Records.push_back(std::move(Record));
			}
			Target.Added = ++AddCount;
			// 終了
			return;
		};
		// ノードを頭（ドキュメントのアンカーと其れを先頭に持つラッパー）又は見出の中に持つドキュメント化対象の定義を求める所属の控え
		if(!Comments.TargetTables) Comments.TargetTables = TablesOf(Syntax, Comments.GetDocumentationSites());
		TargetTables &Tables = *Comments.TargetTables;
		std::unordered_map<NodeId, std::pair<NodeId, uint32_t>> HeaderEntries;
		// 本体を包む例外処理も，最初の実本体の開き迄を同じ定義の見出として辿る
		for(const DocumentationSite &Site : Comments.GetDocumentationSites()) {
			for(NodeId Body = Syntax.GetFirstNamedChildWithRole(Site.Anchor, Role::DefBody); Body != NoNode;) {
				if(Syntax.IsTokenRole(Syntax.GetFirstEdge(Body).Leaf, Role::OpeningBraceToken)) {
					uint32_t Minimum = 0;
					if(Syntax.GetNamedChild(Body, 0) == NoNode) {
						const NodeId Close = Syntax.GetChild(Body, Syntax.GetChildCount(Body) - 1);
						if(Syntax.IsTokenRole(Close, Role::ClosingBraceToken)) {
							HeaderEntries.emplace(Close, std::pair<NodeId, uint32_t>(Body, Syntax.GetNode(Close).Idx));
						}
					}
					for(NodeId Entry = Syntax.GetNamedChild(Body, 0); Entry != NoNode; Entry = Syntax.GetNamedChild(Entry, 0)) {
						Minimum += Syntax.GetNode(Entry).Idx;
						HeaderEntries.emplace(Entry, std::pair<NodeId, uint32_t>(Body, Minimum));
					}
				}
				if(
					Syntax.IsTokenRole(Syntax.GetFirstEdge(Body).Leaf, Role::OpeningBraceToken) ||
					Syntax.IsWord(Syntax.GetChild(Body, 0), Word::ExprBody) || !Syntax.Is(Body, Role::TryStmt)
				) break;
				Body = Syntax.GetFirstNamedChildWithRole(Body, Role::DefBody);
			}
		}
		// アンカーの後の独立した通常コメントの同期対象の判定
		// 定義の頭・見出，又は見出に続く本体の前へ置く物の，同じ定義の先行コメント・見出内コメントへの取込（整形仕様 8.4，8.5）
		// 後置へ変えた語の後続を，其の構文の後に続く物として扱う為の探索
		// 空の本体の記録の除外
		const auto PlacedBefore = [&Syntax, &Tables](const NodeId Anchor) -> NodeId {
			// 空の本体の外の後続ノードの探索
			NodeId Up = Anchor, Next = Syntax.GetFollowingOf(Anchor);
			while(Next != NoNode && !Syntax.IsNamed(Next) && !Syntax.Is(Next, Role::CloserToken) && Syntax.GetParentOf(Up) != NoNode) {
				Next = Syntax.GetFollowingOf(Up = Syntax.GetParentOf(Up));
			}
			// 定義へ統合する位置の後続（開きのトークンの無い本体は本体の中の為に除く）か，統合しなければ `NoNode` の返戻
			return Next != NoNode && (
				GetDefOf(Syntax, Next, Tables) != NoNode || GetDefOf(Syntax, Anchor, Tables) != NoNode && Syntax.Is(Next, Role::DefBody) &&
				(Syntax.IsTokenRole(Syntax.GetFirstEdge(Next).Leaf, Role::OpeningBraceToken) || Syntax.Is(Next, Role::TryStmt)) &&
				Syntax.GetParentOf(Next) == GetDefOf(Syntax, Anchor, Tables)
			) ? Next : NoNode;
		};
		// 同期が所有する原文の記録
		CommentRecordList SrcRecords = std::move(Comments.Records);
		const std::span<CommentRecord> Records = SrcRecords;
		std::unordered_map<NodeId, NodeId> InnerAnchors;
		std::unordered_set<NodeId> OuterAnchors;
		// 見出の開きとの比較は正規化後の構文のトークンで数える為，投影が数えた後に構文正規化で除いたトークンを除く
		const CommentRepository::RemovedTokenCounts &Removed = Comments.RemovedTokens;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Records[Idx];
			if(Rules.IsInnerDoc(Record.Notation)) InnerAnchors[GetFactsOf(Syntax, Record.Anchor, Tables).Enclosing] = Record.Anchor;
			const std::unordered_map<NodeId, std::pair<NodeId, uint32_t>>::const_iterator Entry = HeaderEntries.find(Record.Anchor);
			const bool IsBeforeEntry = Record.Placement.Side == CommentPlacement::Before && Entry != HeaderEntries.end();
			const uint16_t Kept = IsBeforeEntry ? KeptTokensBefore(Syntax, Removed, Record.Anchor, Record.Placement.TokensBefore) : 0;
			const bool IsHeaderEntry = IsBeforeEntry && Kept >= Entry->second.second;
			if(
				Record.Kind != CommentKind::OwnLine || Record.Placement.IsEmptyBody && !IsHeaderEntry || Record.Placement.IsRemovedCaseBody ||
				Rules.IsInnerDoc(Record.Notation)
			) continue;
			if(Record.Placement.Side == CommentPlacement::After) {
				if(const NodeId Next = PlacedBefore(Record.Anchor); Next != NoNode) {
					Record.Anchor = Next;
					Record.Placement.Side = CommentPlacement::Before;
					Record.Placement.TokensBefore = 0;
				}
				continue;
			}
			// 開きより前から最初の子孫へ降ろされた説明を，本体の見出へ戻す
			if(IsHeaderEntry) {
				Record.Placement.TokensBefore = static_cast<uint16_t>(Kept - Entry->second.second);
				Record.Anchor = Entry->second.first;
			}
		}
		// 全先行記録のアンカー毎の所有権の移譲
		for(CommentRecord &Record : SrcRecords) if(Record.Placement.Side == CommentPlacement::Before) {
			if(IsMergeable(Record) && !Rules.IsInnerDoc(Record.Notation)) OuterAnchors.insert(Record.Anchor);
			LeadingAt(Record.Anchor).Records.push_back(std::move(Record));
		}
		// 説明する側毎の同期対象を同じ所属の控えから確定する
		struct SyncSite {
			const DocumentationSite *Site; // 定義の記法
			NodeId Anchor; // 説明を置く境界
			bool IsInner; // 囲む本体の説明か
		};
		std::vector<SyncSite> Sites;
		Sites.reserve(Comments.GetDocumentationSites().size() << 1);
		for(const DocumentationSite &Site : Comments.GetDocumentationSites()) {
			// 見出へ統合する定義は，最終所属の定義だけで骨格を作る
			if(const NodeId Def = GetDefOf(Syntax, Site.Anchor, Tables); Def != NoNode && Def != Site.Anchor) continue;
			const std::unordered_map<NodeId, NodeId>::const_iterator Found = InnerAnchors.find(Site.Anchor);
			const NodeId Inner = Found == InnerAnchors.end() ? NoNode : Found->second;
			const NodeId Outer = GetFactsOf(Syntax, Site.Anchor, Tables).Anchor;
			if(Inner == NoNode || Outer != NoNode && OuterAnchors.contains(Outer)) Sites.push_back({ &Site, Outer, false });
			if(Inner != NoNode) Sites.push_back({ &Site, Inner, true });
		}
		// 実行時に読まれる等，ソース側に保持するドキュメントの形式の定義は生成・同期しない（整形仕様 5.6，8.4）
		const bool IsSrcOwned = Rules.IsDocSrcOwned;
		// 全ての説明する側を同じ同期へ通す
		for(const SyncSite &Location : Sites) {
			const DocumentationSite &Site = *Location.Site;
			const NodeId Node = Site.Anchor;
			const CommentOutputForm *const NewForm = Rules.GetAdoptedFormOf(CommentUse::Doc, Location.IsInner);
			const bool CanCreate = NewForm && IsAtLineStart(Code, Location.Anchor);
			const std::string_view NewMarker = Location.IsInner ? std::string_view() : GetNewDocMarker(Rules);
			// ドキュメントを付けない定義，ソース側に保持するドキュメントの形式の定義と，シグネチャを確定出来ないエラーを持つ定義の読飛（整形仕様 8.4）
			if(!GetFactsOf(Syntax, Node, Tables).IsDef || IsSrcOwned || Syntax.GetNode(Node).Facts.Has(ConstraintKind::ContainsError)) {
				continue;
			}
			// 定義のアンカーと先行する記録
			NodeId Anchor = Location.Anchor;
			std::vector<CommentRecord> OldLeading = TakeLeading(Anchor);
			// アンカーを先頭に持つラッパーの先行コメントの探索
			for(
				NodeId Up = Anchor;
				!Location.IsInner && OldLeading.empty() && Syntax.GetParentOf(Up) != NoNode && !Syntax.GetNode(Up).Idx;
			) {
				Up = Syntax.GetParentOf(Up);
				OldLeading = TakeLeading(Up);
				if(!OldLeading.empty()) Anchor = Up;
			}
			// 独立コメントと既存ドキュメントを同期し，其の他の行末・文中のコメントは其の儘戻す
			const std::vector<CommentRecord>::iterator Split = std::stable_partition(
				OldLeading.begin(),
				OldLeading.end(),
				[&Rules, &Location](const CommentRecord &Comment) -> bool {
					// 同じ側の独立コメント又は同期する既存ドキュメントかの返戻
					return (Comment.Kind == CommentKind::OwnLine || IsMergeable(Comment)) && Rules.IsInnerDoc(Comment.Notation) == Location.IsInner;
				}
			);
			std::vector<CommentRecord> Others(std::make_move_iterator(Split), std::make_move_iterator(OldLeading.end()));
			OldLeading.erase(Split, OldLeading.end());
			// アンカー自身の先行記録の数（其の後は見出の記録のコピー）
			size_t LeadingCount = OldLeading.size();
			// 見出（前置の属性と本体の手前迄の子）の中の先行の独立したドキュメントとドキュメントへ統合し得る独立コメントのコピー（整形仕様 8.4 は行幅・最終テキストでの判断を禁じる為，構文から決める）
			// 元の記録は同期を確定する迄其のアンカーに残し，他の記録は元のアンカーの儘とする
			const auto OutputDocOf = [&Rules](const CommentRecord &Comment) -> std::optional<DocumentFormId> {
				// 出力記法でドキュメントと読む時のドキュメント形式の返戻
				return IsDoc(Comment) ? Rules.GetDocFormOf(CommentRepository::GetOutputNotationOf(Comment)) : std::nullopt;
			};
			std::optional<DocumentFormId> Container = NewForm ? Rules.GetDocFormOf(NewForm->Notation) : std::nullopt;
			for(const CommentRecord &Comment : OldLeading) if(const std::optional<DocumentFormId> Form = OutputDocOf(Comment)) {
				Container = Form;
			}
			// 説明対象（前置の属性を含む）が確定済のコード行の途中から始まる定義へは，通常コメントを統合しない（整形仕様 8.4）
			const bool IsLineHeadDef = Location.IsInner || IsAtLineStart(Code, Location.Anchor);
			// ドキュメントの記法で本文を保てない通常コメントは，統合せず原文の順に残す（整形仕様 8.4，8.5）
			const auto CanMergeInto = [&Rules, &Location, Container, IsLineHeadDef](const CommentRecord &Comment) -> bool {
				// 既存ドキュメント，又は囲みか同じ形式の行記法で本文を保てる統合し得る通常コメントかの返戻
				return IsMergeable(Comment) && (
					IsDoc(Comment) || IsLineHeadDef && (
						!Container || CommentRepository::CanFrame(Rules, CommentRepository::GetOutputTextOf(Comment)) ||
						CommentRepository::FindDocNotation(Rules, *Container, Location.IsInner, false).has_value()
					)
				);
			};
			// 見出の中のメンバー・仮引数・型仮引数へ所属するドキュメントか（整形仕様 8.1 の「既存ドキュメントの認識」）
			// ドキュメントを通常コメントと同じ記法で書く形式（Go の `//` 等）の見出の中のドキュメントは，見出の中の通常コメントとして定義へも所属し，定義へ所属させる（整形仕様 8.1 の「既存ドキュメントの認識」）
			const CommentOutputForm *const PlainForm = Rules.GetAdoptedFormOf(CommentUse::Plain),
			*const DocForm = Rules.GetAdoptedFormOf(CommentUse::Doc);
			const bool IsPlainDocForm = PlainForm && DocForm && PlainForm->Notation == DocForm->Notation;
			const auto IsPartDoc = [&Syntax, &Tables, Node, IsPlainDocForm](const CommentRecord &Comment) -> bool {
				// ドキュメントでない記録と，通常コメントと同じ記法で書く形式のドキュメントの返戻
				if(!IsDoc(Comment) || IsPlainDocForm) return false;
				// 定義と其れを包む宣言の範囲（見出の部分の祖先）
				NodeId Outer = Node;
				for(
					NodeId Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Outer);
					Wrapper != NoNode;
					Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Outer)
				) Outer = Wrapper;
				// 説明対象が定義・包む宣言自身か（定義から包む宣言迄の祖先に在るか）
				const NodeId Target = GetDocTargetOf(Syntax, Comment.Anchor, Tables);
				bool IsWhole = false;
				for(NodeId Up = Node; !IsWhole && Up != NoNode; Up = Up == Outer ? NoNode : Syntax.GetParentOf(Up)) IsWhole = Up == Target;
				// 説明対象が包む宣言の中に在るか
				NodeId Up = Target;
				while(Up != NoNode && Up != Outer) Up = Syntax.GetParentOf(Up);
				// 説明対象が定義の見出の部分（定義自身・包む宣言・説明対象の無い物を除く）かの返戻
				return !IsWhole && Up == Outer;
			};
			// 既に取り込んだ見出の記録の照合
			const auto IsHeaderTaken =
			[&OutputDocOf, &CanMergeInto, &IsPartDoc, &Syntax, &Tables, &Rules, &Location, Container, Node](const CommentRecord &Comment)
			-> bool {
				// ドキュメント形式と既存項目の照合
				const std::optional<DocumentFormId> Form = OutputDocOf(Comment);
				// 見出からドキュメントの側へ移す記録かの返戻
				return !Location.IsInner && !Rules.IsInnerDoc(Comment.Notation) &&
				(Comment.Kind == CommentKind::OwnLine || GetDefOf(Syntax, Comment.Anchor, Tables) == Node) && (!Form || Form == Container) &&
				CanMergeInto(Comment) && !IsPartDoc(Comment);
			};
			// 前置の属性（兄弟の装飾子等）と本体の手前迄の子と，波括弧で開く本体（本体の前に在る物だけを見る，開きのトークンの無い本体の前の物は本体の中）
			struct HeaderSelection {
				NodeId Anchor; // 説明を持つ見出のアンカー
				std::vector<size_t> Indices; // 見出に属する先行コメントの位置
			};
			std::vector<HeaderSelection> HeaderSelections;
			std::vector<NodeId> HeaderParts;
			NodeId Body = NoNode;
			for(NodeId Prefix = SignatureExtractor::GetLeadOf(Syntax, Node); Prefix != Node; Prefix = Syntax.GetNextNamedSibling(Prefix)) {
				HeaderParts.push_back(Prefix);
			}
			for(const NodeId Child : Syntax.GetChildrenOf(Node)) {
				if(IsHeaderEnd(Syntax, Node, Child)) {
					if(SignatureExtractor::IsDefBodyChild(Syntax, Child)) Body = Child;
					break;
				}
				HeaderParts.push_back(Child);
			}
			// 定義を包むテンプレート・公開宣言等の見出を同じ収集へ含める
			for(NodeId Part = Node; Part != Anchor && Part != NoNode;) {
				const NodeId Parent = SignatureExtractor::GetDocWrapperOf(Syntax, Part);
				if(Parent == NoNode || GetDefOf(Syntax, Parent, Tables) != Node) break;
				for(const NodeId Child : Syntax.GetChildrenOf(Parent)) if(!Syntax.HasNodeWithin(Child, Part)) HeaderParts.push_back(Child);
				Part = Parent;
			}
			// 見出の先行記録を持つアンカーの記録と，其の最初の原文順（説明対象の頭は見出の何れの記録よりも前）
			std::vector<LeadingRecords *> HeaderLeadings;
			std::optional<size_t> HeaderFirstOrder;
			// ノードの先行の記録の内，見出からドキュメントの側へ移す物のコピー
			const auto TakeHeader = [&](const NodeId Child) -> void {
				// 見出の先行記録の探索
				const LeadingMap::iterator Found = LeadingOf.find(Child);
				// 記録の無い見出の終了
				if(Found == LeadingOf.end() || Found->second.Records.empty()) return;
				LeadingRecords &Leading = Found->second;
				HeaderLeadings.push_back(&Leading);
				for(const CommentRecord &Record : Leading.Records) {
					HeaderFirstOrder = std::min(HeaderFirstOrder.value_or(Record.OriginalOrder), Record.OriginalOrder);
				}
				HeaderSelection Selection { Child, {} };
				for(size_t Idx = 0; Idx < Leading.Records.size(); ++Idx) {
					if(!IsHeaderTaken(Leading.Records[Idx])) continue;
					OldLeading.push_back(Leading.Records[Idx]);
					Selection.Indices.push_back(Idx);
				}
				if(!Selection.Indices.empty()) {
					HeaderSelections.push_back(std::move(Selection));
					Leading.Added = ++AddCount;
				}
				// 終了
				return;
			};
			// 定義自身とアンカーとの間のラッパーの先行記録の収集
			if(Node != Anchor) {
				TakeHeader(Node);
				for(NodeId Part = Syntax.GetParentOf(Node); Part != Anchor && Part != NoNode && GetDefOf(Syntax, Part, Tables) == Node;) {
					TakeHeader(Part);
					Part = Syntax.GetParentOf(Part);
				}
			}
			for(const NodeId Part : HeaderParts) {
				Core::SyntaxModel::HasStoppedTraversal(
					Syntax,
					Part,
					[&TakeHeader](const NodeId Child) -> WalkStep {
						// 見出の説明の取込
						TakeHeader(Child);
						// 子孫の走査を続ける事の返戻
						return WalkStep::Descend;
					}
				);
			}
			while(Body != NoNode) {
				const bool IsExprBody = Syntax.IsWord(Syntax.GetChild(Body, 0), Word::ExprBody);
				const bool HasOpening = Syntax.IsTokenRole(Syntax.GetFirstEdge(Body).Leaf, Role::OpeningBraceToken);
				if(HasOpening || Syntax.Is(Body, Role::TryStmt) || IsExprBody) TakeHeader(Body);
				// 本体を選ぶ条件付前処理の前の説明は，其の開始の語に対応付く
				if(Syntax.Is(Body, Role::PreprocBranch)) TakeHeader(Syntax.GetChild(Body, 0));
				// 式本体の最初のトークンより前の説明も，定義の前へ置く説明に含める
				if(IsExprBody) for(NodeId Part = Syntax.GetNamedChild(Body, 0); Part != NoNode; Part = Syntax.GetChild(Part, 0)) {
					TakeHeader(Part);
				}
				if(HasOpening || IsExprBody || !Syntax.Is(Body, Role::TryStmt)) break;
				Body = Syntax.GetFirstNamedChildWithRole(Body, Role::DefBody);
			}
			// ドキュメントを持つか（ソース側に保持したドキュメントは改変しない）
			if(
				const bool HasPresentationDoc = std::any_of(
					OldLeading.begin(),
					OldLeading.end(),
					[](const CommentRecord &Comment) -> bool {
						// 通常の説明のドキュメントコメントかの返戻
						return IsDoc(Comment);
					}
				); !CanCreate && !HasPresentationDoc
			) {
				OldLeading.erase(OldLeading.begin() + static_cast<std::ptrdiff_t>(LeadingCount), OldLeading.end());
				OldLeading.insert(OldLeading.end(), std::make_move_iterator(Others.begin()), std::make_move_iterator(Others.end()));
				AddLeading(Anchor, std::move(OldLeading));
				// 既存のコメントの復帰と次の定義への移行
				continue;
			}
			// 型・値の並替後も原文の順を保つ見出の説明の概要への統合
			StableOrder::ByKey(
				std::span(OldLeading).subspan(LeadingCount),
				[](const CommentRecord &Record) -> std::array<size_t, 1> {
					return { Record.OriginalOrder };
				}
			);
			// 同じ記録の訪問で所属・統合可否・原文順を確定し，区間毎の処理でも共有
			// 同期した記録の原文順は説明対象の頭の順（アンカー自身の最後の記録，無ければ見出の最初の記録の順）とし，見出から統合した記録の順に依らない（整形仕様 8.2，8.4）
			std::vector<uint8_t> AllIsDocs(OldLeading.size()), CanMerge(OldLeading.size());
			size_t HeadOrder = LeadingCount ? 0 : HeaderFirstOrder.value_or(std::numeric_limits<size_t>::max());
			std::optional<size_t> LastBoundary, LastDoc;
			for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) {
				const CommentRecord &Record = OldLeading[Idx];
				AllIsDocs[Idx] = IsDoc(Record);
				if(AllIsDocs[Idx]) LastDoc = Idx;
				CanMerge[Idx] = CanMergeInto(Record);
				if(Idx < LeadingCount) HeadOrder = std::max(HeadOrder, Record.OriginalOrder);
			}
			// 原文の入力のグループ毎に項目へ読めない説明（コード領域・説明の継承）は，統合すると後の既存の項目の読みを変える為，ドキュメントの記法で本文を保てない（整形仕様 8.4）
			// 項目へ読めない既存のドキュメントも，他の説明と統合すると後の説明が其の項目の続きに為る為，統合しない
			// 概要を要素で表す形式の通常コメントは，字を変えずに概要の要素の内容とした本文で読む（整形仕様 8.4）
			const DocVocabularyEntry &SummaryEntry = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
			bool HasUnreadableDoc = false;
			for(size_t Idx = 0; Idx < OldLeading.size();) {
				const CommentGroupId Group = OldLeading[Idx].Format.InputGroup;
				size_t End = Idx + 1;
				while(Group != NoCommentGroup && End < OldLeading.size() && OldLeading[End].Format.InputGroup == Group) ++End;
				if(CanMerge[Idx]) {
					std::vector<std::string> Lines;
					for(size_t Part = Idx; Part < End; ++Part) AppendLogicalLines(OldLeading[Part], Lines);
					if(SummaryEntry.Form == DocItemForm::XmlElement && !AllIsDocs[Idx] && !Lines.empty()) {
						Lines.front().insert(0, SummaryEntry.Prefix);
						Lines.back() += SummaryEntry.Suffix;
					}
					DocParamIdx ParamIdx;
					if(!ParseItems(Rules, Lines, Signature(), CodeLineStarts(Rules, Container, Lines), ParamIdx)) {
						HasUnreadableDoc = HasUnreadableDoc || AllIsDocs[Idx];
						std::fill(
							CanMerge.begin() + static_cast<std::ptrdiff_t>(Idx),
							CanMerge.begin() + static_cast<std::ptrdiff_t>(End),
							static_cast<uint8_t>(0)
						);
					}
				}
				Idx = End;
			}
			// 元から其の形式として読めないドキュメントが所属する定義は，自動同期を行わず全てのドキュメントの記法を保つ（整形仕様 8.4 の「同期を止める定義」）
			if(HasUnreadableDoc) {
				// 読めないドキュメントの入力記法を保つ出力の確定
				const auto KeepNotation = [](CommentRecord &Record) -> void {
					if(IsDoc(Record)) {
						Record.ShouldKeepNotation = true;
						CommentRepository::ResolveOutput(Record);
					}
					// 終了
					return;
				};
				for(CommentRecord &Record : OldLeading) KeepNotation(Record);
				for(LeadingRecords *const Leading : HeaderLeadings) for(CommentRecord &Record : Leading->Records) KeepNotation(Record);
				OldLeading.erase(OldLeading.begin() + static_cast<std::ptrdiff_t>(LeadingCount), OldLeading.end());
				OldLeading.insert(OldLeading.end(), std::make_move_iterator(Others.begin()), std::make_move_iterator(Others.end()));
				AddLeading(Anchor, std::move(OldLeading));
				// 既存のコメントの復帰と次の定義への移行
				continue;
			}
			// 通常コメントの括弧・クォートの対応を，記録を移す前の本文全体で確定
			const std::vector<std::vector<size_t>> AllDescriptionStarts =
			CommentNormalizer::GetStackedLineStarts(OldLeading, AllIsDocs, Comments.GetStructure());
			for(size_t Idx = 0; Idx < LeadingCount && Idx < OldLeading.size(); ++Idx) {
				const CommentRecord &Record = OldLeading[Idx];
				if(Record.Kind == CommentKind::OwnLine && !CanMerge[Idx] && !Record.IsEmbeddedEdge) LastBoundary = Idx;
			}
			// 項目へ読めない既存のドキュメントは其の入力のグループだけを区間とし，前後の説明と統合しない
			// 通常コメントは区間を分けず，ドキュメントの纏めを止めない（統合しない物は元の順で保つ，整形仕様 8.4）
			std::vector<size_t> RunEnds;
			for(size_t Idx = 1; LastDoc && LastBoundary && Idx <= *LastBoundary + 1 && Idx < OldLeading.size(); ++Idx) {
				const CommentRecord &Record = OldLeading[Idx], &Previous = OldLeading[Idx - 1];
				const bool IsSameGroup = Record.Format.InputGroup != NoCommentGroup && Record.Format.InputGroup == Previous.Format.InputGroup;
				if(
					Idx <= *LastBoundary && Record.Kind == CommentKind::OwnLine && AllIsDocs[Idx] && !CanMerge[Idx] && !Record.IsEmbeddedEdge &&
					!IsSameGroup || AllIsDocs[Idx - 1] && !CanMerge[Idx - 1] && Previous.Kind == CommentKind::OwnLine && !IsSameGroup
				) RunEnds.push_back(Idx);
			}
			RunEnds.push_back(OldLeading.size());
			// シグネチャの抽出（項目を読まない宣言名の形式で既存のコメントの無い定義は，概要の宣言名だけを取る）
			Signature FunctionSig;
			if(OldLeading.empty() && VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Policy == DocStylePolicy::NameSummary) {
				FunctionSig.Name = SignatureExtractor::GetNameOf(Syntax, Node);
			} else FunctionSig = SignatureExtractor::Extract(Syntax, Flow, Node);
			// 最後の統合可能な区間だけで骨格を補い，他の区間の整合で読んだ項目を共有
			// 定義へ直接続く独立した説明は，既存ドキュメントの無い最後の区間でも統合する
			// 項目へ読めない最後の既存ドキュメントの後の説明は，同じ対象へ別のドキュメントを重ねず元の位置に保つ
			bool HasFinalDescription = false;
			for(
				size_t Idx = RunEnds.size() > 1 ? RunEnds[RunEnds.size() - 2] : 0;
				(!LastDoc || CanMerge[*LastDoc]) && Idx < OldLeading.size();
				++Idx
			) {
				if(
					const CommentRecord &Record = OldLeading[Idx];
					Record.Kind == CommentKind::OwnLine && CanMerge[Idx] && !AllIsDocs[Idx] && !Record.IsEmbeddedEdge
				) HasFinalDescription = true;
			}
			const size_t CompletionRun = LastDoc && !HasFinalDescription ?
			static_cast<size_t>(std::upper_bound(RunEnds.begin(), RunEnds.end(), *LastDoc) - RunEnds.begin()) :
			RunEnds.size() - 1;
			DocCoverage Coverage;
			const size_t TotalLeading = OldLeading.size();
			std::vector<CommentRecord> AllLeading = std::move(OldLeading), SyncedLeading;
			bool HasSynchronized = false;
			for(size_t Run = 0; Run < RunEnds.size(); ++Run) {
				const size_t Start = Run ? RunEnds[Run - 1] : 0, End = RunEnds[Run];
				const size_t OwnCount = LeadingCount > Start ? std::min(LeadingCount, End) - Start : 0;
				std::vector<CommentRecord> OldLeading;
				if(RunEnds.size() == 1) OldLeading = std::move(AllLeading);
				else {
					OldLeading.assign(
						std::make_move_iterator(AllLeading.begin() + static_cast<std::ptrdiff_t>(Start)),
						std::make_move_iterator(AllLeading.begin() + static_cast<std::ptrdiff_t>(End))
					);
				}
				const auto RestoreAsIs = [&] -> void {
					// 見出のコピーを除き，区間内の原文の記録を復元
					OldLeading.erase(OldLeading.begin() + static_cast<std::ptrdiff_t>(OwnCount), OldLeading.end());
					if(RunEnds.size() == 1) SyncedLeading = std::move(OldLeading);
					else {
						SyncedLeading.insert(
							SyncedLeading.end(),
							std::make_move_iterator(OldLeading.begin()),
							std::make_move_iterator(OldLeading.end())
						);
					}
					// 終了
					return;
				};
				const std::span<const uint8_t> IsDocs = std::span<const uint8_t>(AllIsDocs).subspan(Start, End - Start);
				const std::span<const std::vector<size_t>> DescriptionStarts =
				std::span<const std::vector<size_t>>(AllDescriptionStarts).subspan(Start, End - Start);
				if(
					Run != CompletionRun && !std::ranges::any_of(
						IsDocs,
						[](const uint8_t HasDoc) -> bool {
							// 既存の同期対象の有無の返戻
							return HasDoc;
						}
					)
				) {
					RestoreAsIs();
					continue;
				}
				// 行形式のドキュメントの行か（通常コメントと同じ記法で書く形式の見出の中の物は，見出の通常コメントとして原文の順で統合する，整形仕様 8.4.5）
				const auto IsDocLineAt = [&OldLeading, IsDocs, IsPlainDocForm, OwnCount](const size_t Idx) -> bool {
					// ドキュメントの記号を持つ説明のコメントかの返戻
					return IsDocs[Idx] && !GetDocLineMarker(OldLeading[Idx]).empty() && (Idx < OwnCount || !IsPlainDocForm);
				};
				// 新しいドキュメントの位置（対象の定義の直前）
				const size_t NewAt = OwnCount;
				// アンカー自身の最後の囲ドキュメント，又は見出から移した最初の囲ドキュメントの選択（一般の囲みをドキュメントに使う形式と，処理系が読む専用ドキュメントの保持を含む）
				size_t DocIdx = OldLeading.size();
				for(size_t Idx = 0; Idx < OwnCount; ++Idx) {
					if(IsDocs[Idx] && CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(OldLeading[Idx]))) DocIdx = Idx;
				}
				// 本文が囲みを閉じる記号を含む為に行形式で保つドキュメントも，同期後の格納先とする（整形仕様 8.5，8.6）
				for(size_t Idx = DocIdx < OwnCount ? DocIdx + 1 : 0; Idx < OwnCount; ++Idx) {
					if(CommentRepository::IsBlockLineDoc(OldLeading[Idx])) DocIdx = Idx;
				}
				for(size_t Idx = OwnCount; DocIdx == OldLeading.size() && Idx < OldLeading.size(); ++Idx) if(IsDocBlock(OldLeading[Idx])) {
					DocIdx = Idx;
				}
				// 独立ドキュメントを先に選び，其の格納先へ文中の記録を移さない
				for(
					size_t Idx = 0;
					Idx < OldLeading.size() && (DocIdx == OldLeading.size() || OldLeading[DocIdx].Kind != CommentKind::OwnLine);
					++Idx
				) {
					if(
						IsDocs[Idx] && OldLeading[Idx].Kind == CommentKind::OwnLine && (
							CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(OldLeading[Idx])) ||
							CommentRepository::IsBlockLineDoc(OldLeading[Idx])
						)
					) DocIdx = Idx;
				}
				// 独立ドキュメントが無ければ，既存の文中ドキュメントを補完先とする
				for(size_t Idx = 0; DocIdx == OldLeading.size() && Idx < OldLeading.size(); ++Idx) {
					if(IsDocs[Idx] && OldLeading[Idx].Kind != CommentKind::OwnLine) DocIdx = Idx;
				}
				const bool IsInlineDoc = DocIdx < OldLeading.size() && OldLeading[DocIdx].Kind != CommentKind::OwnLine;
				// 行形式のドキュメントの行の添字（アンカー自身の物，見出の行から移した物の順）
				std::vector<size_t> DocLines;
				for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) if(IsDocLineAt(Idx)) DocLines.push_back(Idx);
				// 通常コメントと同じ記法で書く形式では，定義の前のドキュメントの行の間にコードを挟まずに在る独立した行は，記法を保つ同じドキュメントの行とする（整形仕様 8.4.6）
				if(IsPlainDocForm && DocLines.size() > 1 && DocLines.back() < OwnCount) {
					std::vector<size_t> Run;
					for(size_t Pos = 0; Pos + 1 < DocLines.size(); ++Pos) {
						Run.push_back(DocLines[Pos]);
						const CommentGroupId Pairing = OldLeading[DocLines[Pos]].Format.PairingGroup;
						if(Pairing == NoCommentGroup || OldLeading[DocLines[Pos + 1]].Format.PairingGroup != Pairing) continue;
						for(size_t Idx = DocLines[Pos] + 1; Idx < DocLines[Pos + 1]; ++Idx) {
							if(
								const CommentRecord &Record = OldLeading[Idx];
								Record.Kind == CommentKind::OwnLine && !Record.IsEmbeddedEdge && Record.Format.PairingGroup == Pairing &&
								!CommentRepository::IsBlockNotation(Record.Notation)
							) Run.push_back(Idx);
						}
					}
					Run.push_back(DocLines.back());
					DocLines = std::move(Run);
				}
				// 概要を要素で表す形式は纏めを行わず，最後のドキュメント（同じ入力のグループの行）だけを同期の対象とする（整形仕様 8.4）
				if(VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Form == DocItemForm::XmlElement && !DocLines.empty()) {
					const CommentGroupId LastGroup = OldLeading[DocLines.back()].Format.InputGroup;
					std::erase_if(
						DocLines,
						[&OldLeading, LastGroup, Last = DocLines.back()](const size_t Idx) -> bool {
							// 最後のドキュメントの行でない事の返戻
							return Idx != Last && (LastGroup == NoCommentGroup || OldLeading[Idx].Format.InputGroup != LastGroup);
						}
					);
				}
				// 既存の囲ドキュメント・既存の行形式のドキュメント・新しいドキュメントの書式の順に依る出力記法の選択
				const bool IsBlock = DocIdx < OldLeading.size() || DocLines.empty() && NewMarker.empty();
				// 同じ説明対象・ドキュメント形式の囲みの記録（見出内も含め，原文順へ揃える）
				std::vector<size_t> DocBlocks;
				if(IsBlock) {
					const std::optional<DocumentFormId> BlockForm = DocIdx < OldLeading.size() ? OutputDocOf(OldLeading[DocIdx]) : Container;
					// 既存ドキュメントの項目を，位置と種別に依らず同じシグネチャへ対応付ける
					for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) {
						if(
							IsDocs[Idx] && OutputDocOf(OldLeading[Idx]) == BlockForm &&
							OldLeading[Idx].Kind == (IsInlineDoc ? OldLeading[DocIdx].Kind : CommentKind::OwnLine) && (
								!IsInlineDoc || OldLeading[Idx].Anchor == OldLeading[DocIdx].Anchor &&
								OldLeading[Idx].Placement.TokensBefore == OldLeading[DocIdx].Placement.TokensBefore &&
								OldLeading[Idx].Format.ShouldSeparateLogicalLines == OldLeading[DocIdx].Format.ShouldSeparateLogicalLines
							)
						) DocBlocks.push_back(Idx);
					}
					StableOrder::ByKey(
						std::span(DocBlocks),
						[&OldLeading](const size_t Idx) -> std::array<size_t, 1> {
							return { OldLeading[Idx].OriginalOrder };
						}
					);
					// 概要を要素で表す形式は纏めを行わず，定義へ所属する最後のドキュメントだけを同期の対象とする（整形仕様 8.4）
					if(VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Form == DocItemForm::XmlElement && DocBlocks.size() > 1) {
						DocBlocks.erase(DocBlocks.begin(), DocBlocks.end() - 1);
					}
				}
				// 概要を要素で表す形式で同期の対象としない其の他のドキュメントは，元の位置と記法を保つ（整形仕様 8.4.6）
				if(VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Form == DocItemForm::XmlElement) {
					const std::vector<size_t> &Synced = IsBlock ? DocBlocks : DocLines;
					for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) {
						if(!IsDocs[Idx] || std::ranges::find(Synced, Idx) != Synced.end()) continue;
						OldLeading[Idx].ShouldKeepNotation = true;
						CommentRepository::ResolveOutput(OldLeading[Idx]);
					}
				}
				// 定義の前に在る纏めるドキュメントの最後の記録（纏めた物の置場で，此れより前の通常コメントは統合しない）と，見出の中の纏めるドキュメントの有無
				std::optional<size_t> LastOwnDoc;
				bool HasHeaderDoc = false;
				for(const size_t Idx : IsBlock ? DocBlocks : DocLines) {
					if(Idx < OwnCount) LastOwnDoc = std::max(LastOwnDoc.value_or(Idx), Idx);
					else HasHeaderDoc = true;
				}
				// 見出の中のドキュメントと纏める時は，定義の前の最後のドキュメントより後の通常コメントも纏める物の間の物として統合せず，纏めた物を其れ等の後（定義の直前）に置く
				const size_t DocAt = HasHeaderDoc ? NewAt : LastOwnDoc.value_or(NewAt);
				// 統合出来ない記録を挟まず定義へ続く独立コメントの最初（整形仕様 8.4）
				size_t RunStart = NewAt;
				while(
					End == TotalLeading && !IsInlineDoc && RunStart && OldLeading[RunStart - 1].Kind == CommentKind::OwnLine &&
					CanMerge[Start + RunStart - 1]
				) --RunStart;
				// 其の中でドキュメントへ統合する通常コメント（ドキュメントの手前に統合出来ない記録が挟まれば統合しない）と，ドキュメントより前と後の物の論理行
				// 定義の前の最後のドキュメントより前の通常コメント（纏める物の間の物を含む）は統合せず，元の順で纏めた物の前に保つ
				// 同期へ取り込まない空の縁の所属記録からの除去
				std::vector<bool> IsMerged(OldLeading.size());
				for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) IsMerged[Idx] = OldLeading[Idx].IsEmbeddedEdge;
				for(const size_t Idx : DocBlocks) IsMerged[Idx] = true;
				std::vector<std::string> Before, After;
				for(
					size_t Idx = LastOwnDoc ? *LastOwnDoc + 1 : RunStart;
					(!LastOwnDoc || *LastOwnDoc >= RunStart && !HasHeaderDoc) && Idx < NewAt;
					++Idx
				) {
					if(IsDocs[Idx] || OldLeading[Idx].IsEmbeddedEdge) continue;
					IsMerged[Idx] = true;
					AppendDescriptionLines(OldLeading[Idx], DescriptionStarts[Idx], LastOwnDoc ? After : Before);
				}
				// 同期を確定した見出の記録の元のアンカーからの除去（コピーはドキュメントへ統合するかアンカーの先行コメントへ移す）
				if(End == TotalLeading) for(const HeaderSelection &Selection : HeaderSelections) {
					std::vector<CommentRecord> &Leading = LeadingAt(Selection.Anchor).Records;
					size_t Taken = 0, Kept = 0;
					for(size_t Idx = 0; Idx < Leading.size(); ++Idx) {
						if(Taken < Selection.Indices.size() && Selection.Indices[Taken] == Idx) ++Taken;
						else {
							if(Kept != Idx) Leading[Kept] = std::move(Leading[Idx]);
							++Kept;
						}
					}
					Leading.resize(Kept);
				}
				// シグネチャと同期後の記録
				Signature Completion = Run == CompletionRun ? FunctionSig : Signature(), NoCompletion;
				DocParamIdx ParamIdx;
				for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) {
					CommentRecord &Record = OldLeading[Idx];
					if(!IsDocs[Idx] || Record.Kind == CommentKind::OwnLine || IsMerged[Idx]) continue;
					// 同じ対象でも異なる境界のドキュメントは，本文だけを同期して配置を保つ
					std::vector<std::string> Lines;
					AppendLogicalLines(Record, Lines);
					const std::optional<std::vector<DocItem>> Items =
					ParseItems(Rules, Lines, FunctionSig, CodeLineStarts(Rules, Container, Lines, Comments.GetStructure()), ParamIdx);
					CoverItems(Items, Coverage);
					const std::vector<std::string> NewLines = ReconcileLogicalLines(Rules, Lines, FunctionSig, Items, &NoCompletion);
					AssignDocBody(NewLines, std::span<const uint8_t>(), Record);
					Record.Format.HasSummaryPlaceholder = !NewLines.empty() && NewLines.front().empty();
					Record.StructureIndex.reset();
				}
				std::erase_if(
					Completion.Params,
					[&Coverage](const std::string &Name) -> bool {
						// 別の境界の既存項目を重複補完しない事の返戻
						return Coverage.Names.contains(Name);
					}
				);
				Completion.HasReturn = Completion.HasReturn && !Coverage.HasReturn;
				std::vector<CommentRecord> NewLeading;
				// 見出の独立した通常コメントは，纏める前の各ドキュメントの説明を繋げた物の末尾へ原文の順で統合する（整形仕様 8.4.4，8.4.5）
				size_t HeaderNext = OwnCount;
				// 見出の指定の位置より前の説明の論理行の取出
				const auto TakeHeaderDescriptions = [&OldLeading, DescriptionStarts, &IsMerged, &HeaderNext](
					const size_t Limit,
					const std::function<bool(size_t)> &IsDescription,
					std::vector<std::string> &Taken
				) -> void {
					// 統合する見出の説明の論理行の追加
					for(; HeaderNext < Limit; ++HeaderNext) if(IsDescription(HeaderNext)) {
						AppendDescriptionLines(OldLeading[HeaderNext], DescriptionStarts[HeaderNext], Taken);
						IsMerged[HeaderNext] = true;
					}
					// 終了
					return;
				};
				// ドキュメントへ統合する最初の記録の括弧・クォートの対応の単位（整形仕様 8.3，統合する記録が無ければ単位を持たない）
				const auto MergedPairingGroup = [&OldLeading, &IsMerged](const std::span<const size_t> Sources) -> CommentGroupId {
					size_t First = OldLeading.size();
					for(size_t Idx = 0; Idx < OldLeading.size() && First == OldLeading.size(); ++Idx) {
						if(IsMerged[Idx] && !OldLeading[Idx].IsEmbeddedEdge) First = Idx;
					}
					for(const size_t Idx : Sources) First = std::min(First, Idx);
					// 最初の記録の単位の返戻
					return First < OldLeading.size() ? OldLeading[First].Format.PairingGroup : NoCommentGroup;
				};
				// ドキュメントの記法に応じた新しい先行記録の組立
				if(IsBlock) {
					std::vector<std::string> ExistingLines;
					// ドキュメントの説明を残す為，項目の整合前に論理行へ分解
					std::vector<size_t> GroupStarts;
					CommentGroupId LastGroup = NoCommentGroup;
					// 統合する見出の説明（ドキュメントへ統合しない文中の格納先なら見出の説明を統合しない）
					const auto IsHeaderDescription = [&OldLeading, &IsMerged, IsInlineDoc](const size_t Idx) -> bool {
						// 未統合の独立した記録かの返戻
						return !IsMerged[Idx] && !IsInlineDoc && OldLeading[Idx].Kind == CommentKind::OwnLine;
					};
					for(const size_t Idx : DocBlocks) {
						const CommentRecord &Record = OldLeading[Idx];
						if(
							(GroupStarts.empty() || GroupStarts.back() != ExistingLines.size()) && (
								CommentRepository::IsBlockNotation(Record.Notation) || Record.Format.InputGroup == NoCommentGroup ||
								Record.Format.InputGroup != LastGroup
							)
						) GroupStarts.push_back(ExistingLines.size());
						AppendLogicalLines(Record, ExistingLines);
						LastGroup = CommentRepository::IsBlockNotation(Record.Notation) ? NoCommentGroup : Record.Format.InputGroup;
					}
					// 見出の最後のドキュメントより後の説明を直前の説明の後へ纏めて統合
					TakeHeaderDescriptions(OldLeading.size(), IsHeaderDescription, After);
					// 整合した論理行と描画するドキュメントの記録
					std::vector<uint8_t> SplitHeads;
					const std::vector<std::string> NewLines = SynchronizeLines(
						Rules,
						Container,
						Comments.GetStructure(),
						FunctionSig,
						std::move(ExistingLines),
						Before,
						After,
						std::move(GroupStarts),
						SplitHeads,
						&Completion,
						RunEnds.size() > 1 ? &Coverage : nullptr
					);
					// 格納先と，異なる境界の記録へ同じ本文の組立規則を適用
					CommentRecord DocAttach { {}, { CommentPlacement::Before }, 0 };
					AssignDocBody(NewLines, SplitHeads, DocAttach);
					// 既存のドキュメントの入力の記法と正規化のグループの保持（出力記法は整形仕様 8.5 で選ぶ）
					if(DocIdx < OldLeading.size()) {
						const CommentRecord &Original = OldLeading[DocIdx];
						DocAttach.Notation = Original.Notation;
						DocAttach.Format.Group = Original.Format.Group;
						DocAttach.Format.CanBeEncodingHeader = Original.Format.CanBeEncodingHeader;
						DocAttach.Format.ShouldSeparateLogicalLines = Original.Format.ShouldSeparateLogicalLines;
						if(Original.Kind != CommentKind::OwnLine) {
							DocAttach.Kind = Original.Kind;
							DocAttach.Anchor = Original.Anchor;
							DocAttach.Placement = Original.Placement;
							DocAttach.Format = Original.Format;
							DocAttach.OriginalOrder = Original.OriginalOrder;
						}
					} else DocAttach.Notation = NewForm->Notation;
					// 新しいドキュメントの記録への対象定義の記法の共有
					DocAttach.Format.HasSummaryPlaceholder = !NewLines.empty() && NewLines.front().empty();
					DocAttach.Format.PairingGroup = MergedPairingGroup(DocBlocks);
					CommentRepository::AttachRules(*Site.Rules, DocAttach);
					// 定義の前の最後のドキュメントの位置だけを新しい本文へ置換し，ドキュメントへ統合した物を除く（定義の前に無ければ新しいドキュメントの位置）
					const size_t At = DocIdx < OldLeading.size() && OldLeading[DocIdx].Kind != CommentKind::OwnLine ? DocIdx : DocAt;
					for(size_t Idx = 0; Idx <= OldLeading.size(); ++Idx) {
						if(Idx == At) NewLeading.push_back(std::move(DocAttach));
						if(Idx < OldLeading.size() && Idx != DocIdx && !IsMerged[Idx]) NewLeading.push_back(std::move(OldLeading[Idx]));
					}
				} else {
					// ドキュメントの記号（既存のドキュメントの最初の行に揃え，無ければ言語の新しいドキュメントの記号）
					const std::string_view Marker = DocLines.empty() ? NewMarker : GetDocLineMarker(OldLeading[DocLines.front()]);
					// ドキュメントの行の本文と，其の本文毎の元の記録の位置（出現順に取り出す為に逆順に積む）
					std::vector<std::string_view> SrcTexts;
					SrcTexts.reserve(DocLines.size());
					std::vector<std::string> ExistingLines;
					ExistingLines.reserve(DocLines.size());
					std::vector<size_t> GroupStarts;
					CommentGroupId LastGroup = NoCommentGroup;
					// 統合する見出の説明（ドキュメントの行は其の行として統合する）
					const auto IsHeaderDescription = [&OldLeading, &IsMerged, &IsDocLineAt](const size_t Idx) -> bool {
						// 未統合の独立した通常の記録かの返戻
						return !IsMerged[Idx] && !IsDocLineAt(Idx) && OldLeading[Idx].Kind == CommentKind::OwnLine;
					};
					// 原文の照合範囲・編集する論理行・ドキュメントの境界を同じ記録の訪問で確定
					for(const size_t Idx : DocLines) {
						const CommentRecord &Record = OldLeading[Idx];
						const std::string_view Text = GetLogicalText(Record);
						if(GroupStarts.empty() || Record.Format.InputGroup == NoCommentGroup || Record.Format.InputGroup != LastGroup) {
							GroupStarts.push_back(ExistingLines.size());
						}
						LastGroup = Record.Format.InputGroup;
						SrcTexts.push_back(Text);
						ExistingLines.emplace_back(Text);
					}
					std::unordered_map<std::string_view, std::vector<size_t>> Originals;
					for(size_t Pos = DocLines.size(); Pos--;) Originals[SrcTexts[Pos]].push_back(DocLines[Pos]);
					TakeHeaderDescriptions(OldLeading.size(), IsHeaderDescription, After);
					// 記号を含めて説明へ統合した，入力の記号を保つ記法の記録は，其の記法の行の儘ドキュメントの行とする（整形仕様 8.4.4，8.5.2）
					std::unordered_map<std::string, std::vector<size_t>> KeptOriginals;
					for(size_t Pos = OldLeading.size(); Pos--;) {
						if(!IsMerged[Pos] || IsDocs[Pos] || !CommentRepository::IsKeptNotation(Rules, OldLeading[Pos].Notation)) continue;
						std::vector<std::string> Lines;
						AppendDescriptionLines(OldLeading[Pos], DescriptionStarts[Pos], Lines);
						// 原文の先頭でだけ其の記法と読む行（シバン）は，ドキュメントの中で其の記法に為らない為，説明の本文としてドキュメントの記号の記法で書く
						if(Lines.size() == 1 && CommentRepository::NotationOf(Rules, Lines.front(), false) == OldLeading[Pos].Notation) {
							KeptOriginals[std::move(Lines.front())].push_back(Pos);
						}
					}
					// 記号を保つ記法の行の儘置く，其の形式で本文に入らない論理行かの判定
					const auto IsKeptLine = [&KeptOriginals](const std::string_view Line) -> bool {
						// 記号を保つ記法の行の儘置く論理行かの返戻
						return KeptOriginals.contains(std::string(Line));
					};
					std::vector<uint8_t> SplitHeads;
					const std::vector<std::string> NewLines = SynchronizeLines(
						Rules,
						Container,
						Comments.GetStructure(),
						FunctionSig,
						std::move(ExistingLines),
						Before,
						After,
						std::move(GroupStarts),
						SplitHeads,
						&Completion,
						RunEnds.size() > 1 ? &Coverage : nullptr,
						IsKeptLine
					);
					std::vector<CommentRecord> DocRecords;
					DocRecords.reserve(NewLines.size());
					const CommentGroupId PairingGroup = MergedPairingGroup(DocLines);
					for(const std::string &Line : NewLines) {
						// 分割で頭を作った行の記録は，其の行（記録の最初の論理行）を正規化へ渡す（整形仕様 8.3）
						const bool IsSplitHead = DocRecords.size() < SplitHeads.size() && SplitHeads[DocRecords.size()];
						const std::vector<uint32_t> SplitLines = IsSplitHead ? std::vector<uint32_t>{ 0 } : std::vector<uint32_t>();
						if(
							const std::unordered_map<std::string_view, std::vector<size_t>>::iterator Iter = Originals.find(Line);
							Iter != Originals.end() && !Iter->second.empty()
						) {
							const size_t Original = Iter->second.back();
							Iter->second.pop_back();
							// キーは逆順で最初に登録した最後の記録の本文を参照する為，其の移動より先に除く
							if(Iter->second.empty()) Originals.erase(Iter);
							// 元の記録の本文
							DocRecords.push_back(std::move(OldLeading[Original]));
							if(DocRecords.back().Text != Line) {
								DocRecords.back().Text = Line;
								DocRecords.back().StructureIndex.reset();
							}
							DocRecords.back().SplitLines = SplitLines;
							continue;
						}
						if(
							const std::unordered_map<std::string, std::vector<size_t>>::iterator Kept = KeptOriginals.find(Line);
							Kept != KeptOriginals.end() && !Kept->second.empty()
						) {
							DocRecords.push_back(std::move(OldLeading[Kept->second.back()]));
							Kept->second.pop_back();
							DocRecords.back().SplitLines = SplitLines;
							continue;
						}
						// 既存の論理行は元の記録（記号・続きの行のインデント）の儘，補った論理行と空行だけをドキュメントの記号の記法で書く
						CommentRecord Record { Line, { CommentPlacement::Before }, 0 };
						Record.SplitLines = SplitLines;
						Record.Notation = CommentRepository::NotationOf(Rules, Marker, false);
						CommentRepository::AttachRules(*Site.Rules, Record);
						DocRecords.push_back(std::move(Record));
					}
					// ドキュメント全体のコード例を正規化・配置で判定する為の，既存の行・補った行・統合した行の単一のグループ化
					for(size_t Idx = 0; Idx < DocRecords.size(); ++Idx) {
						DocRecords[Idx].Format.Group = NextGroup;
						DocRecords[Idx].Format.PairingGroup = PairingGroup;
						DocRecords[Idx].Format.HasSummaryPlaceholder = !Idx && NewLines.front().empty();
					}
					++NextGroup;
					// 定義の前の最後のドキュメントの行の位置へドキュメントを置き（無ければ新しいドキュメントの位置），ドキュメントへ統合しない他のコメントは元の順
					for(const size_t Idx : DocLines) IsMerged[Idx] = true;
					const size_t At = DocAt;
					for(size_t Idx = 0; Idx <= OldLeading.size(); ++Idx) {
						if(Idx == At) {
							NewLeading.insert(NewLeading.end(), std::make_move_iterator(DocRecords.begin()), std::make_move_iterator(DocRecords.end()));
						}
						if(Idx < OldLeading.size() && !IsMerged[Idx]) NewLeading.push_back(std::move(OldLeading[Idx]));
					}
				}
				HasSynchronized = true;
				if(RunEnds.size() == 1) SyncedLeading = std::move(NewLeading);
				else {
					SyncedLeading.insert(
						SyncedLeading.end(),
						std::make_move_iterator(NewLeading.begin()),
						std::make_move_iterator(NewLeading.end())
					);
				}
			}
			// 保持した独立記録も説明対象の頭の通し番号へ揃え，区間の順を配置へ渡す
			for(CommentRecord &Record : SyncedLeading) if(HasSynchronized && Record.Kind == CommentKind::OwnLine) {
				if(Record.OriginalOrder != HeadOrder) Record.StructureIndex.reset();
				Record.OriginalOrder = HeadOrder;
			}
			// 行末・文中の記録は，元のトークン境界と通し番号の儘戻す
			SyncedLeading.insert(SyncedLeading.end(), std::make_move_iterator(Others.begin()), std::make_move_iterator(Others.end()));
			AddLeading(Anchor, std::move(SyncedLeading));
			// 見出に残る記録は，同じ配置で同じ通し番号の説明対象の頭の記録より後へ戻す
			for(LeadingRecords *const Leading : HeaderLeadings) if(!Leading->Records.empty()) Leading->Added = ++AddCount;
		}
		// 触れたアンカーの先行の記録を最後に戻した順の並びへ移した差替（取り出して戻さなかった記録は除く）
		std::vector<CommentRecord> Kept;
		for(CommentRecord &Record : SrcRecords) if(Record.Placement.Side != CommentPlacement::Before) Kept.push_back(std::move(Record));
		std::vector<LeadingRecords *> Touched;
		Touched.reserve(LeadingOf.size());
		for(LeadingRecords *const Leading : Encountered) if(!Leading->Records.empty()) Touched.push_back(Leading);
		StableOrder::ByKey(
			std::span(Touched),
			[](const LeadingRecords *const Leading) -> std::array<size_t, 1> {
				return { Leading->Added };
			}
		);
		for(LeadingRecords *const Leading : Touched) {
			Kept.insert(Kept.end(), std::make_move_iterator(Leading->Records.begin()), std::make_move_iterator(Leading->Records.end()));
		}
		Comments.Update(std::move(Kept));
		// 終了
		return;
	}

	/**
	 * ドキュメントの位置が確定した後のグループの所属の確定関数（整形仕様 4.4，8.5）
	 * 投影が記録した並びを，確定した配置でドキュメントとして置く記録に従い，配置の段と同じ定義のグループを纏める記法で分ける
	 * 説明対象の前へ置く内側のドキュメントは，同じ形式の外側の記法で出力する
	 * 同期しないドキュメントは，１つずつ同義の記法だけを揃える
	 * 説明対象と配置対象は `RecognizeDocs` の判定の結果を使う
	 * 記録数 C，外側の記法へ揃える記録の本文長の和 B と登録語数 W，`NormalizeTargetDocs` の費用 G，`MembershipOf` の費用 M に対し O(C + (W + 1)(B + C) + G + M)
	 * @param Syntax 正規化後の構文
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void DocCommentSynchronizer::ConfirmGroups(const SyntaxModel &Syntax, CommentRepository &Comments) {
		// 説明対象の前へ置く内側のドキュメントの外側の記法への変換（整形仕様 8.4，8.5）
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			if(
				CommentRecord &Record = Comments.Records[Idx];
				Comments.PlacementTargets[Idx] != NoNode && Comments.PlacementTargets[Idx] != Record.Anchor &&
				CommentRepository::GetRulesOf(Record).IsInnerDoc(Record.Notation)
			) CommentRepository::ResolveOuterOutput(Record);
		}
		// 構文を確定出来ない保護領域を説明対象とするドキュメントは，記法を選ばず入力の記法の儘とする（整形仕様 8.4）
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(
				Comments.DocTargets[Idx] == NoNode || !Syntax.Is(Comments.DocTargets[Idx], Role::Error) ||
				Record.Output && Record.Output->Transformation == CommentOutput::Change::None
			) continue;
			Record.StructureIndex.reset();
			Record.Output = CommentOutput{ CommentOutput::Change::None, Record.Notation };
			Record.Output->ShouldAttachFirstLine = Record.Format.ShouldAttachFirstLine;
		}
		// 同期しないドキュメントの同義の記法の統一
		NormalizeTargetDocs(Syntax, Comments);
		const std::span<const CommentRecord> Records = Comments.GetRecords();
		std::vector<uint8_t> IsDocs(Records.size());
		// 記法と所属に依る枠付の条件の保存（本文の行数は正規化後に確定する）
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			IsDocs[Idx] = Comments.PlacementTargets[Idx] != NoNode;
			Record.Output->ShouldFrame = Record.Output->Transformation == CommentOutput::Change::Frame ||
			IsDocs[Idx] && CommentRepository::GetRulesOf(Record).IsAvailable(CommentNotation::DoubleStarBlock) &&
			!Record.Format.ShouldAttachFirstLine && IsDocBlock(Record);
		}
		const std::vector<CommentGroupId> Groups = CommentRepository::MembershipOf(Records, IsDocs);
		bool HasChanged = false;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			HasChanged = HasChanged || Record.Format.Group != Groups[Idx] || Record.StructureIndex != Idx ||
			static_cast<bool>(IsDocs[Idx]) != Comments.GetStructure()->IsDoc(Idx);
			Record.Format.Group = Groups[Idx];
		}
		// 確定した所属（グループとドキュメントか）で変わったグループだけを判定し，未変更の本文の保護マスクを共有
		if(HasChanged) Comments.SetStructure(CommentNormalizer::Inspect(ReadOnlyCommentView(Records, IsDocs), Comments.GetStructure()));
		// 終了
		return;
	}
} // namespace Core
