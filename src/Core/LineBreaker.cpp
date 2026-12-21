#include "LineBreaker.hpp"
#include "FormatIR.hpp"
#include "NodeId.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/ParserAllocator.hpp"
#include "../Util/TextMetrics.hpp"
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

namespace Core {
	namespace {
		// 測定区間の行幅要約（行分割仕様 2.2，先頭行・末尾行・上限と比べる行の最大幅と，行・境界の有無）
		struct WidthSummary {
			uint32_t Head = 0; // 先頭行の文字数
			uint32_t Tail = 0; // 末尾行の文字数
			uint32_t Max = 0; // 上限と比べる行の最大の文字数
			bool HasNewline = false; // 行の境界の有無
			bool HasBreak = false; // 測定区間を分ける境界の有無
		};

		/**
		 * 行幅要約の定数時間の合成関数
		 * O(1)
		 * @param Left 前の要約
		 * @param Right 後の要約
		 * @return 両者を繋いだ要約
		 */
		WidthSummary Join(const WidthSummary &Left, const WidthSummary &Right) {
			// 行幅要約の合成
			WidthSummary Result;
			Result.Head = Left.Head + (Left.HasNewline ? 0 : Right.Head);
			Result.Tail = (Right.HasNewline ? 0 : Left.Tail) + Right.Tail;
			Result.Max = std::max({ Left.Max, Right.Max, Left.Tail + Right.Head });
			Result.HasNewline = Left.HasNewline || Right.HasNewline;
			Result.HasBreak = Left.HasBreak || Right.HasBreak;
			// 合成した要約の返戻
			return Result;
		}

		/**
		 * 改行を含まない幅の要約の取得関数
		 * @param Width 文字数
		 * @return 先頭行・末尾行・最大幅が同じ要約
		 */
		WidthSummary Line(const uint32_t Width) {
			// １行の要約の返戻
			return { Width, Width, Width, false, false };
		}

		/**
		 * 行の境界の要約の取得関数
		 * @param Head 境界の前の行へ続く文字数（逐語の先頭行）
		 * @param Tail 境界の後の行へ続く文字数（逐語の末尾行）
		 * @param IsBreak 測定区間を分ける境界か（偽はリテラルの改行）
		 * @return 改行を持つ要約
		 */
		WidthSummary Edge(const uint32_t Head, const uint32_t Tail, const bool IsBreak) {
			// 改行を持つ要約の返戻
			return { Head, Tail, 0, true, IsBreak };
		}

		/**
		 * 生成形式の操作の照合関数
		 * @param Form 要素に記録した操作（操作に１を足した値）
		 * @param Operation 照合する操作
		 * @return 一致すれば true
		 */
		bool IsForm(const uint8_t Form, const FormOperation Operation) {
			// 操作の一致の返戻
			return Form == static_cast<uint8_t>(Operation) + 1;
		}
	} // namespace

	// １回の解決の作業状態（行分割仕様第２章，要素の列を出力順に１度辿り，決定単位の最後のグループの終了で採否を確定する）
	struct LineBreaker::Resolver {
		enum class GroupState : uint8_t { Pending, Flat, Broken }; // グループの状態（未評価・平坦・展開）

		// 出力順の位置（統合宣言を区分した時だけ要素の順と異なる）
		struct Position {
			uint32_t Element; // 要素の位置（宣言の間の改行は NoItem）
			uint32_t Row; // グループ番号を引き直す区分の番号（０は元の番号）
			bool IsRepeated; // ２つ目以降の宣言で再び出す共有部分又は型注釈のコピーか
		};

		// 出力順のグループの情報（再び出す共有部分のグループは区分毎に別の番号を持つ）
		struct GroupInfo {
			uint32_t Owner = NoGroup; // 決定単位の代表
			uint32_t Prefix = NoGroup; // 継続括弧又は制御見出の連鎖で参照する外側のグループ
			uint32_t Annotation = NoGroup; // 右辺より先にラッパーを確定する型注釈の継続グループ
			uint32_t ExpansionDependency = NoGroup; // 展開を必要とする先行グループ
			uint32_t Provider = NoGroup; // 先に確定を待つ後続のグループ
			uint32_t Rank = NoGroup; // 出力順の後行順の番号
			uint32_t LastEnd = NoItem; // 最後の出現の終了の位置
			uint8_t Form = 0; // 生成形式の操作に１を足した値
			bool IsChainBody = false; // 本体が制御見出の連鎖か
			bool IsContinuationContent = false; // 継続単位の括弧外の候補を所有するか
			bool IsContinuationList = false; // 継続括弧と要素区切を同じコンテナーとして選ぶか
			bool IsContinuationMember = false; // 後続のコンテナーより先に確定するメンバー参照か
			bool IsContinuationType = false; // 型の内側の評価で未確定の継続境界を保つか
		};

		// 合法形の測定で採否を仮に変えるグループ（平坦と試すグループは別の表に登録する）
		struct Trial {
			uint32_t Evaluated = NoGroup; // 平坦と試す評価中のグループ
			uint32_t Expanded = NoGroup; // 展開形の条件付断片を読むグループ
		};

		// 統合宣言の部分の出力順の範囲（要素の位置の半開区間）
		struct DeclShape {
			uint32_t Begin = 0; // 統合宣言の開始の位置
			std::pair<uint32_t, uint32_t> Prefix {}; // 共有する接頭部
			std::pair<uint32_t, uint32_t> Middle {}; // 共有する中間部
			std::pair<uint32_t, uint32_t> Tail {}; // 共有する終端部
			std::vector<std::pair<uint32_t, uint32_t>> Names {}; // 宣言子毎の名前
			std::vector<std::pair<uint32_t, uint32_t>> NameSeparators {}; // 名前の前の区切（最初の宣言子は空）
			std::vector<std::pair<uint32_t, uint32_t>> Vals {}; // 宣言子毎の初期化子
			std::vector<std::pair<uint32_t, uint32_t>> ValSeparators {}; // 初期化子の前の区切（無ければ空）
			std::vector<std::pair<uint32_t, uint32_t>> Types {}; // 宣言子毎の前の宣言子が借りる型注釈（借りられなければ空，借りる宣言子が無ければ列も空）
			std::vector<uint32_t> Lenders {}; // 宣言子毎の借りる型注釈を持つ宣言子の番号（借りなければ NoItem，借りる宣言子が無ければ列も空）
			std::vector<uint32_t> Rows {}; // 出力する宣言毎の最初の宣言子の番号
			uint32_t SharedCount = 0; // ２つ目以降の宣言で再び出す共有部分のグループの数
			std::vector<uint32_t> TypeStarts {}; // 宣言子毎の借りられる型注釈の最初のグループのローカル番号（宣言子の数より１つ多く，最後は総数）
		};

		// 左右の文脈の控えを書いた走査の記録（越えた条件付断片で区切り，区切より走査の終わりの側の記録の失効を始まりの側の記録へ伝える）
		struct ContextRecord {
			uint32_t StopGroup = NoGroup; // 走査を止めた選択可能な境界のグループ（無は NoGroup）
			uint32_t StopPos = NoItem; // 走査を止めた選択可能な境界の位置
			uint32_t Frontier = NoItem; // 未評価の範囲の前計算した幅を読んだ時の走査済の位置の終端（読まなければ NoItem で，終端が進むと失効する）
			uint32_t Watchers = NoItem; // 此の記録の失効で失効する記録の辺の先頭
			bool IsValid = true; // 控えが有効か
			bool HasFragment = false; // 文脈が条件付断片を含むか
		};

		const size_t MaxChars; // １行の最大文字数（０は無制限）

		#if defined(ShaveFormatLineBreakerTestHooks)

		TrialLog *Trials = nullptr; // テスト用の測定区間の観測先（観測しなければ無）

		#endif

		mutable std::vector<TextMetrics::LineSummary> Lexemes; // 要素毎のテキストの行幅（必要に為った時に１度数え，幅０では数えない）
		mutable std::vector<uint8_t> IsMeasured; // テキストの行幅を数えたか
		mutable std::vector<uint32_t> RightContext; // 未評価の境界を残した右の文脈の先頭行の幅（行分割仕様 2.2，必要に為った位置だけ１度求める）
		mutable std::vector<uint32_t> ContextPath; // 右の文脈を求める時に辿った位置（求める毎に容量を再使用する）
		mutable std::vector<uint32_t> KeptContext; // グループの開始の左の文脈の行内の幅と，走査済の範囲のグループの終了の右の文脈の先頭行の幅（開始と終了の位置で引く）
		mutable std::vector<uint32_t> KeptRecordAt; // グループの開始と終了の文脈の控えを書いた記録（無は NoItem）
		mutable std::vector<ContextRecord> ContextRecords; // 左右の文脈の控えを書いた走査の記録
		mutable std::vector<uint32_t> GroupWatchers; // グループ毎の其の確定で失効する記録の辺の先頭
		mutable std::vector<std::pair<uint32_t, uint32_t>> Watches; // 失効を伝える辺（同じ失効元の次の辺と失効する記録）
		mutable std::vector<std::pair<uint32_t, uint32_t>> CrossedPath; // 左右の文脈を求める時に越えたグループの開始又は終了と，走査の始まりから其処迄の幅
		mutable std::vector<std::pair<uint32_t, uint32_t>> CrossedCuts; // 左右の文脈を求める時に越えた条件付断片の手前で越えた開始又は終了の数と未評価の断片のグループ
		std::vector<uint32_t> Expired; // 失効を伝える記録の作業列
		FormatIR &IR; // 解決する中間表現
		std::vector<Position> Order; // 出力順の位置（統合宣言を区分しなければ空で，要素の順に辿る）
		std::vector<DeclShape> Decls; // 統合宣言の部分と区分
		std::vector<std::pair<uint32_t, WidthSummary>> DeclForms; // 平坦要約を求め，外側の統合宣言が未だ読まないネストした統合宣言の開始の位置と要約（開始の位置の降順に積む）
		std::vector<uint32_t> RowBases; // 区分毎の再び出す共有部分又は型注釈のコピーのグループ番号の基底（０番の区分は元の番号を使う）
		std::vector<uint32_t> RowDecls; // 区分毎の割当のキー（統合宣言の番号，型注釈のコピーは統合宣言の数との和）
		std::vector<uint32_t> LocalGroups; // 元のグループ毎の共有部分又は借りられる型注釈の中のローカル番号
		std::vector<uint32_t> LocalDecls; // 元のグループ毎のローカル番号を与えた割当のキー（無は NoItem）
		std::vector<uint32_t> LocalMarks; // 元のグループ毎のローカル番号を数えた割当の世代
		std::vector<uint8_t> IsLocalCurrent; // 割当のキー毎のローカル番号が有効か（ネストした宣言の割当で上書きされると無効）
		uint32_t LocalGen = 0; // ローカル番号の割当の世代
		uint32_t GroupTotal = 0; // 区分毎に引き直すグループを含むグループの数
		std::vector<GroupInfo> Groups; // 出力順のグループ番号で引く情報
		std::vector<GroupState> States; // グループの状態
		std::vector<uint32_t> GroupAt; // 出力順の位置のグループ番号（グループ・条件付断片・選択可能な境界）
		std::vector<uint32_t> MatchAt; // 出力順の位置の対の相手（開始と終了の要素）
		std::vector<uint32_t> MemberStarts; // 決定単位の代表毎の所属グループの列の先頭
		std::vector<uint32_t> Members; // 決定単位の代表毎の所属グループ（出力順の後行順）
		std::vector<uint32_t> ChildStarts; // グループ毎の直接の子のグループの列の先頭
		std::vector<uint32_t> Children; // グループ毎の直接の子のグループ
		std::vector<uint32_t> CandidateStarts; // グループ毎の選択可能な境界の列の先頭
		std::vector<uint32_t> Candidates; // グループ毎の選択可能な境界の位置
		std::vector<uint32_t> OccurrenceStarts; // グループ毎の出現の列の先頭
		std::vector<uint32_t> Occurrences; // グループ毎の出現の開始の位置
		std::vector<uint32_t> ZeroSegments; // 幅０で使う必須境界の区間番号
		std::vector<WidthSummary> Spans; // 確定したグループの出現の要約（開始の位置で引く）
		std::vector<uint8_t> HasSpan; // 出現の要約が確定済か
		std::vector<uint32_t> TextFormAt; // 中に境界の無い確定した出現の，テキストの全行で測った要約の番号（開始の位置で引き，未計算は NoItem，必要に為った時に用意する）
		std::vector<WidthSummary> TextForms; // テキストの全行で測った確定した出現の要約
		std::vector<std::pair<uint32_t, WidthSummary>> TextStack; // テキストの全行で測る区間と出現の開始の位置と途中の要約（底は区間で NoItem）
		std::vector<uint8_t> HasBrokenHeader; // 見出の展開を持つか
		std::vector<uint8_t> TrialFlat; // 平坦と試すグループ
		std::vector<uint32_t> TrialLimit; // 平坦と試す境界の位置の上限（連鎖の外側は本体の前迄）
		std::vector<uint32_t> RemainingMembers; // 代表毎の閉じて居ない所属グループの数
		std::vector<uint32_t> RankGroups; // 出力順の後行順の番号のグループ
		std::vector<uint32_t> Dependencies; // 代表毎の未確定の依存（所属しない子と先に確定する後続のグループ）の数
		std::vector<uint32_t> DependentStarts; // グループ毎の其の確定を待つ代表の列の先頭
		std::vector<uint32_t> Dependents; // グループ毎の其の確定を待つ代表（依存の数だけ重ねる）
		std::vector<uint32_t> ReadyLevels; // 評価出来る単位の桶と其の要約の段毎の語の先頭（最上段は１語）
		std::vector<uint64_t> ReadyBits; // 最小の後行順の番号で引く評価出来る単位の桶と，空でない桶を 64 個ずつ纏めた要約
		uint32_t WaitingCount = 0; // 所属グループが全て閉じて評価を待つ決定単位の数
		uint32_t Frontier = 0; // 走査済の位置の終端（此処から右は未評価）
		uint32_t RowCount = 0; // 番号を引き直す区分の数
		uint32_t MarkCount = 0; // 平坦と試すグループの数
		bool IsRightKept = false; // 評価中の決定単位の走査済の範囲が所属グループの外へ及び，右の文脈を控えるか
		uint32_t GetSize() const; // 出力順の位置の数の取得関数
		const FormatItem *ElementAt(const uint32_t Pos) const; // 出力順の位置の要素の参照関数
		uint32_t MapGroup(const uint32_t Group, const uint32_t Row) const; // 区分毎のグループ番号の取得関数
		const TextMetrics::LineSummary &GetLexeme(const uint32_t Index) const; // テキストの行幅の１度の計数関数
		bool IsTrialFlat(const uint32_t Group, const uint32_t Pos, const Trial &Test) const; // 平坦と試す境界かの判定関数
		bool IsShown(const uint32_t Pos, const Trial &Test) const; // 条件付断片の可視性の判定関数
		bool GetPiece(const uint32_t Pos, const Trial &Test, WidthSummary &Piece) const; // 要素の行幅要約の取得関数
		WidthSummary WalkForward(const uint32_t Begin, const uint32_t End, const Trial &Test) const; // 区間の行幅要約の取得関数
		void Watch(const uint32_t Record, uint32_t &Head) const; // 失効を伝える辺の追加関数

		void Keep(
			const uint32_t Result,
			const uint32_t Reached,
			const uint32_t StopGroup,
			const uint32_t StopPos,
			const uint32_t Static
		) const; // 左右の文脈の控えの記録関数

		uint32_t GetLeftTail(const uint32_t Pos, const Trial &Test) const; // 左の文脈の末尾行の幅の取得関数
		uint32_t GetRightContext(const uint32_t Pos) const; // 未評価の範囲の右の文脈の先頭行の幅の取得関数
		uint32_t GetRightHead(const uint32_t Pos, const Trial &Test) const; // 右の文脈の先頭行の幅の取得関数
		std::span<const uint32_t> GetCandidatesOf(const uint32_t Group) const; // グループの選択可能な境界の位置の取得関数
		std::span<const uint32_t> GetMembersOf(const uint32_t Owner) const; // 決定単位の所属グループの取得関数
		uint32_t AssignLocal(const uint32_t Key); // 共有部分又は借りられる型注釈のグループへのローカル番号の割当関数
		void Expire(const uint32_t Group); // グループの確定に依る左の文脈の控えの失効関数
		void Enqueue(const uint32_t Owner); // 評価出来る決定単位の桶への追加関数
		uint32_t Dequeue(); // 最小の後行順の番号の評価出来る決定単位の取出関数
		WidthSummary MeasureStatic(const uint32_t Begin, const uint32_t End); // 平坦形の静的な行幅要約の取得関数
		void Partition(); // 統合宣言の区分関数（行分割仕様 3.1）
		void AppendRange(const std::pair<uint32_t, uint32_t> Range, const uint32_t Row, const bool IsRepeated); // 要素の範囲の出力順への追加関数
		void BuildOrder(); // 出力順の位置の構築関数
		void Prepare(); // グループの情報・境界・文脈の控えの準備関数
		bool Fits(const uint32_t First, const uint32_t Last, const Trial &Test); // 合法形が上限内に収まるかの判定関数
		bool FitsRange(const std::pair<uint32_t, uint32_t> Range, const Trial &Test); // 候補の無い合法形も含めて収まるかの判定関数
		void Mark(const uint32_t Group, const uint32_t Limit = NoItem); // 平坦と試すグループの登録関数
		void Unmark(const std::span<const uint32_t> Marked); // 平坦と試すグループの解除関数
		bool FitsGroup(const uint32_t Group, const Trial &Test); // グループの全候補を除けるかの判定関数
		bool GetTextForm(const uint32_t Begin, const uint32_t End, WidthSummary &Result); // テキストの全行で測った区間の平坦な要約の取得関数

		bool FitsContinuation(
			const uint32_t Group,
			const uint32_t Prefix,
			const std::vector<uint32_t> &Content,
			const uint32_t Expanded,
			const bool IsContainer
		); // 継続括弧を省ける全測定区間の判定関数

		void Decide(const uint32_t Group, const bool IsFlat); // グループの状態の確定関数
		void RecordSpans(const uint32_t Group); // 中の全てのグループが確定した出現の要約の記録関数
		void EvaluateBrace(const uint32_t Body, const std::span<const uint32_t> Unit, const bool IsBodyForced); // 制御本体と見出の決定単位の評価関数
		void EvaluateContinuation(const uint32_t Group, const std::span<const uint32_t> Unit); // 継続括弧の決定単位の評価関数
		void EvaluateUnit(const uint32_t Owner); // 決定単位の評価関数（行分割仕様 2.4）
		void Drain(); // 確定を待つ決定単位の評価関数
		void Sweep(); // 出力順の１度の走査に依る選択の確定関数
		BrokenIR WriteBack(); // 採否の要素への書込関数
		BrokenIR Run(); // 区分・準備・走査・書込の順の解決関数

		/**
		 * コンストラクター（解決の対象と設定）
		 * @param Chars 行幅上限（０は無制限）
		 * @param Format 解決する中間表現
		 */
		Resolver(const size_t Chars, FormatIR &Format) : MaxChars(Chars), IR(Format) {}
	};

	/**
	 * 出力順の位置の数の取得関数
	 * @return 位置の数
	 */
	uint32_t LineBreaker::Resolver::GetSize() const {
		// 区分の無い列の要素数と区分した出力順の位置の数の返戻
		return static_cast<uint32_t>(Order.empty() ? IR.GetSize() : Order.size());
	}

	/**
	 * 出力順の位置の要素の参照関数
	 * @param Pos 出力順の位置
	 * @return 要素（宣言の間の改行は nullptr）
	 */
	const FormatItem *LineBreaker::Resolver::ElementAt(const uint32_t Pos) const {
		// 要素の参照の返戻
		const uint32_t Element = Order.empty() ? Pos : Order[Pos].Element;
		return Element == NoItem ? nullptr : &IR.At(Element);
	}

	/**
	 * 区分毎のグループ番号の取得関数（行分割仕様 3.1，区分の基底の番号と統合宣言の中のローカル番号の和）
	 * 区分の割当のキーのローカル番号が有効な事を前提とする
	 * O(1)
	 * @param Group 元のグループ番号
	 * @param Row 区分の番号（０は元の出現）
	 * @return 区分で再び出す共有部分又は型注釈のコピーのグループ番号（再び出さなければ元の番号）
	 */
	uint32_t LineBreaker::Resolver::MapGroup(const uint32_t Group, const uint32_t Row) const {
		// 元の出現と，再び出さないグループの返戻
		if(!Row || Group == NoGroup) return Group;
		// 区分の割当のキーがローカル番号を与えたグループの番号の返戻
		return LocalDecls[Group] == RowDecls[Row] ? RowBases[Row] + LocalGroups[Group] : Group;
	}

	/**
	 * 共有部分又は借りられる型注釈のグループへのローカル番号の割当関数（行分割仕様 3.1）
	 * 統合宣言の番号のキーは，２つ目以降の宣言で再び出す接頭部・中間部・終端部のグループに，最初の出現の順で０からの番号を与える
	 * 統合宣言の数との和のキーは，借りる宣言子で終える宣言へコピーする型注釈のグループに，同じく番号を与えて宣言子毎の番号の始まりを記録する
	 * 同じグループへ番号を与えた別のキー（ネストした宣言）の番号は無効にする
	 * 割り当てる範囲の要素数 S に対し O(S)
	 * @param Key 割当のキー（統合宣言の番号，又は其れと統合宣言の数との和）
	 * @return 割り当てたグループの数
	 */
	uint32_t LineBreaker::Resolver::AssignLocal(const uint32_t Key) {
		// 共有部分又は借りられる型注釈のグループの開始の順の番号付
		++LocalGen;
		uint32_t Count = 0;
		const auto Number = [this, Key, &Count](const std::pair<uint32_t, uint32_t> &Range) -> void {
			// 範囲のグループの開始への番号付
			for(uint32_t Pos = Range.first; Pos < Range.second; ++Pos) {
				const FormatItem &Element = IR.At(Pos);
				if(Element.Kind != FormatItemKind::GroupBegin || LocalMarks[Element.Group] == LocalGen) continue;
				LocalMarks[Element.Group] = LocalGen;
				if(const uint32_t Other = LocalDecls[Element.Group]; Other != NoItem && Other != Key) IsLocalCurrent[Other] = 0;
				LocalDecls[Element.Group] = Key;
				LocalGroups[Element.Group] = Count++;
			}
			// 終了
			return;
		};
		if(Key < Decls.size()) {
			const DeclShape &Shape = Decls[Key];
			for(const std::pair<uint32_t, uint32_t> &Range : { Shape.Prefix, Shape.Middle, Shape.Tail }) Number(Range);
		} else {
			// 宣言子毎の型注釈のコピーが其の型注釈のグループだけの基底を得る為の，宣言子毎の番号の始まり
			DeclShape &Shape = Decls[Key - Decls.size()];
			Shape.TypeStarts.assign(1, 0);
			for(const std::pair<uint32_t, uint32_t> &Range : Shape.Types) {
				Number(Range);
				Shape.TypeStarts.push_back(Count);
			}
		}
		IsLocalCurrent[Key] = 1;
		// 割り当てたグループの数の返戻
		return Count;
	}

	/**
	 * テキストの行幅の１度の計数関数（行分割仕様 2.2，行幅が正の時に必要に為った要素だけを数える）
	 * 初回はテキストのバイト数 B に対し O(B)，２度目以降は O(1)
	 * @param Index 要素の位置
	 * @return 先頭行・末尾行・最大行の幅と改行の有無
	 */
	const TextMetrics::LineSummary &LineBreaker::Resolver::GetLexeme(const uint32_t Index) const {
		// 未計数のテキストの計数
		if(!IsMeasured[Index]) {
			const FormatItem &Element = IR.At(Index);
			Lexemes[Index] = TextMetrics::MeasureLines(IR.GetTextOf(Element));
			IsMeasured[Index] = 1;
		}
		// 数えた行幅の返戻
		return Lexemes[Index];
	}

	/**
	 * 平坦形の静的な行幅要約の取得関数（行分割仕様 3.1，宣言の区分は各部分を幅非依存の平坦形で測る）
	 * ネストした統合宣言は先に求めた要約を使って読み飛ばし，平坦時に出さない断片の中のネストの要約は捨てる
	 * 区間の要素数からネストした統合宣言の内側を除いた数 N に対し O(N)
	 * @param Begin 区間の始まりの要素の位置
	 * @param End 区間の終わりの要素の位置（含まない）
	 * @return 必須境界を含む各行の幅の要約
	 */
	WidthSummary LineBreaker::Resolver::MeasureStatic(const uint32_t Begin, const uint32_t End) {
		// 平坦時に出す要素の行幅の合成
		WidthSummary Result;
		for(uint32_t Pos = Begin; Pos < End; ++Pos) {
			const FormatItem &Element = IR.At(Pos);
			switch(Element.Kind) {
			case FormatItemKind::DeclBegin:
				Result = Join(Result, DeclForms.back().second);
				DeclForms.pop_back();
				Pos = Element.Match;
				break;
			case FormatItemKind::IfBrokenBegin:
				if(Element.Traits & IsActivatedWhenFlatTrait) break;
				while(!DeclForms.empty() && DeclForms.back().first < Element.Match) DeclForms.pop_back();
				Pos = Element.Match;
				break;
			case FormatItemKind::Token:
			case FormatItemKind::Space:
			case FormatItemKind::SoftBreak:
			case FormatItemKind::Verbatim:
				if(Element.Text.Size) {
					const TextMetrics::LineSummary &Text = GetLexeme(Pos);
					const bool IsBreak =
					Element.Kind == FormatItemKind::Verbatim ? static_cast<bool>(Element.Traits & HasCodeNewlineTrait) : Text.HasNewline;
					Result = Join(Result, { Text.Head, Text.Tail, Text.Max, Text.HasNewline, IsBreak });
				}
				break;
			case FormatItemKind::HardBreak:
			case FormatItemKind::BlankLine:
			case FormatItemKind::OwnedRegion:
				Result = Join(Result, Edge(0, 0, true));
				break;
			default:
				break;
			}
		}
		// 平坦形の要約の返戻
		return Result;
	}

	/**
	 * 統合宣言の区分関数（行分割仕様 2.1 の２，3.1）
	 * 宣言子の順を保ち，共有部分と各宣言子の平坦要約を左から加算して行幅内へ収まる最長の連続範囲を１つの宣言に纏める
	 * 後続の型注釈を借りる宣言子で終える範囲は，借りる型注釈の要約も加えて測る
	 * 平坦要約は内側の統合宣言から１度ずつ求め，外側の測定は内側の要約を使う
	 * 必須改行を含む宣言子は其の構造を保って他の宣言子と纏めず，行幅０では分けない
	 * 要素数 N に対し O(N)
	 * @throws std::bad_alloc 区分のメモリーを確保出来ない場合
	 * @throws std::length_error 区分の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Partition() {
		// 行幅が正の時だけ，必要に為った要素の行幅を１度数える表を用意する
		if(MaxChars) {
			Lexemes.resize(IR.GetSize());
			IsMeasured.assign(IR.GetSize(), 0);
		}
		// 統合宣言の開始の収集
		for(uint32_t Begin = 0; Begin < IR.GetSize(); ++Begin) if(IR.At(Begin).Kind == FormatItemKind::DeclBegin) {
			Decls.emplace_back().Begin = Begin;
		}
		// 内側の統合宣言から部分の範囲と平坦要約を求めた区分
		for(size_t Idx = Decls.size(); Idx--;) {
			DeclShape &Shape = Decls[Idx];
			const uint32_t Begin = Shape.Begin;
			bool IsNameSeparator = true;
			WidthSummary Head, Middle, Tail, Separator, Whole;
			std::vector<WidthSummary> NameForms, ValForms, TypeForms;
			std::vector<uint8_t> Borrows; // 宣言子毎の後続の型注釈を借りるか（借りる宣言子が無ければ空）
			for(uint32_t Part = Begin + 1; IR.At(Part).Kind == FormatItemKind::DeclPart; Part = IR.At(Part).Match) {
				const std::pair<uint32_t, uint32_t> Range { Part + 1, IR.At(Part).Match };
				const WidthSummary Form = MaxChars ? MeasureStatic(Range.first, Range.second) : WidthSummary();
				Whole = Join(Whole, Form);
				switch(static_cast<DeclPartRole>(IR.At(Part).Form)) {
				case DeclPartRole::Prefix:
					Shape.Prefix = Range;
					Head = Form;
					break;
				case DeclPartRole::Name:
					Shape.Names.push_back(Range);
					NameForms.push_back(Form);
					if(Shape.NameSeparators.size() < Shape.Names.size()) Shape.NameSeparators.emplace_back();
					break;
				case DeclPartRole::Separator:
					if(IsNameSeparator) {
						Shape.NameSeparators.push_back(Range);
						if(Shape.NameSeparators.size() == 2) Separator = Form;
					} else Shape.ValSeparators.push_back(Range);
					break;
				case DeclPartRole::Middle:
					Shape.Middle = Range;
					Middle = Form;
					IsNameSeparator = false;
					break;
				case DeclPartRole::Val:
					Shape.Vals.push_back(Range);
					ValForms.push_back(Form);
					if(Shape.ValSeparators.size() < Shape.Vals.size()) Shape.ValSeparators.emplace_back();
					break;
				case DeclPartRole::Tail:
					Shape.Tail = Range;
					Tail = Form;
					break;
				case DeclPartRole::Borrow:
					Borrows.resize(Shape.Names.size());
					Borrows.back() = 1;
					break;
				case DeclPartRole::Type:
					Shape.Types.resize(Shape.Names.size());
					TypeForms.resize(Shape.Names.size());
					Shape.Types.back() = Range;
					TypeForms.back() = Form;
					Shape.Names.back().second = Range.second;
					NameForms.back() = Join(NameForms.back(), Form);
					break;
				case DeclPartRole::Rest:
					// 名前に続く型注釈の後の残りを含めた宣言子の範囲と要約
					Shape.Names.back().second = Range.second;
					NameForms.back() = Join(NameForms.back(), Form);
					break;
				}
			}
			// 外側の統合宣言の測定が読む此の宣言の平坦要約
			if(MaxChars) DeclForms.emplace_back(Begin, Whole);
			const size_t Count = Shape.Names.size();
			Shape.Rows.push_back(0);
			// 型注釈を借りる宣言子毎の，其の後で最初に型注釈を持つ宣言子
			if(!Borrows.empty()) {
				Borrows.resize(Count);
				Shape.Types.resize(Count);
				TypeForms.resize(Count);
				Shape.Lenders.assign(Count, NoItem);
				uint32_t Lender = NoItem;
				for(size_t Item = Count; Item--;) {
					if(Shape.Types[Item].first < Shape.Types[Item].second) Lender = static_cast<uint32_t>(Item);
					if(Borrows[Item]) Shape.Lenders[Item] = Lender;
				}
			}
			// 行幅０と宣言子が１つの宣言の区分の省略
			if(!MaxChars || Count < 2) continue;
			// 要約の定数時間の合成に依る，同じ宣言へ収まる最長の連続範囲の選択
			const bool HasVals = !Shape.Vals.empty() && Shape.Vals[0].first < Shape.Vals[0].second;
			ValForms.resize(Count);
			for(size_t Start = 0, End = 0; Start < Count; Start = End) {
				WidthSummary NameForm = NameForms[Start], ValForm = ValForms[Start];
				for(
					End = Start + 1;
					End < Count && !NameForm.HasBreak && !ValForm.HasBreak && !NameForms[End].HasBreak && !ValForms[End].HasBreak &&
					!Separator.HasBreak;
					++End
				) {
					const WidthSummary NextName = Join(Join(NameForm, Separator), NameForms[End]);
					const WidthSummary NextVal = Join(HasVals ? Join(ValForm, Separator) : ValForm, ValForms[End]);
					// 型注釈を借りる宣言子で終える宣言は，借りる型注釈のコピーを含めて測る
					const uint32_t Lender = Shape.Lenders.empty() ? NoItem : Shape.Lenders[End];
					const WidthSummary LastName = Lender == NoItem ? NextName : Join(NextName, TypeForms[Lender]);
					if(Join(Join(Join(Join(Head, LastName), Middle), NextVal), Tail).Max > MaxChars) break;
					NameForm = NextName;
					ValForm = NextVal;
				}
				if(End < Count) Shape.Rows.push_back(static_cast<uint32_t>(End));
			}
		}
		// 終了
		return;
	}

	/**
	 * 要素の範囲の出力順への追加関数（ネストの区分した統合宣言は其の区分の順で辿る）
	 * ２つ目以降の宣言の区分には，共有部分のグループの数だけのグループ番号の基底を割り当てる
	 * 型注釈を借りる宣言子で終える宣言は，借りる型注釈をコピーし，コピー毎に其の型注釈のグループの数だけの基底を割り当てる
	 * 追加する位置の数 N に対し O(N)
	 * @param Range 要素の位置の半開区間
	 * @param Row グループ番号を引き直す区分の番号
	 * @param IsRepeated 再び出す共有部分又は型注釈のコピーか
	 * @throws FormatLimitExceeded 区分毎のグループの数が番号の範囲を超える場合
	 * @throws std::bad_alloc 出力順のメモリーを確保出来ない場合
	 * @throws std::length_error 出力順の位置の数が上限を超える場合
	 */
	void LineBreaker::Resolver::AppendRange(const std::pair<uint32_t, uint32_t> Range, const uint32_t Row, const bool IsRepeated) {
		// 範囲の要素の追加
		for(uint32_t Pos = Range.first; Pos < Range.second; ++Pos) {
			const FormatItem &Element = IR.At(Pos);
			if(Element.Kind == FormatItemKind::DeclPart) continue;
			if(Element.Kind == FormatItemKind::DeclBegin) {
				const std::vector<DeclShape>::const_iterator Found = std::lower_bound(
					Decls.cbegin(),
					Decls.cend(),
					Pos,
					// 開始の位置の順に並ぶ統合宣言の比較
					[](const DeclShape &Shape, const uint32_t Begin) -> bool {
						// 前に在る宣言かの返戻
						return Shape.Begin < Begin;
					}
				);
				if(Found != Decls.cend() && Found->Begin == Pos && Found->Rows.size() > 1 && !IsRepeated) {
					// 区分した統合宣言の宣言毎の出力（２つ目以降の宣言の共有部分は区分の番号でグループを引き直す）
					const DeclShape &Shape = *Found;
					const uint32_t DeclIdx = static_cast<uint32_t>(Found - Decls.cbegin());
					Order.push_back({ Pos, Row, IsRepeated });
					for(size_t Line = 0; Line < Shape.Rows.size(); ++Line) {
						const size_t Start = Shape.Rows[Line], End = Line + 1 < Shape.Rows.size() ? Shape.Rows[Line + 1] : Shape.Names.size();
						uint32_t RowId = Row;
						if(Line) {
							RowId = ++RowCount;
							Order.push_back({ NoItem, RowId, false });
							if(Shape.SharedCount > NoGroup - 1 - GroupTotal) {
								throw FormatLimitExceeded("the format IR has too many groups", FailureReason::FormatterDefect);
							}
							RowDecls.push_back(DeclIdx);
							RowBases.push_back(GroupTotal);
							GroupTotal += Shape.SharedCount;
						}
						AppendRange(Shape.Prefix, RowId, static_cast<bool>(Line));
						for(size_t Idx = Start; Idx < End; ++Idx) {
							if(Idx > Start) AppendRange(Shape.NameSeparators[Idx], RowId, false);
							AppendRange(Shape.Names[Idx], RowId, false);
						}
						// 型注釈を借りる宣言子で終える宣言への，後の宣言に在る借りる型注釈のコピー（コピー毎の区分の番号でグループを引き直す）
						if(const uint32_t Lender = Shape.Lenders.empty() ? NoItem : Shape.Lenders[End - 1]; Lender != NoItem) {
							const uint32_t Copy = ++RowCount, First = Shape.TypeStarts[Lender], Size = Shape.TypeStarts[Lender + 1] - First;
							if(Size > NoGroup - 1 - GroupTotal) {
								throw FormatLimitExceeded("the format IR has too many groups", FailureReason::FormatterDefect);
							}
							// コピーする型注釈の最初のグループのローカル番号が此の基底からの番号に為る様に，其の番号を引いた基底（符号無の剰余の和）
							RowDecls.push_back(static_cast<uint32_t>(DeclIdx + Decls.size()));
							RowBases.push_back(GroupTotal - First);
							GroupTotal += Size;
							AppendRange(Shape.Types[Lender], Copy, true);
						}
						AppendRange(Shape.Middle, RowId, static_cast<bool>(Line));
						for(size_t Idx = Start; Idx < End && Idx < Shape.Vals.size(); ++Idx) {
							if(Idx > Start) AppendRange(Shape.ValSeparators[Idx], RowId, false);
							AppendRange(Shape.Vals[Idx], RowId, false);
						}
						AppendRange(Shape.Tail, RowId, static_cast<bool>(Line));
					}
					Pos = Element.Match;
					Order.push_back({ Pos, Row, IsRepeated });
					continue;
				}
			}
			Order.push_back({ Pos, Row, IsRepeated });
		}
		// 終了
		return;
	}

	/**
	 * 出力順の位置の構築関数
	 * 区分した統合宣言が無ければ要素の順を其の儘使い，位置の列を作らない
	 * 区分した統合宣言毎に共有部分と借りられる型注釈のグループのローカル番号を数え，区分毎の基底の番号と合わせてグループ番号を引き直す
	 * 要素数 N，グループ数 G と再び出す共有部分の位置の数 C に対し O(N + G + C)
	 * @throws FormatLimitExceeded 位置又はグループの数が番号の範囲を超える場合
	 * @throws std::bad_alloc 出力順のメモリーを確保出来ない場合
	 * @throws std::length_error 出力順の位置の数が上限を超える場合
	 */
	void LineBreaker::Resolver::BuildOrder() {
		// 区分した統合宣言の有無の確認
		GroupTotal = IR.GroupCount;
		bool IsPartitioned = false;
		for(const DeclShape &Shape : Decls) IsPartitioned = IsPartitioned || Shape.Rows.size() > 1;
		// 区分が無い場合の終了
		if(!IsPartitioned) return;
		// 区分した統合宣言毎の共有部分のグループのローカル番号と数
		LocalGroups.assign(IR.GroupCount, 0);
		LocalDecls.assign(IR.GroupCount, NoItem);
		LocalMarks.assign(IR.GroupCount, 0);
		IsLocalCurrent.assign(Decls.size() << 1, 0);
		for(uint32_t Decl = 0; Decl < Decls.size(); ++Decl) if(Decls[Decl].Rows.size() > 1) {
			Decls[Decl].SharedCount = AssignLocal(Decl);
			if(!Decls[Decl].Types.empty()) AssignLocal(static_cast<uint32_t>(Decl + Decls.size()));
		}
		RowDecls.assign(1, NoItem);
		RowBases.assign(1, 0);
		AppendRange({ 0, static_cast<uint32_t>(IR.GetSize()) }, 0, false);
		if(Order.size() >= NoItem) {
			throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
		}
		// 終了
		return;
	}

	/**
	 * グループの情報・境界・文脈の控えの準備関数
	 * 出力順に１度辿って対の位置・所属・決定単位・子のグループを集め，決定単位毎の未確定の依存の数と其の逆引きを作る
	 * 行幅が正なら出現の要約と左右の文脈の控えを空で用意する
	 * 出力順の位置の数 N，グループ数 G と待ちの依存数 E に対し O(N + G + E)
	 * @throws FormatLimitExceeded 対の無い要素又は範囲の外の条件付断片が在る場合（中間表現の不具合）
	 * @throws std::bad_alloc 作業表のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Prepare() {
		// 出力順の位置の数と，区分毎に引き直すグループを含むグループの数
		const uint32_t Size = GetSize(), GroupCount = GroupTotal;
		Groups.assign(GroupCount, GroupInfo());
		States.assign(GroupCount, GroupState::Pending);
		GroupAt.assign(Size, NoGroup);
		MatchAt.assign(Size, NoItem);
		std::vector<uint32_t> Opened, OpenGroups, CandidateCounts(GroupCount + 1, 0), ChildCounts(GroupCount + 1, 0);
		std::vector<uint32_t> OccurrenceCounts(GroupCount + 1, 0);
		std::vector<std::pair<uint32_t, uint32_t>> Links; // 親と子のグループ
		std::vector<uint8_t> IsSeen(GroupCount, 0);
		// 開始と終了の対・所属・グループの属性の収集
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			const FormatItem *const Element = ElementAt(Pos);
			if(!Element) continue;
			const uint32_t Row = Order.empty() ? 0 : Order[Pos].Row;
			// ネストした宣言の割当で上書きされた区分の統合宣言のローカル番号の割当直し
			if(Row && !IsLocalCurrent[RowDecls[Row]]) AssignLocal(RowDecls[Row]);
			switch(Element->Kind) {
			case FormatItemKind::GroupBegin:
				{
					const uint32_t Group = MapGroup(Element->Group, Row);
					GroupAt[Pos] = Group;
					++OccurrenceCounts[Group];
					Opened.push_back(Pos);
					if(!OpenGroups.empty() && OpenGroups.back() != Group) Links.emplace_back(OpenGroups.back(), Group);
					OpenGroups.push_back(Group);
					if(IsSeen[Group]) break;
					IsSeen[Group] = 1;
					// 再び出すグループの参照先は同じ区分で再び出すグループ，又は元のグループを引く（型注釈は再び出す物だけ）
					const FormatItemDetail &Detail = IR.GetDetailOf(*Element);
					const uint32_t Remap = Group == Element->Group ? 0 : Row;
					GroupInfo &Info = Groups[Group];
					Info.Owner = Detail.UnitOwner == NoGroup ? Group : MapGroup(Detail.UnitOwner, Remap);
					Info.Prefix = MapGroup(Detail.Prefix, Remap);
					Info.Annotation = MapGroup(Detail.Annotation, Remap);
					if(Remap && Info.Annotation == Detail.Annotation) Info.Annotation = NoGroup;
					Info.ExpansionDependency = MapGroup(Detail.ExpansionDependency, Remap);
					Info.Provider = MapGroup(Detail.Provider, Remap);
					Info.Form = Element->Form;
					Info.IsChainBody = Detail.IsChainBody;
					Info.IsContinuationContent = Detail.IsContinuationContent;
					Info.IsContinuationList = Detail.IsContinuationList;
					Info.IsContinuationMember = Detail.IsContinuationMember;
					Info.IsContinuationType = Detail.IsContinuationType;
				}
				break;
			case FormatItemKind::IfBrokenBegin:
				GroupAt[Pos] = MapGroup(Element->Group, Row);
				#if defined(ShaveFormatRefFacts)
				// 条件付断片は其の決定を参照するグループ又は決定単位の範囲の内側に置く（整形仕様 7.1，検査用の構築だけで確かめる）
				if(std::find(OpenGroups.begin(), OpenGroups.end(), GroupAt[Pos]) == OpenGroups.end()) {
					const uint32_t Owner = Groups[GroupAt[Pos]].Owner;
					bool IsInside = false;
					for(const uint32_t Open : OpenGroups) IsInside = IsInside || Owner != NoGroup && Groups[Open].Owner == Owner;
					if(!IsInside) throw FormatLimitExceeded("a conditional fragment lies outside its group", FailureReason::FormatterDefect);
				}
				#endif
				Opened.push_back(Pos);
				break;
			case FormatItemKind::AnchorBegin:
			case FormatItemKind::IndentBegin:
			case FormatItemKind::DeclBegin:
				Opened.push_back(Pos);
				break;
			case FormatItemKind::GroupEnd:
			case FormatItemKind::IfBrokenEnd:
			case FormatItemKind::AnchorEnd:
			case FormatItemKind::IndentEnd:
			case FormatItemKind::DeclEnd:
				{
					if(Opened.empty()) throw FormatLimitExceeded("the format IR has an unpaired element", FailureReason::FormatterDefect);
					const uint32_t Begin = Opened.back();
					Opened.pop_back();
					MatchAt[Begin] = Pos;
					MatchAt[Pos] = Begin;
					GroupAt[Pos] = GroupAt[Begin];
					if(Element->Kind == FormatItemKind::GroupEnd) {
						Groups[GroupAt[Pos]].LastEnd = Pos;
						OpenGroups.pop_back();
					}
				}
				break;
			case FormatItemKind::SoftBreak:
				GroupAt[Pos] = MapGroup(Element->Group, Row);
				if(GroupAt[Pos] != NoGroup) ++CandidateCounts[GroupAt[Pos]];
				break;
			default:
				break;
			}
		}
		if(!Opened.empty()) throw FormatLimitExceeded("the format IR has an unpaired element", FailureReason::FormatterDefect);
		// 最後の出現の終了の順の番号と，決定単位の代表毎の所属の列
		std::vector<uint32_t> MemberCounts(GroupCount + 1, 0);
		RankGroups.reserve(GroupCount);
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			if(const uint32_t Group = GroupAt[Pos]; Group != NoGroup && Groups[Group].LastEnd == Pos) {
				Groups[Group].Rank = static_cast<uint32_t>(RankGroups.size());
				RankGroups.push_back(Group);
				if(Groups[Group].Owner >= GroupCount) Groups[Group].Owner = Group;
				++MemberCounts[Groups[Group].Owner];
			}
		}
		if(RankGroups.size() != GroupCount) {
			throw FormatLimitExceeded("the format IR refers to an unknown group", FailureReason::FormatterDefect);
		}
		RemainingMembers.assign(MemberCounts.begin(), MemberCounts.end() - 1);
		MemberStarts.assign(GroupCount + 1, 0);
		for(uint32_t Group = 0; Group < GroupCount; ++Group) MemberStarts[Group + 1] = MemberStarts[Group] + MemberCounts[Group];
		Members.assign(GroupCount, NoGroup);
		std::vector<uint32_t> Fill(MemberStarts.begin(), MemberStarts.end() - 1);
		for(const uint32_t Group : RankGroups) Members[Fill[Groups[Group].Owner]++] = Group;
		// グループ毎の選択可能な境界の位置と直接の子のグループの列
		CandidateStarts.assign(GroupCount + 1, 0);
		for(uint32_t Group = 0; Group < GroupCount; ++Group) {
			CandidateStarts[Group + 1] = CandidateStarts[Group] + CandidateCounts[Group];
		}
		Candidates.assign(CandidateStarts.back(), 0);
		Fill.assign(CandidateStarts.begin(), CandidateStarts.end() - 1);
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			if(
				const FormatItem *const Element = ElementAt(Pos);
				Element && Element->Kind == FormatItemKind::SoftBreak && GroupAt[Pos] != NoGroup
			) Candidates[Fill[GroupAt[Pos]]++] = Pos;
		}
		OccurrenceStarts.assign(GroupCount + 1, 0);
		for(uint32_t Group = 0; Group < GroupCount; ++Group) {
			OccurrenceStarts[Group + 1] = OccurrenceStarts[Group] + OccurrenceCounts[Group];
		}
		Occurrences.assign(OccurrenceStarts.back(), 0);
		Fill.assign(OccurrenceStarts.begin(), OccurrenceStarts.end() - 1);
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			if(const FormatItem *const Element = ElementAt(Pos); Element && Element->Kind == FormatItemKind::GroupBegin) {
				Occurrences[Fill[GroupAt[Pos]]++] = Pos;
			}
		}
		for(const std::pair<uint32_t, uint32_t> &Link : Links) ++ChildCounts[Link.first];
		ChildStarts.assign(GroupCount + 1, 0);
		for(uint32_t Group = 0; Group < GroupCount; ++Group) ChildStarts[Group + 1] = ChildStarts[Group] + ChildCounts[Group];
		Children.assign(ChildStarts.back(), 0);
		Fill.assign(ChildStarts.begin(), ChildStarts.end() - 1);
		for(const std::pair<uint32_t, uint32_t> &Link : Links) Children[Fill[Link.first]++] = Link.second;
		// 決定単位毎の未確定の依存（所属しない子と先に確定する後続のグループ）の数と，グループ毎の其の確定を待つ代表の列
		std::vector<std::pair<uint32_t, uint32_t>> Waits; // 待つ代表と待たれるグループ
		for(uint32_t Member = 0; Member < GroupCount; ++Member) {
			const uint32_t Owner = Groups[Member].Owner, Provider = Groups[Member].Provider;
			if(Provider != NoGroup && Groups[Provider].Owner != Owner) Waits.emplace_back(Owner, Provider);
			for(uint32_t Idx = ChildStarts[Member]; Idx < ChildStarts[Member + 1]; ++Idx) {
				if(const uint32_t Child = Children[Idx]; Groups[Child].Owner != Owner) Waits.emplace_back(Owner, Child);
			}
		}
		Dependencies.assign(GroupCount, 0);
		DependentStarts.assign(GroupCount + 1, 0);
		for(const std::pair<uint32_t, uint32_t> &Wait : Waits) {
			++Dependencies[Wait.first];
			++DependentStarts[Wait.second + 1];
		}
		for(uint32_t Group = 0; Group < GroupCount; ++Group) DependentStarts[Group + 1] += DependentStarts[Group];
		Dependents.assign(Waits.size(), NoGroup);
		Fill.assign(DependentStarts.begin(), DependentStarts.end() - 1);
		for(const std::pair<uint32_t, uint32_t> &Wait : Waits) Dependents[Fill[Wait.second]++] = Wait.first;
		// 評価出来る単位の桶と，空でない桶を最上段の１語迄 64 個ずつ纏めた要約
		ReadyLevels.assign(1, 0);
		for(uint32_t Words = GroupCount; ReadyLevels.size() < 2 || Words > 1;) {
			Words = std::max((Words >> 6) + static_cast<uint32_t>(static_cast<bool>(Words % 64)), 1U);
			ReadyLevels.push_back(ReadyLevels.back() + Words);
		}
		ReadyBits.assign(ReadyLevels.back(), 0);
		HasBrokenHeader.assign(GroupCount, 0);
		TrialFlat.assign(GroupCount, 0);
		TrialLimit.assign(GroupCount, NoItem);
		if(!MaxChars) {
			// 幅０では文字数を数えず，条件の無い必須境界の区間だけを記録する
			ZeroSegments.assign(Size, 0);
			uint32_t Segment = 0, Cond = 0;
			for(uint32_t Pos = 0; Pos < Size; ++Pos) {
				ZeroSegments[Pos] = Segment;
				const FormatItem *const Element = ElementAt(Pos);
				if(!Element) {
					++Segment;
					continue;
				}
				switch(Element->Kind) {
				case FormatItemKind::IfBrokenBegin:
					++Cond;
					break;
				case FormatItemKind::IfBrokenEnd:
					--Cond;
					break;
				case FormatItemKind::HardBreak:
				case FormatItemKind::BlankLine:
				case FormatItemKind::OwnedRegion:
					if(!Cond) ++Segment;
					break;
				case FormatItemKind::Verbatim:
					if(!Cond && Element->Traits & HasCodeNewlineTrait) ++Segment;
					break;
				default:
					break;
				}
			}
			// 幅０の準備の終了
			return;
		}
		#if !defined(ShaveFormatRefFacts)
		// 確定したグループの出現の要約と，未評価の範囲の右の文脈・グループの開始の左の文脈の控え
		Spans.assign(Size, WidthSummary());
		HasSpan.assign(Size, 0);
		RightContext.assign(Size + 1, NoItem);
		RightContext[Size] = 0;
		KeptContext.assign(Size, 0);
		KeptRecordAt.assign(Size, NoItem);
		GroupWatchers.assign(GroupCount, NoItem);
		#endif
		// 終了
		return;
	}

	/**
	 * 平坦と試す境界かの判定関数
	 * @param Group 境界の所属するグループ
	 * @param Pos 境界の位置
	 * @param Test 試す形
	 * @return 試す形で平坦にする境界なら true
	 */
	bool LineBreaker::Resolver::IsTrialFlat(const uint32_t Group, const uint32_t Pos, const Trial &Test) const {
		// 評価中又は平坦と試すグループの範囲内の境界かの返戻
		return Group == Test.Evaluated || TrialFlat[Group] && Pos < TrialLimit[Group];
	}

	/**
	 * 条件付断片の可視性の判定関数（行分割仕様 2.4）
	 * 平坦と試すグループは平坦形，展開を試すグループは展開形，其の他は確定した形（未評価は平坦形）を読む
	 * @param Pos 条件付断片の開始又は終了の位置
	 * @param Test 試す形
	 * @return 断片を出すなら true
	 */
	bool LineBreaker::Resolver::IsShown(const uint32_t Pos, const Trial &Test) const {
		// 断片の従うグループの形の判定
		const uint32_t Group = GroupAt[Pos];
		const bool IsFlatForm =
		TrialFlat[Group] || Group == Test.Evaluated ? true : Group == Test.Expanded ? false : States[Group] != GroupState::Broken;
		// 平坦時又は展開時に有効な断片の可視性の返戻
		return ElementAt(Pos)->Traits & IsActivatedWhenFlatTrait ? IsFlatForm : !IsFlatForm;
	}

	/**
	 * 要素の行幅要約の取得関数（行分割仕様 2.2）
	 * 必須改行・空行・所有領域・コードの改行を含む逐語・平坦でないグループの境界は測定区間の境界とし，リテラルの改行は行だけを分ける
	 * @param Pos 出力順の位置
	 * @param Test 試す形
	 * @param Piece 要約の格納先
	 * @return 幅又は境界を持つ要素なら true
	 */
	bool LineBreaker::Resolver::GetPiece(const uint32_t Pos, const Trial &Test, WidthSummary &Piece) const {
		// 宣言の間の改行
		const uint32_t Index = Order.empty() ? Pos : Order[Pos].Element;
		if(Index == NoItem) {
			Piece = Edge(0, 0, true);
			// 区分した宣言の間の改行の返戻
			return true;
		}
		const FormatItem &Element = IR.At(Index);
		switch(Element.Kind) {
		case FormatItemKind::Token:
		case FormatItemKind::Space:
			// テキストの無い要素の返戻
			if(!Element.Text.Size) return false;
			Piece = Line(GetLexeme(Index).Head);
			// 先頭行の文字数の返戻
			return true;
		case FormatItemKind::SoftBreak:
			if(
				const uint32_t Group = GroupAt[Pos];
				Group != NoGroup && !IsTrialFlat(Group, Pos, Test) && States[Group] != GroupState::Flat
			) {
				Piece = Edge(0, 0, true);
				// 残る境界の返戻
				return true;
			}
			// 平坦時のテキストを持たない境界の返戻
			if(!Element.Text.Size) return false;
			Piece = Line(GetLexeme(Index).Head);
			// 平坦時のテキストの文字数の返戻
			return true;
		case FormatItemKind::Verbatim:
			// テキストの無い逐語の返戻
			if(!Element.Text.Size) return false;
			if(Element.Traits & HasNewlineTrait) {
				Piece = Edge(GetLexeme(Index).Head, GetLexeme(Index).Tail, Element.Traits & HasCodeNewlineTrait);
			} else Piece = Line(GetLexeme(Index).Head);
			// 逐語の行の返戻
			return true;
		case FormatItemKind::HardBreak:
		case FormatItemKind::BlankLine:
		case FormatItemKind::OwnedRegion:
			Piece = Edge(0, 0, true);
			// 必須境界の返戻
			return true;
		default:
			// 幅を持たない要素の返戻
			return false;
		}
	}

	/**
	 * 区間の行幅要約の取得関数
	 * 確定したグループの出現は確定時の要約を１度で合成する
	 * 区間の中で確定したグループの外の位置の数 K に対し O(K)
	 * @param Begin 区間の始まり
	 * @param End 区間の終わり（含まない）
	 * @param Test 試す形
	 * @return 区間の行幅要約
	 */
	WidthSummary LineBreaker::Resolver::WalkForward(const uint32_t Begin, const uint32_t End, const Trial &Test) const {
		// 区間の要素の合成
		WidthSummary Result;
		for(uint32_t Pos = Begin; Pos < End; ++Pos) {
			const FormatItem *const Element = ElementAt(Pos);
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(Pos, Test)) {
				Pos = MatchAt[Pos];
				continue;
			}
			#if !defined(ShaveFormatRefFacts)
			if(Element && Element->Kind == FormatItemKind::GroupBegin && HasSpan[Pos] && MatchAt[Pos] < End) {
				Result = Join(Result, Spans[Pos]);
				Pos = MatchAt[Pos];
				continue;
			}
			#endif
			if(WidthSummary Piece; GetPiece(Pos, Test, Piece)) Result = Join(Result, Piece);
		}
		// 区間の要約の返戻
		return Result;
	}

	/**
	 * 失効を伝える辺の追加関数
	 * O(1)
	 * @param Record 失効元の確定又は失効で失効する記録
	 * @param Head 失効元の辺の列の先頭
	 * @throws std::bad_alloc 辺のメモリーを確保出来ない場合
	 * @throws std::length_error 辺の数が上限を超える場合
	 */
	void LineBreaker::Resolver::Watch(const uint32_t Record, uint32_t &Head) const {
		// 列の先頭への辺の追加
		Watches.emplace_back(Head, Record);
		Head = static_cast<uint32_t>(Watches.size() - 1);
		// 終了
		return;
	}

	/**
	 * 左右の文脈の控えの記録関数（行分割仕様 2.2）
	 * 越えた条件付断片で区切った範囲毎に記録を作り，各記録を其の先の断片の未評価のグループと，走査の終わりの側の範囲の記録の失効へ繋ぐ
	 * 走査の終わりの範囲の記録は，走査を止めた未評価の境界のグループ又は読んだ控えの記録の失効へ繋ぐ
	 * 越えた開始又は終了の数 P と条件付断片の数 F に対し O(P + F)
	 * @param Result 走査の始まりの文脈の幅
	 * @param Reached 読んだ控えの記録（無は NoItem）
	 * @param StopGroup 走査を止めた選択可能な境界のグループ（無は NoGroup）
	 * @param StopPos 走査を止めた選択可能な境界の位置
	 * @param Static 未評価の範囲の前計算した幅を読んだ時の走査済の位置の終端（読まなければ NoItem）
	 * @throws FormatLimitExceeded 記録又は辺の数が番号の範囲を超える場合
	 * @throws std::bad_alloc 記録又は辺のメモリーを確保出来ない場合
	 * @throws std::length_error 記録又は辺の数が上限を超える場合
	 */
	void LineBreaker::Resolver::Keep(
		const uint32_t Result,
		const uint32_t Reached,
		const uint32_t StopGroup,
		const uint32_t StopPos,
		const uint32_t Static
	) const {
		// 記録と辺の番号の範囲の確認
		const size_t Cuts = CrossedCuts.size();
		if(ContextRecords.size() + Cuts + 1 > NoItem - 1 || Watches.size() + (Cuts << 1) + 1 > NoItem - 1) {
			throw FormatLimitExceeded("the intermediate representation exceeds its index range", FailureReason::FormatterDefect);
		}
		// 走査の終わりの範囲の記録と，走査を止めた境界又は読んだ控えへの接続
		const uint32_t First = static_cast<uint32_t>(ContextRecords.size()), Last = First + static_cast<uint32_t>(Cuts);
		ContextRecords.resize(ContextRecords.size() + Cuts + 1);
		if(Reached != NoItem) {
			ContextRecords[Last].StopGroup = ContextRecords[Reached].StopGroup;
			ContextRecords[Last].StopPos = ContextRecords[Reached].StopPos;
			ContextRecords[Last].Frontier = ContextRecords[Reached].Frontier;
			ContextRecords[Last].HasFragment = ContextRecords[Reached].HasFragment;
			Watch(Last, ContextRecords[Reached].Watchers);
		} else {
			ContextRecords[Last].StopGroup = StopGroup;
			ContextRecords[Last].StopPos = StopPos;
			ContextRecords[Last].Frontier = Static;
			if(StopGroup != NoGroup && States[StopGroup] == GroupState::Pending) Watch(Last, GroupWatchers[StopGroup]);
		}
		// 走査の始まりの側の範囲の記録の，先の断片の未評価のグループと終わりの側の記録への接続
		for(uint32_t Record = Last; Record-- > First;) {
			ContextRecords[Record].StopGroup = ContextRecords[Last].StopGroup;
			ContextRecords[Record].StopPos = ContextRecords[Last].StopPos;
			ContextRecords[Record].Frontier = ContextRecords[Last].Frontier;
			ContextRecords[Record].HasFragment = true;
			Watch(Record, ContextRecords[Record + 1].Watchers);
			if(const uint32_t Group = CrossedCuts[Record - First].second; Group != NoGroup) Watch(Record, GroupWatchers[Group]);
		}
		// 越えた開始又は終了の幅と，其の先に在る断片の数で決まる範囲の記録
		for(size_t Idx = 0, Range = 0; Idx < CrossedPath.size(); ++Idx) {
			while(Range < Cuts && CrossedCuts[Range].first <= Idx) ++Range;
			KeptContext[CrossedPath[Idx].first] = Result - CrossedPath[Idx].second;
			KeptRecordAt[CrossedPath[Idx].first] = First + static_cast<uint32_t>(Range);
		}
		// 終了
		return;
	}

	/**
	 * グループの確定に依る左右の文脈の控えの失効関数
	 * 未評価の境界又は条件付断片として此のグループを読んだ記録と，其の記録を読んだ記録を失効させる
	 * 失効させる記録と辺の数 R に対し O(R)
	 * @param Group 確定したグループ
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Expire(const uint32_t Group) {
		// グループを読んだ記録の収集
		std::vector<uint32_t> &Stack = Expired;
		Stack.clear();
		for(uint32_t Edge = GroupWatchers[Group]; Edge != NoItem; Edge = Watches[Edge].first) Stack.push_back(Watches[Edge].second);
		GroupWatchers[Group] = NoItem;
		// 失効した記録を読んだ記録への伝播
		while(!Stack.empty()) {
			ContextRecord &Record = ContextRecords[Stack.back()];
			Stack.pop_back();
			if(!Record.IsValid) continue;
			Record.IsValid = false;
			for(uint32_t Edge = Record.Watchers; Edge != NoItem; Edge = Watches[Edge].first) Stack.push_back(Watches[Edge].second);
			Record.Watchers = NoItem;
		}
		// 終了
		return;
	}

	/**
	 * 左の文脈の末尾行の幅の取得関数（行分割仕様 2.2）
	 * 左へ辿って最初に残る境界又は行の境界から位置迄の行内の幅を求め，越えたグループの開始の幅を控えて兄弟・祖先の評価で再び辿らない
	 * 控えは，走査を止めた未評価の境界又は越えた未評価の条件付断片のグループが確定した時だけ失効する
	 * 試す形では，止めた境界が試す形で除かれず，条件付断片を含まない控えだけを読む
	 * 試す形で除く境界と可視性の変わる条件付断片より右の開始は控えず，其れより左の開始は試す形でも控える
	 * 有効な控え又は残る境界迄に越える，確定したグループの外の位置の数 K に対し O(K)
	 * @param Pos 文脈の終わり（含まない）
	 * @param Test 試す形
	 * @return 行内の幅
	 * @throws FormatLimitExceeded 控えの記録の数が番号の範囲を超える場合
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	uint32_t LineBreaker::Resolver::GetLeftTail(const uint32_t Pos, const Trial &Test) const {
		// 左の境界迄の幅の加算
		uint32_t Width = 0;
		#if !defined(ShaveFormatRefFacts)
		// 越えたグループの開始の幅と条件付断片の区切の控え（評価中のグループの他に試すグループが在るか）
		const bool IsTrial = MarkCount || Test.Expanded != NoGroup;
		const Trial None;
		std::vector<std::pair<uint32_t, uint32_t>> &Path = CrossedPath;
		Path.clear();
		CrossedCuts.clear();
		uint32_t Reached = NoItem, StopGroup = NoGroup, StopPos = NoItem;
		// 越えたグループの開始の控えの照合と記録（試す形でも同じ幅に為る有効な控えが有れば其の幅を返す）
		const auto Reach = [&](const uint32_t Begin, uint32_t &Result) -> bool {
			// 有効な控えの読取
			if(const uint32_t Id = KeptRecordAt[Begin]; Id != NoItem && ContextRecords[Id].IsValid) {
				const ContextRecord &Record = ContextRecords[Id];
				if((!IsTrial || !Record.HasFragment) && (Record.StopGroup == NoGroup || !IsTrialFlat(Record.StopGroup, Record.StopPos, Test))) {
					Result = Width + KeptContext[Begin];
					Reached = Id;
					// 控えた幅に依る結果の返戻
					return true;
				}
			}
			Path.emplace_back(Begin, Width);
			// 控えの無い事の返戻
			return false;
		};
		#endif
		uint32_t Result = 0;
		bool IsReached = false;
		for(uint32_t Cur = Pos; Cur-- && !IsReached;) {
			const FormatItem *const Element = ElementAt(Cur);
			#if !defined(ShaveFormatRefFacts)
			// 越えた条件付断片の区切の記録（未評価のグループの断片は其の確定で右の控えを失効させる）と，試す形でだけ越える境界と可視性の変わる断片の右と中の開始の破棄
			if(Element) {
				if(
					const uint32_t Group = GroupAt[Cur];
					(Element->Kind == FormatItemKind::IfBrokenBegin || Element->Kind == FormatItemKind::IfBrokenEnd) &&
					(!IsTrial || IsShown(Cur, Test) == IsShown(Cur, None))
				) CrossedCuts.emplace_back(static_cast<uint32_t>(Path.size()), States[Group] == GroupState::Pending ? Group : NoGroup);
				else if(
					Element->Kind == FormatItemKind::IfBrokenBegin || Element->Kind == FormatItemKind::IfBrokenEnd ||
					Element->Kind == FormatItemKind::SoftBreak && Group != NoGroup && IsTrialFlat(Group, Cur, Test) &&
					States[Group] != GroupState::Flat
				) {
					Path.clear();
					CrossedCuts.clear();
				}
			}
			#endif
			if(Element && Element->Kind == FormatItemKind::IfBrokenEnd && !IsShown(Cur, Test)) {
				Cur = MatchAt[Cur];
				continue;
			}
			#if !defined(ShaveFormatRefFacts)
			if(Element && Element->Kind == FormatItemKind::GroupBegin) {
				IsReached = Reach(Cur, Result);
				continue;
			}
			if(Element && Element->Kind == FormatItemKind::GroupEnd && HasSpan[MatchAt[Cur]]) {
				const WidthSummary &Span = Spans[MatchAt[Cur]];
				Cur = MatchAt[Cur];
				if(Span.HasNewline) {
					// 確定したグループの中の行の境界に依る幅
					Result = Width + Span.Tail;
					IsReached = true;
					continue;
				}
				Width += Span.Head;
				IsReached = Reach(Cur, Result);
				continue;
			}
			#endif
			WidthSummary Piece;
			if(!GetPiece(Cur, Test, Piece)) continue;
			if(Piece.HasNewline) {
				// 行の境界に依る幅
				Result = Width + Piece.Tail;
				IsReached = true;
				#if !defined(ShaveFormatRefFacts)
				if(Element && Element->Kind == FormatItemKind::SoftBreak) {
					StopGroup = GroupAt[Cur];
					StopPos = Cur;
				}
				#endif
				continue;
			}
			Width += Piece.Head;
		}
		// 出力の先頭迄の幅
		if(!IsReached) Result = Width;
		#if !defined(ShaveFormatRefFacts)
		if(!Path.empty()) Keep(Result, Reached, StopGroup, StopPos, NoItem);
		#endif
		// 左の文脈の行内の幅の返戻
		return Result;
	}

	/**
	 * 未評価の範囲の右の文脈の先頭行の幅の取得関数（行分割仕様 2.2）
	 * 未評価の範囲では全ての候補が仮の境界として残る為，位置から次の境界迄の幅は評価の順に依らず，各位置を１度だけ求めて控える
	 * 初めて辿る位置の数 K に対し O(K)，控えた位置は O(1)
	 * @param Pos 未評価の範囲の位置
	 * @return 次の境界又は行の境界迄の幅
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	uint32_t LineBreaker::Resolver::GetRightContext(const uint32_t Pos) const {
		// 控えた位置又は境界迄の前方の走査
		std::vector<uint32_t> &Path = ContextPath;
		Path.clear();
		uint32_t Cur = Pos, Width = 0;
		const Trial None;
		while(RightContext[Cur] == NoItem) {
			const FormatItem *const Element = ElementAt(Cur);
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(Cur, None)) {
				// 選ばない形の断片は幅を持たず，其の後の位置と同じ幅を持つ
				Path.push_back(Cur);
				Cur = MatchAt[Cur] + 1;
				continue;
			}
			if(WidthSummary Piece; GetPiece(Cur, None, Piece) && Piece.HasNewline) {
				RightContext[Cur] = Piece.Head;
				break;
			}
			Path.push_back(Cur++);
		}
		Width = RightContext[Cur];
		// 辿った位置の後ろからの控え
		for(size_t Idx = Path.size(); Idx--;) {
			const uint32_t At = Path[Idx];
			const FormatItem *const Element = ElementAt(At);
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(At, None)) {
				for(uint32_t Inner = At; Inner <= MatchAt[At]; ++Inner) RightContext[Inner] = Width;
				continue;
			}
			if(WidthSummary Piece; GetPiece(At, None, Piece)) Width += Piece.Head;
			RightContext[At] = Width;
		}
		// 位置の右の文脈の幅の返戻
		return RightContext[Pos];
	}

	/**
	 * 右の文脈の先頭行の幅の取得関数（行分割仕様 2.2）
	 * 未評価の範囲は後ろから１度求めた幅を読み，終端より右の候補を仮の境界として残す
	 * 走査済の範囲が所属グループの外へ及ぶ決定単位の評価では，越えたグループの終了の幅を控えて再び辿らない
	 * 控えは，走査を止めた未評価の境界又は越えた未評価の条件付断片のグループが確定した時に失効し，未評価の範囲の幅を読んだ控えは走査済の位置の終端が進んだ時にも失効する
	 * 試す形では，止めた境界が試す形で除かれず，条件付断片を含まない控えだけを読む
	 * 試す形で除く境界と可視性の変わる条件付断片より左の終了は控えず，其れより右の終了は試す形でも控える
	 * 有効な控え，残る境界又は未評価の範囲迄に越える，確定したグループの外の位置の数 K に対し O(K)
	 * @param Pos 文脈の始まり
	 * @param Test 試す形
	 * @return 行内の幅
	 * @throws FormatLimitExceeded 控えの記録の数が番号の範囲を超える場合
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	uint32_t LineBreaker::Resolver::GetRightHead(const uint32_t Pos, const Trial &Test) const {
		// 右の境界迄の幅の加算
		uint32_t Width = 0;
		const uint32_t Size = GetSize();
		#if !defined(ShaveFormatRefFacts)
		// 越えたグループの終了の幅と条件付断片の区切の控え（評価中のグループの他に試すグループが在るか）
		const bool IsTrial = MarkCount || Test.Expanded != NoGroup;
		const Trial None;
		std::vector<std::pair<uint32_t, uint32_t>> &Path = CrossedPath;
		Path.clear();
		CrossedCuts.clear();
		uint32_t Reached = NoItem, StopGroup = NoGroup, StopPos = NoItem, Static = NoItem;
		// 越えたグループの終了の控えの照合と記録（試す形でも同じ幅に為る有効な控えが有れば其の幅を返す）
		const auto Reach = [&](const uint32_t End, uint32_t &Result) -> bool {
			// 走査済の位置の終端の進まない有効な控えの読取
			if(const uint32_t Id = KeptRecordAt[End]; Id != NoItem && ContextRecords[Id].IsValid) {
				const ContextRecord &Record = ContextRecords[Id];
				if(
					(Record.Frontier == NoItem || Record.Frontier == Frontier) && (!IsTrial || !Record.HasFragment) &&
					(Record.StopGroup == NoGroup || !IsTrialFlat(Record.StopGroup, Record.StopPos, Test))
				) {
					Result = Width + KeptContext[End];
					Reached = Id;
					// 控えた幅に依る結果の返戻
					return true;
				}
			}
			Path.emplace_back(End, Width);
			// 控えの無い事の返戻
			return false;
		};
		#endif
		uint32_t Result = 0, Cur = Pos;
		for(; Cur < Size; ++Cur) {
			#if !defined(ShaveFormatRefFacts)
			if(Cur >= Frontier) {
				// 未評価の範囲の前計算した幅
				Result = Width + GetRightContext(Cur);
				Static = Frontier;
				break;
			}
			#endif
			const FormatItem *const Element = ElementAt(Cur);
			#if !defined(ShaveFormatRefFacts)
			// 越えた条件付断片の区切の記録（未評価のグループの断片は其の確定で左の控えを失効させる）と，試す形でだけ越える境界と可視性の変わる断片の左と中の終了の破棄
			if(IsRightKept && Element) {
				if(
					const uint32_t Group = GroupAt[Cur];
					(Element->Kind == FormatItemKind::IfBrokenBegin || Element->Kind == FormatItemKind::IfBrokenEnd) &&
					(!IsTrial || IsShown(Cur, Test) == IsShown(Cur, None))
				) CrossedCuts.emplace_back(static_cast<uint32_t>(Path.size()), States[Group] == GroupState::Pending ? Group : NoGroup);
				else if(
					Element->Kind == FormatItemKind::IfBrokenBegin || Element->Kind == FormatItemKind::IfBrokenEnd ||
					Element->Kind == FormatItemKind::SoftBreak && Group != NoGroup && IsTrialFlat(Group, Cur, Test) &&
					States[Group] != GroupState::Flat
				) {
					Path.clear();
					CrossedCuts.clear();
				}
			}
			#endif
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(Cur, Test)) {
				Cur = MatchAt[Cur];
				continue;
			}
			#if !defined(ShaveFormatRefFacts)
			if(IsRightKept && Element && Element->Kind == FormatItemKind::GroupEnd) {
				if(Reach(Cur, Result)) break;
				continue;
			}
			if(Element && Element->Kind == FormatItemKind::GroupBegin && HasSpan[Cur]) {
				const WidthSummary &Span = Spans[Cur];
				Cur = MatchAt[Cur];
				if(Span.HasNewline) {
					// 確定したグループの中の行の境界に依る幅
					Result = Width + Span.Head;
					break;
				}
				Width += Span.Head;
				if(IsRightKept && Reach(Cur, Result)) break;
				continue;
			}
			#endif
			WidthSummary Piece;
			if(!GetPiece(Cur, Test, Piece)) continue;
			if(Piece.HasNewline) {
				// 行の境界に依る幅
				Result = Width + Piece.Head;
				#if !defined(ShaveFormatRefFacts)
				if(Element && Element->Kind == FormatItemKind::SoftBreak) {
					StopGroup = GroupAt[Cur];
					StopPos = Cur;
				}
				#endif
				break;
			}
			Width += Piece.Head;
		}
		// 出力の終端迄の幅
		if(Cur == Size) Result = Width;
		#if !defined(ShaveFormatRefFacts)
		if(!Path.empty()) Keep(Result, Reached, StopGroup, StopPos, Static);
		#endif
		// 右の文脈の先頭行の幅の返戻
		return Result;
	}

	/**
	 * 合法形が上限内に収まるかの判定関数（行分割仕様 2.3）
	 * 最初と最後の候補の間に他の残る境界が無く，左の文脈・候補の区間・右の文脈を繋いだ各行が上限以下なら収まる
	 * 行幅０では条件の無い必須境界を挟まない事だけを確かめる
	 * 候補の区間と両端の文脈の確定したグループの外の位置の数 K に対し O(K)
	 * @param First 最初の候補の位置
	 * @param Last 最後の候補の位置
	 * @param Test 試す形
	 * @return 収まるなら true
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	bool LineBreaker::Resolver::Fits(const uint32_t First, const uint32_t Last, const Trial &Test) {
		// 幅０の合法な平坦形の返戻
		if(!MaxChars) return ZeroSegments[First] == ZeroSegments[Last];
		const WidthSummary Middle = WalkForward(First, Last + 1, Test);
		if(Middle.HasBreak) {
			#if defined(ShaveFormatLineBreakerTestHooks)
			if(Trials) Trials->emplace_back(NoItem, false);
			#endif
			// 候補が複数の測定区間へ分かれる事の返戻
			return false;
		}
		const WidthSummary Whole = Join(Join(Line(GetLeftTail(First, Test)), Middle), Line(GetRightHead(Last + 1, Test)));
		#if defined(ShaveFormatLineBreakerTestHooks)
		if(Trials) Trials->emplace_back(Whole.Max, Whole.Max <= MaxChars);
		#endif
		// 接続した各行が上限内である事の返戻
		return Whole.Max <= MaxChars;
	}

	/**
	 * グループの選択可能な境界の位置の取得関数
	 * @param Group グループ
	 * @return 昇順の位置
	 */
	std::span<const uint32_t> LineBreaker::Resolver::GetCandidatesOf(const uint32_t Group) const {
		// 共有の列の範囲の返戻
		return std::span<const uint32_t>(Candidates).subspan(
			CandidateStarts[Group],
			CandidateStarts[Group + 1] - CandidateStarts[Group]
		);
	}

	/**
	 * 決定単位の所属グループの取得関数
	 * @param Owner 決定単位の代表
	 * @return 後行順の所属グループ
	 */
	std::span<const uint32_t> LineBreaker::Resolver::GetMembersOf(const uint32_t Owner) const {
		// 共有の列の範囲の返戻
		return std::span<const uint32_t>(Members).subspan(MemberStarts[Owner], MemberStarts[Owner + 1] - MemberStarts[Owner]);
	}

	/**
	 * 平坦と試すグループの登録関数
	 * @param Group グループ
	 * @param Limit 平坦と試す境界の位置の上限（無は全て）
	 */
	void LineBreaker::Resolver::Mark(const uint32_t Group, const uint32_t Limit) {
		// 試す形への登録
		if(Group == NoGroup) return;
		MarkCount += !TrialFlat[Group];
		TrialFlat[Group] = 1;
		TrialLimit[Group] = Limit;
		// 終了
		return;
	}

	/**
	 * 平坦と試すグループの解除関数
	 * @param Marked 登録したグループ
	 */
	void LineBreaker::Resolver::Unmark(const std::span<const uint32_t> Marked) {
		// 試す形からの解除
		for(const uint32_t Group : Marked) if(Group != NoGroup) {
			MarkCount -= TrialFlat[Group];
			TrialFlat[Group] = 0;
			TrialLimit[Group] = NoItem;
		}
		// 終了
		return;
	}

	/**
	 * グループの全候補を除けるかの判定関数（行分割仕様 2.3）
	 * @param Group 評価するグループ
	 * @param Test 試す形（評価するグループを平坦と試す）
	 * @return 全候補を除けるなら true
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	bool LineBreaker::Resolver::FitsGroup(const uint32_t Group, const Trial &Test) {
		const std::span<const uint32_t> Positions = GetCandidatesOf(Group);
		// 候補の無いグループの返戻
		if(Positions.empty()) return true;
		// 最初と最後の候補を同じ測定区間で測った結果の返戻
		return Fits(Positions.front(), Positions.back(), Test);
	}

	/**
	 * グループの状態の確定関数
	 * 未評価から確定した時，此のグループを待つ決定単位の依存の数を減らし，閉じて依存の無く為った単位を桶へ入れ，代表以外の所属グループは出現の要約を記録する
	 * 此のグループを待つ依存の数 D，失効させる控えの記録と辺の数 R と出現の中の確定したグループの外の位置の数 K に対し O(D L + R + K)（L は桶の要約の段数）
	 * @param Group グループ
	 * @param IsFlat 平坦か
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Decide(const uint32_t Group, const bool IsFlat) {
		// 状態の書込
		const bool WasPending = States[Group] == GroupState::Pending;
		States[Group] = IsFlat ? GroupState::Flat : GroupState::Broken;
		// 確定済だったグループの終了
		if(!WasPending) return;
		// 此のグループを待つ決定単位の依存の数の減算と，閉じて依存の無く為った単位の桶への追加
		for(uint32_t Idx = DependentStarts[Group]; Idx < DependentStarts[Group + 1]; ++Idx) {
			if(const uint32_t Owner = Dependents[Idx]; !--Dependencies[Owner] && !RemainingMembers[Owner]) Enqueue(Owner);
		}
		#if !defined(ShaveFormatRefFacts)
		// 未評価の境界又は条件付断片として此のグループを読んだ左右の文脈の控えの失効
		if(MaxChars) Expire(Group);
		// 同じ決定単位の外側のグループの測定で中を辿り直さない為，試す形の無い間は代表以外の所属グループの確定した出現の要約を直ぐに記録する
		if(MaxChars && !MarkCount && Groups[Group].Owner != Group) RecordSpans(Group);
		#endif
		// 終了
		return;
	}

	/**
	 * 中の全てのグループが確定した出現の要約の記録関数
	 * 未評価のグループの要素を含む出現は記録せず，決定単位の評価の後に記録する
	 * 出現の中の確定したグループの外の位置の数 K に対し O(K)
	 * @param Group 確定したグループ
	 */
	void LineBreaker::Resolver::RecordSpans(const uint32_t Group) {
		const Trial None;
		for(uint32_t Idx = OccurrenceStarts[Group]; Idx < OccurrenceStarts[Group + 1]; ++Idx) {
			const uint32_t Begin = Occurrences[Idx], End = MatchAt[Begin] + 1;
			if(HasSpan[Begin]) continue;
			// 出現の要素の合成（未評価のグループの要素で止める）
			WidthSummary Result;
			uint32_t Pos = Begin;
			for(; Pos < End; ++Pos) {
				if(const uint32_t Owner = GroupAt[Pos]; Owner != NoGroup && States[Owner] == GroupState::Pending) break;
				const FormatItem *const Element = ElementAt(Pos);
				if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(Pos, None)) {
					Pos = MatchAt[Pos];
					continue;
				}
				if(Element && Element->Kind == FormatItemKind::GroupBegin && Pos != Begin && HasSpan[Pos] && MatchAt[Pos] < End) {
					Result = Join(Result, Spans[Pos]);
					Pos = MatchAt[Pos];
					continue;
				}
				if(WidthSummary Piece; GetPiece(Pos, None, Piece)) Result = Join(Result, Piece);
			}
			if(Pos < End) continue;
			Spans[Begin] = Result;
			HasSpan[Begin] = 1;
		}
		// 終了
		return;
	}

	/**
	 * 候補の無い合法形も含めて収まるかの判定関数
	 * @param Range 最初と最後の候補の位置（候補が無ければ NoItem の組）
	 * @param Test 試す形
	 * @return 収まるなら true（候補が無ければ測らず true）
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	bool LineBreaker::Resolver::FitsRange(const std::pair<uint32_t, uint32_t> Range, const Trial &Test) {
		// 候補の無い合法形の返戻
		if(Range.first == NoItem) return true;
		// 候補の区間の判定結果の返戻
		return Fits(Range.first, Range.second, Test);
	}

	/**
	 * テキストの全行で測った区間の平坦な要約の取得関数（行分割仕様 3.3，内部を折れない内容の判定）
	 * 逐語の途中の行も含めて各要素のテキストの全行を合成し，残る境界が在れば其処で止める
	 * 確定した出現は，境界を持てば其処で止め，持たなければ中を１度だけ合成して控え，中の確定した出現も同時に控える
	 * 区間と控えの無い確定した出現の中の，控えた出現の外の位置の数 K に対し O(K)
	 * @param Begin 区間の始まり
	 * @param End 区間の終わり（含まない）
	 * @param Result 要約の格納先（残る境界が在れば不定）
	 * @return 区間に残る境界が無ければ true
	 * @throws std::bad_alloc 控えのメモリーを確保出来ない場合
	 * @throws std::length_error 控えの要素数が上限を超える場合
	 */
	bool LineBreaker::Resolver::GetTextForm(const uint32_t Begin, const uint32_t End, WidthSummary &Result) {
		// 区間と，中を合成する確定した出現の積上げ
		const Trial None;
		std::vector<std::pair<uint32_t, WidthSummary>> &Stack = TextStack;
		Stack.assign(1, { NoItem, WidthSummary() });
		for(uint32_t Pos = Begin;; ++Pos) {
			if(const uint32_t Open = Stack.back().first; Open == NoItem ? Pos >= End : Pos == MatchAt[Open]) {
				if(Open == NoItem) {
					Result = Stack.back().second;
					// 境界の無い区間の要約の返戻
					return true;
				}
				// 閉じた出現の控えと外側への合成
				const WidthSummary Form = Stack.back().second;
				Stack.pop_back();
				TextFormAt[Open] = static_cast<uint32_t>(TextForms.size());
				TextForms.push_back(Form);
				Stack.back().second = Join(Stack.back().second, Form);
				continue;
			}
			const FormatItem *const Element = ElementAt(Pos);
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin && !IsShown(Pos, None)) {
				Pos = MatchAt[Pos];
				continue;
			}
			#if !defined(ShaveFormatRefFacts)
			if(Element && Element->Kind == FormatItemKind::GroupBegin && HasSpan[Pos] && MatchAt[Pos] < End) {
				// 境界を持つ確定した出現の返戻
				if(Spans[Pos].HasBreak) return false;
				if(TextFormAt.empty()) TextFormAt.assign(GetSize(), NoItem);
				if(TextFormAt[Pos] == NoItem) Stack.emplace_back(Pos, WidthSummary());
				else {
					Stack.back().second = Join(Stack.back().second, TextForms[TextFormAt[Pos]]);
					Pos = MatchAt[Pos];
				}
				continue;
			}
			#endif
			WidthSummary Piece;
			if(!GetPiece(Pos, None, Piece)) continue;
			// 残る境界の返戻
			if(Piece.HasBreak) return false;
			const TextMetrics::LineSummary &Text = GetLexeme(Order.empty() ? Pos : Order[Pos].Element);
			Stack.back().second = Join(Stack.back().second, { Text.Head, Text.Tail, Text.Max, Text.HasNewline, false });
		}
	}

	namespace {
		/**
		 * 候補の区間の拡張関数
		 * @param Positions 昇順の候補の位置
		 * @param Range 最初と最後の候補の位置（候補が無ければ NoItem の組）
		 * @param Limit 含める位置の上限（含まない）
		 */
		void Extend(const std::span<const uint32_t> Positions, std::pair<uint32_t, uint32_t> &Range, const uint32_t Limit = NoItem) {
			// 上限より前の最初と最後の候補の合成
			if(Positions.empty() || Positions.front() >= Limit) return;
			uint32_t Last = Positions.back();
			for(size_t Idx = Positions.size(); Last >= Limit;) Last = Positions[--Idx];
			Range.first = Range.first == NoItem ? Positions.front() : std::min(Range.first, Positions.front());
			Range.second = Range.second == NoItem ? Last : std::max(Range.second, Last);
			// 終了
			return;
		}
	} // namespace

	/**
	 * 継続括弧を省ける全測定区間の判定関数
	 * 内側の確定した境界を保ち，ラッパーと括弧外の候補を同じ平坦形で測る
	 * ラッパーの範囲の確定したグループの外の位置の数 K に対し O(K)
	 * @param Group ラッパーを選ぶグループ
	 * @param Prefix ラッパーの外側の接頭部のグループ
	 * @param Content ラッパーと同時に平坦形を試す括弧外のグループ
	 * @param Expanded 展開形の条件付断片を読むグループ
	 * @param IsContainer 入口・要素区切・出口を同じ測定区間へ保つか
	 * @return 全ての測定区間がラッパーを省く形で収まれば true
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	bool LineBreaker::Resolver::FitsContinuation(
		const uint32_t Group,
		const uint32_t Prefix,
		const std::vector<uint32_t> &Content,
		const uint32_t Expanded,
		const bool IsContainer
	) {
		// ラッパー自身と括弧外のメンバーの候補の区間
		std::vector<uint32_t> Marked(Content);
		Marked.push_back(Prefix);
		for(const uint32_t Member : Marked) Mark(Member);
		const Trial Test { Group, Expanded };
		std::pair<uint32_t, uint32_t> Range { NoItem, NoItem };
		Extend(GetCandidatesOf(Group), Range);
		for(const uint32_t Member : Content) Extend(GetCandidatesOf(Member), Range);
		bool IsFlat = true;
		if(Range.first == NoItem || IsContainer) IsFlat = FitsRange(Range, Test);
		else if(MaxChars) {
			// 試す形で変えない境界で分けた測定区間毎の判定
			std::pair<uint32_t, uint32_t> Run { NoItem, NoItem };
			bool IsInTrialFragment = false;
			for(uint32_t Pos = Range.first; Pos <= Range.second && IsFlat; ++Pos) {
				const FormatItem *const Element = ElementAt(Pos);
				bool IsBoundary = false;
				if(!Element) IsBoundary = true;
				else switch(Element->Kind) {
				case FormatItemKind::IfBrokenBegin:
					if(!IsShown(Pos, Test)) Pos = MatchAt[Pos];
					else IsInTrialFragment = GroupAt[Pos] == Group || GroupAt[Pos] == Expanded || TrialFlat[GroupAt[Pos]];
					break;
				case FormatItemKind::IfBrokenEnd:
					IsInTrialFragment = false;
					break;
					#if !defined(ShaveFormatRefFacts)
				case FormatItemKind::GroupBegin:
					if(HasSpan[Pos]) {
						IsBoundary = Spans[Pos].HasBreak;
						Pos = MatchAt[Pos];
					}
					break;
					#endif
				case FormatItemKind::SoftBreak:
					if(const uint32_t Owner = GroupAt[Pos]; Owner == Group || Owner != NoGroup && TrialFlat[Owner]) {
						if(Owner != Prefix) {
							if(Run.first == NoItem) Run.first = Pos;
							Run.second = Pos;
						}
					} else IsBoundary = Owner != NoGroup && States[Owner] != GroupState::Flat;
					break;
				case FormatItemKind::HardBreak:
				case FormatItemKind::BlankLine:
				case FormatItemKind::OwnedRegion:
					IsBoundary = !IsInTrialFragment;
					break;
				case FormatItemKind::Verbatim:
					IsBoundary = !IsInTrialFragment && Element->Traits & HasCodeNewlineTrait;
					break;
				default:
					break;
				}
				if(IsBoundary && Run.first != NoItem) {
					IsFlat = Fits(Run.first, Run.second, Test);
					Run = { NoItem, NoItem };
				}
			}
			if(IsFlat && Run.first != NoItem) IsFlat = Fits(Run.first, Run.second, Test);
		}
		Unmark(Marked);
		// 継続括弧を省く合法形の判定の返戻
		return IsFlat;
	}

	/**
	 * 制御本体と見出の決定単位の評価関数（行分割仕様 3.2）
	 * 同行形・見出の後のラッパー形・見出を折った同行形を此の順で試し，成立した最優先の形で本体と見出を確定する
	 * 本体・見出・連鎖の外側の候補の区間の位置の数 K に対し O(K)
	 * @param Body 本体のグループ
	 * @param Unit 決定単位の所属グループ（後行順）
	 * @param IsBodyForced 先行するグループの展開が本体のラッパーを必要とするか
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::EvaluateBrace(const uint32_t Body, const std::span<const uint32_t> Unit, const bool IsBodyForced) {
		// 見出と連鎖の外側のグループの収集
		std::vector<uint32_t> Headers, Prefix;
		for(const uint32_t Member : Unit) if(Member != Body) Headers.push_back(Member);
		// 最内の本体だけが，直接の親を辿って連鎖の見出を参照する
		if(MaxChars && !Groups[Body].IsChainBody) {
			for(uint32_t Outer = Groups[Body].Prefix; Outer != NoGroup; Outer = Groups[Outer].Prefix) {
				const GroupInfo &Info = Groups[Outer];
				if(
					!Info.IsChainBody || Info.Owner != Outer || States[Outer] != GroupState::Pending ||
					Info.ExpansionDependency != NoGroup && States[Info.ExpansionDependency] == GroupState::Broken
				) break;
				for(const uint32_t Member : GetMembersOf(Outer)) Prefix.push_back(Member);
			}
		}
		std::pair<uint32_t, uint32_t> HeaderRange { NoItem, NoItem }, BodyRange { NoItem, NoItem };
		for(const uint32_t Header : Headers) {
			Extend(GetCandidatesOf(Header), HeaderRange);
			Mark(Header);
		}
		Extend(GetCandidatesOf(Body), BodyRange);
		// 連鎖全体の見出が収まる時だけ，外側の未確定の境界を測定上で除く
		bool HasChainPrefix = false;
		if(!Prefix.empty() && BodyRange.first != NoItem) {
			std::pair<uint32_t, uint32_t> PrefixRange = HeaderRange;
			for(const uint32_t Outer : Prefix) {
				Extend(GetCandidatesOf(Outer), PrefixRange, BodyRange.first);
				Mark(Outer, BodyRange.first);
			}
			HasChainPrefix = FitsRange(PrefixRange, { NoGroup, Body });
			if(HasChainPrefix) HeaderRange = PrefixRange;
			else Unmark(Prefix);
		}
		bool IsFlat = false;
		if(!IsBodyForced) {
			std::pair<uint32_t, uint32_t> Whole = HeaderRange;
			Extend(GetCandidatesOf(Body), Whole);
			IsFlat = FitsRange(Whole, { Body, NoGroup });
		}
		bool IsHeaderFlat = IsFlat;
		if(!IsFlat) {
			// 波括弧を含む見出の測定と本体を次行へ送る形の優先
			IsHeaderFlat = HasChainPrefix || FitsRange(HeaderRange, { NoGroup, Body });
			if(!IsHeaderFlat && !IsBodyForced) {
				// 見出の残存境界に続く本体の同行形を測る
				Unmark(Headers);
				Unmark(Prefix);
				IsFlat = FitsRange(BodyRange, { Body, NoGroup });
			}
		}
		Unmark(Headers);
		Unmark(Prefix);
		Decide(Body, IsFlat);
		// 結合形を棄却した見出の後行順の１度の確定
		for(const uint32_t Header : Headers) Decide(Header, IsHeaderFlat || FitsGroup(Header, { Header, NoGroup }));
		// 終了
		return;
	}

	/**
	 * 継続括弧の決定単位の評価関数（行分割仕様 3.3）
	 * 括弧の内側のコンテナーと型注釈を先に確定し，括弧外の候補とラッパーを同じ平坦形で測って継続括弧の採否を決める
	 * 内部を折れない内容の判定は，確定した出現をテキストの全行で測った控えで読み飛ばす
	 * 所属グループ毎の測定で辿る候補の区間と文脈の位置と，内部を折れない内容の判定で辿る位置の内，確定した出現の要約と控えで読み飛ばさない位置の数の和 K に対し O(K)
	 * @param Group ラッパーのグループ
	 * @param Unit 決定単位の所属グループ（後行順）
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::EvaluateContinuation(const uint32_t Group, const std::span<const uint32_t> Unit) {
		// 括弧外の候補と途中のコンテナーの分類
		const GroupInfo &Info = Groups[Group];
		const uint32_t Annotation = Info.Annotation;
		const auto IsBeforeAnnotation = [&](const uint32_t Member) -> bool {
			// 型注釈より前のグループかの返戻
			return Annotation != NoGroup && Groups[Member].Rank < Groups[Annotation].Rank;
		};
		std::vector<uint32_t> Content, AnnotationContent, Enclosed, InnerFlattened;
		for(const uint32_t Member : Unit) {
			if(Member == Group || Member == Annotation) continue;
			if(!Groups[Member].IsContinuationContent || Groups[Member].IsContinuationMember) {
				Enclosed.push_back(Member);
				if(Groups[Member].IsContinuationMember && (Annotation == NoGroup || Groups[Annotation].Rank < Groups[Member].Rank)) {
					InnerFlattened.push_back(Member);
				}
			} else if(IsBeforeAnnotation(Member)) AnnotationContent.push_back(Member);
			else Content.push_back(Member);
		}
		bool HasMemberBreak = false, HasAnnotationMemberBreak = false;
		if(!Enclosed.empty()) {
			// 全コンテナーの候補が同じ測定区間で平坦に為る場合の共有した成立の判定
			bool IsEnclosedFlat = false;
			if(!Info.IsContinuationList && !Info.IsContinuationType && Annotation == NoGroup) {
				std::pair<uint32_t, uint32_t> Range { NoItem, NoItem };
				Extend(GetCandidatesOf(Group), Range);
				std::vector<uint32_t> Marked(Enclosed);
				Marked.push_back(Group);
				Marked.push_back(Info.Prefix);
				for(const uint32_t Member : Marked) {
					Mark(Member);
					if(Member != NoGroup) Extend(GetCandidatesOf(Member), Range);
				}
				IsEnclosedFlat = FitsRange(Range, { Group, NoGroup });
				Unmark(Marked);
			}
			// 外側の未確定の演算・要素区切は残し，接頭部を含む継続括弧無の形の成立を先に確かめる
			const bool IsInnerUnwrapped = IsEnclosedFlat ||
			!Info.IsContinuationList && !Info.IsContinuationType && FitsContinuation(Group, Info.Prefix, InnerFlattened, NoGroup, false);
			const std::vector<uint32_t> Unwrapped { IsInnerUnwrapped ? Group : NoGroup, IsInnerUnwrapped ? Info.Prefix : NoGroup };
			for(const uint32_t Member : Enclosed) {
				// 演算・要素区切の仮の境界と継続記号を反映した，コンテナーの１度の確定
				const bool IsTypeContent = Info.IsContinuationType || IsBeforeAnnotation(Member);
				if(!IsTypeContent) for(const uint32_t Outer : Unwrapped) Mark(Outer);
				// 同時に平坦形を測ったメンバーは，同じ測定区間の成立を再利用する
				const bool IsFlat = IsEnclosedFlat || FitsGroup(Member, { Member, IsTypeContent || IsInnerUnwrapped ? NoGroup : Group });
				if(!IsTypeContent) Unmark(Unwrapped);
				Decide(Member, IsFlat);
				if(Groups[Member].IsContinuationMember && !IsFlat) {
					if(IsBeforeAnnotation(Member)) HasAnnotationMemberBreak = true;
					else HasMemberBreak = true;
				}
			}
		}
		if(Annotation != NoGroup) {
			// 後続の開括弧を含めた型注釈のラッパーの確定
			const bool IsAnnotationFlat =
			!HasAnnotationMemberBreak && FitsContinuation(Annotation, Groups[Annotation].Prefix, AnnotationContent, Group, false);
			Decide(Annotation, IsAnnotationFlat);
			for(const uint32_t Member : AnnotationContent) Decide(Member, IsAnnotationFlat || FitsGroup(Member, { Member, Group }));
		}
		// 確定済の境界を用いた継続括弧の選択
		bool IsFlat = !HasMemberBreak && FitsContinuation(Group, Info.Prefix, Content, NoGroup, Info.IsContinuationList);
		// 内部を折れず，独立した行でも幅を超える内容には継続括弧を採用しない
		if(
			const std::span<const uint32_t> Positions = GetCandidatesOf(Group);
			!IsFlat && MaxChars && Content.empty() && Positions.size() == 2
		) {
			WidthSummary Inner;
			if(GetTextForm(Positions.front() + 1, Positions.back(), Inner) && Inner.Max > MaxChars) IsFlat = true;
		}
		Decide(Group, IsFlat);
		// 内容の各グループの後行順での１度の確定
		for(const uint32_t Member : Content) Decide(Member, IsFlat || FitsGroup(Member, { Member, NoGroup }));
		// 終了
		return;
	}

	/**
	 * 決定単位の評価関数（行分割仕様 2.4）
	 * 生成形式の合法形を優先順位の順に測り，成立した最優先の形で単位のグループを同時に確定する
	 * 所属グループの候補の区間と文脈の位置の数 K に対し O(K)
	 * @param Owner 決定単位の代表
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::EvaluateUnit(const uint32_t Owner) {
		// 子の見出の展開と先行グループの展開に依る本体の必須展開
		const std::span<const uint32_t> Unit = GetMembersOf(Owner);
		const GroupInfo &Info = Groups[Owner];
		// 複数のグループを持つか後続のグループの確定を待った単位だけが，同じ走査済の範囲を測る後の評価の為に右の文脈を控える
		IsRightKept = Unit.size() > 1 || Info.LastEnd + 1 != Frontier;
		bool HasBrokenChildHeader = false;
		for(const uint32_t Member : Unit) for(uint32_t Idx = ChildStarts[Member]; Idx < ChildStarts[Member + 1]; ++Idx) {
			HasBrokenChildHeader = HasBrokenChildHeader || HasBrokenHeader[Children[Idx]];
		}
		const bool IsBrace = IsForm(Info.Form, FormOperation::BraceBody);
		const bool IsBodyForced = Info.IsChainBody && HasBrokenChildHeader ||
		Info.ExpansionDependency != NoGroup && States[Info.ExpansionDependency] == GroupState::Broken;
		if(IsBrace && Unit.size() > 1) EvaluateBrace(Owner, Unit, IsBodyForced);
		else if(IsForm(Info.Form, FormOperation::Continuation)) EvaluateContinuation(Owner, Unit);
		else if(Unit.size() > 1) {
			// 相互依存するラッパーの全平坦形の先行した測定と，棄却時だけのラッパーの採用
			std::pair<uint32_t, uint32_t> Range { NoItem, NoItem };
			for(const uint32_t Member : Unit) {
				Extend(GetCandidatesOf(Member), Range);
				Mark(Member);
			}
			const bool IsFlat = FitsRange(Range, { Owner, NoGroup });
			Unmark(Unit);
			Decide(Owner, IsFlat);
			for(const uint32_t Member : Unit) if(Member != Owner) Decide(Member, IsFlat || FitsGroup(Member, { Member, NoGroup }));
		} else Decide(Owner, !IsBodyForced && FitsGroup(Owner, { Owner, NoGroup }));
		// 見出の展開の伝播
		bool HasOwnBrokenHeader = false;
		if(IsBrace) for(const uint32_t Member : Unit) {
			HasOwnBrokenHeader = HasOwnBrokenHeader || Member != Owner && States[Member] == GroupState::Broken;
		}
		const bool HasHeader = HasOwnBrokenHeader || (!IsBrace || Info.IsChainBody) && HasBrokenChildHeader;
		for(const uint32_t Member : Unit) HasBrokenHeader[Member] = HasHeader;
		#if !defined(ShaveFormatRefFacts)
		// 確定した出現の要約を内側から１度求め，後の測定で中を辿らない
		if(MaxChars) {
			for(const uint32_t Member : Unit) for(uint32_t Idx = OccurrenceStarts[Member]; Idx < OccurrenceStarts[Member + 1]; ++Idx) {
				const uint32_t Begin = Occurrences[Idx];
				// 確定時に記録済の出現の継続
				if(HasSpan[Begin]) continue;
				Spans[Begin] = WalkForward(Begin, MatchAt[Begin] + 1, Trial());
				HasSpan[Begin] = 1;
			}
		}
		#endif
		// 終了
		return;
	}

	/**
	 * 評価出来る決定単位の桶への追加関数
	 * 単位の最小の後行順の番号の桶のビットを立て，空だった語は上段の要約のビットも立てる（各桶は高々１つの単位を持つ）
	 * 桶の要約の段数 L に対し O(L)（L は 64 を底とするグループ数の対数で，32 ビットの番号では６以下）
	 * @param Owner 所属グループが全て閉じ，未確定の依存の無い決定単位の代表
	 */
	void LineBreaker::Resolver::Enqueue(const uint32_t Owner) {
		// 桶と，空だった語の上段の要約のビットの設定
		uint32_t Bit = Groups[Members[MemberStarts[Owner]]].Rank;
		for(size_t Level = 0; Level + 1 < ReadyLevels.size(); ++Level, Bit >>= 6) {
			uint64_t &Word = ReadyBits[ReadyLevels[Level] + (Bit >> 6)];
			const bool IsMarked = static_cast<bool>(Word);
			Word |= 1ULL << (Bit & 63);
			if(IsMarked) break;
		}
		// 終了
		return;
	}

	/**
	 * 最小の後行順の番号の評価出来る決定単位の取出関数
	 * 最上段の要約から空でない最小の語を辿って桶を選び，桶のビットを外し，空に為った語は上段の要約のビットも外す
	 * 桶の要約の段数 L に対し O(L)
	 * @return 評価出来る決定単位の代表（無ければ NoGroup）
	 */
	uint32_t LineBreaker::Resolver::Dequeue() {
		const size_t Levels = ReadyLevels.size() - 1;
		// 評価出来る単位が無い事の返戻
		if(!ReadyBits[ReadyLevels[Levels - 1]]) return NoGroup;
		// 最上段から辿った空でない最小の桶
		uint32_t Bit = 0;
		for(size_t Level = Levels; Level--;) {
			Bit = Bit << 6 | static_cast<uint32_t>(std::countr_zero(ReadyBits[ReadyLevels[Level] + Bit]));
		}
		// 取り出した桶と，空に為った語の上段の要約のビットの解除
		for(uint32_t Level = 0, Idx = Bit; Level < Levels; ++Level, Idx >>= 6) {
			uint64_t &Word = ReadyBits[ReadyLevels[Level] + (Idx >> 6)];
			Word &= ~(1ULL << (Idx & 63));
			if(Word) break;
		}
		// 桶の決定単位の代表の返戻
		return Groups[RankGroups[Bit]].Owner;
	}

	/**
	 * 確定を待つ決定単位の評価関数
	 * 評価出来る単位を最小の後行順から１つずつ評価し，評価で依存の無く為った単位も同じ桶から取り出して，桶が空に為る迄繰り返す
	 * 評価する単位の数 U と桶の要約の段数 L に対し O(U L) と各評価の費用
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Drain() {
		// 評価出来る単位の最小の後行順からの評価
		for(uint32_t Owner = Dequeue(); Owner != NoGroup; Owner = Dequeue()) {
			--WaitingCount;
			EvaluateUnit(Owner);
		}
		// 終了
		return;
	}

	/**
	 * 出力順の１度の走査に依る選択の確定関数（行分割仕様 2.1）
	 * 後行順にグループの最後の出現が閉じた時，其の決定単位の全てのグループが閉じ，未確定の依存が無ければ単位を評価する
	 * 出力順の位置の数 N，決定単位の数 U と桶の要約の段数 L に対し O(N + U L) と各評価の費用
	 * @throws FormatLimitExceeded 確定出来ない決定単位が残る場合（中間表現の不具合）
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 * @throws std::bad_alloc 作業列のメモリーを確保出来ない場合
	 * @throws std::length_error 作業列の要素数が上限を超える場合
	 */
	void LineBreaker::Resolver::Sweep() {
		// グループの最後の出現の終了での評価
		const uint32_t Size = GetSize();
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			if(!(Pos & 0XFFF)) ParserAllocator::CheckInterruption();
			Frontier = Pos + 1;
			const FormatItem *const Element = ElementAt(Pos);
			if(!Element || Element->Kind != FormatItemKind::GroupEnd || Groups[GroupAt[Pos]].LastEnd != Pos) continue;
			const uint32_t Owner = Groups[GroupAt[Pos]].Owner;
			if(--RemainingMembers[Owner]) continue;
			++WaitingCount;
			if(!Dependencies[Owner]) Enqueue(Owner);
			Drain();
		}
		// 未解決の依存の不変条件違反に依る終了
		if(WaitingCount) {
			throw FormatLimitExceeded("the format IR has unresolved decision dependencies", FailureReason::FormatterDefect);
		}
		// 終了
		return;
	}

	/**
	 * 採否の要素への書込関数（整形仕様 7.1）
	 * 選ばなかった形の断片と行端の区切空白を出さない要素とし，展開したグループと改行に為る境界を記録する
	 * 空行の規則が参照する宣言の複数行を，同じ出力順で数えた行から求める
	 * 幅で分けた統合宣言の各宣言の最初の宣言子の番号は，ノード番号で引く表へ連ねる
	 * 出力順の位置の数 N と，空行の規則と分けた統合宣言が参照する最大のノード番号 V に対し O(N + V)
	 * @return 全ての選択を解決した中間表現
	 * @throws std::bad_alloc 採否・複数行・宣言の区分の表のメモリーを確保出来ない場合
	 * @throws std::length_error 表の要素数が上限を超える場合
	 */
	BrokenIR LineBreaker::Resolver::WriteBack() {
		// 選ばなかった形の断片と，展開したグループ・改行に為る境界の記録
		const uint32_t Size = GetSize();
		std::vector<uint8_t> Resolution(Size, 0);
		const Trial None;
		for(uint32_t Pos = 0; Pos < Size; ++Pos) {
			const FormatItem *const Element = ElementAt(Pos);
			if(!Element) continue;
			switch(Element->Kind) {
			case FormatItemKind::IfBrokenBegin:
				if(!IsShown(Pos, None)) {
					const uint32_t End = MatchAt[Pos];
					for(; Pos <= End; ++Pos) Resolution[Pos] |= IsHiddenResolution;
					--Pos;
				}
				break;
			case FormatItemKind::GroupBegin:
			case FormatItemKind::GroupEnd:
				if(States[GroupAt[Pos]] == GroupState::Broken) Resolution[Pos] |= IsBrokenResolution;
				break;
			case FormatItemKind::SoftBreak:
				if(GroupAt[Pos] != NoGroup && States[GroupAt[Pos]] == GroupState::Broken) Resolution[Pos] |= IsBrokenResolution;
				break;
			default:
				break;
			}
		}
		// 行の端に接するかの更新（Forward は前から辿る時，偽は後ろから辿る時）
		const auto UpdateEdge = [&](const uint32_t Pos, const bool IsForward, bool &IsAtEdge) -> void {
			// 位置の要素に依る行の端の状態の更新
			const FormatItem *const Element = ElementAt(Pos);
			if(!Element) IsAtEdge = true;
			else switch(Element->Kind) {
			case FormatItemKind::HardBreak:
			case FormatItemKind::BlankLine:
			case FormatItemKind::OwnedRegion:
				IsAtEdge = true;
				break;
			case FormatItemKind::SoftBreak:
				if(Resolution[Pos] & IsBrokenResolution) IsAtEdge = true;
				else if(Element->Traits & HasHeadContentTrait) IsAtEdge = false;
				break;
			case FormatItemKind::Verbatim:
				if(Element->Traits & HasNewlineTrait) IsAtEdge = !(Element->Traits & (IsForward ? HasTailContentTrait : HasHeadContentTrait));
				else if(Element->Traits & HasHeadContentTrait) IsAtEdge = false;
				break;
			case FormatItemKind::Token:
			case FormatItemKind::Space:
				if(Element->Traits & HasHeadContentTrait) IsAtEdge = false;
				break;
			default:
				break;
			}
			// 終了
			return;
		};
		// 条件付の区切空白の行の端の判定（前後の何方かが行の端なら出さない）
		std::vector<uint8_t> IsLeftEdge(Size, 0);
		bool IsAtEdge = true;
		for(uint32_t Pos = 0, Cond = 0; Pos < Size; ++Pos) {
			if(Resolution[Pos] & IsHiddenResolution) continue;
			const FormatItem *const Element = ElementAt(Pos);
			if(Element && Element->Kind == FormatItemKind::IfBrokenBegin) ++Cond;
			else if(Element && Element->Kind == FormatItemKind::IfBrokenEnd) --Cond;
			else if(Cond && Element && Element->Kind == FormatItemKind::Space) IsLeftEdge[Pos] = IsAtEdge;
			UpdateEdge(Pos, true, IsAtEdge);
		}
		IsAtEdge = true;
		for(uint32_t Pos = Size, Cond = 0; Pos--;) {
			if(Resolution[Pos] & IsHiddenResolution) continue;
			const FormatItem *const Element = ElementAt(Pos);
			if(Element && Element->Kind == FormatItemKind::IfBrokenEnd) ++Cond;
			else if(Element && Element->Kind == FormatItemKind::IfBrokenBegin) --Cond;
			else if(Cond && Element && Element->Kind == FormatItemKind::Space && (IsLeftEdge[Pos] || IsAtEdge || !Element->Text.Size)) {
				Resolution[Pos] |= IsHiddenResolution;
			}
			UpdateEdge(Pos, false, IsAtEdge);
		}
		std::vector<uint8_t>().swap(IsLeftEdge);
		// 空行の規則が参照する宣言
		BrokenIR Result;
		std::vector<uint8_t> BlankRefs;
		for(uint32_t Pos = 0; Pos < IR.GetSize(); ++Pos) {
			const FormatItem &Element = IR.At(Pos);
			if(Element.Kind != FormatItemKind::BlankLine) continue;
			for(const NodeId Node : { IR.GetDetailOf(Element).Before, IR.GetDetailOf(Element).After }) {
				if(Node == NoNode) continue;
				if(Node >= BlankRefs.size()) BlankRefs.resize(static_cast<size_t>(Node) + 1, 0);
				BlankRefs[Node] = 1;
			}
		}
		Result.Multiline.assign(BlankRefs.size(), 0);
		// 参照する宣言の出力の行数の計数
		if(!BlankRefs.empty()) {
			std::vector<std::pair<NodeId, size_t>> OpenDecls;
			size_t Line = 0, LastContentLine = 0;
			const auto IsRef = [&BlankRefs](const NodeId Node) -> bool {
				// 空行の規則が参照するノードかの返戻
				return Node < BlankRefs.size() && BlankRefs[Node];
			};
			for(uint32_t Pos = 0; Pos < Size; ++Pos) {
				if(Resolution[Pos] & IsHiddenResolution) continue;
				const FormatItem *const Element = ElementAt(Pos);
				const bool IsRepeated = !Order.empty() && Order[Pos].IsRepeated;
				if(!Element) {
					++Line;
					continue;
				}
				switch(Element->Kind) {
				case FormatItemKind::AnchorBegin:
					if(!IsRepeated && IsRef(Element->Node)) OpenDecls.emplace_back(Element->Node, Line);
					break;
				case FormatItemKind::AnchorEnd:
					if(!IsRepeated && !OpenDecls.empty() && OpenDecls.back().first == Element->Node) {
						if(LastContentLine > OpenDecls.back().second) Result.Multiline[Element->Node] = 1;
						OpenDecls.pop_back();
					}
					break;
				case FormatItemKind::SoftBreak:
					if(Resolution[Pos] & IsBrokenResolution) ++Line;
					else if(Element->Text.Size) LastContentLine = Line;
					break;
				case FormatItemKind::HardBreak:
					++Line;
					break;
				case FormatItemKind::OwnedRegion:
					LastContentLine = Line++;
					break;
				case FormatItemKind::Verbatim:
					if(Element->Traits & HasBlankNewlineTrait) {
						++Line;
						if(!IsRepeated && IsRef(Element->Node)) Result.Multiline[Element->Node] = 1;
					}
					LastContentLine = Line;
					break;
				case FormatItemKind::Token:
				case FormatItemKind::Space:
					if(Element->Text.Size) LastContentLine = Line;
					break;
				default:
					break;
				}
			}
		}
		// 幅で２つ以上の宣言へ分けた統合宣言毎の各宣言の最初の宣言子の番号を，ノード番号の順に連ねた表
		std::vector<uint32_t> &Starts = Result.DeclRows.Starts;
		for(const DeclShape &Shape : Decls) if(const NodeId Node = IR.At(Shape.Begin).Node; Shape.Rows.size() > 1) {
			if(Node + 1 >= Starts.size()) Starts.resize(static_cast<size_t>(Node) + 2, 0);
			Starts[Node + 1] = static_cast<uint32_t>(Shape.Rows.size());
		}
		for(size_t Node = 1; Node < Starts.size(); ++Node) Starts[Node] += Starts[Node - 1];
		Result.DeclRows.Rows.resize(Starts.empty() ? 0 : Starts.back());
		for(const DeclShape &Shape : Decls) if(Shape.Rows.size() > 1) {
			std::copy(Shape.Rows.begin(), Shape.Rows.end(), Result.DeclRows.Rows.begin() + Starts[IR.At(Shape.Begin).Node]);
		}
		// 採否の書込と出力順の引渡
		if(Order.empty()) for(uint32_t Pos = 0; Pos < Size; ++Pos) IR.At(Pos).Resolution = Resolution[Pos];
		else {
			Result.Order.reserve(Order.size());
			for(const Position &Entry : Order) Result.Order.push_back({ Entry.Element, Entry.IsRepeated });
			Result.OrderResolution = std::move(Resolution);
		}
		Result.Items = std::move(IR.Items);
		Result.Sequence = std::move(IR.Sequence);
		Result.Details = std::move(IR.Details);
		Result.Texts = std::move(IR.Texts);
		Result.Regions = std::move(IR.Regions);
		// 解決済の中間表現の返戻
		return Result;
	}

	/**
	 * 区分・準備・走査・書込の順の解決関数（行分割仕様第２章）
	 * 要素数 N，テキストのバイト数 B と各決定単位の候補の区間と文脈の位置の数の和 K に対し期待 O(N + B + K)
	 * @return 全ての選択を解決した中間表現
	 * @throws FormatLimitExceeded 中間表現の対・グループ・決定単位が不整合の場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 作業表又は結果のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表又は結果の要素数が上限を超える場合
	 * @throws ProcessingInterrupted 処理の中断を要求された場合
	 */
	BrokenIR LineBreaker::Resolver::Run() {
		// 統合宣言の区分・出力順・準備・走査の順の確定
		Partition();
		BuildOrder();
		Prepare();
		Sweep();
		// 採否を書き込んだ中間表現の返戻
		return WriteBack();
	}

	/**
	 * 選択の解決関数（行分割仕様第２章）
	 * 統合宣言を先に区分し，出力順に１度辿って決定単位毎に合法形を測り，採否を要素へ書き込む
	 * 代表以外の所属グループは確定の時に子の要約から出現の要約を記録する為，同じ決定単位の後の測定は確定した出現の中を辿らない
	 * 測定毎に辿る位置の数は，候補の区間と其の両端から最初に残る境界迄の位置の内，確定した出現の要約と有効な左右の文脈の控えで読み飛ばさない位置の数とし，全測定の和を S とする
	 * 出力順の位置の数 N，テキストのバイト数 B，グループ数 G，待ちの依存数 E，桶の要約の段数 L（６以下）と S に対し O(N + B + G L + E + S)
	 * @param IR 幅非依存の中間表現
	 * @return 全ての選択を解決した中間表現
	 * @throws FormatLimitExceeded 中間表現の対・グループ・決定単位が不整合の場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 作業表又は結果のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表又は結果の要素数が上限を超える場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	BrokenIR LineBreaker::Resolve(FormatIR IR) const {
		// 区分・準備・走査・書込の順の解決
		ParserAllocator::CheckInterruption();
		Resolver State(MaxChars, IR);
		// 解決済の中間表現の返戻
		return State.Run();
	}

	#if defined(ShaveFormatLineBreakerTestHooks)

	/**
	 * 製品の選択とテスト用の測定区間の観測を共有する解決関数（行分割仕様第２章）
	 * 出力順の位置の数 N，テキストのバイト数 B，グループ数 G，待ちの依存数 E，桶の要約の段数 L と，全測定で辿る位置の数の和 S に対し O(N + B + G L + E + S)
	 * @param IR 幅非依存の中間表現
	 * @param Trials 測定区間の幅と採否の観測先
	 * @return 全ての選択を解決した中間表現
	 * @throws FormatLimitExceeded 中間表現の対・グループ・決定単位が不整合の場合（フォーマッターの不具合）
	 * @throws std::bad_alloc 作業表・観測又は結果のメモリーを確保出来ない場合
	 * @throws std::length_error 作業表・観測又は結果の要素数が上限を超える場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	BrokenIR LineBreaker::ResolveObserved(FormatIR IR, TrialLog *const Trials) const {
		// 観測先を持つ解決
		ParserAllocator::CheckInterruption();
		Resolver State(MaxChars, IR);
		State.Trials = Trials;
		// 解決済の中間表現の返戻
		return State.Run();
	}

	#endif

	/**
	 * コンストラクター（行幅上限の設定）
	 * @param Chars １行の最大文字数（０は無制限）
	 */
	LineBreaker::LineBreaker(const size_t Chars) : MaxChars(Chars) {}
} // namespace Core
