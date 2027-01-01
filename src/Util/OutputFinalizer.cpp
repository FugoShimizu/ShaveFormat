#include "OutputFinalizer.hpp"
#include "FormatLimitExceeded.hpp"
#include "LayoutTypes.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

/**
 * ========== 出力確定 ==========
 */
/**
 * 出力確定関数（整形仕様 4.3, 5.1.1, 7.4, 10.1）
 * 確定済の配置枠へコメント行の列を差し込みながら，コードの断片を其の順に１度だけ出力のエンコーディングでシリアライズして終端契約を満たす
 * 書く際に，書いたバイトが選んだ読みで書いた文字に読まれるかを判定し，書出の後に全文を読み直さない
 * 独立したコメント行を終える改行は出すが，空の物理行を生む改行は出さず，空行の断片を変更しない
 * 断片の数 F，テキストの長さ N，割当の数 C に対し O(F + N + C)（BOM 無の UTF-8 で書いて其の儘読む出力の他は，最長の元の文字列の長さ L と固定した表の範囲数 E に対し O(F + N (L + E) + C)）
 * @param Code 変更不能なコードの出力
 * @param Plan 出力の順に並べた同じ出力の配置枠へのコメントの割当
 * @param Encoding 出力のエンコーディングと，出力の BOM とエンコーディング宣言から選んだ読み
 * @return 出力のエンコーディングの最終テキスト（逐語の末尾データは其の終端を保ち，其の他は終端契約の改行に従う）
 * @throws FormatLimitExceeded 配置計画が別のコードの物である場合，文字を出力のエンコーディングで表せない場合と，書いたバイトが選んだ読みで書いた文字に読まれない場合（フォーマッターの不具合）と，出力が大きさの上限を超える場合
 * @throws std::bad_alloc テキスト・要素・作業列又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テキスト・要素又は作業列が保持領域の最大長を超える場合
 * @throws ProcessingInterrupted 書戻以外の処理の中断を要求済の場合
 */
std::string OutputFinalizer::Finalize(
	const LaidOutCode &Code,
	const CommentPlacementPlan &Plan,
	const OutputEncoding &Encoding
) {
	// 別の出力に属する計画の不具合の検出
	if(Plan.GetOwner() != Code.GetIdentity()) {
		throw FormatLimitExceeded("comment placement plan belongs to another output", FailureReason::FormatterDefect);
	}
	// コード断片とコメント割当の取得
	const std::span<const CodeFragment> Fragments = Code.GetFragments();
	const std::span<const CommentInsertion> Insertions = Plan.GetInsertions();
	// コードとコメントの合計バイト数から，最初の出力の前に改行を置かないドキュメントの末尾の行の分を除いた長さ
	const size_t CodeBytes = Code.GetCodeByteCount();
	const size_t Size = CodeBytes + Plan.GetCommentByteCount() -
	(!CodeBytes && !Insertions.empty() && Insertions.front().GetSlot().Kind == CommentSlotKind::DocEnd);
	const CommentSlotId *const LastSlot = Insertions.empty() ? nullptr : &Insertions.back().GetSlot();
	const bool HasEnding = Size && (
		Code.GetEnding().DoesEndWithNewline || Fragments.empty() || LastSlot && (
			LastSlot->Kind == CommentSlotKind::DocEnd ||
			LastSlot->Kind == CommentSlotKind::OwnLine && LastSlot->Fragment + 1 == Fragments.size()
		)
	);
	if(Size + HasEnding > MaxInputBytes) throw FormatLimitExceeded("output exceeds size limit");
	std::string Output;
	Output.reserve(Size + HasEnding);
	// 内部の文字を書く順に出力のエンコーディングへ変える書出
	OutputEncoding::Writer Writer(Encoding, Output, Size + HasEnding, true);
	std::string &Text = Writer.GetBuffer();
	// 次に出す割当
	size_t Next = 0;
	// 次に出す割当が断片の配置枠の種類かの判定
	const auto IsNextAt = [&Insertions, &Next](const uint32_t Fragment, const CommentSlotKind Kind) -> bool {
		// 割当を出し終えた場合の返戻
		if(Next >= Insertions.size()) return false;
		const CommentSlotId &Slot = Insertions[Next].GetSlot();
		// 断片と種類の一致の返戻
		return Slot.Fragment == Fragment && Slot.Kind == Kind;
	};
	// 次の割当のコメント行の列の追記（行の間と，先行コードの行を終える割当の前だけに改行を置く）
	const auto AppendNext = [&Text, &Insertions, &Next] -> void {
		// 割当のコメント行の順次追加
		const CommentInsertion &Insertion = Insertions[Next];
		bool HasBreak = Insertion.ShouldBreakBefore(Next ? &Insertions[Next - 1] : nullptr);
		++Next;
		for(const std::string &Line : Insertion.GetComment().GetLines()) {
			if(HasBreak) Text += '\n';
			Text += Line;
			HasBreak = true;
		}
		// 終了
		return;
	};
	for(uint32_t Idx = 0; Idx < Fragments.size(); ++Idx) {
		const CodeFragment &Fragment = Fragments[Idx];
		// 断片の区切の改行
		if(Idx) Text += '\n';
		// 此の行の割当が無ければ，種類毎に同じ配置先を照合せずコード行だけを出す
		if(Next == Insertions.size() || Insertions[Next].GetSlot().Fragment != Idx) {
			Fragment.AppendTo(0, Fragment.End - Fragment.Start, Text);
			Writer.Flush();
			continue;
		}
		// 行の前の独立したコメント（行を終える改行を添える）
		while(IsNextAt(Idx, CommentSlotKind::BeforeLine)) {
			AppendNext();
			Text += '\n';
		}
		// 文中のコメントを位置順に差し込んだコード行
		uint32_t Copied = Fragment.Start;
		while(IsNextAt(Idx, CommentSlotKind::Inline)) {
			const uint32_t Offset = Insertions[Next].GetSlot().Offset;
			Fragment.AppendTo(Copied - Fragment.Start, Offset - Copied, Text);
			Copied = Offset;
			AppendNext();
		}
		// 行末のコメントは逐語の CRLF の手前に置く
		const bool HasCR =
		IsNextAt(Idx, CommentSlotKind::LineEnd) && Copied < Fragment.End && Idx + 1 < Fragments.size() && Fragment.Text.ends_with('\r');
		Fragment.AppendTo(Copied - Fragment.Start, Fragment.End - Copied - HasCR, Text);
		while(IsNextAt(Idx, CommentSlotKind::LineEnd)) AppendNext();
		if(HasCR) Text += '\r';
		while(IsNextAt(Idx, CommentSlotKind::OwnLine)) {
			Text += '\n';
			AppendNext();
		}
		Writer.Flush();
	}
	// ドキュメントの末尾の独立した行のコメント
	while(Next < Insertions.size()) {
		if(Writer.GetLength()) Text += '\n';
		AppendNext();
	}
	// コードが空でもコメントの行を終える改行を出す終端契約（整形仕様 7.4）
	if(HasEnding) Text += '\n';
	// 残りの文字を書き，書いたバイトが選んだ読みで書いた文字に読まれるかの判定（整形仕様 5.1.1）
	Writer.Finish();
	// 最終テキストの返戻
	return Output;
}
