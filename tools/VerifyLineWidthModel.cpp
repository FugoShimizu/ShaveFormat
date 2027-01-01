#include "LineWidthDefinitions.hpp"
#include "Util/TextMetrics.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

/**
 * テスト条件の検査関数
 * O(1)
 * @param IsSatisfied 成功条件
 * @param Msg 失敗箇所
 * @throws std::runtime_error 条件を満たさない場合
 */
static void Check(const bool IsSatisfied, const char *const Msg) {
	// テスト条件の確認
	if(!IsSatisfied) throw std::runtime_error(Msg);
	// 終了
	return;
}

/**
 * 行幅の要約の全項目の照合関数
 * O(1)
 * @param Actual 照合する要約
 * @param Expected 期待する要約
 * @return 全項目が一致すれば `true`
 */
static bool IsSame(const WidthSummary &Actual, const WidthSummary &Expected) {
	// 全項目の一致の返戻
	return Actual.Head == Expected.Head && Actual.Tail == Expected.Tail && Actual.Max == Expected.Max &&
	Actual.HasNewline == Expected.HasNewline && Actual.HasBreak == Expected.HasBreak;
}

/**
 * 小さい要約の３つ組の総当りに依る合成の照合関数
 * 結合の順に依らない事と，各行の文字数を並べて求めた幅との一致を確かめる
 * 要約の数 P に対し O(P³)
 * @return 照合した３つ組の数
 * @throws std::bad_alloc 要約の列のメモリーを確保出来ない場合
 * @throws std::runtime_error 合成の結果が一致しない場合
 */
static uint32_t VerifyJoins() {
	// 幅０〜４の行と行の境界の要約の生成
	std::vector<WidthSummary> Pieces;
	for(uint32_t Head = 0; Head < 5; ++Head) {
		Pieces.push_back(Line(Head));
		for(uint32_t Tail = 0; Tail < 5; ++Tail) {
			Pieces.push_back(Edge(Head, Tail, false));
			Pieces.push_back(Edge(Head, Tail, true));
		}
	}
	uint32_t Count = 0;
	for(const WidthSummary &First : Pieces) for(const WidthSummary &Second : Pieces) for(const WidthSummary &Third : Pieces) {
		const WidthSummary Joined = Join(Join(First, Second), Third);
		Check(IsSame(Joined, Join(First, Join(Second, Third))), "the join order changed the summary");
		uint32_t Rows[4] = {2, 0, 0, 0}; // 左の文脈の幅２から始まる各行の文字数
		size_t Last = 0;
		for(const WidthSummary &Piece : {First, Second, Third}) {
			Rows[Last] += Piece.Head;
			if(Piece.HasNewline) Rows[++Last] = Piece.Tail;
		}
		Rows[Last] += 3; // 右の文脈の幅
		Check(
			IsSame(
				Join(Join(Line(2), Joined), Line(3)),
				{
					Rows[0],
					Rows[Last],
					*std::max_element(std::begin(Rows), std::begin(Rows) + Last + 1),
					First.HasNewline || Second.HasNewline || Third.HasNewline,
					First.HasBreak || Second.HasBreak || Third.HasBreak
				}
			),
			"the joined summary differs from the explicit rows"
		);
		++Count;
	}
	// 照合した３つ組の数の返戻
	return Count;
}

/**
 * Unicode スカラー値の UTF-8 への変換関数
 * O(1)
 * @param Scalar スカラー値
 * @return 最短形の UTF-8 のバイト列
 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
 */
static std::string Encode(const uint32_t Scalar) {
	// ASCII の１バイトの返戻
	if(Scalar < 0X80) return std::string(1, static_cast<char>(Scalar));
	const size_t Len = Scalar < 0X800 ? 2 : Scalar < 0X10000 ? 3 : 4;
	std::string Bytes(Len, '\0');
	uint32_t Rest = Scalar;
	for(size_t Idx = Len - 1; Idx; --Idx) {
		Bytes[Idx] = static_cast<char>(0X80 | Rest & 0X3F);
		Rest >>= 6;
	}
	Bytes[0] = static_cast<char>((Len == 2 ? 0XC0 : Len == 3 ? 0XE0 : 0XF0) | Rest);
	// 複数バイトの文字の返戻
	return Bytes;
}

/**
 * 全ての Unicode スカラー値の幅の照合関数
 * スカラー値の数 N に対し O(N)
 * @return 照合したスカラー値の数
 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
 * @throws std::runtime_error 計数した幅又は改行の有無が一致しない場合
 */
static uint32_t VerifyScalars() {
	// サロゲートを除く全スカラー値の計数
	uint32_t Count = 0;
	for(uint32_t Scalar = 0; Scalar < 0X110000; ++Scalar) {
		if(Scalar > 0XD7FF && Scalar < 0XE000) continue;
		const TextMetrics::LineSummary Summary = TextMetrics::MeasureLines(Encode(Scalar));
		const uint32_t Expected = Scalar < 0X20 || Scalar > 0X7E && Scalar < 0XA0 ? 0 : 1; // 一般カテゴリー `Cc` の範囲は０
		Check(
			Summary.Head == Expected && Summary.Tail == Expected && Summary.Max == Expected && Summary.HasNewline == (Scalar == '\n'),
			"the scalar width differs from its category"
		);
		++Count;
	}
	// 照合したスカラー値の数の返戻
	return Count;
}

/**
 * 行幅の要約の有限のテストの実行関数
 * 要約の数 P とスカラー値の数 N に対し O(P³ + N)
 * @return 検査の成否に応じた終了状態
 */
int main() {
	// 合成・文字の幅・桁あふれの反例の照合
	try {
		std::printf("joins %u\n", static_cast<unsigned>(VerifyJoins()));
		std::printf("scalars %u\n", static_cast<unsigned>(VerifyScalars()));
		const WidthSummary One = Line(1), Large = Line(std::numeric_limits<uint32_t>::max() - 1);
		std::printf(
			"overflow %u %u\n",
			static_cast<unsigned>(Join(Join(One, One), Large).Max),
			static_cast<unsigned>(Join(One, Join(One, Large)).Max)
		);
	} catch(const std::exception &E) {
		std::fprintf(stderr, "line width model: %s\n", E.what());
		// 照合の中の例外で失敗とする事の返戻
		return 1;
	}
	// 全ての照合を通った事の返戻
	return 0;
}
