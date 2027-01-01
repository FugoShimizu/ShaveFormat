#include "Util/Lang.hpp"
#include "Util/ParserAllocator.hpp"
#include <tree_sitter/api.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ios>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)

#include <fcntl.h>
#include <io.h>

#endif

/**
 * 入力の読込と出力バッファーへの書込を確認したソースの取得
 * 入力のバイト数 B に対し O(B)
 * @param Input 読込元のストリーム
 * @param Src 完了したソースの格納先
 * @return 入力エラーの無い EOF に達し，全バイトを出力バッファーへ書き込めれば `true`
 * @throws std::bad_alloc ソース又は出力バッファーのメモリーを確保出来ない場合
 * @throws std::length_error ソースの最大長を超える場合
 */
static bool IsSourceReadSuccessful(std::FILE *const Input, std::string &Src) {
	// 読込を開始出来ない状態の失敗の返戻
	if(!Input || std::ferror(Input)) return false;
	std::ostringstream Output;
	char Buffer[4096]; // １回に読み込む入力のバイト数
	while(true) {
		const size_t Count = std::fread(Buffer, 1, sizeof(Buffer), Input);
		if(Count) Output.write(Buffer, static_cast<std::streamsize>(Count));
		// 入力のエラー又は出力バッファーの失敗が有る場合の返戻
		if(std::ferror(Input) || !Output) return false;
		if(Count < sizeof(Buffer)) {
			// 正常な EOF 以外の短い読込の失敗の返戻
			if(!std::feof(Input)) return false;
			break;
		}
	}
	Src = Output.str();
	// 読込と書込の完了の返戻
	return true;
}

/**
 * JSON 文字列としてのエンコーディング関数
 * 原文のバイト数 N に対し O(N)
 * @param Src 元の文字列
 * @return 制御文字・引用符を保護した文字列
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
std::string QuoteJson(const std::string_view Src) {
	// 引用符と制御文字エスケープに用いる出力領域と１６進数字
	std::string Text = "\"";
	static constexpr char Hex[] = "0123456789abcdef";
	// 原文バイトの順次エンコーディング
	for(const unsigned char Char : Src) {
		// JSON 特殊文字のエスケープ接頭辞
		if(Char == '"' || Char == '\\') Text += '\\';
		// 単一行出力を保つ表示不能制御文字の Unicode エスケープ化
		if(Char < 0X20) { // ASCII 制御文字の上限
			Text += "\\u00";
			Text += Hex[Char >> 4]; // 上位４ビット
			Text += Hex[Char & 0XF]; // 下位４ビットのマスク
		} else Text += static_cast<char>(Char);
	}
	Text += '"';
	// 可逆な文字列の返戻
	return Text;
}

/**
 * AST の単一ノードの階層付出力
 * 出力の文字数 M に対し O(M)
 * @param Src ソース文字列
 * @param Node 出力対象ノード
 * @param Prefix 行頭の接頭辞
 * @param IsLast 親内で最後の子か
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 文字列の要素数上限を超える場合
 */
void DumpNode(const std::string &Src, const TSNode Node, const std::string &Prefix, const bool IsLast) {
	// ノード状態と原文範囲の出力
	const uint32_t Start = ts_node_start_byte(Node);
	const std::string Text = QuoteJson(std::string_view(Src).substr(Start, ts_node_end_byte(Node) - Start));
	std::printf(
		"%s%s[%s:%s] %s\n",
		Prefix.c_str(),
		IsLast ? "└─" : "├─",
		ts_node_is_named(Node) ? "N" : "U",
		QuoteJson(ts_node_is_missing(Node) ? "MISSING" : ts_node_type(Node)).c_str(),
		Text.c_str()
	);
	// 終了
	return;
}

/**
 * 明示した作業列に依る AST の先行順の出力
 * ノード数 N と出力の文字数 M に対し O(N+M)
 * @param Src ソース文字列
 * @param Node 出力対象の根ノード
 * @param IsTypesOnly 型名だけを出力するか
 * @param IsSpans 階層とバイト範囲だけを出力するか
 * @return カーソルが子の対応を全て辿れたか
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
bool IsDumpSuccessful(const std::string &Src, const TSNode Node, const bool IsTypesOnly, const bool IsSpans) {
	// ノードが無い場合の返戻
	if(ts_node_is_null(Node)) return true;
	// 先行順走査の作業枠
	struct Frame {
		TSNode Node;
		uint32_t ChildCount;
		uint32_t NextChild;
		bool IsLast;
		size_t PrefixSize;
		const char *Field;
	};
	std::vector<Frame> Pending = {{Node, ts_node_child_count(Node), 0, true, 0, nullptr}};
	std::string Prefix; // 走査中の祖先と共有する罫線接頭辞
	TSTreeCursor Cursor = ts_tree_cursor_new(Node);
	// 各ノードの初訪問での出力と子の順次走査
	while(!Pending.empty()) {
		Frame &Current = Pending.back();
		if(!Current.NextChild) {
			if(IsTypesOnly) std::puts(ts_node_is_missing(Current.Node) ? "MISSING" : ts_node_type(Current.Node));
			else if(IsSpans) {
				std::printf(
					"[%zu,\"%s\",%s,%u,%u,%s]\n",
					Pending.size() - 1,
					ts_node_is_named(Current.Node) ? "N" : "U",
					QuoteJson(ts_node_is_missing(Current.Node) ? "MISSING" : ts_node_type(Current.Node)).c_str(),
					ts_node_start_byte(Current.Node),
					ts_node_end_byte(Current.Node),
					QuoteJson(Current.Field ? Current.Field : "").c_str()
				);
			} else DumpNode(Src, Current.Node, Prefix, Current.IsLast);
		}
		if(Current.NextChild < Current.ChildCount) {
			if(
				const bool HasMoved = Current.NextChild ? ts_tree_cursor_goto_next_sibling(&Cursor) : ts_tree_cursor_goto_first_child(&Cursor);
				!HasMoved
			) {
				ts_tree_cursor_delete(&Cursor);
				// 不完全な走査の失敗の返戻
				return false;
			}
			const char *const Field = ts_tree_cursor_current_field_name(&Cursor);
			const TSNode Child = ts_tree_cursor_current_node(&Cursor);
			++Current.NextChild;
			const bool IsLast = Current.NextChild == Current.ChildCount;
			if(!IsTypesOnly && !IsSpans) Prefix += Current.IsLast ? "\t" : "│\t";
			Pending.push_back({Child, ts_node_child_count(Child), 0, IsLast, Prefix.size(), Field});
		} else {
			if(Current.ChildCount && !ts_tree_cursor_goto_parent(&Cursor)) {
				ts_tree_cursor_delete(&Cursor);
				// 子から所有者へ戻れない走査の失敗の返戻
				return false;
			}
			Pending.pop_back();
			if(!IsTypesOnly && !IsSpans) Prefix.resize(Pending.empty() ? 0 : Pending.back().PrefixSize);
		}
	}
	ts_tree_cursor_delete(&Cursor);
	// 走査の完了の返戻
	return true;
}

/**
 * １つのソースの解析と，指定した形の出力
 * 解析の費用 T と出力の文字数 M に対し O(T+M)
 * @param Src ソース文字列
 * @param Path 言語の判定に使う入力パス
 * @param IsTypesOnly 型名だけを出力するか
 * @param IsSpans 階層とバイト範囲だけを出力するか
 * @param IsSexpr S 式を出力するか
 * @return 解析し，全体を出力出来たか
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 生成した関連付の正規表現が不正な場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
bool IsSourceDumped(
	const std::string &Src,
	const std::string &Path,
	const bool IsTypesOnly,
	const bool IsSpans,
	const bool IsSexpr
) {
	// 拡張子・基底名からの言語判定
	const TSLanguage *const Lang = Lang::FromPath(Path).value_or(Lang::Get(Lang::Unknown)).GetTreeSitterLang();
	if(!Lang) {
		std::fprintf(stderr, "Unsupported language for: %s\n", Path.c_str());
		// 未対応拡張子の失敗の返戻
		return false;
	}
	// パーサーの生成と言語設定
	TSParser *const Parser = ts_parser_new();
	if(!ts_parser_set_language(Parser, Lang)) {
		std::fputs("Incompatible parser language\n", stderr);
		ts_parser_delete(Parser);
		// 文法を設定出来ない失敗の返戻
		return false;
	}
	// 構文木の生成
	TSTree *const Tree = ts_parser_parse_string(Parser, nullptr, Src.c_str(), static_cast<uint32_t>(Src.size()));
	if(!Tree) {
		std::fputs("Failed to parse source\n", stderr);
		ts_parser_delete(Parser);
		// 構文木を取得出来ない失敗の返戻
		return false;
	}
	// 根ノードの用途別出力
	const TSNode Root = ts_tree_root_node(Tree);
	const bool WasDumped = IsSexpr ?
	[&] -> bool {
		// tree-sitter の S 式の出力（登録した確保器の領域は其の解放関数で返す）
		const std::unique_ptr<char, decltype(&ParserAllocator::Release)> Text(ts_node_string(Root), ParserAllocator::Release);
		// 加工しない S 式の出力結果の返戻
		return Text && std::puts(Text.get()) > -1;
	}() :
	IsDumpSuccessful(Src, Root, IsTypesOnly, IsSpans);
	// 構文木とパーサーの解放
	ts_tree_delete(Tree);
	ts_parser_delete(Parser);
	if(!WasDumped) std::fputs("Failed to traverse source tree\n", stderr);
	// 完全な出力かの返戻
	return WasDumped;
}

/**
 * 標準入力から続けて受ける要求への応答
 * 要求は `拡張子 バイト数` の行と其のバイト数のソースとし，応答は構文木の後に，完全な出力なら `=`，失敗なら `!` だけの行を置く
 * 解析の費用の総和 T と出力の総文字数 M に対し O(T+M)
 * @param IsSpans 階層とバイト範囲だけを出力するか
 * @param IsSexpr S 式を出力するか
 * @return 要求の境界で入力が終わり，全ての応答を書き込めれば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 生成した関連付の正規表現が不正な場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
bool AreRequestsServed(const bool IsSpans, const bool IsSexpr) {
	char Ext[16];
	size_t Size;
	int Count;
	// 入力の終わり迄の要求毎の応答
	while((Count = std::scanf("%15s %zu", Ext, &Size)) == 2 && std::getchar() == '\n') {
		std::string Src(Size, '\0');
		// 途中で終わる要求の失敗の返戻
		if(std::fread(Src.data(), 1, Size, stdin) != Size) return false;
		std::puts(IsSourceDumped(Src, "x." + std::string(Ext), false, IsSpans, IsSexpr) ? "=" : "!");
		// 応答を書き込めない失敗の返戻
		if(std::fflush(stdout) || std::ferror(stdout)) return false;
	}
	// 要求の境界での終了かの返戻
	return Count == EOF && !std::ferror(stdin);
}

/**
 * dumpast エントリーポイント
 * 拡張子（標準入力では次の引数，既定は tsx）で言語を判定し AST をダンプする
 * 呼び出す処理・検査の総費用 Q に対し O(Q)
 * @param Argc コマンドライン引数の数
 * @param Argv コマンドライン引数の配列
 * @return 正常終了時０，引数不正時１
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 生成した関連付の正規表現が不正な場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::system_error 関連付の正規表現の状態の組立を待てない場合
 */
int main(const int Argc, char *const Argv[]) {
	// 入力原文と仮想を含む入力パス
	std::string Src, Path;
	// 型一覧出力指定の解析
	const bool IsTypesOnly = Argc > 1 && std::string(Argv[1]) == "--types-only";
	const bool IsSpans = Argc > 1 && std::string(Argv[1]) == "--spans", IsSexpr = Argc > 1 && std::string(Argv[1]) == "--sexp";
	const size_t Count = static_cast<size_t>(Argc), ArgIdx = IsTypesOnly || IsSpans || IsSexpr ? 2 : 1; // 引数の数と入力パスの位置（型一覧の指定の後）
	// 入力の指定が無い場合（空の入力は空の構文木として表示する為，中身の有無では判定しない）
	if(Count <= ArgIdx) {
		std::fprintf(stderr, "使用法：dumpast [--types-only|--spans|--sexp] <file>（言語は拡張子で自動判定）\n");
		std::fprintf(stderr, "　　　　dumpast [--types-only|--spans|--sexp] - [ext]（標準入力から，ext=tsx 等）\n");
		std::fprintf(stderr, "       echo \"code\" | dumpast --types-only - tsx\n");
		std::fprintf(stderr, "       dumpast [--spans|--sexp] --serve (`<ext> <bytes>` line and source, repeated on stdin)\n");
		// 入力の指定無の場合の１の返戻
		return 1;
	}
	#if defined(_WIN32)
	// 標準入出力の改行の変換を止めれない失敗の返戻
	if(_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1) return 1;
	#endif
	ParserAllocator::Install();
	// 続けて受ける要求への応答の成否の返戻（型名だけの出力は，応答の終わりの行と区別出来ない為に除く）
	if(!IsTypesOnly && std::string(Argv[ArgIdx]) == "--serve") return !AreRequestsServed(IsSpans, IsSexpr);
	// 入力元に応じたソースと仮想パスの構築
	if(std::string(Argv[ArgIdx]) != "-") {
		Path = Argv[ArgIdx];
		std::unique_ptr<std::FILE, decltype(&std::fclose)> Input(std::fopen(Path.c_str(), "rb"), std::fclose);
		if(!Input) {
			std::fprintf(stderr, "Cannot open: %s\n", Path.c_str());
			// オープン失敗時の１の返戻
			return 1;
		}
		// ファイル全体の読込
		const bool IsRead = IsSourceReadSuccessful(Input.get(), Src);
		if(const int Closed = std::fclose(Input.release()); !IsRead || Closed) {
			std::fprintf(stderr, "Failed to read: %s\n", Path.c_str());
			// 読込失敗時の１の返戻
			return 1;
		}
	} else {
		// 標準入力からの読込
		if(!IsSourceReadSuccessful(stdin, Src)) {
			std::fputs("Failed to read standard input\n", stderr);
			// 読込失敗時の１の返戻
			return 1;
		}
		Path = "x." + std::string(Count > ArgIdx + 1 ? Argv[ArgIdx + 1] : "tsx");
	}
	// 解析と出力の失敗の返戻
	if(!IsSourceDumped(Src, Path, IsTypesOnly, IsSpans, IsSexpr)) return 1;
	// 標準出力の完了検査
	if(std::fflush(stdout) || std::ferror(stdout)) {
		std::fputs("Failed to write syntax tree\n", stderr);
		// 出力失敗時の１の返戻
		return 1;
	}
	// 全解析完了時の正常終了の返戻
	return 0;
}
