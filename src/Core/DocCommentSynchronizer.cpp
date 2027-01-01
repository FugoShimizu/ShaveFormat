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
	 * ドキュメント形式が同義と定めるタグと照合で同じ物と為る綴りの内，採用するドキュメント形式が綴りを定める項目の物だけを採用する綴りへ揃える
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
	 * 纏めないドキュメントの同義の記法の統一と概要の位置の空の論理行の確定の関数（整形仕様 8.3.4，8.5）
	 * 纏めるドキュメントと同じく，文毎に分けた後の論理行で項目を読む
	 * 定義へ所属しない物は項目の最初の論理行の同義の記法を揃え，同期を止める定義へ所属する物は記法と，説明の無い時に概要の位置に在る空の論理行を保つ
	 * 其の他の本文と項目の順は変えず，論理行を分けるのは正規化の段に委ねる
	 * 論理行の長さの和 B と項目の読取費用 Q に対し O(B + Q)
	 * @param Indices １つのドキュメントを成す記録の位置（原文の順）
	 * @param IsStoppedDef 同期を止める定義へ所属するドキュメントか
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param Records 記録（項目の最初の論理行を持つ記録の出力の本文，又は最初の記録の空の論理行の有無を書き換える）
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 本文又は項目のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::NormalizeLoneDoc(
		const std::span<const size_t> Indices,
		const bool IsStoppedDef,
		const CommentStructure *const Previous,
		CommentRecordList &Records
	) {
		const NotationRules &Rules = CommentRepository::GetRulesOf(Records[Indices.front()]);
		// 論理行と，其の論理行を持つ記録と出力の本文の中の開始
		std::vector<std::string> Lines;
		std::vector<std::pair<size_t, size_t>> Origins;
		for(const size_t Idx : Indices) {
			const std::string_view Text = Records[Idx].Text, Logical = GetLogicalText(Records[Idx]);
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
		// 文毎に分けた後の論理行の，記録と出力の本文の中の開始
		std::vector<bool> IsLineSplitHead;
		std::vector<std::pair<size_t, size_t>> Parts;
		std::optional<DocReading> Reading = CodeLineStarts(Rules, Form, Lines, Previous);
		if(SplitSentenceLines(Rules, Reading, Previous, Lines, IsLineSplitHead, &Parts)) {
			for(std::pair<size_t, size_t> &Part : Parts) Part = {Origins[Part.first].first, Origins[Part.first].second + Part.second};
			Origins = std::move(Parts);
			Reading = CodeLineStarts(Rules, Form, Lines, Previous);
		}
		const std::optional<std::vector<DocItem>> Items = ParseItems(Rules, Lines, Signature(), Reading, ParamIdx);
		// 項目へ読めないドキュメントの終了
		if(!Items) return;
		// 同期を止める定義のドキュメントは，説明が無ければ概要の位置に在る空の論理行を保ち，無ければ加えない（整形仕様 8.3.4，8.4.8）
		if(IsStoppedDef) {
			CommentRecord &Head = Records[Indices.front()];
			// 囲みの開始記号だけの行を除いた，本文の最初の論理行が空か
			const bool HasEmptyLine = Head.Text.empty() || Head.Text.starts_with(Head.Format.ShouldSeparateOpener ? "\n\n" : "\n");
			Head.Format.HasSummaryPlaceholder = HasEmptyLine && NeedsSummaryLine(Rules, Lines, *Items);
			// 項目の記法を保つドキュメントの終了
			return;
		}
		// 項目の変更を原文順に転写し，同じ記録の後続本文の移動を繰り返さない
		size_t Current = Records.size(), From = 0;
		std::string Output;
		const auto Flush = [&] -> void {
			// 転写する変更の無い場合の終了
			if(Current == Records.size()) return;
			CommentRecord &Record = Records[Current];
			Output.append(Record.Text, From, std::string::npos);
			Record.Text = std::move(Output);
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
			Output.append(Records[Idx].Text, From, At - From);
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
	 * @param IsLineSplitHead 論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空）
	 * @param Record 本文と番号の格納先
	 * @throws std::bad_alloc 本文又は番号の列のメモリーを確保出来ない場合
	 * @throws std::length_error 本文又は番号の列の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::AssignDocBody(
		const std::vector<std::string> &Lines,
		const BoolView IsLineSplitHead,
		CommentRecord &Record
	) {
		// 格納先の本文と番号の初期化
		Record.Text.clear();
		Record.SplitLines.clear();
		Record.Format.LineIndents.clear();
		// 空でない論理行の本文への連結と，本文での番号の記録
		uint32_t Line = 0;
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) if(!Lines[Idx].empty()) {
			if(Line) Record.Text.push_back('\n');
			Record.Text.append(Lines[Idx]);
			if(Idx < IsLineSplitHead.size() && IsLineSplitHead[Idx]) Record.SplitLines.push_back(Line);
			++Line;
		}
		// 終了
		return;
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
		const std::string_view Text = Record.Text;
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
	 * 積んだ記号を論理行の区切として読み，空のコメント行を除いた各論理行の本文を変えずに加える（整形仕様 8.3.4，8.4.4）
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
			// 囲みの空の本文は論理行を持たない為，記号だけの行の追加
			if(Lines.size() == First) Lines.emplace_back();
			const std::string_view Opener = CommentRepository::GetOpenerOf(Record.Notation);
			const std::vector<uint32_t> &Unseparated = Record.Format.UnseparatedLines;
			for(size_t Idx = First; Idx < Lines.size(); ++Idx) {
				std::string &Line = Lines[Idx];
				Line.erase(0, std::min(Line.find_first_not_of(" \t"), Line.size()));
				// 積んだ記号で分けない論理行は原文の論理行と同じ番号で，原文の区切空白の有無を保つ
				const bool IsUnseparated = Starts.empty() && std::ranges::binary_search(Unseparated, static_cast<uint32_t>(Idx - First));
				Line.insert(0, Line.empty() || IsUnseparated ? std::string(Opener) : std::string(Opener) + ' ');
			}
			// 終了
			return;
		}
		// 空のコメント行の除去
		Lines.erase(
			std::remove_if(
				Lines.begin() + static_cast<std::ptrdiff_t>(First),
				Lines.end(),
				[](const std::string_view Line) -> bool {
					// 本文の無い論理行かの返戻
					return Line.find_first_not_of(" \t") == std::string_view::npos;
				}
			),
			Lines.end()
		);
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
	 * @param DescriptionEnd 説明の論理行の終わり（概要を要素で表す形式では読まない）
	 * @param Lines ドキュメントの論理行列（記号除去済，説明から始まる纏めの後の並び，ドキュメントが無ければ空，統合した行を加える）
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::MergeDescription(
		const NotationRules &Rules,
		const std::optional<std::vector<DocItem>> &Items,
		const std::vector<std::string> &Before,
		const std::vector<std::string> &After,
		const size_t DescriptionEnd,
		std::vector<std::string> &Lines
	) {
		// ドキュメント形式の概要の語彙の取得
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		// 通常の概要への前後の説明の統合（統合する通常コメントの本文は字を変えずに加える，整形仕様 8.4）
		if(Summary.Form != DocItemForm::XmlElement) {
			Lines.insert(Lines.begin() + static_cast<std::ptrdiff_t>(DescriptionEnd), After.begin(), After.end());
			Lines.insert(Lines.begin(), Before.begin(), Before.end());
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
		[&Lines](const DocItem &Tag, const std::vector<std::string> &HeadLines, const std::vector<std::string> &TailLines) -> void {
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
			Lines.erase(Lines.begin() + static_cast<std::ptrdiff_t>(OpenLine), Lines.begin() + static_cast<std::ptrdiff_t>(CloseLine + 1));
			Lines.insert(Lines.begin() + static_cast<std::ptrdiff_t>(OpenLine), Content.begin(), Content.end());
			// 終了
			return;
		};
		if(First) Merge(*First, Before, After);
		else {
			// 対の概要の要素の無いドキュメントへ，説明の概要の要素を先頭へ補う（整形仕様 8.4.2）
			std::vector<std::string> Content = Before;
			Content.insert(Content.end(), After.begin(), After.end());
			Content.front().insert(0, Summary.Prefix);
			Content.back() += Summary.Suffix;
			Lines.insert(Lines.begin(), Content.begin(), Content.end());
		}
		// 終了
		return;
	}

	/**
	 * 概要の位置へ空の論理行を置く，説明の無いドキュメントかの判定関数（整形仕様 8.3.4）
	 * 論理行の長さの和 B，項目数 I，語彙の照合の費用 Q に対し O(B + I + Q)
	 * @param Rules 投影済の記法
	 * @param Lines ドキュメントの論理行列（記号除去済）
	 * @param Items 同じ本文世代の項目
	 * @param IsOutsideBody 其の形式でドキュメントの本文に入らない論理行（記号を保つ記法の行の儘置く物）の判定（無ければ全て本文）
	 * @return 概要を要素で表さない形式の，区切子だけでない概要の無いドキュメントなら `true`
	 * @throws std::bad_alloc 本文を判定するメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・作業表の要素数が格納先の上限を超える場合
	 */
	bool DocCommentSynchronizer::NeedsSummaryLine(
		const NotationRules &Rules,
		const std::vector<std::string> &Lines,
		const std::vector<DocItem> &Items,
		const std::function<bool(std::string_view)> &IsOutsideBody
	) {
		const bool HasTag = VocabularyOf(Rules.Vocabulary, DocDescription::Other).Form == DocItemForm::Tag;
		// 本文の正規化で除く区切子だけの行は概要の本文に数えない（整形仕様 8.3.2，8.4）
		// 概要・説明の本文を示すタグ（`@brief` 等）の語は説明に数えない（整形仕様 8.4 の「説明」）
		// 説明の無い事の返戻
		return VocabularyOf(Rules.Vocabulary, DocDescription::Summary).Form != DocItemForm::XmlElement && std::ranges::none_of(
			Items,
			[&Rules, &Lines, &IsOutsideBody, HasTag](const DocItem &Item) -> bool {
				// 概要でない項目の返戻
				if(Item.Kind != DocItemKind::Summary) return false;
				// 概要の各論理行の本文の照合（其の形式で本文に入らない論理行は数えない，整形仕様 8.4.6）
				for(size_t Idx = Item.Begin; Idx < std::min(Item.End, Item.HeadingLine); ++Idx) {
					std::string_view Line = GetLineOf(Item, Lines, Idx);
					if(IsOutsideBody && IsOutsideBody(Line) || DocCommentReader::IsAttributeCommandLine(Rules, Line)) continue;
					if(Idx == Item.Begin && HasTag) ConsumeDocItemTag(Rules, DocDescription::Summary, Line);
					// 区切子だけでない本文を持つ概要の返戻
					if(!CommentNormalizer::IsSeparatorsOnly(Line)) return true;
				}
				// 区切子だけの概要の返戻
				return false;
			}
		);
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
	 * @param IsLineSplitHead 既存の論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空）
	 * @param IsResultHead 補正後の論理行毎の，文毎の分割で頭を作った行か（分けて居なければ空，無ければ記録しない）
	 * @param IsOutsideBody 其の形式でドキュメントの本文に入らない論理行（記号を保つ記法の行の儘置く物）の判定（無ければ全て本文）
	 * @return 補正後の論理行列（説明・寄せの順の種類・其の順に無い種類の順，開いた儘のコード例で終わる項目は最後）
	 * @throws std::bad_alloc 論理行又はインデックスの領域を確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> DocCommentSynchronizer::ReconcileLogicalLines(
		const NotationRules &Rules,
		const std::vector<std::string> &Existing,
		const Signature &FunctionSig,
		const std::optional<std::vector<DocItem>> &Items,
		const Signature *const Completion,
		const BoolView IsLineSplitHead,
		std::vector<bool> *const IsResultHead,
		const std::function<bool(std::string_view)> &IsOutsideBody
	) {
		if(!Items) {
			if(IsResultHead) IsResultHead->assign(IsLineSplitHead.begin(), IsLineSplitHead.end());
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
				// 其の他の項目は綴りの有る種類と照らす（名前を読めない仮引数・型仮引数の項目も其の種類の位置に置く）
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
		// 開いた儘のコード例で終わるドキュメントでは，他の項目を其のコード例の中へ入れない為に最後に置く項目（最初の説明だけなら無い，整形仕様 8.5.2）
		const bool IsOpen = !Items->empty() && Items->back().IsOpen;
		const DocItem *Last = nullptr;
		if(IsOpen) {
			const std::vector<DocItem>::const_reverse_iterator Owner = std::ranges::find_if(
				Items->rbegin(),
				Items->rend(),
				[](const DocItem &Item) -> bool {
					// 説明でない項目かの返戻
					return Item.Kind != DocItemKind::Summary && Item.Kind != DocItemKind::Inline;
				}
			);
			// 失敗条件・其の他の項目の後の，項目を始めない要素は其の項目と共に置く
			if(Owner != Items->rend()) {
				Last = Items->back().Kind == DocItemKind::Inline && (Owner->Kind == DocItemKind::Failure || Owner->Kind == DocItemKind::Other) ?
				&*Owner :
				&Items->back();
			}
		}
		// 補正後の論理行と，其れを並べる時の事実の組（行と事実を同じ要素で動かす）
		struct LogicalLine {
			std::string Text; // 論理行
			bool IsSplitHead = false; // 文毎の分割で頭を作った行か
			bool IsLast = false; // 最後に置く項目の行か
		};
		std::vector<LogicalLine> Result;
		// 元の説明行と不足の項目を１度で収めれる容量の確保
		Result.reserve(Existing.size() + FunctionSig.Params.size() + 4); // 概要・戻値等の項目用の余裕
		// 原文を共有し，採用する項目の転写先でだけタグの同義語を統一するローカル関数
		const auto AppendLines = [&Rules, &Existing, IsLineSplitHead, Last](
			const DocItem &Item,
			const size_t First,
			const size_t End,
			std::vector<LogicalLine> &Output
		) -> void {
			// 同じ本文世代の行内範囲に従う転写（分割で頭を作った行は，其の頭から転写する時だけ其の事実を移す）
			const size_t Begin = Output.size();
			for(size_t Idx = First; Idx < End; ++Idx) {
				if(const std::string_view Line = GetLineOf(Item, Existing, Idx); Line.find_first_not_of(" \t\r") != std::string_view::npos) {
					Output.push_back(
						{
							.Text = std::string(Line),
							.IsSplitHead = Idx < IsLineSplitHead.size() && IsLineSplitHead[Idx] && Line.data() == Existing[Idx].data(),
							.IsLast = Last && &Item >= Last
						}
					);
				}
			}
			if(First == Item.Begin && Begin < Output.size()) NormalizeItemHead(Rules, Item, Output[Begin].Text);
			// 終了
			return;
		};
		// 既存項目の全論理行を転写するローカル関数
		const auto Append = [&Result, &AppendLines](const DocItem &Item) -> void {
			// 既存項目の論理行の追加
			AppendLines(Item, Item.Begin, Item.End, Result);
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
		const DocItemForm ParamForm = VocabularyOf(Rules.Vocabulary, DocDescription::Param).Form;
		// 項目を種類毎に原文の順で分ける（整形仕様 8.4.9）
		// 項目の後の，項目を始めない要素は其の項目の後に保つ
		// 最後の概要でない項目を置いた列（説明の中なら無い）
		std::vector<const DocItem *> *Tail = nullptr;
		// 説明を終える見出行からの部分（全ての説明の後へ原文の順で置く，整形仕様 8.4.4，8.4.9）
		std::vector<LogicalLine> HeadingLines;
		for(const DocItem &Item : *Items) {
			// 寄せの順の位置（其の順に無い種類は順の長さ）
			size_t Position = Order.size();
			switch(Item.Kind) {
			case DocItemKind::Summary:
				// 他の項目の後に在る物も含めた，先頭の説明への纏め（整形仕様 8.4.4，8.4.9）
				// 開いた儘のコード例が説明で終わるドキュメントでは，後の部分を其のコード例の中へ入れない為に原文の順を保つ
				if(const size_t End = IsOpen && !Last ? Item.End : std::min(Item.End, Item.HeadingLine); End < Item.End) {
					AppendLines(Item, Item.Begin, End, Result);
					AppendLines(Item, End, Item.End, HeadingLines);
				} else Append(Item);
				break;
			case DocItemKind::Inline:
				// 其の形式で項目を始めない最上位の要素は，説明の中なら説明の中の，項目の後なら其の項目の後の原文の位置に置く
				if(Tail) Tail->push_back(&Item);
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
				if(std::string_view Rest; ParamForm == DocItemForm::List) {
					Callout(Existing[Item.Begin], Rest);
					if(!HasTextFrom(Item, Item.Begin + 1) && Rest.find_first_not_of(" \t:") == std::string_view::npos) break;
				}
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
		for(LogicalLine &Line : HeadingLines) Result.push_back(std::move(Line));
		// 同期する定義の説明の無いドキュメントは，タグの引数の有無に依らず，概要の位置へ空の論理行を１つ置く（整形仕様 8.3 の空のコメント行の例外）
		const bool NeedsSummary = NeedsSummaryLine(Rules, Existing, *Items, IsOutsideBody);
		// 項目を加える形式（タグ・XML の要素・Swift の一覧の語で仮引数・戻値の項目を表す形式，整形仕様 8.4）
		// 開いた儘のコード例が最初の説明に在るドキュメントでは，説明の後が全て其のコード例の中と為り，加える項目の位置が無い
		const bool CanAddItems =
		(!IsOpen || Last) && (ParamForm == DocItemForm::Tag || ParamForm == DocItemForm::XmlElement || ParamForm == DocItemForm::List);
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
			AppendLines(Item, Item.Begin, Item.End, Output);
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
				ParamLines.push_back({.Text = NewItemLine(Rules, DocDescription::Param, Name)});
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
				) Result.push_back({.Text = std::string(Header)});
				for(LogicalLine &Line : ParamLines) Result.push_back(std::move(Line));
				break;
			case DocDescription::TypeParam:
				// シグネチャの順に並べた型仮引数の項目
				for(LogicalLine &Line : TypeParamLines) Result.push_back(std::move(Line));
				break;
			case DocDescription::Return:
				// 既存の戻値の項目が無く，結果を持つ場合だけ雛形を補う（呼出結果が未確定なら加えない）
				if(CanAddItems && Ordered[Idx].empty() && FunctionSig.HasReturn && (!Completion || Completion->HasReturn)) {
					Result.push_back({.Text = std::string(GetNewReturnLine(Rules))});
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
		// 開いた儘のコード例で終わる項目の，最後への移動
		if(Last) {
			std::ranges::stable_partition(
				Result,
				[](const LogicalLine &Line) -> bool {
					// 最後に置く項目でない行かの返戻
					return !Line.IsLast;
				}
			);
		}
		// 論理行と分割の頭のマーカーの分離（分けて居なければマーカーを記録しない）
		std::vector<std::string> Lines;
		Lines.reserve(Result.size());
		if(IsResultHead) IsResultHead->clear();
		const bool HasHeads = IsResultHead && !IsLineSplitHead.empty();
		for(LogicalLine &Line : Result) {
			Lines.push_back(std::move(Line.Text));
			if(HasHeads) IsResultHead->push_back(Line.IsSplitHead);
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
	 * 論理行の長さの和 N と行数 L に対し O(N + L)
	 * @param Rules 投影済の記法
	 * @param Reading 分ける前の論理行の読取（読めない本文は無）
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param Lines ドキュメントの論理行（分けた行で置き換える）
	 * @param IsLineSplitHead 分けた後の論理行毎の，分割で頭を作った行か（分けなければ変えない）
	 * @param Origins 分けた後の論理行毎の，元の論理行の番号と其の中の開始（無ければ記録せず，分けなければ変えない）
	 * @return 論理行を分けたら `true`
	 * @throws std::bad_alloc 論理行と位置のメモリーを確保出来ない場合
	 * @throws std::length_error 論理行又は位置の要素数が格納先の上限を超える場合
	 */
	bool DocCommentSynchronizer::SplitSentenceLines(
		const NotationRules &Rules,
		const std::optional<DocReading> &Reading,
		const CommentStructure *const Previous,
		std::vector<std::string> &Lines,
		std::vector<bool> &IsLineSplitHead,
		std::vector<std::pair<size_t, size_t>> *const Origins
	) {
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
		// 説明と各項目を其々１つの本文として括弧・クォートの対応を決める（整形仕様 8.3）
		std::vector<size_t> BodyStarts{0};
		for(const std::pair<size_t, size_t> &Start : GetBodyStarts(Rules, Lines, Reading)) {
			BodyStarts.push_back(LineStarts[Start.first] + Start.second);
		}
		// 論理行毎の後続文の開始位置（項目の読取が参照する論理行は，分けない時に変えない）
		std::vector<std::vector<size_t>> Positions(Lines.size());
		bool HasSplit = false;
		size_t Line = 0;
		const bool CanWiden = !Previous || Previous->CanWidenSeparators();
		for(const size_t Start : CommentNormalizer::GetSentenceStarts(Text, Protected, &Rules, BodyStarts, CanWiden)) {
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
		std::vector<bool> IsHead;
		IsHead.reserve(Lines.size());
		for(size_t Idx = 0; Idx < Lines.size(); ++Idx) {
			size_t From = 0;
			// 分けた論理行は頭の区切子の除去の後の形で項目を読む（整形仕様 8.3.2）
			const auto AppendPart = [&](const size_t End) -> void {
				std::string_view Part = std::string_view(Lines[Idx]).substr(From, End - From);
				while(End < Lines[Idx].size() && !Part.empty() && (Part.back() == ' ' || Part.back() == '\t')) Part.remove_suffix(1);
				std::string &Added = Result.emplace_back(Part);
				size_t Removed = 0;
				if(From) if(
					const std::pair<size_t, size_t> Range = CommentNormalizer::GetLeadingSeparators(
						Rules,
						Added,
						std::span<const unsigned char>(Protected).subspan(LineStarts[Idx] + From, Added.size())
					);
					Range.second < Added.size()
				) {
					Removed = Range.second - Range.first;
					Added.erase(Range.first, Removed);
				}
				IsHead.push_back(static_cast<bool>(From));
				if(Origins) Origins->emplace_back(Idx, From + Removed);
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
		IsLineSplitHead = std::move(IsHead);
		// 分けた事の返戻
		return true;
	}

	/**
	 * 纏めるドキュメントの論理行と其の境界の追加関数
	 * 本文長 N と記録数 C に対し O(N + C)
	 * @param Docs 纏めるドキュメントの記録の位置（置く順）
	 * @param Records 記録
	 * @param Lines 論理行の追加先
	 * @param Indents 論理行毎の原文のインデントの桁数の追加先（見出行を読まない形式のドキュメントは０）
	 * @param GroupStarts 原文のドキュメント毎の最初の論理行の追加先
	 * @param RecordStarts 記録毎の最初の論理行と全体の終わりの追加先
	 * @throws std::bad_alloc 本文のメモリーを確保出来ない場合
	 * @throws std::length_error 要素数が格納先の上限を超える場合
	 */
	void DocCommentSynchronizer::AppendDocLines(
		const std::span<const size_t> Docs,
		const std::span<const CommentRecord> Records,
		std::vector<std::string> &Lines,
		std::vector<uint32_t> &Indents,
		std::vector<size_t> &GroupStarts,
		std::vector<size_t> &RecordStarts
	) {
		CommentGroupId LastGroup = NoCommentGroup;
		for(const size_t Idx : Docs) {
			const CommentRecord &Record = Records[Idx];
			const size_t Start = Lines.size();
			RecordStarts.push_back(Start);
			AppendLogicalLines(Record, Lines);
			// 内容の無いドキュメントは論理行の区間を持たない
			if(Lines.size() == Start) continue;
			// 囲みの先頭の，論理行に数えない空行の後の論理行のインデント
			const size_t Skipped = static_cast<size_t>(GetLogicalText(Record).data() - Record.Text.data());
			const std::span<const uint32_t> Own = Record.Format.LineIndents;
			for(size_t Line = Start; Line < Lines.size(); ++Line) {
				const size_t At = Skipped + Line - Start;
				Indents.push_back(At < Own.size() ? Own[At] : 0);
			}
			const CommentGroupId Group = CommentRepository::IsBlockNotation(Record.Notation) ? NoCommentGroup : Record.Format.InputGroup;
			if(Group == NoCommentGroup || Group != LastGroup) GroupStarts.push_back(Start);
			LastGroup = Group;
		}
		RecordStarts.push_back(Lines.size());
		// 終了
		return;
	}

	/**
	 * 元のドキュメント毎の読取で行頭の区切子を除いた論理行の取得関数（整形仕様 8.3.2）
	 * 項目の記法と引数の後の区切子は，統合・纏めの後の並びで読む時に除く為に残す
	 * 区切子だけの論理行は其の儘残し，論理行の数を保つ
	 * 本文長 N，記録数 C，本文構造の判定費用 Q に対し O(C + 256 + N + Q)
	 * @param Docs ドキュメントの記録の位置（論理行の順）
	 * @param Records 記録（行頭の区切子を除く前の本文を持つ）
	 * @param Lines 記録の論理行
	 * @param RecordStarts 記録毎の最初の論理行と全体の終わり
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @return 行頭の区切子を除いた論理行
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 * @throws std::bad_alloc 本文と構造のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	std::vector<std::string> DocCommentSynchronizer::GetSettledLines(
		const std::span<const size_t> Docs,
		const std::span<const CommentRecord> Records,
		const std::vector<std::string> &Lines,
		const std::span<const size_t> RecordStarts,
		const CommentStructure *const Previous
	) {
		std::vector<CommentRecord> Own;
		Own.reserve(Docs.size());
		for(const size_t Idx : Docs) Own.push_back(Records[Idx]);
		const std::vector<bool> IsDocs(Own.size(), true);
		const std::vector<CommentGroupId> Groups = CommentRepository::MembershipOf(Own, IsDocs);
		const CommentStructure Structure = CommentNormalizer::Inspect(ReadOnlyCommentView(Own, IsDocs, Groups), Previous);
		std::vector<std::string> Result = Lines;
		for(size_t Pos = 0; Pos < Own.size(); ++Pos) {
			const CommentRecord &Record = Own[Pos];
			size_t Begin = static_cast<size_t>(GetLogicalText(Record).data() - Record.Text.data());
			for(size_t Line = RecordStarts[Pos]; Line < RecordStarts[Pos + 1]; ++Line) {
				const std::pair<size_t, size_t> Range = CommentNormalizer::GetLeadingSeparators(
					CommentRepository::GetRulesOf(Record),
					Lines[Line],
					Structure.GetCodeMask(Pos).subspan(Begin, Lines[Line].size())
				);
				if(Range.second < Lines[Line].size()) Result[Line].erase(Range.first, Range.second - Range.first);
				Begin += Lines[Line].size() + 1;
			}
		}
		// 行頭の区切子を除いた論理行の返戻
		return Result;
	}

	/**
	 * 統合・纏めをする記録の行頭の区切子と積んだ記号の読直関数（整形仕様 8.3.3，8.4.6）
	 * 行頭の区切子は記録の種別毎の並びで除いて在る為，統合・纏めの対象の決まった記録を，統合・纏めの後の並びで繋いだ１つのドキュメントとして元の本文から読み直す
	 * 並びは，ドキュメントより前の通常コメント，各ドキュメントの説明，ドキュメントより後の通常コメント，説明以外の部分の順とする（概要を要素で表す形式と項目を読まない形式は，ドキュメント全体を説明とする）
	 * 内側のシグネチャは元のドキュメントの終わり迄続き，寄せの順に無い種類なので，其の他の説明以外の部分より後に置く（整形仕様 8.4.7，8.4.9）
	 * 置場を決める項目は，元のドキュメント毎の読取で行頭の区切子を除いた形から読む
	 * 既に１つのドキュメントとして読んだ記録だけなら読み直さない
	 * 対象の本文長 N，対象の記録数 C，項目の読取費用と本文構造の判定費用の和 Q に対し平均 O(C + 256 + N + Q)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param FunctionSig 定義のシグネチャ
	 * @param Heads ドキュメントより前の統合する通常コメントの記録の位置（置く順）
	 * @param Docs 纏めるドキュメントの記録の位置（置く順）
	 * @param Tails ドキュメントより後の統合する通常コメントの記録の位置（置く順）
	 * @param IsDocs 記録毎のドキュメントか
	 * @param Records 記録（読み直した本文を書き換える）
	 * @return 統合する通常コメントの積んだ記号と，纏めた後の並びのドキュメントの論理行
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 本文又は構造のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 */
	DocCommentSynchronizer::MergedReading DocCommentSynchronizer::ReadMergedRecords(
		const NotationRules &Rules,
		const std::optional<DocumentFormId> Form,
		const CommentStructure *const Previous,
		const Signature &FunctionSig,
		const std::span<const size_t> Heads,
		const std::span<const size_t> Docs,
		const std::span<const size_t> Tails,
		const BoolView IsDocs,
		std::vector<CommentRecord> &Records
	) {
		MergedReading Result{.StackedStarts = std::vector<std::vector<size_t>>(Records.size())};
		// 同じ入力のグループの続く行記法のドキュメントだけか
		bool IsRead = Heads.empty() && Tails.empty();
		for(size_t Pos = 1; IsRead && Pos < Docs.size(); ++Pos) {
			const CommentRecord &Last = Records[Docs[Pos - 1]], &Next = Records[Docs[Pos]];
			IsRead =
			Docs[Pos] == Docs[Pos - 1] + 1 && Next.Notation == Last.Notation && !CommentRepository::IsBlockNotation(Next.Notation) &&
			Next.Format.Group != NoCommentGroup && Next.Format.Group == Last.Format.Group && Next.Format.InputGroup != NoCommentGroup &&
			Next.Format.InputGroup == Last.Format.InputGroup;
		}
		bool HasInput = false;
		if(!IsRead) for(const size_t Idx : Docs) {
			HasInput = HasInput || Records[Idx].InputText;
			CommentNormalizer::RestoreInputText(Records[Idx]);
		}
		std::vector<std::string> Lines;
		std::vector<uint32_t> Indents;
		std::vector<size_t> GroupStarts, RecordStarts;
		AppendDocLines(Docs, Records, Lines, Indents, GroupStarts, RecordStarts);
		// 元の一覧の深さを照合出来る間に，ネストした仮引数を単独の項目の記法へ揃える（整形仕様 8.4.2, 8.4.6, 8.5）
		const DocVocabularyEntry &ParamEntry = VocabularyOf(Rules.Vocabulary, DocDescription::Param);
		if(ParamEntry.Form == DocItemForm::List) {
			DocParamIdx ParamIdx;
			const std::optional<DocReading> Reading = CodeLineStarts(Rules, Form, Lines, Previous, GroupStarts, Indents);
			const std::optional<std::vector<DocItem>> Items = ParseItems(Rules, Lines, FunctionSig, Reading, ParamIdx, GroupStarts);
			if(Items) for(const DocItem &Item : *Items) {
				std::string_view Rest;
				if(Item.Kind != DocItemKind::Param || Callout(Lines[Item.Begin], Rest, Rules.DocParamNameTerminators) != Item.Name) continue;
				std::string &Line = Lines[Item.Begin];
				std::string_view Body = std::string_view(Line).substr(2);
				SkipSpace(Body);
				Line = std::string(ParamEntry.Prefix) + std::string(Body);
			}
		}
		if(IsRead) {
			Result.Lines = std::move(Lines);
			// 読み直さない記録の論理行の返戻
			return Result;
		}
		enum class DocPart : uint8_t {Description, Item, Nested}; // 論理行毎の，纏めた後の並びでの部分（各部分は元のドキュメントの順に並べる） // 説明，説明以外の部分，内側のシグネチャ
		std::vector<DocPart> Parts(Lines.size(), DocPart::Description);
		std::vector<bool> HasChanged(Docs.size());
		const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
		if(Summary.Form != DocItemForm::XmlElement && Summary.Policy != DocStylePolicy::NameSummary) {
			DocParamIdx ParamIdx;
			const std::vector<std::string> Settled = HasInput ? GetSettledLines(Docs, Records, Lines, RecordStarts, Previous) : Lines;
			const std::optional<std::vector<DocItem>> Items = ParseItems(
				Rules,
				Settled,
				FunctionSig,
				CodeLineStarts(Rules, Form, Settled, Previous, GroupStarts, Indents),
				ParamIdx,
				GroupStarts
			);
			// 他の項目の後に在る物を含む概要と，概要の見出行からの部分を含む其の他の項目と，内側のシグネチャの論理行の標識（整形仕様 8.4.4）
			if(Items) for(const DocItem &Item : *Items) {
				const bool IsSummary = Item.Kind == DocItemKind::Summary;
				if(const size_t Begin = IsSummary ? Item.HeadingLine : Item.Begin; Begin < Item.End) {
					std::fill(
						Parts.begin() + static_cast<std::ptrdiff_t>(Begin),
						Parts.begin() + static_cast<std::ptrdiff_t>(Item.End),
						Item.Kind == DocItemKind::NestedSig ? DocPart::Nested : DocPart::Item
					);
				}
			}
		}
		// 統合・纏めの後の並びに置いた記録と，其の種別と元の位置（通常コメントは記録の位置と空の範囲，ドキュメントの区間は `Docs` の中の位置と論理行の範囲）
		std::vector<CommentRecord> Merged;
		std::vector<bool> IsMergedDoc;
		std::vector<std::array<size_t, 3>> Origins;
		const auto AddRecords = [&](const std::span<const size_t> Indices) -> void {
			for(const size_t Idx : Indices) {
				Merged.push_back(std::move(Records[Idx]));
				Merged.back().OriginalOrder = Merged.size();
				IsMergedDoc.push_back(IsDocs[Idx]);
				Origins.push_back({Idx, 0, 0});
			}
			// 終了
			return;
		};
		const auto AddParts = [&](const DocPart Target) -> void {
			for(size_t Pos = 0; Pos < Docs.size(); ++Pos) {
				for(size_t Line = RecordStarts[Pos], End = Line; Line < RecordStarts[Pos + 1]; Line = End) {
					while(End < RecordStarts[Pos + 1] && Parts[End] == Parts[Line]) ++End;
					if(Parts[Line] != Target) continue;
					CommentRecord &Part = Merged.emplace_back(Records[Docs[Pos]]);
					Part.Text = Lines[Line];
					for(size_t Next = Line + 1; Next < End; ++Next) Part.Text.append(1, '\n').append(Lines[Next]);
					Part.StructureIndex.reset();
					Part.OriginalOrder = Merged.size();
					IsMergedDoc.push_back(true);
					Origins.push_back({Pos, Line, End});
				}
			}
			// 終了
			return;
		};
		AddRecords(Heads);
		AddParts(DocPart::Description);
		AddRecords(Tails);
		AddParts(DocPart::Item);
		AddParts(DocPart::Nested);
		std::vector<std::vector<size_t>> Starts = CommentNormalizer::SettleMergedLineHeads(Merged, IsMergedDoc, Previous);
		// 通常コメントの復帰と，変えたドキュメントの区間の最初の論理行への格納（空に為った区間は論理行を持たない）
		std::vector<bool> IsRemoved(Lines.size());
		for(size_t Pos = 0; Pos < Merged.size(); ++Pos) {
			CommentRecord &Record = Merged[Pos];
			const auto [Idx, First, Last] = Origins[Pos];
			if(First == Last) {
				Record.OriginalOrder = Records[Idx].OriginalOrder;
				Records[Idx] = std::move(Record);
				Result.StackedStarts[Idx] = std::move(Starts[Pos]);
			} else if(Record.InputText) {
				Lines[First] = std::move(Record.Text);
				std::fill(IsRemoved.begin() + static_cast<std::ptrdiff_t>(First), IsRemoved.begin() + static_cast<std::ptrdiff_t>(Last), true);
				IsRemoved[First] = Lines[First].empty();
				HasChanged[Idx] = true;
			}
		}
		for(size_t Pos = 0; Pos < Docs.size(); ++Pos) if(HasChanged[Pos]) {
			std::string Text;
			bool HasLine = false;
			for(size_t Line = RecordStarts[Pos]; Line < RecordStarts[Pos + 1]; ++Line) if(!IsRemoved[Line]) {
				if(HasLine) Text.push_back('\n');
				Text += Lines[Line];
				HasLine = true;
			}
			CommentRecord &Record = Records[Docs[Pos]];
			Record.InputText = std::exchange(Record.Text, std::move(Text));
			Record.StructureIndex.reset();
		}
		// 纏めた後の並びのドキュメントの論理行（変えた区間は最初の論理行に纏めて在る）
		for(const DocPart Part : {DocPart::Description, DocPart::Item, DocPart::Nested}) {
			for(size_t Line = 0; Line < Lines.size(); ++Line) if(Parts[Line] == Part && !IsRemoved[Line]) {
				const std::string &Text = Lines[Line];
				for(size_t Begin = 0, End = 0; Begin <= Text.size(); Begin = End + 1) {
					End = std::min(Text.find('\n', Begin), Text.size());
					Result.Lines.push_back(Text.substr(Begin, End - Begin));
				}
			}
			if(Part == DocPart::Description) Result.DescriptionEnd = Result.Lines.size();
		}
		// 積んだ記号と論理行の返戻
		return Result;
	}

	/**
	 * 本文世代毎の項目を共有する説明の統合・整合関数
	 * 本文長 B，構造判定費用 I，項目整合費用 R に対し O(B + I + R)
	 * @param Rules 投影済の記法
	 * @param Form ドキュメントの形式
	 * @param Previous 共有する本文世代の構造（無ければ初回）
	 * @param FunctionSig 実シグネチャ
	 * @param Lines 通常コメントの統合前の，纏めた後の並びのドキュメントの論理行
	 * @param DescriptionEnd 説明の論理行の終わり
	 * @param Before ドキュメントの無い定義の直前の説明
	 * @param After ドキュメントより後の説明
	 * @param IsLineSplitHead 統合・整合後の論理行毎の，文毎の分割で頭を作った行か（分けなければ空）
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
		const size_t DescriptionEnd,
		const std::vector<std::string> &Before,
		const std::vector<std::string> &After,
		std::vector<bool> &IsLineSplitHead,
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
			// 概要の位置に空の論理行を置かない形式なので，先頭の内容の無い論理行を除く（整形仕様 8.3.2）
			Lines.erase(Lines.begin(), std::ranges::find_if_not(Lines, IsBlank));
			if(!HasDescription) Lines.insert(Lines.begin(), FunctionSig.Name);
			// 統合した論理行の返戻
			return Lines;
		}
		// 本文の統合に依らず，同じシグネチャのインデックスを共有する
		DocParamIdx ParamIdx;
		std::optional<DocReading> Reading; // 現在の論理行の読取（文毎の分割と項目の読取で共有する）
		// 纏めた後の並びの論理行の，１つのドキュメントとしての読取（整形仕様 8.4.6）
		const auto Read = [&] -> std::optional<std::vector<DocItem>> {
			Reading = CodeLineStarts(Rules, Form, Lines, Previous);
			// 項目の返戻
			return ParseItems(Rules, Lines, FunctionSig, Reading, ParamIdx);
		};
		std::optional<std::vector<DocItem>> Items = Read();
		if(!Before.empty() || !After.empty()) {
			MergeDescription(Rules, Items, Before, After, DescriptionEnd, Lines);
			Items = Read();
		}
		// 統合と纏めを済ませた本文を文毎の論理行へ分け（整形仕様 8.3），分けた後の本文で項目を読む（整形仕様 8.4）
		std::vector<bool> IsHead;
		if(SplitSentenceLines(Rules, Reading, Previous, Lines, IsHead)) Items = Read();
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
			if(!IsHead.empty()) IsHead.insert(IsHead.begin(), false);
			Items = Read();
		}
		// 概要を要素で表す形式の最初の開始・終了の対の概要の要素が，正規化の後に内容を持たず別の論理行に跨る時は，其の対を１つの論理行とし内容の位置を空とする（整形仕様 2.3，8.3）
		if(Items && Summary.Form == DocItemForm::XmlElement) if(
			const std::vector<DocItem>::const_iterator Pair = std::ranges::find_if(*Items, IsSummaryPair);
			Pair != Items->end() && Pair->OpenLine < Pair->CloseLine
		) {
			const size_t OpenLine = Pair->OpenLine, CloseLine = Pair->CloseLine, OpenEnd = Pair->OpenOffset + 1;
			const size_t CloseStart = Pair->CloseOffset;
			// 内容の各論理行の部分が，空白と正規化で除く区切子だけか
			bool IsEmpty = true;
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
				if(!IsHead.empty()) {
					IsHead.erase(
						IsHead.begin() + static_cast<std::ptrdiff_t>(OpenLine + 1),
						IsHead.begin() + static_cast<std::ptrdiff_t>(CloseLine + 1)
					);
				}
				Items = Read();
			}
		}
		// 整合で使う同じ項目の，区間間の補完判定への共有
		if(Coverage) CoverItems(Items, *Coverage);
		// 同じ項目を使った整合結果の返戻
		return ReconcileLogicalLines(Rules, Lines, FunctionSig, Items, Completion, IsHead, &IsLineSplitHead, IsOutsideBody);
	}

	/**
	 * 同期しないドキュメントの同義の記法の統一と概要の位置の空の論理行の確定の関数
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
		// 説明対象が，同期を止めて記法を保った定義自身又は其れを包む宣言か（整形仕様 8.4.8）
		const auto IsStoppedDef = [&Syntax, &Tables, &Comments, &Records](const size_t Idx) -> bool {
			const NodeId Target = Comments.DocTargets[Idx];
			const NodeId Def = GetFactsOf(Syntax, Target, Tables).IsDef ? Target : GetDefOf(Syntax, Target, Tables);
			// 同期を止める定義へ所属するかの返戻
			return Records[Idx].ShouldKeepNotation && Def != NoNode && (Def == Target || SignatureExtractor::IsDocWrapper(Syntax, Target));
		};
		// 同期しない独立したドキュメントの記録の番号と，振分の作業列
		std::vector<size_t> Indices, Scratch;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			const CommentRecord &Record = Records[Idx];
			if(Record.Kind != CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before || Record.IsEmbeddedEdge) continue;
			const NodeId Target = Comments.DocTargets[Idx], Place = Comments.PlacementTargets[Idx];
			if(Place == NoNode || Syntax.Is(Target, Role::Error)) continue;
			// 同期を止める定義へ所属するドキュメントの追加（本体の中の内側の物は，本体の先頭に在るかを此の段で決めない為に除く）
			if(IsStoppedDef(Idx)) {
				if(!CommentRepository::GetRulesOf(Record).IsInnerDoc(Record.Notation)) Indices.push_back(Idx);
				continue;
			}
			if(GetFactsOf(Syntax, Target, Tables).IsDef) continue;
			// 包む宣言を含めて定義へ所属するドキュメント（同期の段が扱う）と，エラーを持つ定義の部分のドキュメント（記法を保つ）の読飛し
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
		// 既存の順を保てる列は共有し，其の他は固定幅の番号を下位の桁から安定して振り分ける
		const auto Distribute = [&Indices, &Scratch]<typename Key>(const Key &KeyOf) -> void {
			// 既に目的の順に並ぶ列の保持
			if(std::ranges::is_sorted(Indices, std::less(), KeyOf)) return;
			Scratch.resize(Indices.size());
			for(size_t Shift = 0; Shift < static_cast<size_t>(std::numeric_limits<decltype(KeyOf(size_t()))>::digits); Shift += 8) {
				std::array<size_t, 256> Starts{};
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
				NormalizeLoneDoc(
					std::span<const size_t>(Indices).subspan(Begin, End - Begin),
					IsStoppedDef(Indices[Begin]),
					Comments.GetStructure(),
					Records
				);
				Begin = End;
			}
			PlaceBegin = PlaceEnd;
		}
		// 終了
		return;
	}

	/**
	 * 埋込ドキュメントの記法を要する後続文と，行の位置を保つエンコーディング宣言の後続文の所属の分離関数
	 * 読取専用の文境界と共有するコード判定から分離し，句点・読点・空白の正規化はグループ確定後の段へ残す
	 * 処理系が宣言を読む頭部に置かれ得る記録の，行記法へ変えるとエンコーディング宣言の形に為る文はドキュメントへ取り込まず，前の説明文とは別の記録にする
	 * 行の位置を保つ宣言の行はドキュメントに入らない為，宣言の文の後の文だけを別の記録にして説明とし，宣言の行は原文のドキュメントの境界からも外す（整形仕様 5.1.2）
	 * 記録数 C，対象本文長 N，文境界の収集費用 Q と固定した登録定義の照合費用 R に対し O(C + N + Q + R)
	 * @param Comments 分解した本文と其の共有構造を持つ記録
	 * @throws std::bad_alloc 記録・テキスト又は共有構造のメモリーを確保出来ない場合
	 * @throws std::length_error 記録・テキスト又は共有構造が格納先の上限を超える場合
	 * @throws FormatLimitExceeded 記法の定義が無い場合
	 */
	void DocCommentSynchronizer::SplitRecords(CommentRepository &Comments) {
		// 分離する記録と文境界の位置
		struct Partitions {
			size_t Record; // 分ける元の記録
			std::vector<size_t> Starts; // 後続文の開始位置
		};
		std::vector<Partitions> Selected;
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			const std::string &Text = Record.Text;
			const bool IsFixed = Record.Format.HasFixedEncodingLine;
			if(
				!IsFixed && (Record.Notation != CommentNotation::RubyEmbeddedDocument || !Record.Format.CanBeEncodingHeader) ||
				Text.find('\n') < Text.size() || Comments.GetOutputStructure().HasUnclosedCode(Idx)
			) continue;
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			const CommentStructure &Structure = Comments.GetOutputStructure();
			const std::vector<size_t> Boundaries =
			CommentNormalizer::GetSentenceStarts(Text, Structure.GetCodeMask(Idx), nullptr, {}, Structure.CanWidenSeparators());
			// 宣言の文の後の最初の文の開始
			if(IsFixed) {
				const std::optional<CommentRepository::EncodingDecl> Decl =
				CommentRepository::FindEncodingDecl(Rules.OutputForms.Conditions, Text, false);
				const std::vector<size_t>::const_iterator Next = Decl ? std::ranges::lower_bound(Boundaries, Decl->NameEnd) : Boundaries.end();
				if(Next == Boundaries.end()) Record.Format.InputGroup = NoCommentGroup;
				else Selected.push_back({Idx, {*Next}});
				continue;
			}
			// 採用する `# ` の行記法は登録形だけを照合し，文毎の末尾の合成を省く
			if(
				std::vector<size_t> Starts = CommentRepository::GetRegisteredSentenceStarts(Rules.OutputForms.Conditions, Text, Boundaries);
				!Starts.empty()
			) Selected.push_back({Idx, std::move(Starts)});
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
			Record.InputText.reset();
			size_t Begin = 0;
			for(const size_t End : Starts) {
				CommentRecord &Part = Split.emplace_back(Record);
				Part.Text = std::string_view(Text).substr(Begin, End - Begin);
				if(Record.Format.HasFixedEncodingLine) {
					if(Begin) {
						Part.Format.HasEncodingDecl = Part.Format.HasFixedEncodingLine = false;
						Part.SplitLines = {0};
					} else Part.Format.InputGroup = NoCommentGroup;
				}
				CommentRepository::ResolveOutput(Part);
				Begin = End;
			}
		}
		Comments.AnchorIdx.clear();
		Comments.Records = std::move(Split);
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), BoolView()), Comments.GetStructure())
		);
		// 終了
		return;
	}

	/**
	 * 確定済のコード行に依るドキュメントの種別と後続境界の確定関数（整形仕様 8.2，8.4）
	 * 何処にも所属しない前のメンバーのドキュメント（定義の本体の中の通常の文に付いた物，定義の見出の途中に在る独立した物，空に畳む本体の中の物と，項目の無いファイル・囲みの中の物）は，通常コメントへ変える
	 * 説明対象（前置の属性を含む）が確定済のコード行の途中から始まる独立したドキュメントと，定義の見出の中に在り何れにも所属しない独立したドキュメントは，通常の独立コメントへ変える
	 * 確定済のコード行で説明対象より後へ出る行末のドキュメントは，通常の行末コメントへ変える
	 * 境界トークンがコード行の途中に為った独立した通常コメントは，其のコード行の先頭のトークンを後続境界とアンカーにする
	 * 見出の中かを置換の前のアンカーで判定する為，定義の見出の中から其の定義の頭へ移る物は置き換えず，本体の中から移る物は見出の中の物とする
	 * 記録数 C，ノード数 N，コードの断片数 A，説明対象・ラッパー・本体の判定費用 T，通常コメントへ変える記録の本文長の和 B に対し，ハッシュ操作の期待値で O(C + N + A + T + B)
	 * @param Syntax 読取専用の正規化後の構文
	 * @param Code 確定済のコード配置
	 * @param Comments アンカーのノード毎のコメント
	 * @return 記録毎のドキュメントとして読むか
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	std::vector<bool> DocCommentSynchronizer::SettleLineBoundaries(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		CommentRepository &Comments
	) {
		std::vector<bool> IsDocs(Comments.Records.size());
		// 記録の無い場合の返戻
		if(Comments.Records.empty()) return IsDocs;
		Comments.Reindex();
		if(!Comments.TargetTables) Comments.TargetTables = TablesOf(Syntax, Comments.GetDocumentationSites());
		// 前の要素が宣言・メンバー・仮引数でなく定義の見出の途中である独立した記録か（整形仕様 8.4.3，8.4.5）
		const auto IsMidHeader = [&Syntax, &Comments](const CommentRecord &Record) -> bool {
			// 見出の中の独立した物が属する定義
			TargetTables &Tables = *Comments.TargetTables;
			const NodeId Def = Record.Kind == CommentKind::OwnLine && Record.Placement.Side == CommentPlacement::Before ?
			GetDefOf(Syntax, Record.Anchor, Tables) :
			NoNode;
			// 定義の見出の外に在る事の返戻
			if(Def == NoNode) return false;
			const NodeId Target = GetDocTargetOf(Syntax, Record.Anchor, Record.Kind, Tables);
			const NodeId Head = SignatureExtractor::GetLeadOf(Syntax, GetFactsOf(Syntax, Def, Tables).Anchor);
			// 後続が見出の部分・メンバーでなく，見出の最初のトークンより後に在るかの返戻
			return Target != NoNode && Syntax.HasNodeWithin(Target, Def) &&
			Syntax.GetFirstEdge(Head).Leaf != Syntax.GetFirstEdge(Record.Anchor).Leaf;
		};
		// 何処にも所属しない前のメンバーのドキュメント（定義の本体の中の通常の文に付いた物，定義の見出の途中に在る独立した物，空に畳む本体の中の物と，項目の無いファイル・囲みの中の物）の記法は，通常コメントへ変える（保護領域・型のメンバー・最上位の宣言の物は記法を保つ）
		for(CommentRecord &Record : Comments.Records) {
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			if(
				!CommentRepository::IsMemberDoc(Rules, Record) || !Record.Placement.IsEmptyBody && !Record.IsFromBody && (
					Record.Anchor != Syntax.GetRoot() && Record.Placement.Side != CommentPlacement::Inside ||
					Syntax.GetNamedChild(Record.Anchor, 0) != NoNode
				) && (
					!GetFactsOf(Syntax, Record.Anchor, *Comments.TargetTables).IsInDefBody ||
					GetDocTargetOf(Syntax, Record.Anchor, Record.Kind, *Comments.TargetTables) != NoNode
				) && !IsMidHeader(Record)
			) continue;
			CommentRepository::ConvertDoc(Rules, Record);
			CommentRepository::ResolveOutput(Record);
		}
		const std::vector<NodeId> Targets = GetDocTargets(Syntax, Comments, &Comments.TargetTables);
		const std::vector<NodeId> Placed = PlacedTargets(Syntax, Code, Comments.GetRecords(), Targets);
		// 前のメンバーのドキュメントは，置く位置を持たずに元の位置で記法を保つ為，ドキュメントとする（整形仕様 8.1.2）
		for(size_t Idx = 0; Idx < IsDocs.size(); ++Idx) {
			const CommentRecord &Record = Comments.Records[Idx];
			IsDocs[Idx] = Placed[Idx] != NoNode || CommentRepository::IsMemberDoc(CommentRepository::GetRulesOf(Record), Record);
		}
		// 説明対象が行の途中から始まる独立・行末のドキュメントと，定義の見出の中の何れにも所属しない独立したドキュメントの，同じ種別の通常コメントへの変更
		// 本体の開きの前の物も見出の中に在り，見出の中の型のメンバーの並びの末尾の前のメンバーのドキュメントは，行の最初から始まる其のメンバーへ所属する
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(Placed[Idx] != NoNode || Record.Kind != CommentKind::OwnLine && Targets[Idx] == NoNode || !IsDoc(Record)) continue;
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			if(Targets[Idx] == NoNode) {
				if(Record.Placement.Side != CommentPlacement::Before || Record.IsEmbeddedEdge || Rules.IsInnerDoc(Record.Notation)) continue;
				const uint16_t Kept = KeptTokensBefore(Syntax, Comments.RemovedTokens, Record.Anchor, Record.Placement.TokensBefore);
				const NodeId Opener = GetCrossedToken(Syntax, Record.Anchor, Kept, Role::OpeningBraceToken);
				// 本体の外で，開きの前の位置を囲む構文
				NodeId Outer = Opener == NoNode ? Record.Anchor : Syntax.GetParentOf(Opener);
				while(
					Syntax.Is(Outer, Role::DefBody) &&
					(Syntax.IsTokenRole(Syntax.GetFirstEdge(Outer).Leaf, Role::OpeningBraceToken) || Syntax.Is(Outer, Role::TryStmt))
				) Outer = Syntax.GetParentOf(Outer);
				// 型のメンバーの並びの末尾の物は，其のメンバーが行の最初から始まるかだけで決まる
				if(
					CommentRepository::IsMemberDoc(Rules, Record) && IsTypeMemberSeq(Syntax, Syntax.GetParentOf(Record.Anchor)) ?
					IsAtLineStart(Code, GetPrevMemberOf(Syntax, Comments.RemovedTokens, Record)) :
					GetDefOf(Syntax, Outer, *Comments.TargetTables) == NoNode ||
					Opener == NoNode && GetDocTargetOf(Syntax, Record.Anchor, Record.Kind, *Comments.TargetTables) != NoNode
				) continue;
			}
			const CommentOutputForm *const Plain = Rules.GetAdoptedFormOf(CommentUse::Plain);
			// ソース側に保持するドキュメントの形式は記法を変えない（整形仕様 5.6，8.4）
			if(!Plain || Rules.IsDocSrcOwned) continue;
			CommentRepository::ConvertDoc(Rules, Record);
			Record.Notation = Plain->Notation;
			CommentRepository::ResolveOutput(Record);
			IsDocs[Idx] = false;
		}
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		// 行頭のドキュメント化対象の定義の頭（包む宣言と前置の属性を含む）の直前に在る文中・行末のドキュメントは，定義の開始を独立したコード行へ置き，採用形式の行に分ける為，説明対象に依らず独立したドキュメントへ変える（整形仕様 2.2, 7.2.1, 8.1.2, 8.5.2）
		// 行末の前のメンバーのドキュメントは，後の定義を説明しない
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(
				Targets[Idx] == NoNode || Record.Kind == CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before ||
				Record.Placement.TokensBefore || !IsDoc(Record) || Record.Anchor >= Anchors.Nodes.size() ||
				!IsAtLineStart(Code, Record.Anchor) ||
				Record.Kind == CommentKind::Trailing && CommentRepository::IsMemberDoc(CommentRepository::GetRulesOf(Record), Record)
			) continue;
			const NodeId Def = GetDefOf(Syntax, Record.Anchor, *Comments.TargetTables);
			if(Def == NoNode) continue;
			if(
				const NodeId Head = GetFactsOf(Syntax, Def, *Comments.TargetTables).Anchor;
				Head >= Anchors.Nodes.size() || !Anchors.Nodes[Head].IsPlaced || Anchors.Nodes[Head].Start != Anchors.Nodes[Record.Anchor].Start
			) continue;
			Record.Kind = CommentKind::OwnLine;
			CommentRepository::ResolveOutput(Record);
		}
		// 境界を置き換える候補だけを集め，候補が無ければノードを走査しない
		std::vector<size_t> Candidates;
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			const CommentRecord &Record = Comments.Records[Idx];
			const NotationRules &Rules = CommentRepository::GetRulesOf(Record);
			if(
				Record.Kind != CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before || Record.IsEmbeddedEdge ||
				Record.Anchor >= Anchors.Nodes.size() || IsAtLineStart(Code, Record.Anchor) ||
				Code.IsContinuationOpen(Anchors.Nodes[Record.Anchor].Start) || IsDoc(Record) && (IsDocs[Idx] || !IsPlainDocForm(Rules)) ||
				Rules.IsInnerDoc(Record.Notation)
			) continue;
			Candidates.push_back(Idx);
		}
		// 候補の無い場合の返戻
		if(Candidates.empty()) return IsDocs;
		// 確定済のコード行毎の先頭のトークン
		const std::span<const CodeFragment> Fragments = Code.GetFragments();
		std::vector<NodeId> LineHeads(Fragments.size(), NoNode);
		for(NodeId Node = 0; Node < Anchors.Nodes.size(); ++Node) {
			const NodeSpan &Span = Anchors.Nodes[Node];
			if(
				!Span.IsPlaced || Span.StartFragment >= Fragments.size() || Syntax.GetChildCount(Node) ||
				LineHeads[Span.StartFragment] != NoNode
			) continue;
			if(Span.Start == Fragments[Span.StartFragment].Start + Fragments[Span.StartFragment].PrefixTabs) {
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
			if(Def == NoNode) return {NoStart, NoStart};
			std::vector<NodeId> Path;
			DefStarts Starts{NoStart, NoStart};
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
		// 後続境界のトークンか構文（空に畳む本体の物は，本体を持つ構文の頭でなく本体の閉じ，整形仕様 8.1.1，8.2）
		const auto BoundaryOf = [&Syntax, &Anchors](const CommentRecord &Record) -> NodeId {
			const NodeId Close = Record.Placement.IsEmptyBody ? Syntax.GetLastEdge(Record.Anchor).Leaf : NoNode;
			// 出力に在る本体の閉じか，アンカーの返戻
			return Syntax.IsTokenRole(Close, Role::ClosingBraceToken) && Close < Anchors.Nodes.size() && Anchors.Nodes[Close].IsPlaced ?
			Close :
			Record.Anchor;
		};
		for(const size_t Idx : Candidates) Positions.try_emplace(BoundaryOf(Comments.Records[Idx]));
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
			return {Node, 0, Starts};
		};
		std::vector<LineFrame> Stack{Enter(Syntax.GetRoot(), DefStarts(NoStart, NoStart))};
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
			const NodeId Boundary = BoundaryOf(Record), Head = LineHeads[Anchors.Nodes[Boundary].StartFragment];
			const LinePosition Position = Positions.at(Boundary);
			if(Head == NoNode || Position.IsInHeader) continue;
			Record.Anchor = Head;
			Record.Placement.IsEmptyBody = false;
			Record.Placement.TokensBefore = 0;
			Record.IsFromBody = Position.IsInBody;
			// ドキュメントを通常コメントと同じ記法で書く形式では，宣言の直前へ移った物が其の宣言のドキュメントに為る（整形仕様 8.1.2）
			IsDocs[Idx] = IsDoc(Record) && GetDocTargetOf(Syntax, Head, Record.Kind, Tables) != NoNode;
		}
		// 記録毎の種別の返戻
		return IsDocs;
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
	 * @param OpaqueBase 入力が不透明なバイトを表した字の先頭（読まなければ０）
	 * @param CanWiden 出力のエンコーディングが全角の区切子を表せるか
	 * @param HasSharedReferences 親が XML では文字参照として読む綴りを，字の儘持つ入力か
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 記録又はドキュメントのメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
	 */
	void DocCommentSynchronizer::Synchronize(
		const SyntaxModel &Syntax,
		const LaidOutCode &Code,
		CommentRepository &Comments,
		const char32_t OpaqueBase,
		const bool CanWiden,
		const bool HasSharedReferences
	) {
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
			// 除いた閉括弧の前の物は，同じ位置へ継続括弧を補った時だけ，括弧の中身の後に結び付ける（整形仕様 2.3，8.2）
			if(const NodeId Enclosed = std::exchange(Record.Placement.Enclosed, NoNode); Enclosed < Anchors.Nodes.size()) {
				if(const NodeSpan &Span = Anchors.Nodes[Enclosed]; Span.IsPlaced && Code.GetContinuationCloseAfter(Span.End)) {
					Record.Anchor = Record.Placement.Enclosed = Enclosed;
					Record.Placement.Side = CommentPlacement::After;
					Record.Placement.TokensBefore = 0;
				}
			}
			if(
				Record.Kind != CommentKind::OwnLine || Record.Placement.Side != CommentPlacement::Before ||
				Record.Anchor >= Anchors.Nodes.size() || !Anchors.Nodes[Record.Anchor].IsPlaced
			) continue;
			// 空文を除いて空に為った本体の閉じの前へ移した物も，元から空の本体の物と同じに扱う
			if(
				const NodeId Body = Syntax.GetParentOf(Record.Anchor);
				!Record.Placement.IsEmptyBody && (
					!Syntax.Is(Record.Anchor, Role::CloserToken) || Syntax.GetNamedChild(Body, 0) != NoNode ||
					!SignatureExtractor::IsDefBodyChild(Syntax, Body)
				)
			) continue;
			const std::unordered_map<uint32_t, NodeId>::const_iterator Found = LineDefs.find(Anchors.Nodes[Record.Anchor].StartFragment);
			if(Found == LineDefs.end()) continue;
			// 本体の中に行を持てない内側のドキュメントは，外側のドキュメントとして同じ同期へ渡す（整形仕様 8.4.1，8.4.6）
			if(CommentRepository::GetRulesOf(Record).IsInnerDoc(Record.Notation)) {
				Record.Notation = CommentRepository::GetOuterNotationOf(Record);
				CommentRepository::ResolveOutput(Record);
			}
			Record.Anchor = Found->second;
			Record.Placement.IsEmptyBody = false;
			Record.Placement.TokensBefore = 0;
			Record.IsFromBody = true;
		}
		// 行の途中から始まる説明対象のドキュメントの通常コメントへの変更と，行の途中に為った後続境界の置換（統合・纏めの対象を決める前）
		const std::vector<bool> IsDocs = SettleLineBoundaries(Syntax, Code, Comments);
		// 項目・コード例を読む前の，入力の論理行の頭の区切子の除去と行頭に出るコード例の開きの確定（整形仕様 8.3.2）
		CommentNormalizer::SettleLineHeads(Comments, IsDocs, OpaqueBase, CanWiden, HasSharedReferences);
		// シグネチャとの対応付
		SynchronizeRecords(Syntax, Code, Comments);
		// 同期の後の種別の判定を所属の確定が共有する
		RecognizeDocs(Syntax, Code, Comments);
		ConfirmGroups(Syntax, Code, Comments);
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
	 * 所属の取得費用 F，アンカー・見出の延照合数 A，原文の記録数 C，見出の開きとの比較で遡るトークン・祖先の延数 W，触れた記録の総数 K，２つ以上の要素を並べる整列の回数 S とドキュメント毎の処理費用の和 D に対し，ハッシュ操作の期待値で O(F + C + A + W + K + 256 S + D)（整列は２つ以下のキーの基数ソート）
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
		// 記録の分離・差替に入る時点でアンカーのインデックスを無効化する
		Comments.AnchorIdx.clear();
		// 記録も同期する定義も無い場合の終了
		if(Comments.GetRecords().empty() && Comments.GetDocumentationSites().empty()) return;
		const ControlFlow Flow(Syntax);
		SplitRecords(Comments);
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
		// 開きから数えた位置を使う，本体の最初の子孫から見出の終わりへの対応付
		const auto AddEntries = [&Syntax, &HeaderEntries](const NodeId End, NodeId Entry, const uint32_t Open) -> void {
			for(uint32_t Minimum = 0; Entry != NoNode; Entry = Syntax.GetNamedChild(Entry, 0)) {
				Minimum += Syntax.GetNode(Entry).Idx;
				HeaderEntries.emplace(Entry, std::pair<NodeId, uint32_t>(End, Minimum - Open));
			}
			// 終了
			return;
		};
		// 本体を包む例外処理も，最初の実本体の開き迄を同じ定義の見出として辿る
		for(const DocumentationSite &Site : Comments.GetDocumentationSites()) {
			// 本体のノードを持たない定義の本体の開き
			if(
				const NodeId End = Syntax.GetChild(Site.Anchor, GetHeaderEndOf(Syntax, Site.Anchor, Tables));
				End != NoNode && Syntax.IsTokenRole(End, Role::OpeningBraceToken)
			) AddEntries(End, Syntax.GetNextNamedSibling(End), Syntax.GetNode(End).Idx);
			for(NodeId Body = Syntax.GetFirstNamedChildWithRole(Site.Anchor, Role::DefBody); Body != NoNode;) {
				if(Syntax.IsTokenRole(Syntax.GetFirstEdge(Body).Leaf, Role::OpeningBraceToken)) {
					if(Syntax.GetNamedChild(Body, 0) == NoNode) {
						const NodeId Close = Syntax.GetChild(Body, Syntax.GetChildCount(Body) - 1);
						if(Syntax.IsTokenRole(Close, Role::ClosingBraceToken)) {
							HeaderEntries.emplace(Close, std::pair<NodeId, uint32_t>(Body, Syntax.GetNode(Close).Idx));
						}
					}
					AddEntries(Body, Syntax.GetNamedChild(Body, 0), 0);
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
		const auto PlacedBefore = [&Syntax, &Code, &Tables](const CommentRecord &Record) -> NodeId {
			// 空の本体の外の後続ノードの探索
			const NodeId Anchor = Record.Anchor;
			NodeId Up = Anchor, Next = Syntax.GetFollowingOf(Anchor);
			while(Next != NoNode && !Syntax.IsNamed(Next) && !Syntax.Is(Next, Role::CloserToken) && Syntax.GetParentOf(Up) != NoNode) {
				Next = Syntax.GetFollowingOf(Up = Syntax.GetParentOf(Up));
			}
			// 後続の行との間に，行幅で補った閉じ（継続括弧・本体の波括弧）の行が在る物の，統合しない事の返戻（整形仕様 8.1.1）
			if(
				const std::vector<NodeSpan> &Spans = Code.GetAnchors().Nodes;
				Record.Placement.Enclosed != NoNode ||
				Anchor < Spans.size() && Next < Spans.size() && Spans[Anchor].IsPlaced && Spans[Next].IsPlaced &&
				Code.GetNextCodeFragment(Spans[Anchor].EndFragment) < Spans[Next].StartFragment
			) return NoNode;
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
		// 前のメンバーのドキュメントが説明する定義（定義でない物を説明するなら `NoNode`）
		const auto MemberDefOf = [&Syntax, &Tables, &Comments](const CommentRecord &Record) -> NodeId {
			// 定義の閉じ・本体の末尾に付く物も，其の定義を説明する
			for(
				NodeId Member = GetPrevMemberOf(Syntax, Comments.RemovedTokens, Record);
				Member != NoNode;
				Member = Syntax.GetParentOf(Member)
			) {
				const NodeId Def = GetDefOf(Syntax, Member, Tables);
				if(Def != NoNode && Syntax.HasNodeWithin(Member, Def)) {
					const NodeId Head = GetFactsOf(Syntax, Def, Tables).Anchor;
					// 定義と其れを包む宣言の範囲の返戻
					return Head != NoNode && Syntax.HasNodeWithin(Head, Member) ? Def : NoNode;
				}
				const NodeId Parent = Syntax.GetParentOf(Member);
				if(Parent == NoNode || Syntax.GetNode(Member).Idx + 1 < Syntax.GetChildCount(Parent)) break;
			}
			// 説明する定義の無い事の返戻
			return NoNode;
		};
		// 元から其の形式として読めない前のメンバーのドキュメントが所属する定義（整形仕様 8.1.2，8.4.8）
		std::unordered_set<NodeId> UnreadableMemberDefs;
		for(size_t Idx = 0; !Rules.MemberDocHead.empty() && Idx < Records.size();) {
			const CommentRecord &First = Records[Idx];
			size_t End = Idx + 1;
			if(!CommentRepository::IsMemberDoc(Rules, First)) {
				Idx = End;
				continue;
			}
			// 原文のドキュメントの境界の中で続く前のメンバーのドキュメントの範囲
			const CommentGroupId Group = First.Format.InputGroup;
			for(size_t Next = End; Group != NoCommentGroup && Next < Records.size(); ++Next) {
				const CommentRecord &Record = Records[Next];
				if(Record.Format.InputGroup == NoCommentGroup) continue;
				if(Record.Format.InputGroup != Group || !CommentRepository::IsMemberDoc(Rules, Record)) break;
				End = Next + 1;
			}
			// 定義を説明する物だけの，本文が其の形式として読めるかの確認
			if(const NodeId Def = MemberDefOf(First); Def != NoNode) {
				// 記号の一部である頭を除いた論理行（囲みの頭は最初の論理行だけに在る）
				std::vector<std::string> Lines;
				for(size_t Part = Idx; Part < End; ++Part) {
					if(!CommentRepository::IsMemberDoc(Rules, Records[Part])) continue;
					const size_t Begin = Lines.size();
					AppendLogicalLines(Records[Part], Lines);
					const size_t HeadEnd =
					CommentRepository::IsBlockNotation(Records[Part].Notation) ? std::min(Begin + 1, Lines.size()) : Lines.size();
					for(size_t Line = Begin; Line < HeadEnd; ++Line) if(Lines[Line].starts_with(Rules.MemberDocHead)) {
						Lines[Line].erase(0, Rules.MemberDocHead.size());
					}
				}
				DocParamIdx ParamIdx;
				if(!ParseItems(Rules, Lines, Signature(), CodeLineStarts(Rules, Rules.GetDocFormOf(First.Notation), Lines), ParamIdx)) {
					UnreadableMemberDefs.insert(Def);
				}
			}
			Idx = End;
		}
		// 内側のドキュメントが所属する項目と，其の同期の対象の位置（同期の対象が無ければ `NoNode`）
		std::unordered_map<NodeId, NodeId> InnerAnchors;
		std::unordered_set<NodeId> OuterAnchors;
		// 本文を持つ内側のドキュメントの入力のグループ（其の中の空の論理行は，本文を持つドキュメントの行とする）
		std::unordered_set<CommentGroupId> InnerGroups;
		for(const CommentRecord &Record : Records) if(Rules.IsInnerDoc(Record.Notation) && !CommentRepository::IsContentless(Record)) {
			InnerGroups.insert(Record.Format.InputGroup);
		}
		// 宣言の統合等で行コメントの後へ積む行記法の内側のドキュメントは，次の整形で通常コメントの論理行と読む為，囲む項目の説明として数えない（整形仕様 8.5.5）
		// 囲みの物は，前の通常コメントを囲みで置いて保つ（整形仕様 8.5.2，8.6）
		std::vector<bool> IsInLineComment(Records.size());
		if(!InnerGroups.empty()) {
			// 出力のコード行へ積む行末コメント
			struct StackedComment {
				uint32_t Fragment; // コード行
				size_t Order; // 原文での順
				size_t Idx; // 記録の位置
			};
			std::vector<StackedComment> Stacked;
			const AnchorPositionMap &Anchors = Code.GetAnchors();
			for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
				const CommentRecord &Record = Records[Idx];
				if(
					Record.Kind != CommentKind::Trailing || CommentRepository::IsContentless(Record) || Record.Anchor >= Anchors.Nodes.size() ||
					!Anchors.Nodes[Record.Anchor].IsPlaced
				) continue;
				Stacked.push_back({Anchors.Nodes[Record.Anchor].EndFragment, Record.OriginalOrder, Idx});
			}
			// 記録はアンカーの順に並ぶ為，配置の段と同じく行毎に原文の順へ揃える
			StableOrder::ByKey(
				std::span(Stacked),
				[](const StackedComment &Comment) -> std::array<size_t, 2> {
					return {Comment.Fragment, Comment.Order};
				}
			);
			for(size_t Pos = 1; Pos < Stacked.size(); ++Pos) {
				// 同じ行の前のコメントが，囲みの内側のドキュメントを除き行コメントとして置かれるか（整形仕様 8.5.2）
				const CommentNotation Prior = Records[Stacked[Pos - 1].Idx].Notation;
				IsInLineComment[Stacked[Pos].Idx] =
				Stacked[Pos - 1].Fragment == Stacked[Pos].Fragment && !CommentRepository::IsBlockNotation(Records[Stacked[Pos].Idx].Notation) &&
				!(Rules.IsInnerDoc(Prior) && CommentRepository::IsBlockNotation(Prior));
			}
		}
		InnerGroups.erase(NoCommentGroup);
		// ドキュメントの入力記法を保つ出力の確定
		const auto KeepNotation = [](CommentRecord &Record) -> void {
			if(IsDoc(Record)) {
				Record.ShouldKeepNotation = true;
				CommentRepository::ResolveOutput(Record);
			}
			// 終了
			return;
		};
		// 見出の開きとの比較は正規化後の構文のトークンで数える為，投影が数えた後に構文正規化で除いたトークンを除く
		const CommentRepository::RemovedTokenCounts &Removed = Comments.RemovedTokens;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Records[Idx];
			const std::unordered_map<NodeId, std::pair<NodeId, uint32_t>>::const_iterator Entry = HeaderEntries.find(Record.Anchor);
			const bool IsBeforeEntry = Record.Placement.Side == CommentPlacement::Before && Entry != HeaderEntries.end();
			const uint16_t Kept = IsBeforeEntry ? KeptTokensBefore(Syntax, Removed, Record.Anchor, Record.Placement.TokensBefore) : 0;
			const bool IsHeaderEntry = IsBeforeEntry && Kept >= Entry->second.second;
			// 本体の先頭にコードを挟まずに続く独立した内側のドキュメントだけを同期の対象とし，其の他は元の位置と記法を保つ（整形仕様 8.4.6）
			if(Rules.IsInnerDoc(Record.Notation)) {
				const NodeId Enclosing = GetFactsOf(Syntax, Record.Anchor, Tables).Enclosing;
				const bool IsSynced = IsBeforeEntry && !IsHeaderEntry && Record.Kind == CommentKind::OwnLine;
				const bool IsInDef = Enclosing != NoNode && GetFactsOf(Syntax, Enclosing, Tables).IsDef;
				// 概要を記述する為の空の論理行は同期の対象だけが持つ為，他の位置の本文の無い物は所属を持たない空のコメント行とする（整形仕様 8.3.4）
				// 定義でない物（ファイル等）の独立した説明の無いドキュメントは，新しい記録を作らない為に其の儘保つ
				if(
					CommentRepository::IsContentless(Record) && !IsSynced && !InnerGroups.contains(Record.Format.InputGroup) &&
					(Record.Kind != CommentKind::OwnLine || IsInDef)
				) {
					CommentRepository::ConvertDoc(Rules, Record);
					CommentRepository::ResolveOutput(Record);
				} else if(!IsInLineComment[Idx]) {
					NodeId &Inner = InnerAnchors.try_emplace(Enclosing, NoNode).first->second;
					if(IsSynced) Inner = Record.Anchor;
					else if(IsInDef) KeepNotation(Record);
				}
				continue;
			}
			// 開きより前から最初の子孫へ降ろされた記録を，種別に依らず本体の見出へ戻す（整形仕様 8.1.2，8.4.6）
			if(IsHeaderEntry) {
				Record.Placement.TokensBefore = static_cast<uint16_t>(Kept - Entry->second.second);
				Record.Anchor = Entry->second.first;
			} else if(
				Record.Kind == CommentKind::OwnLine && !Record.Placement.IsEmptyBody && Record.Placement.Side == CommentPlacement::After
			) if(const NodeId Next = PlacedBefore(Record); Next != NoNode) {
				Record.Anchor = Next;
				Record.Placement.Side = CommentPlacement::Before;
				Record.Placement.TokensBefore = 0;
			}
		}
		// 統合し得るドキュメントを持つアンカーと，前置の語の断片より後に統合し得る独立した説明を持つ定義（其の中のドキュメントの有無）
		std::unordered_set<NodeId> DocAnchors;
		std::unordered_map<NodeId, bool> FollowingDocs;
		// 全先行記録のアンカー毎の所有権の移譲
		for(CommentRecord &Record : SrcRecords) if(Record.Placement.Side == CommentPlacement::Before) {
			if(IsMergeable(Record) && !Rules.IsInnerDoc(Record.Notation)) {
				OuterAnchors.insert(Record.Anchor);
				if(IsDoc(Record)) DocAnchors.insert(Record.Anchor);
				const NodeId Def = Record.Kind == CommentKind::OwnLine ? GetDefOf(Syntax, Record.Anchor, Tables) : NoNode;
				// 定義の部分のドキュメントは，定義の説明でない為に除く
				if(
					Def != NoNode && SignatureExtractor::GetLeadingFragmentOf(Syntax, Def) != NoNode && Syntax.HasNodeWithin(Def, Record.Anchor) &&
					(!IsDoc(Record) || Syntax.HasNodeWithin(GetDocTargetOf(Syntax, Record.Anchor, Record.Kind, Tables), Def))
				) {
					bool &HasDoc = FollowingDocs.try_emplace(Def, false).first->second;
					HasDoc = HasDoc || IsDoc(Record);
				}
			}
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
			// 前置の語の断片は保護領域の為，既存の説明は断片と同じ側へ纏める（両側に在ればドキュメントの在る側，双方に在れば定義の直前，整形仕様 5.4，8.4.6）
			const std::unordered_map<NodeId, bool>::const_iterator Following = FollowingDocs.find(Site.Anchor);
			const NodeId Outer = Following != FollowingDocs.end() &&
			(Following->second || !DocAnchors.contains(SignatureExtractor::GetLeadingFragmentOf(Syntax, Site.Anchor))) ?
			Site.Anchor :
			GetFactsOf(Syntax, Site.Anchor, Tables).Anchor;
			if(Found == InnerAnchors.end() || Outer != NoNode && OuterAnchors.contains(Outer)) Sites.push_back({&Site, Outer, false});
			if(Inner != NoNode) Sites.push_back({&Site, Inner, true});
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
			// ドキュメントを付けない定義と，ソース側に保持するドキュメントの形式の定義の読飛し（整形仕様 8.4）
			if(!GetFactsOf(Syntax, Node, Tables).IsDef || IsSrcOwned) continue;
			// 定義の始まりがマクロの読みで分かれ，定義との間に統合し得る説明が無いか，マクロの側にドキュメントが在る場合の，説明を置く位置が定まらない事に依る読飛し（整形仕様 5.4）
			if(
				const NodeId Item = SignatureExtractor::GetSplitItemOf(Syntax, Location.Anchor);
				Item != NoNode && !DocAnchors.contains(Location.Anchor) &&
				(DocAnchors.contains(Item) || !OuterAnchors.contains(Location.Anchor))
			) continue;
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
			// 前置の属性を含む定義の頭（此処に付く物は定義の前，前置の属性の後のアンカーに付く行末・文中の物は見出の中に在る）
			const NodeId Head = Location.IsInner ? Anchor : SignatureExtractor::GetDocLeadOf(Syntax, Anchor, Anchor);
			// 独立コメントと既存ドキュメントを同期し，前のメンバーのドキュメントと，其の他の行末・文中のコメントは其の儘戻す
			const std::vector<CommentRecord>::iterator Split = std::stable_partition(
				OldLeading.begin(),
				OldLeading.end(),
				[&Rules, &Location, IsBeforeDef = Head == Anchor](const CommentRecord &Comment) -> bool {
					// 同じ側の独立コメント又は同期する既存ドキュメントかの返戻
					return (Comment.Kind == CommentKind::OwnLine || IsBeforeDef && IsMergeable(Comment)) &&
					!CommentRepository::IsMemberDoc(Rules, Comment) && Rules.IsInnerDoc(Comment.Notation) == Location.IsInner;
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
			// 同期の対象の形式（独立したドキュメントを先に見て，最後の物の形式を対象とし，形式の異なる物は元の記法を保つ，整形仕様 8.4.6，8.5.2）
			std::optional<DocumentFormId> Container = NewForm ? Rules.GetDocFormOf(NewForm->Notation) : std::nullopt;
			bool HasOwnLineDoc = false;
			for(const CommentRecord &Comment : OldLeading) if(const std::optional<DocumentFormId> Form = OutputDocOf(Comment)) {
				const bool IsOwnLine = Comment.Kind == CommentKind::OwnLine;
				if(IsOwnLine || !HasOwnLineDoc) Container = Form;
				HasOwnLineDoc = HasOwnLineDoc || IsOwnLine;
			}
			// 説明対象（前置の属性を含む）が確定済のコード行の途中から始まる定義へは，通常コメントを統合しない（整形仕様 8.4）
			const bool IsLineHeadDef = Location.IsInner || IsAtLineStart(Code, Location.Anchor);
			const auto CanMergeInto = [IsLineHeadDef](const CommentRecord &Comment) -> bool {
				// 既存ドキュメント又は統合し得る通常コメントかの返戻
				return IsMergeable(Comment) && (IsDoc(Comment) || IsLineHeadDef);
			};
			enum class DocScope : uint8_t {Whole, Part, Outside}; // 定義に対するドキュメントの説明対象の区分（整形仕様 8.1 の「既存ドキュメントの認識」） // 定義自身又は其れを包む宣言，見出の中のメンバー・仮引数・型仮引数，其の他
			const auto GetScopeOf = [&Syntax, &Tables, Node](const CommentRecord &Comment) -> DocScope {
				// 定義と其れを包む宣言の範囲（見出の部分の祖先）
				NodeId Outer = Node;
				for(
					NodeId Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Outer);
					Wrapper != NoNode;
					Wrapper = SignatureExtractor::GetDocWrapperOf(Syntax, Outer)
				) Outer = Wrapper;
				// 説明対象が定義・包む宣言自身か（定義から包む宣言迄の祖先に在るか）
				const NodeId Target = GetDocTargetOf(Syntax, Comment.Anchor, Comment.Kind, Tables);
				// 説明対象が定義・包む宣言自身である事の返戻
				for(NodeId Up = Node; Up != NoNode; Up = Up == Outer ? NoNode : Syntax.GetParentOf(Up)) if(Up == Target) return DocScope::Whole;
				// 説明対象を含む，包む宣言自身又は其の前置の属性の探索
				const NodeId Parent = Syntax.GetParentOf(Outer);
				NodeId Up = Target;
				while(Up != NoNode && Up != Outer) {
					const NodeId Next = Syntax.GetParentOf(Up);
					if(Up != Target && Next == Parent) break;
					Up = Next;
				}
				// 見出の部分か定義の外かの返戻
				return Up == Outer || Up != NoNode && Syntax.Is(Up, Role::AttachPrefix) ? DocScope::Part : DocScope::Outside;
			};
			// 見出の中のメンバー・仮引数・型仮引数へ所属するドキュメントか
			// ドキュメントを通常コメントと同じ記法で書く形式（Go の `//` 等）の見出の中のドキュメントは，見出の中の通常コメントとして定義へも所属し，定義へ所属させる（整形仕様 8.1 の「既存ドキュメントの認識」）
			const bool IsPlainDocForm = DocCommentReader::IsPlainDocForm(Rules);
			// 概要を要素で表し，ドキュメントを纏めない形式か（整形仕様 8.4.6）
			const DocVocabularyEntry &Summary = VocabularyOf(Rules.Vocabulary, DocDescription::Summary);
			const bool IsXmlDocForm = Summary.Form == DocItemForm::XmlElement;
			const auto IsPartDoc = [&GetScopeOf, IsPlainDocForm](const CommentRecord &Comment) -> bool {
				// 通常コメントと同じ記法で書く形式の物を除く，説明対象が定義の見出の部分のドキュメントかの返戻
				return IsDoc(Comment) && !IsPlainDocForm && GetScopeOf(Comment) == DocScope::Part;
			};
			// 説明を置く境界との間に前置の語の断片を挟む記録（断片を越えて移さない，整形仕様 5.4）の照合
			const bool HasFragment = !Location.IsInner && SignatureExtractor::GetLeadingFragmentOf(Syntax, Node) != NoNode;
			const auto IsAcrossFragment = [&Syntax, Node, HasFragment, IsAfter = Anchor == Node](const CommentRecord &Comment) -> bool {
				// 断片の前後の異なる側に在るかの返戻
				return HasFragment && Syntax.HasNodeWithin(Node, Comment.Anchor) != IsAfter;
			};
			// 見出から同期するドキュメントへ移す記録（見出の中の独立した物と，前置の属性の前に在る物）の照合（整形仕様 8.4.5，8.4.6）
			const auto IsHeaderMergeable =
			[&CanMergeInto, &IsPartDoc, &IsAcrossFragment, &Rules, &Location, Head](const CommentRecord &Comment) -> bool {
				// 形式に依らず見出からドキュメントの側へ移せる記録かの返戻
				return !Location.IsInner && !Rules.IsInnerDoc(Comment.Notation) &&
				(Comment.Kind == CommentKind::OwnLine || Comment.Anchor == Head) && CanMergeInto(Comment) && !IsPartDoc(Comment) &&
				!IsAcrossFragment(Comment);
			};
			// 見出の中の最後の独立したドキュメントの原文順
			size_t HeaderDocOrder = 0;
			// 同期の対象とする見出の中のドキュメントより前に在り，統合せずに其の前へ置く通常コメントの照合（整形仕様 8.4.5）
			const auto IsBeforeHeaderDoc = [&HeaderDocOrder, &IsAcrossFragment, IsPlainDocForm](const CommentRecord &Comment) -> bool {
				// 対象より前に在る独立した通常コメントかの返戻
				return !IsPlainDocForm && Comment.Kind == CommentKind::OwnLine && Comment.OriginalOrder < HeaderDocOrder && !IsDoc(Comment) &&
				IsMergeable(Comment) && !IsAcrossFragment(Comment);
			};
			// 見出から定義のドキュメントの側へ移す記録（対象の前へ置く通常コメントを除く）の照合
			const auto IsHeaderTaken = [&OutputDocOf, &IsHeaderMergeable, &Container](const CommentRecord &Comment) -> bool {
				// 独立した記録は形式に依らず移す
				if(Comment.Kind == CommentKind::OwnLine) return IsHeaderMergeable(Comment);
				// ドキュメント形式の照合
				const std::optional<DocumentFormId> Form = OutputDocOf(Comment);
				// 見出からドキュメントの側へ移す記録かの返戻
				return (!Form || Form == Container) && IsHeaderMergeable(Comment);
			};
			// 見出の中の元の位置に保つ，定義へ所属する独立でないドキュメントと断片を挟むドキュメント（前のメンバーの物を除く）の照合（整形仕様 5.4，8.4.6）
			const auto IsHeaderKept = [&GetScopeOf, &IsAcrossFragment, &Rules, &Location, Head](const CommentRecord &Comment) -> bool {
				// 囲む本体の説明の同期と内側のドキュメントを除く，定義へ所属する見出の中の文中・行末のドキュメントかの返戻
				return (Comment.Kind != CommentKind::OwnLine || IsAcrossFragment(Comment)) && Comment.Anchor != Head && !Location.IsInner &&
				IsDoc(Comment) && !Rules.IsInnerDoc(Comment.Notation) && !CommentRepository::IsMemberDoc(Rules, Comment) &&
				GetScopeOf(Comment) == DocScope::Whole;
			};
			// 前置の属性（兄弟の装飾子等）と本体の手前迄の子と，波括弧で開く本体（本体の前に在る物だけを見る，開きのトークンの無い本体の前の物は本体の中）
			struct HeaderSelection {
				LeadingRecords *Leading; // 説明を持つ見出のアンカーの先行の記録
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
					if(!Syntax.Is(Child, Role::CloserToken)) Body = Child;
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
			// 見出の先行記録の最初の原文順（説明対象の頭は見出の何れの記録よりも前）
			std::optional<size_t> HeaderFirstOrder;
			// 先行の記録を持つ見出のノードの収集と，定義の前に独立したドキュメントが無い時の，見出の中の最後の物に依る同期の対象の形式の確定
			const auto TakeHeader = [&](const NodeId Child) -> void {
				// 見出の先行記録の探索
				const LeadingMap::iterator Found = LeadingOf.find(Child);
				// 記録の無い見出の終了
				if(Found == LeadingOf.end() || Found->second.Records.empty()) return;
				HeaderSelections.push_back({&Found->second, {}});
				for(const CommentRecord &Record : Found->second.Records) {
					HeaderFirstOrder = std::min(HeaderFirstOrder.value_or(Record.OriginalOrder), Record.OriginalOrder);
					if(HasOwnLineDoc || Record.Kind != CommentKind::OwnLine || Record.OriginalOrder < HeaderDocOrder) continue;
					if(const std::optional<DocumentFormId> Form = OutputDocOf(Record); Form && IsHeaderMergeable(Record)) {
						Container = Form;
						HeaderDocOrder = Record.OriginalOrder;
					}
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
			// 元の位置と記法を保つドキュメントの，形式と論理行の収集
			std::vector<std::pair<std::optional<DocumentFormId>, std::vector<std::string>>> KeptDocs;
			const auto KeepInPlace = [&IsHeaderKept, &KeepNotation, &OutputDocOf, &KeptDocs](CommentRecord &Record) -> void {
				if(IsHeaderKept(Record)) {
					KeepNotation(Record);
					AppendLogicalLines(Record, KeptDocs.emplace_back(OutputDocOf(Record), std::vector<std::string>()).second);
				}
				// 終了
				return;
			};
			for(CommentRecord &Record : Others) KeepInPlace(Record);
			// 見出の中の統合し得る通常コメントと，同期するドキュメントの有無
			std::vector<const CommentRecord *> HeaderPlains;
			bool HasHeaderDocs = false;
			for(HeaderSelection &Selection : HeaderSelections) for(const CommentRecord &Record : Selection.Leading->Records) {
				const bool IsBefore = IsBeforeHeaderDoc(Record);
				if(!IsBefore && !IsHeaderTaken(Record)) continue;
				Selection.Indices.push_back(static_cast<size_t>(&Record - Selection.Leading->Records.data()));
				if(IsBefore) continue;
				if(!IsDoc(Record)) HeaderPlains.push_back(&Record);
				else if(Record.Kind == CommentKind::OwnLine && OutputDocOf(Record) == Container && !(IsXmlDocForm && HasOwnLineDoc)) {
					HasHeaderDocs = true;
				}
			}
			StableOrder::ByKey(
				std::span(HeaderPlains),
				[](const CommentRecord *const Record) -> std::array<size_t, 1> {
					// 原文の順の返戻
					return {Record->OriginalOrder};
				}
			);
			// 定義へ続く通常コメントの最初（見出の中のドキュメントと纏める時は統合しない，整形仕様 8.4.6）
			size_t PlainStart = LeadingCount;
			while(
				!HasHeaderDocs && PlainStart && OldLeading[PlainStart - 1].Kind == CommentKind::OwnLine && !IsDoc(OldLeading[PlainStart - 1])
			) --PlainStart;
			std::vector<std::string> PlainLines;
			for(size_t Idx = PlainStart; Idx < LeadingCount; ++Idx) if(CanMergeInto(OldLeading[Idx])) {
				AppendLogicalLines(OldLeading[Idx], PlainLines);
			}
			for(const CommentRecord *const Record : HeaderPlains) AppendLogicalLines(*Record, PlainLines);
			// 同じ形式の行記法を持たない形式で，囲みに入れる統合後の本文
			std::string FramedText;
			if(Container && !CommentRepository::FindDocNotation(Rules, *Container, Location.IsInner, false)) {
				for(const std::string &Line : PlainLines) FramedText.append(Line).push_back('\n');
			}
			// 概要を要素で表す形式の通常コメントは，字を変えずに概要の要素の内容とした本文で読む（整形仕様 8.4.4）
			if(IsXmlDocForm && !PlainLines.empty()) {
				PlainLines.front().insert(0, Summary.Prefix);
				PlainLines.back() += Summary.Suffix;
			}
			// 全てを加えた後のドキュメントが其の形式として読めない定義は，通常コメントを統合しない（整形仕様 8.4.4，8.4.8）
			DocParamIdx PlainParams;
			const bool CanMergePlains = CommentRepository::CanFrame(Rules, FramedText) &&
			(PlainLines.empty() || ParseItems(Rules, PlainLines, Signature(), CodeLineStarts(Rules, Container, PlainLines), PlainParams));
			// 後続境界のコード行が定義の頭の行か（統合しない物は，頭の行に在れば定義の前へ，其の他の行に在れば其の行の前へ置く，整形仕様 8.2，8.5.4）
			const auto IsOnHeadLine = [&Spans = Code.GetAnchors().Nodes, Head](const CommentRecord &Comment) -> bool {
				// 位置を持たない物を含む，定義の頭と同じ行に在る事の返戻
				return Comment.Anchor >= Spans.size() || Head >= Spans.size() || !Spans[Comment.Anchor].IsPlaced ||
				Spans[Comment.Anchor].StartFragment == Spans[Head].StartFragment;
			};
			// 見出の先行の記録の内，見出からドキュメントの側へ移す物のコピー
			for(HeaderSelection &Selection : HeaderSelections) {
				std::vector<CommentRecord> &Records = Selection.Leading->Records;
				// 統合出来ず，定義の頭の行にも無い通常コメントは移さない
				if(!CanMergePlains) {
					std::erase_if(
						Selection.Indices,
						[&Records, &IsOnHeadLine, &IsBeforeHeaderDoc](const size_t Idx) -> bool {
							// 元のアンカーに保つ記録かの返戻
							return !IsDoc(Records[Idx]) && !IsOnHeadLine(Records[Idx]) && !IsBeforeHeaderDoc(Records[Idx]);
						}
					);
				}
				for(size_t Idx = 0, Taken = 0; Idx < Records.size(); ++Idx) {
					if(Taken < Selection.Indices.size() && Selection.Indices[Taken] == Idx) {
						OldLeading.push_back(Records[Idx]);
						++Taken;
					} else KeepInPlace(Records[Idx]);
				}
				if(!Selection.Indices.empty()) Selection.Leading->Added = ++AddCount;
			}
			// 型・値の並替後も原文の順を保つ見出の説明の概要への統合
			StableOrder::ByKey(
				std::span(OldLeading).subspan(LeadingCount),
				[](const CommentRecord &Record) -> std::array<size_t, 1> {
					return {Record.OriginalOrder};
				}
			);
			// 同じ記録の訪問で所属・統合可否・原文順を確定し，区間毎の処理でも共有
			// 定義の直前の原文順は説明対象の頭の順（アンカー自身の最後の記録，無ければ見出の最初の記録の順）とし，見出から統合した記録の順に依らない（整形仕様 8.2，8.4）
			std::vector<bool> IsAllDocs(OldLeading.size()), CanMerge(OldLeading.size());
			size_t HeadOrder = LeadingCount ? 0 : HeaderFirstOrder.value_or(std::numeric_limits<size_t>::max());
			std::optional<size_t> LastBoundary, LastDoc;
			for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) {
				const CommentRecord &Record = OldLeading[Idx];
				IsAllDocs[Idx] = IsDoc(Record);
				if(IsAllDocs[Idx]) LastDoc = Idx;
				CanMerge[Idx] =
				CanMergeInto(Record) && (CanMergePlains || IsAllDocs[Idx]) && (Idx < LeadingCount || !IsBeforeHeaderDoc(Record));
				if(Idx < LeadingCount) HeadOrder = std::max(HeadOrder, Record.OriginalOrder);
			}
			// 新しいドキュメントは，定義の前に残る前のメンバーのドキュメント等より後の，定義の直前に置く（整形仕様 8.4.2）
			for(const CommentRecord &Record : Others) if(!Location.IsInner && Record.Kind == CommentKind::OwnLine) {
				HeadOrder = std::max(HeadOrder, Record.OriginalOrder + 1);
			}
			// 項目へ読めない既存のドキュメントは，他の説明と統合すると後の説明が其の項目の続きに為る為，統合しない
			// エラーを持つ定義か，元から其の形式として読めないドキュメントが所属する定義か（整形仕様 8.4.8）
			bool ShouldStopSync =
			Syntax.GetNode(Node).Facts.Has(ConstraintKind::ContainsError) || UnreadableMemberDefs.contains(Node) || std::ranges::any_of(
				KeptDocs,
				[&Rules](const std::pair<std::optional<DocumentFormId>, std::vector<std::string>> &Doc) -> bool {
					DocParamIdx ParamIdx;
					// 元の位置に保つドキュメントが其の形式として読めない事の返戻
					return !ParseItems(Rules, Doc.second, Signature(), CodeLineStarts(Rules, Doc.first, Doc.second), ParamIdx);
				}
			);
			for(size_t Idx = 0; Idx < OldLeading.size();) {
				const CommentGroupId Group = OldLeading[Idx].Format.InputGroup;
				size_t End = Idx + 1;
				while(Group != NoCommentGroup && End < OldLeading.size() && OldLeading[End].Format.InputGroup == Group) ++End;
				if(CanMerge[Idx] && IsAllDocs[Idx]) {
					std::vector<std::string> Lines;
					for(size_t Part = Idx; Part < End; ++Part) AppendLogicalLines(OldLeading[Part], Lines);
					DocParamIdx ParamIdx;
					if(!ParseItems(Rules, Lines, Signature(), CodeLineStarts(Rules, Container, Lines), ParamIdx)) {
						ShouldStopSync = true;
						std::fill(CanMerge.begin() + static_cast<std::ptrdiff_t>(Idx), CanMerge.begin() + static_cast<std::ptrdiff_t>(End), false);
					}
				}
				Idx = End;
			}
			// 同期を止める定義の全てのドキュメントの記法の保持（整形仕様 8.4.8）
			if(ShouldStopSync) {
				for(CommentRecord &Record : OldLeading) KeepNotation(Record);
				for(const HeaderSelection &Selection : HeaderSelections) for(CommentRecord &Record : Selection.Leading->Records) {
					KeepNotation(Record);
				}
			}
			// 同期を止める定義と，同期するドキュメントが無く新しいドキュメントも作らない定義（ソース側に保持したドキュメントは改変しない）は，自動同期を行わない
			if(ShouldStopSync || (!CanCreate || !KeptDocs.empty()) && !LastDoc) {
				OldLeading.erase(OldLeading.begin() + static_cast<std::ptrdiff_t>(LeadingCount), OldLeading.end());
				OldLeading.insert(OldLeading.end(), std::make_move_iterator(Others.begin()), std::make_move_iterator(Others.end()));
				AddLeading(Anchor, std::move(OldLeading));
				// 既存のコメントの復帰と次の定義への移行
				continue;
			}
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
					Idx <= *LastBoundary && Record.Kind == CommentKind::OwnLine && IsAllDocs[Idx] && !CanMerge[Idx] && !Record.IsEmbeddedEdge &&
					!IsSameGroup || IsAllDocs[Idx - 1] && !CanMerge[Idx - 1] && Previous.Kind == CommentKind::OwnLine && !IsSameGroup
				) RunEnds.push_back(Idx);
			}
			RunEnds.push_back(OldLeading.size());
			// シグネチャの抽出（項目を読まない宣言名の形式で既存のコメントの無い定義は，概要の宣言名だけを取る）
			Signature FunctionSig;
			if(OldLeading.empty() && Summary.Policy == DocStylePolicy::NameSummary) {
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
					Record.Kind == CommentKind::OwnLine && CanMerge[Idx] && !IsAllDocs[Idx] && !Record.IsEmbeddedEdge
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
				const BoolView IsDocs{IsAllDocs.cbegin() + Start, IsAllDocs.cbegin() + End};
				if(
					Run != CompletionRun && !std::ranges::any_of(
						IsDocs,
						[](const bool HasDoc) -> bool {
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
				// 見出の中の物か（本体の中から定義の行の頭へ移した統合出来る通常コメントを含む，整形仕様 8.4.3）
				const auto IsHeaderAt = [&OldLeading, &CanMerge, IsDocs, IsPlainDocForm, OwnCount, Start](const size_t Idx) -> bool {
					// 見出から移した記録か，本体の中から移した統合出来る通常コメントかの返戻
					return Idx >= OwnCount || !IsPlainDocForm && OldLeading[Idx].IsFromBody && !IsDocs[Idx] && CanMerge[Start + Idx];
				};
				// 通常コメントと同じ記法で書く形式では，ドキュメントの後の記号を保つ記法の記録と其れより後の記録は，説明の中の位置と記号を保つ為，本文へ統合せず原文の順でドキュメントの直後に置く（整形仕様 8.4.4，8.4.5）
				// 囲みのドキュメントの間に在る見出の外の物は，纏めた物の前に保つ（整形仕様 8.4.6）
				size_t SyncEnd = OldLeading.size();
				if(IsPlainDocForm) {
					size_t LastDocAt = OldLeading.size(), OwnDocEnd = 0;
					for(size_t Idx = 0; Idx < OwnCount; ++Idx) if(IsDocs[Idx] && OldLeading[Idx].Kind == CommentKind::OwnLine) OwnDocEnd = Idx + 1;
					for(size_t Idx = 0; Idx < SyncEnd; ++Idx) {
						const CommentRecord &Record = OldLeading[Idx];
						if(Record.Kind != CommentKind::OwnLine || Record.IsEmbeddedEdge) continue;
						if(IsDocs[Idx]) LastDocAt = Idx;
						else if(
							LastDocAt < Idx && CommentRepository::IsKeptNotation(Rules, Record.Notation) && (
								Idx >= OwnDocEnd || Record.IsFromBody || !CommentRepository::IsBlockNotation(OldLeading[LastDocAt].Notation) &&
								Record.Format.PairingGroup == OldLeading[LastDocAt].Format.PairingGroup
							)
						) SyncEnd = Idx;
					}
				}
				// 定義の前の物の内で同期する物の終わりと，新しいドキュメントの位置（対象の定義の直前）
				const size_t OwnSyncEnd = std::min(OwnCount, SyncEnd), NewAt = OwnCount;
				// 囲みで書くドキュメント（本文が囲みを閉じる記号を含む為に行形式で保つ物を含む）の格納先の，定義の前の最後の独立した物・見出から移した最後の独立した物・文中の物の順の選択（整形仕様 8.4.6, 8.5, 8.6）
				std::optional<size_t> FinalOwnDoc, OwnStore, HeaderStore, InlineStore;
				bool HasLineDoc = false;
				// 行形式のドキュメントの行の添字（アンカー自身の物，見出の行から移した物の順）
				std::vector<size_t> DocLines;
				for(size_t Idx = 0; Idx < SyncEnd; ++Idx) if(IsDocs[Idx]) {
					if(IsDocLineAt(Idx)) DocLines.push_back(Idx);
					const CommentRecord &Record = OldLeading[Idx];
					const bool IsOwn = Idx < OwnCount, IsOwnLine = Record.Kind == CommentKind::OwnLine, IsTarget = OutputDocOf(Record) == Container;
					const bool IsStore = IsTarget && (
						CommentRepository::IsBlockNotation(CommentRepository::GetOutputNotationOf(Record)) || CommentRepository::IsBlockLineDoc(Record)
					);
					if(IsOwnLine) {
						HasLineDoc = HasLineDoc || IsTarget;
						if(IsOwn) {
							FinalOwnDoc = Idx;
							// 続く行を１つのドキュメントとする形式では，前の囲みへ纏める
							if(IsStore) OwnStore = Idx;
							else if(!IsPlainDocForm) OwnStore.reset();
						} else if(IsStore) HeaderStore = Idx;
					} else if(IsTarget && (IsOwn && IsStore || !InlineStore)) InlineStore = Idx;
				}
				size_t DocIdx = OldLeading.size();
				if(OwnStore) DocIdx = *OwnStore;
				else if(HeaderStore) DocIdx = *HeaderStore;
				else if(InlineStore && !HasLineDoc) DocIdx = *InlineStore;
				const bool IsInlineDoc = DocIdx < OldLeading.size() && OldLeading[DocIdx].Kind != CommentKind::OwnLine;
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
				// 定義の前のドキュメント（無ければ見出の中の物）は，最後の物（同じ入力のグループの行）だけを同期の対象とする（整形仕様 8.4.6）
				// 通常コメントと同じ記法で書く形式では続く行を１つのドキュメントとし，纏めない形式では，定義の前の物が在れば見出の中の物を対象としない
				const auto KeepLastDoc =
				[&OldLeading, &FinalOwnDoc, IsPlainDocForm, IsXmlDocForm, OwnCount](std::vector<size_t> &Docs) -> void {
					// 続く行を１つのドキュメントとする形式と，対象の無い列の終了
					if(IsPlainDocForm || Docs.empty()) return;
					size_t Last = Docs.size() - 1;
					while(Last && Docs[Last] >= OwnCount) --Last;
					const bool HasOwnDoc = Docs[Last] < OwnCount;
					if(!HasOwnDoc) Last = Docs.size() - 1;
					const size_t Final = HasOwnDoc ? FinalOwnDoc.value_or(Docs[Last]) : Docs[Last];
					const CommentGroupId FinalGroup = OldLeading[Final].Format.InputGroup;
					size_t Kept = 0;
					for(size_t Pos = 0; Pos < Docs.size(); ++Pos) {
						const bool IsFinalGroup = FinalGroup != NoCommentGroup && OldLeading[Docs[Pos]].Format.InputGroup == FinalGroup;
						if(Pos > Last && !IsXmlDocForm || Docs[Pos] == Final || IsFinalGroup) Docs[Kept++] = Docs[Pos];
					}
					Docs.resize(Kept);
					// 終了
					return;
				};
				// 既存の囲ドキュメント・既存の行形式のドキュメント・新しいドキュメントの書式の順に依る出力記法の選択
				const bool IsBlock = DocIdx < OldLeading.size() || DocLines.empty() && NewMarker.empty();
				// 同じ説明対象・ドキュメント形式の囲みの記録（見出内も含め，原文順へ揃える）
				std::vector<size_t> DocBlocks;
				if(IsBlock) {
					// 既存ドキュメントの項目を，位置と種別に依らず同じシグネチャへ対応付ける
					for(size_t Idx = 0; Idx < SyncEnd; ++Idx) {
						if(
							IsDocs[Idx] && OutputDocOf(OldLeading[Idx]) == Container &&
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
							return {OldLeading[Idx].OriginalOrder};
						}
					);
					KeepLastDoc(DocBlocks);
					if(IsXmlDocForm && !DocBlocks.empty()) DocIdx = DocBlocks.back();
				} else KeepLastDoc(DocLines);
				// 定義の前に在るドキュメントの最後の記録（同期するドキュメントの置場で，此れより前の通常コメントは統合しない）と，見出の中の纏めるドキュメントの有無
				std::optional<size_t> LastOwnDoc;
				bool HasHeaderDoc = false;
				std::vector<bool> IsMerged(OldLeading.size());
				for(const size_t Idx : IsBlock ? DocBlocks : DocLines) {
					IsMerged[Idx] = true;
					if(Idx < OwnCount) LastOwnDoc = Idx;
					else HasHeaderDoc = true;
				}
				// 同期の対象としない其の他のドキュメントは記法を保ち，見出の中の物と，見出の中の対象より前の通常コメントは同期するドキュメントの前に置く（整形仕様 8.4.5，8.4.6）
				size_t HeaderDocAt = NewAt;
				for(size_t Idx = 0; !IsPlainDocForm && Idx < OldLeading.size(); ++Idx) {
					if(Idx >= OwnCount && IsBeforeHeaderDoc(OldLeading[Idx])) HeaderDocAt = Idx + 1;
					const bool IsOwnLine = OldLeading[Idx].Kind == CommentKind::OwnLine;
					if(!IsDocs[Idx] || IsMerged[Idx] || !IsXmlDocForm && !IsOwnLine) continue;
					OldLeading[Idx].ShouldKeepNotation = true;
					CommentRepository::ResolveOutput(OldLeading[Idx]);
					if(!IsOwnLine) continue;
					if(Idx >= OwnCount) HeaderDocAt = Idx + 1;
					else LastOwnDoc = std::max(LastOwnDoc.value_or(Idx), Idx);
				}
				// 見出の中のドキュメントと纏める時は，定義の前の最後のドキュメントより後の通常コメントも纏める物の間の物として統合せず，纏めた物を其れ等の後（定義の直前）に置く
				// 既存のドキュメントが無ければ，統合せずに残る見出の物より後の定義の直前に，新しいドキュメントを置く（整形仕様 8.4.2）
				const size_t DocAt = HasHeaderDoc || HeaderDocAt != NewAt ? HeaderDocAt : LastOwnDoc.value_or(std::max(NewAt, SyncEnd));
				// 同期したドキュメントの順（定義の前の最後のドキュメントの順，無ければ定義の直前の順）
				const size_t DocOrder = DocAt < OwnCount ? OldLeading[DocAt].OriginalOrder : HeadOrder;
				// コードを挟まず定義へ続く独立コメントの最初（整形仕様 8.4）
				size_t RunStart = NewAt;
				while(End == TotalLeading && !IsInlineDoc && RunStart && OldLeading[RunStart - 1].Kind == CommentKind::OwnLine) --RunStart;
				// 其の中でドキュメントへ統合する通常コメント（統合出来ない物は記法を保って残す）の，ドキュメントより前と後の物
				// 定義の前の最後のドキュメントより前の通常コメント（纏める物の間の物を含む）は統合せず，元の順で纏めた物の前に保つ
				// 同期へ取り込まない空の縁の所属記録からの除去
				for(size_t Idx = 0; Idx < OldLeading.size(); ++Idx) IsMerged[Idx] = OldLeading[Idx].IsEmbeddedEdge || IsBlock && IsMerged[Idx];
				std::vector<size_t> Heads, Tails;
				for(
					size_t Idx = LastOwnDoc ? *LastOwnDoc + 1 : RunStart;
					!HasHeaderDoc && (!LastOwnDoc || *LastOwnDoc >= RunStart) && Idx < OwnSyncEnd;
					++Idx
				) {
					if(IsDocs[Idx] || !CanMerge[Start + Idx] || OldLeading[Idx].IsEmbeddedEdge || IsHeaderAt(Idx)) continue;
					IsMerged[Idx] = true;
					(LastOwnDoc ? Tails : Heads).push_back(Idx);
				}
				const size_t HeaderTail = Tails.size();
				// 見出の独立した通常コメントは，纏める前の各ドキュメントの説明を繋げた物の末尾へ原文の順で統合する（ドキュメントは纏める物と元の順に保つ物に限り，格納先が文中なら統合せず，加えると形式として読めない物は統合しない，整形仕様 8.4.4〜8.4.6）
				for(size_t Idx = 0; !IsInlineDoc && Idx < SyncEnd; ++Idx) {
					if(
						!IsHeaderAt(Idx) || IsMerged[Idx] || OldLeading[Idx].Kind != CommentKind::OwnLine || IsDocLineAt(Idx) ||
						(IsDocs[Idx] ? IsBlock || !IsPlainDocForm : !CanMerge[Start + Idx])
					) continue;
					IsMerged[Idx] = true;
					Tails.push_back(Idx);
				}
				StableOrder::ByKey(
					std::span(Tails).subspan(HeaderTail),
					[&OldLeading](const size_t Idx) -> std::array<size_t, 1> {
						return {OldLeading[Idx].OriginalOrder};
					}
				);
				// 統合・纏めの後の並びで読み直した，ドキュメントと統合する通常コメントの論理行（整形仕様 8.4.6）
				MergedReading Merged = ReadMergedRecords(
					Rules,
					Container,
					Comments.GetStructure(),
					FunctionSig,
					Heads,
					IsBlock ? DocBlocks : DocLines,
					Tails,
					IsDocs,
					OldLeading
				);
				std::vector<std::string> Before, After;
				for(const size_t Idx : Heads) AppendDescriptionLines(OldLeading[Idx], Merged.StackedStarts[Idx], Before);
				for(const size_t Idx : Tails) AppendDescriptionLines(OldLeading[Idx], Merged.StackedStarts[Idx], After);
				// 同期を確定した見出の記録の元のアンカーからの除去（コピーはドキュメントへ統合するかアンカーの先行コメントへ移す）
				if(End == TotalLeading) for(const HeaderSelection &Selection : HeaderSelections) {
					std::vector<CommentRecord> &Leading = Selection.Leading->Records;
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
					const std::vector<std::string> NewLines = ReconcileLogicalLines(Rules, Lines, FunctionSig, Items, &NoCompletion);
					AssignDocBody(NewLines, BoolView(), Record);
					Record.Format.HasSummaryPlaceholder = !NewLines.empty() && NewLines.front().empty();
					Record.StructureIndex.reset();
				}
				std::erase_if(
					Completion.Params,
					[&Coverage](const std::string &Name) -> bool {
						// 別の区間の既存項目を重複補完しない事の返戻
						return Coverage.Names.contains(Name);
					}
				);
				Completion.HasReturn = Completion.HasReturn && !Coverage.HasReturn;
				std::vector<CommentRecord> NewLeading;
				// ドキュメントへ統合する最初の記録（無ければ `nullptr`）
				const auto GetFirstMerged = [&OldLeading, &IsMerged](const std::span<const size_t> Sources) -> const CommentRecord * {
					size_t First = OldLeading.size();
					for(size_t Idx = 0; Idx < OldLeading.size() && First == OldLeading.size(); ++Idx) {
						if(IsMerged[Idx] && !OldLeading[Idx].IsEmbeddedEdge) First = Idx;
					}
					for(const size_t Idx : Sources) First = std::min(First, Idx);
					// 最初の記録の返戻
					return First < OldLeading.size() ? &OldLeading[First] : nullptr;
				};
				// ドキュメントの記法に応じた新しい先行記録の組立
				if(IsBlock) {
					// 整合した論理行と描画するドキュメントの記録
					std::vector<bool> IsLineSplitHead;
					const std::vector<std::string> NewLines = SynchronizeLines(
						Rules,
						Container,
						Comments.GetStructure(),
						FunctionSig,
						std::move(Merged.Lines),
						Merged.DescriptionEnd,
						Before,
						After,
						IsLineSplitHead,
						&Completion,
						RunEnds.size() > 1 ? &Coverage : nullptr
					);
					// 格納先と，異なる境界の記録へ同じ本文の組立規則を適用
					CommentRecord DocAttach{{}, {CommentPlacement::Before}, 0};
					AssignDocBody(NewLines, IsLineSplitHead, DocAttach);
					DocAttach.OriginalOrder = DocOrder;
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
					// 統合した記録の括弧・クォートの対応の単位の継承（整形仕様 8.3）と，既存のドキュメントが無い時の並びの所属の継承（前後に残る記録を隣り合う物として繋がない）
					if(const CommentRecord *const First = GetFirstMerged(DocBlocks)) {
						DocAttach.Format.PairingGroup = First->Format.PairingGroup;
						if(DocIdx == OldLeading.size()) DocAttach.Format.Group = First->Format.Group;
					}
					// 新しいドキュメントの記録への対象定義の記法の共有
					DocAttach.Format.HasSummaryPlaceholder = !NewLines.empty() && NewLines.front().empty();
					CommentRepository::AttachRules(*Site.Rules, DocAttach);
					// 定義の前の最後のドキュメントの位置だけを新しい本文へ置換し，ドキュメントへ統合した物を除く（定義の前に無ければ，元の順に保つ見出のドキュメントの後の，新しいドキュメントの位置）
					const size_t At =
					DocIdx < OldLeading.size() && (OldLeading[DocIdx].Kind != CommentKind::OwnLine || DocIdx > DocAt) ? DocIdx : DocAt;
					for(size_t Idx = 0; Idx <= OldLeading.size(); ++Idx) {
						if(Idx == At) NewLeading.push_back(std::move(DocAttach));
						if(Idx < OldLeading.size() && Idx != DocIdx && !IsMerged[Idx]) NewLeading.push_back(std::move(OldLeading[Idx]));
					}
				} else {
					// ドキュメントの記号（既存のドキュメントの最初の行に揃え，無ければ言語の新しいドキュメントの記号）
					const std::string_view Marker = DocLines.empty() ? NewMarker : GetDocLineMarker(OldLeading[DocLines.front()]);
					// ドキュメントの行の本文毎の元の記録の位置（出現順に取り出す為に逆順に積む）
					std::unordered_map<std::string_view, std::vector<size_t>> Originals;
					for(size_t Pos = DocLines.size(); Pos--;) Originals[GetLogicalText(OldLeading[DocLines[Pos]])].push_back(DocLines[Pos]);
					// 記号を含めて説明へ統合した，入力の記号を保つ記法の記録は，其の記録の儘ドキュメントの中に置く（整形仕様 8.4.4，8.5.2）
					// 最初の論理行毎の，記録の位置と論理行の数（出現順に取り出す為に逆順に積む）
					std::unordered_map<std::string, std::vector<std::pair<size_t, size_t>>> KeptOriginals;
					std::unordered_set<std::string> KeptLines;
					for(size_t Pos = OldLeading.size(); Pos--;) {
						if(!IsMerged[Pos] || IsDocs[Pos] || !CommentRepository::IsKeptNotation(Rules, OldLeading[Pos].Notation)) continue;
						std::vector<std::string> Lines;
						AppendDescriptionLines(OldLeading[Pos], Merged.StackedStarts[Pos], Lines);
						// 原文の先頭でだけ其の記法と読む行（シバン）は，ドキュメントの中で其の記法に為らない為，説明の本文としてドキュメントの記号の記法で書く
						if(CommentRepository::NotationOf(Rules, Lines.front(), false) != OldLeading[Pos].Notation) continue;
						KeptOriginals[Lines.front()].emplace_back(Pos, Lines.size());
						KeptLines.insert(std::make_move_iterator(Lines.begin()), std::make_move_iterator(Lines.end()));
					}
					// 記号を保つ記法の記録の儘置く，其の形式で本文に入らない論理行かの判定
					const auto IsKeptLine = [&KeptLines](const std::string_view Line) -> bool {
						// 記号を保つ記法の記録の儘置く論理行かの返戻
						return KeptLines.contains(std::string(Line));
					};
					std::vector<bool> IsLineSplitHead;
					const std::vector<std::string> NewLines = SynchronizeLines(
						Rules,
						Container,
						Comments.GetStructure(),
						FunctionSig,
						std::move(Merged.Lines),
						Merged.DescriptionEnd,
						Before,
						After,
						IsLineSplitHead,
						&Completion,
						RunEnds.size() > 1 ? &Coverage : nullptr,
						IsKeptLine
					);
					std::vector<CommentRecord> DocRecords;
					DocRecords.reserve(NewLines.size());
					const CommentRecord *const FirstMerged = GetFirstMerged(DocLines);
					const CommentGroupId PairingGroup = FirstMerged ? FirstMerged->Format.PairingGroup : NoCommentGroup;
					for(size_t LineIdx = 0; LineIdx < NewLines.size(); ++LineIdx) {
						const std::string &Line = NewLines[LineIdx];
						// 分割で頭を作った行の記録は，其の行（記録の最初の論理行）を正規化へ渡す（整形仕様 8.3）
						const bool IsSplitHead = LineIdx < IsLineSplitHead.size() && IsLineSplitHead[LineIdx];
						const std::vector<uint32_t> SplitLines = IsSplitHead ? std::vector<uint32_t>{0} : std::vector<uint32_t>();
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
							const std::unordered_map<std::string, std::vector<std::pair<size_t, size_t>>>::iterator Kept = KeptOriginals.find(Line);
							Kept != KeptOriginals.end() && !Kept->second.empty()
						) {
							// 本文に入らない論理行は分割されず続いて居る為，記録の論理行を纏めて元の記録とする
							const std::pair<size_t, size_t> Original = Kept->second.back();
							Kept->second.pop_back();
							DocRecords.push_back(std::move(OldLeading[Original.first]));
							DocRecords.back().SplitLines = SplitLines;
							LineIdx += Original.second - 1;
							continue;
						}
						// 既存の論理行は元の記録（記号・続きの行のインデント）の儘，補った論理行と空行だけをドキュメントの記号の記法で書く
						CommentRecord Record{Line, {CommentPlacement::Before}, 0};
						Record.SplitLines = SplitLines;
						Record.Notation = CommentRepository::NotationOf(Rules, Marker, false);
						CommentRepository::AttachRules(*Site.Rules, Record);
						DocRecords.push_back(std::move(Record));
					}
					// ドキュメント全体のコード例を正規化・配置で判定する為の，既存の行・補った行・統合した行の単一のグループ化
					for(size_t Idx = 0; Idx < DocRecords.size(); ++Idx) {
						if(DocRecords[Idx].OriginalOrder != DocOrder) DocRecords[Idx].StructureIndex.reset();
						DocRecords[Idx].OriginalOrder = DocOrder;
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
			// 保持した独立記録は，元の順を保って説明対象の頭の順を越えない通し番号とし，区間の順を配置へ渡す
			size_t Order = 0;
			for(CommentRecord &Record : SyncedLeading) if(HasSynchronized && Record.Kind == CommentKind::OwnLine) {
				if(Record.OriginalOrder != HeadOrder) Record.StructureIndex.reset();
				Order = Record.OriginalOrder = std::max(Order, std::min(Record.OriginalOrder, HeadOrder));
			}
			// 行末・文中の記録は，元のトークン境界と通し番号の儘戻す
			SyncedLeading.insert(SyncedLeading.end(), std::make_move_iterator(Others.begin()), std::make_move_iterator(Others.end()));
			AddLeading(Anchor, std::move(SyncedLeading));
			// 見出に残る記録は，同じ配置で同じ通し番号の説明対象の頭の記録より後へ戻す
			for(const HeaderSelection &Selection : HeaderSelections) if(!Selection.Leading->Records.empty()) {
				Selection.Leading->Added = ++AddCount;
			}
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
				return {Leading->Added};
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
	 * 同期しないドキュメントは，１つずつ同義の記法と概要の位置の空の論理行だけを揃える
	 * 入力に改行の無い文中のドキュメントは，説明対象の前の独立した行へ出る物と，改行を加えれる位置の物だけに枠を付ける（整形仕様 8.5.2，8.6）
	 * 其の他の行の途中に残る物は，１つのドキュメントを保つ為に文毎に分けない
	 * 説明対象と配置対象は `RecognizeDocs` の判定の結果を使う
	 * 記録数 C，外側の記法へ揃える記録の本文長の和 B と登録語数 W，`NormalizeTargetDocs` の費用 G，`MembershipOf` の費用 M に対し O(C + (W + 1)(B + C) + G + M)
	 * @param Syntax 正規化後の構文
	 * @param Code 変更不能なコードの出力
	 * @param Comments アンカーのノード毎のコメント
	 * @throws FormatLimitExceeded 読む記録に記法の定義が無い場合
	 * @throws std::bad_alloc 必要なテキスト・記録・作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 構築する文字列・記録・作業表の要素数が格納先の上限を超える場合
	 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
	 */
	void DocCommentSynchronizer::ConfirmGroups(const SyntaxModel &Syntax, const LaidOutCode &Code, CommentRepository &Comments) {
		// 説明対象の前へ置く内側のドキュメントの外側の記法への変換（整形仕様 8.4，8.5）
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			if(
				CommentRecord &Record = Comments.Records[Idx];
				Record.Kind == CommentKind::OwnLine && Comments.PlacementTargets[Idx] != NoNode &&
				Comments.PlacementTargets[Idx] != Record.Anchor && CommentRepository::GetRulesOf(Record).IsInnerDoc(Record.Notation)
			) CommentRepository::ResolveOuterOutput(Record);
		}
		// 構文を確定出来ない保護領域を説明対象とするドキュメントは，記法を選ばず入力の記法の儘とする（整形仕様 8.4）
		for(size_t Idx = 0; Idx < Comments.Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			if(Comments.DocTargets[Idx] == NoNode || !Syntax.Is(Comments.DocTargets[Idx], Role::Error)) continue;
			Record.ShouldKeepNotation = true;
			CommentRepository::ResolveOutput(Record);
		}
		// 同期しないドキュメントの同義の記法の統一と概要の位置の空の論理行の確定
		NormalizeTargetDocs(Syntax, Comments);
		const std::span<const CommentRecord> Records = Comments.GetRecords();
		std::vector<bool> IsDocs(Records.size());
		// 改行を持てる記録か（文中の物は，入力に改行が在るか，改行で読みが変わらないか，アンカーと置く位置が同じ行の最初の内容に在る物）
		const auto CanSeparateLines = [&Syntax, &Code, &Comments](const CommentRecord &Record, const NodeId Place) -> bool {
			// 文中でない物と，入力に改行の在る物，改行を加えても読みの変わらない物の返戻
			if(Record.Kind != CommentKind::Inline || Record.Format.ShouldSeparateLogicalLines || Record.Format.CanAddLineBreaks) {
				return true;
			}
			const std::vector<NodeSpan> &Spans = Code.GetAnchors().Nodes;
			// アンカーが行の最初の内容で，間に残るトークンが無く，置く位置と同じ行に在るかの返戻
			return IsAtLineStart(Code, Record.Anchor) &&
			!KeptTokensBefore(Syntax, Comments.RemovedTokens, Record.Anchor, Record.Placement.TokensBefore) && (
				Place == Record.Anchor ||
				Place < Spans.size() && Record.Anchor < Spans.size() && Spans[Place].StartFragment == Spans[Record.Anchor].StartFragment
			);
		};
		// 記法と所属に依る枠付の条件の保存（本文の行数は正規化後に確定する）
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			IsDocs[Idx] = Comments.PlacementTargets[Idx] != NoNode;
			// 採用形式の囲み又は記法を保つ一般の囲みで置くドキュメントか
			const bool IsFramed = IsDocs[Idx] && !Record.Format.ShouldAttachFirstLine && (
				Record.ShouldKeepNotation && Record.Notation == CommentNotation::Block ||
				CommentRepository::GetRulesOf(Record).IsAvailable(CommentNotation::DoubleStarBlock) && IsDocBlock(Record) &&
				CommentRepository::GetLinePlacementOf(Record, true) == CommentRepository::LinePlacement::None
			);
			Record.Output->ShouldFrame = Record.Output->Transformation == CommentOutput::Change::Frame ||
			IsFramed && CanSeparateLines(Record, Comments.PlacementTargets[Idx]);
			Record.Output->ShouldKeepLine = IsFramed && !Record.Output->ShouldFrame;
		}
		const std::vector<CommentGroupId> Groups = CommentRepository::MembershipOf(Records, IsDocs);
		// 間の通常コメントをドキュメントへ統合して隣り合う様に為った前のメンバーのドキュメントを，１つの並びとして行頭の区切子を除く前から読み直す（整形仕様 8.3.2，8.3.3）
		for(size_t Begin = 0, End = 0; Begin < Records.size(); Begin = End) {
			End = Begin + 1;
			while(Groups[Begin] != NoCommentGroup && End < Records.size() && Groups[End] == Groups[Begin]) ++End;
			const std::span<CommentRecord> Run = std::span(Comments.Records).subspan(Begin, End - Begin);
			if(
				CommentRepository::IsMemberDoc(CommentRepository::GetRulesOf(Run.front()), Run.front()) && std::ranges::any_of(
					Run,
					[&Run](const CommentRecord &Record) -> bool {
						// 原文で別のグループに在った，行頭の区切子を除いた記録かの返戻
						return Record.InputText && Record.Format.InputGroup != Run.front().Format.InputGroup;
					}
				)
			) {
				CommentNormalizer::SettleMergedLineHeads(
					Run,
					BoolView(IsDocs.cbegin() + Begin, IsDocs.cbegin() + End),
					Comments.GetStructure()
				);
			}
		}
		bool HasChanged = false;
		for(size_t Idx = 0; Idx < Records.size(); ++Idx) {
			CommentRecord &Record = Comments.Records[Idx];
			HasChanged = HasChanged || Record.Format.Group != Groups[Idx] || Record.StructureIndex != Idx ||
			IsDocs[Idx] != Comments.GetStructure()->IsDoc(Idx);
			Record.Format.Group = Groups[Idx];
		}
		// 確定した所属（グループとドキュメントか）で変わったグループだけを判定し，未変更の本文の保護マスクを共有
		if(HasChanged) Comments.SetStructure(CommentNormalizer::Inspect(ReadOnlyCommentView(Records, IsDocs), Comments.GetStructure()));
		// 終了
		return;
	}
} // namespace Core
