#pragma once

#include <bitset>
#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 同梱の関連付が使う正規表現を，バックトラックせずに照合するオートマトン（状態は，必ず含む字の並びを満たす入力を初めて照合する時に組み立てる）
class AssociationRegex {
private:

	using ByteSet = std::bitset<256>; // 照合するバイトの集合

	enum class Kind { Accept, Begin, Boundary, Branch, Byte, End, NonBoundary }; // 遷移の条件

	struct State {
		Kind Type;
		ByteSet Bytes;
		size_t First = NoState; // 第１の遷移先（未接続は `NoState`）
		size_t Second = NoState; // 第２の遷移先（未接続は `NoState`）
	};

	struct Fragment {
		size_t Start;
		std::vector<std::pair<size_t, bool>> Pending; // 未接続の辺（`true` は第２の辺）
		Kind Type; // 断片の開始の遷移の条件
		int Byte; // 断片がリテラル又はエスケープの１字なら其のバイト（其の他は -1）
	};

	struct Symbol {
		ByteSet Bytes; // 受理するバイトの集合
		int Byte; // リテラル又はエスケープの１字なら其のバイト（文字の種類は -1）
	};

	static constexpr size_t NoState = static_cast<size_t>(-1); // 未接続の辺
	std::string Source; // 正規表現の原文
	std::once_flag Built; // 状態の組立を１度だけ行うフラグ
	std::vector<State> States;
	size_t Start = NoState;
	std::vector<std::pair<std::string, bool>> Literals; // 一致する入力が必ず含む最上位の字の並び（`true` は入力の終端で終わる並び）
	std::string_view Pattern; // 読取中だけ参照し，照合には使わない
	size_t Pos = 0; // 読取中の位置
	size_t Depth = 0; // 読取中の括弧の深さ
	bool IsScanning = true; // 状態を作らず，構文の検査と字の並びの収集だけをするか

	/**
	 * ASCII の語の字の判定関数
	 * @param Byte 判定するバイト
	 * @return JavaScript のフラグ無の語の字なら `true`
	 */
	static inline bool IsWord(const unsigned char Byte) {
		return Byte >= 'a' && Byte <= 'z' || Byte >= 'A' && Byte <= 'Z' || Byte >= '0' && Byte <= '9' || Byte == '_';
	}

	/**
	 * 未接続の辺を後続の開始へ繋ぐ関数
	 * @param Edges 未接続の辺
	 * @param Target 後続の状態
	 */
	inline void Connect(const std::vector<std::pair<size_t, bool>> &Edges, const size_t Target) {
		for(const std::pair<size_t, bool> &Edge : Edges) (Edge.second ? States[Edge.first].Second : States[Edge.first].First) = Target;
		// 終了
		return;
	}

	/**
	 * １状態から成る断片の追加関数
	 * @param Type 遷移の条件
	 * @param Bytes 照合するバイトの集合
	 * @param Byte リテラル又はエスケープの１字なら其のバイト（其の他は -1）
	 * @return 開始と未接続の辺（構文の検査だけの読取では状態を作らない）
	 * @throws std::bad_alloc 状態を確保出来ない場合
	 */
	inline Fragment Add(const Kind Type, const ByteSet &Bytes = ByteSet(), const int Byte = -1) {
		// 状態を作らない断片の返戻
		if(IsScanning) return { NoState, {}, Type, Byte };
		States.push_back({ Type, Bytes });
		// 追加した断片の返戻
		return { States.size() - 1, { { States.size() - 1, false } }, Type, Byte };
	}

	/**
	 * リテラル又はエスケープの文字集合の読取関数
	 * @param IsInClass 文字集合の中のエスケープか
	 * @return 受理するバイトの集合と，１字なら其のバイト
	 * @throws std::invalid_argument エスケープが未完か，照合するバイト列で表せない字・未対応の記法を指す場合
	 */
	inline Symbol ReadBytes(const bool IsInClass = true) {
		ByteSet Result;
		const char Byte = Pattern[Pos++];
		if(Byte != '\\') {
			Result.set(static_cast<unsigned char>(Byte));
			// リテラルの返戻
			return { Result, static_cast<unsigned char>(Byte) };
		}
		if(Pos == Pattern.size()) throw std::invalid_argument("unfinished association escape");
		char Escaped = Pattern[Pos++];
		// フラグ無の JavaScript の 16 進のエスケープ（桁が揃わなければ其の字自体）は，ASCII の字だけを照合するバイトで表せる
		if(Escaped == 'x' || Escaped == 'u') {
			const size_t Digits = Escaped == 'x' ? 2 : 4;
			unsigned Value = 0;
			size_t Count = 0;
			for(; Count < Digits && Pos + Count < Pattern.size(); ++Count) {
				const char Digit = Pattern[Pos + Count];
				const int Nibble = Digit >= '0' && Digit <= '9' ?
				Digit - '0' :
				Digit >= 'a' && Digit <= 'f' ? Digit - 'a' + 10 : Digit >= 'A' && Digit <= 'F' ? Digit - 'A' + 10 : -1;
				if(Nibble < 0) break;
				Value = Value << 4 | static_cast<unsigned>(Nibble);
			}
			if(Count == Digits) {
				if(Value > 0X7F) throw std::invalid_argument("non-ASCII association escape");
				Pos += Digits;
				Escaped = static_cast<char>(Value);
			}
		} else if(Escaped == '0') {
			if(Pos < Pattern.size() && Pattern[Pos] >= '0' && Pattern[Pos] <= '9') {
				throw std::invalid_argument("unsupported association escape");
			}
			Escaped = '\0';
		} else if(Escaped >= '1' && Escaped <= '9' || Escaped == 'c') throw std::invalid_argument("unsupported association escape");
		else if(IsInClass && Escaped == 'b') Escaped = '\b';
		else if(Escaped == 't' || Escaped == 'n' || Escaped == 'r' || Escaped == 'v' || Escaped == 'f') {
			Escaped = Escaped == 't' ? '\t' : Escaped == 'n' ? '\n' : Escaped == 'r' ? '\r' : Escaped == 'v' ? '\v' : '\f';
		} else if(Escaped == 's' || Escaped == 'S' || Escaped == 'w' || Escaped == 'W' || Escaped == 'd' || Escaped == 'D') {
			for(size_t Value = 0; Value < Result.size(); ++Value) {
				const bool IsSpace = Value == ' ' || Value == '\t' || Value == '\n' || Value == '\r' || Value == '\v' || Value == '\f';
				const bool IsMatched = Escaped == 's' || Escaped == 'S' ?
				IsSpace :
				Escaped == 'w' || Escaped == 'W' ? IsWord(static_cast<unsigned char>(Value)) : Value >= '0' && Value <= '9';
				Result.set(Value, IsMatched != (Escaped == 'S' || Escaped == 'W' || Escaped == 'D'));
			}
			// 文字の種類の集合の返戻
			return { Result, -1 };
		}
		Result.set(static_cast<unsigned char>(Escaped));
		// エスケープした１字の返戻
		return { Result, static_cast<unsigned char>(Escaped) };
	}

	/**
	 * 選択の読取関数
	 * @return 選択の開始と未接続の辺
	 * @throws std::bad_alloc 状態を確保出来ない場合
	 * @throws std::invalid_argument 不正な正規表現の場合
	 */
	inline Fragment ReadChoice() {
		Fragment Result = ReadSequence();
		while(Pos < Pattern.size() && Pattern[Pos] == '|') {
			++Pos;
			Fragment Right = ReadSequence();
			if(!IsScanning) {
				States.push_back({ Kind::Branch, ByteSet(), Result.Start, Right.Start });
				Result.Start = States.size() - 1;
				Result.Pending.insert(Result.Pending.end(), Right.Pending.begin(), Right.Pending.end());
			} else if(!Depth) Literals.clear(); // 最上位の選択は，何れかの選択肢だけの字の並びを入力に求めない
		}
		// 選択の断片の返戻
		return Result;
	}

	/**
	 * 連結と繰返の読取関数
	 * @return 連結した断片
	 * @throws std::bad_alloc 状態を確保出来ない場合
	 * @throws std::invalid_argument 不正な正規表現の場合
	 */
	inline Fragment ReadSequence() {
		Fragment Result = Add(Kind::Branch);
		std::string Run; // 最上位の繰返の無いリテラル又はエスケープの１字の連続
		while(Pos < Pattern.size() && Pattern[Pos] != '|' && Pattern[Pos] != ')') {
			Fragment Part = ReadAtom();
			const bool IsRepeated = Pos < Pattern.size() && (Pattern[Pos] == '*' || Pattern[Pos] == '+' || Pattern[Pos] == '?');
			if(IsScanning && !Depth && !IsRepeated && Part.Byte > -1) Run += static_cast<char>(Part.Byte);
			else if(IsScanning && !Depth) {
				// フラグ無の `$` の直前の並びは入力の終端で終わる
				if(!Run.empty()) Literals.emplace_back(std::move(Run), !IsRepeated && Part.Type == Kind::End);
				Run.clear();
			}
			if(IsRepeated && !IsScanning) {
				const char Quantifier = Pattern[Pos];
				const size_t Branch = States.size();
				States.push_back({ Kind::Branch, ByteSet(), Part.Start, NoState });
				if(Quantifier == '?') Part.Pending.emplace_back(Branch, true);
				else {
					Connect(Part.Pending, Branch);
					Part.Pending = { { Branch, true } };
				}
				if(Quantifier != '+') Part.Start = Branch;
			}
			if(IsRepeated) ++Pos;
			Connect(Result.Pending, Part.Start);
			Result.Pending = std::move(Part.Pending);
		}
		if(IsScanning && !Depth && !Run.empty()) Literals.emplace_back(std::move(Run), false);
		// 連結の断片の返戻
		return Result;
	}

	/**
	 * 括弧・文字集合・位置の条件の読取関数
	 * @return 読み取った断片
	 * @throws std::bad_alloc 状態を確保出来ない場合
	 * @throws std::invalid_argument コピーに未対応又は不正な記法が在る場合
	 */
	inline Fragment ReadAtom() {
		const char Byte = Pattern[Pos];
		if(Byte == '(') {
			++Pos;
			if(Pattern.substr(Pos, 2) == "?:") Pos += 2;
			++Depth;
			Fragment Result = ReadChoice();
			--Depth;
			if(Pos == Pattern.size() || Pattern[Pos++] != ')') throw std::invalid_argument("unfinished association group");
			// 囲みの断片の返戻
			return Result;
		}
		if(Byte == '^' || Byte == '$' || Pattern.substr(Pos, 2) == "\\b" || Pattern.substr(Pos, 2) == "\\B") {
			const char Escaped = Byte == '\\' ? Pattern[Pos + 1] : Byte;
			Pos += Byte == '\\' ? 2 : 1;
			// 位置の条件の返戻
			return Add(Escaped == '^' ? Kind::Begin : Escaped == '$' ? Kind::End : Escaped == 'b' ? Kind::Boundary : Kind::NonBoundary);
		}
		Symbol Atom { ByteSet(), -1 };
		if(Byte == '.') {
			++Pos;
			Atom.Bytes.set();
			Atom.Bytes.reset('\r');
			Atom.Bytes.reset('\n');
		} else if(Byte == '[') {
			++Pos;
			const bool IsNegated = Pos < Pattern.size() && Pattern[Pos] == '^';
			if(IsNegated) ++Pos;
			while(Pos < Pattern.size() && Pattern[Pos] != ']') {
				const Symbol First = ReadBytes();
				if(Pos + 1 < Pattern.size() && Pattern[Pos] == '-' && Pattern[Pos + 1] != ']') {
					++Pos;
					const Symbol Last = ReadBytes();
					// 逆順の範囲は JavaScript と同じく拒み，フラグ無の JavaScript が受理する文字の種類を端に持つ範囲は未対応として拒む
					if(First.Byte < 0 || First.Byte > Last.Byte) throw std::invalid_argument("invalid association range");
					for(int Value = First.Byte; Value <= Last.Byte; ++Value) Atom.Bytes.set(static_cast<size_t>(Value));
				} else Atom.Bytes |= First.Bytes;
			}
			if(Pos == Pattern.size()) throw std::invalid_argument("unfinished association class");
			++Pos;
			if(IsNegated) Atom.Bytes.flip();
		} else {
			if(Byte == '?' || Byte == '*' || Byte == '+' || Byte == '{' || Byte == '}') {
				throw std::invalid_argument("unsupported association atom");
			}
			Atom = ReadBytes(false);
		}
		// 文字を読む断片の返戻（字の並びには，リテラル又はエスケープの１字だけを使う）
		return Add(Kind::Byte, Atom.Bytes, Atom.Byte);
	}

	/**
	 * 原文の読取関数（構文の検査と字の並びの収集だけか，状態の組立かは `IsScanning` に依る）
	 * 原文長 N に対し O(N)
	 * @throws std::bad_alloc 状態又は字の並びを確保出来ない場合
	 * @throws std::invalid_argument コピーに未対応又は不正な記法が在る場合
	 */
	inline void Read() {
		Pattern = Source;
		Pos = 0;
		const Fragment Result = ReadChoice();
		if(Pos != Pattern.size()) throw std::invalid_argument("unexpected association token");
		if(!IsScanning) {
			Start = Result.Start;
			Connect(Result.Pending, States.size());
			States.push_back({ Kind::Accept, ByteSet() });
		}
		Pattern = std::string_view();
		// 終了
		return;
	}

public:

	/**
	 * 到達する状態を位置毎に１度だけ辿る照合関数
	 * 状態数 S と入力長 L に対し O(SL)，追加メモリー O(S)
	 * @param Text JavaScript の文字クラスと一致するバイト列
	 * @return 何れかの位置から受理状態へ到達すれば `true`
	 * @throws std::bad_alloc 状態又は到達状態を確保出来ない場合
	 * @throws std::system_error 状態の組立を待てない場合
	 */
	inline bool IsMatched(const std::string_view Text) {
		// 必ず含む字の並びの確認（状態を辿る前に除ける入力を除く）
		for(const std::pair<std::string, bool> &Literal : Literals) {
			if(Literal.second ? Text.ends_with(Literal.first) : Text.find(Literal.first) != std::string_view::npos) continue;
			// 必ず含む字の並びを欠く入力の不一致の返戻
			return false;
		}
		std::call_once(
			Built,
			[this] -> void {
				// 組立に失敗した場合も，次の照合で初めから組み立てる
				States.clear();
				IsScanning = false;
				Read();
			}
		);
		std::vector<size_t> Current, Next, Seen(States.size(), NoState);
		for(size_t At = 0; At <= Text.size(); ++At) {
			Current.push_back(Start);
			while(!Current.empty()) {
				const size_t Idx = Current.back();
				Current.pop_back();
				if(Idx == NoState || Seen[Idx] == At) continue;
				Seen[Idx] = At;
				const State &Node = States[Idx];
				// 一致の返戻
				if(Node.Type == Kind::Accept) return true;
				else if(Node.Type == Kind::Byte) {
					if(At < Text.size() && Node.Bytes.test(static_cast<unsigned char>(Text[At]))) Next.push_back(Node.First);
				} else if(Node.Type == Kind::Branch) {
					Current.push_back(Node.First);
					Current.push_back(Node.Second);
				} else if(Node.Type == Kind::Begin) {
					if(!At) Current.push_back(Node.First);
				} else if(Node.Type == Kind::End) {
					// フラグ無の `$` は入力の終端だけで成立する
					if(At == Text.size()) Current.push_back(Node.First);
				} else if(
					(At && IsWord(static_cast<unsigned char>(Text[At - 1]))) !=
					(At < Text.size() && IsWord(static_cast<unsigned char>(Text[At]))) == (Node.Type == Kind::Boundary)
				) Current.push_back(Node.First);
			}
			Current.swap(Next);
			Next.clear();
		}
		// 一致する位置の無い事の返戻
		return false;
	}

	/**
	 * 生成データの正規表現の構文を検査し，必ず含む字の並びを集めるコンストラクター（状態は `IsMatched` で初めて要る時に組み立てる）
	 * @param Text 正規表現の原文
	 * @throws std::bad_alloc 原文又は字の並びを確保出来ない場合
	 * @throws std::invalid_argument コピーに未対応又は不正な記法が在る場合
	 */
	explicit inline AssociationRegex(const std::string_view Text) : Source(Text) {
		Read();
		// 終了
		return;
	}
};
