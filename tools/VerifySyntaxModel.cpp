#include "Formatter.hpp"
#include "Core/Canonicalizer.hpp"
#include "Core/CodeLayout.hpp"
#include "Core/CommentPlacer.hpp"
#include "Core/CommentRepository.hpp"
#include "Core/ControlFlow.hpp"
#include "Core/CoreObservation.hpp"
#include "Core/DocCommentReader.hpp"
#include "Core/DocCommentSynchronizer.hpp"
#include "Core/FormatIR.hpp"
#include "Core/LineBreaker.hpp"
#include "Core/OutputPosition.hpp"
#include "Core/SignatureExtractor.hpp"
#include "Core/SourceProjector.hpp"
#include "Core/SyntaxModel.hpp"
#include "Core/SyntaxNormalizer.hpp"
#include "Lint/LintAnalyzer.hpp"
#include "Profile/GrammarProfile.hpp"
#include "Profile/ReferenceProjection.hpp"
#include "Util/AssociationRegex.hpp"
#include "Util/CommentNormalizer.hpp"
#include "Util/FormatLimitExceeded.hpp"
#include "Util/InputNormalizer.hpp"
#include "Util/Lang.hpp"
#include "Util/LayoutTypes.hpp"
#include "Util/LineDiff.hpp"
#include "Util/OutputFinalizer.hpp"
#include "Util/Parallel.hpp"
#include "Util/ParseAdapter.hpp"
#include "Util/ParsedTree.hpp"
#include "Util/ParserAllocator.hpp"
#include "Util/SyntaxParser.hpp"
#include "Util/WorkSort.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

/**
 * テスト条件の検査関数
 * 失敗時の説明の長さ B に対し O(B)（成功時は O(1)）
 * @param IsSatisfied 成功条件
 * @param Msg 失敗箇所の説明
 * @param Src 固定入力のテキスト（指定しなければ入力を付けない）
 * @throws std::runtime_error 条件が成り立たない場合
 * @throws std::bad_alloc 失敗の説明のメモリーを確保出来ない場合
 * @throws std::length_error 失敗の説明がテキストの上限を超える場合
 */
static void Check(const bool IsSatisfied, const char *const Msg, const char *const Src = nullptr) {
	// 最初の不一致でのテスト停止
	if(!IsSatisfied) throw std::runtime_error(Src ? std::string(Msg) + " input=" + Src : Msg);
	// 終了
	return;
}

/**
 * 安定整列の比較と二分探索の比較順の検査関数
 * 同じ値の順序と比較の回数は最小の列から手で定める
 * @throws std::runtime_error 値・順序又は比較の回数が期待と違う場合
 * @throws std::bad_alloc テストの列を確保出来ない場合
 * @throws std::length_error テキスト又はコンテナーの要素数上限を超える場合
 */
static void CheckWorkSort() {
	// 安定整列の入力と比較の回数の準備
	std::vector<std::pair<int, int>> Values { { 2, 0 }, { 1, 1 }, { 2, 2 }, { 1, 3 } }; // 整列キーと元の位置
	size_t Comparisons = 0;
	WorkSort::Stable(
		std::span(Values),
		[&](const std::pair<int, int> &Left, const std::pair<int, int> &Right) -> bool {
			// 比較の回数の記録
			++Comparisons;
			// キーだけの大小の返戻
			return Left.first < Right.first;
		}
	);
	// ２組の比較と次の合成の３回の比較
	Check(Values == std::vector<std::pair<int, int>>{ { 1, 1 }, { 1, 3 }, { 2, 0 }, { 2, 2 } }, "work sort lost stability");
	Check(Comparisons == 5, "work sort comparison count changed");
	constexpr std::array<int, 4> Sorted { 1, 3, 3, 5 };
	std::vector<int> Compared;
	const size_t Boundary = WorkSort::LowerBound(
		std::span<const int>(Sorted),
		3,
		[&](const int Item, const int Wanted) -> bool {
			Compared.push_back(Item);
			// 境界より小さい事の返戻
			return Item < Wanted;
		}
	);
	Check(Boundary == 1 && Compared == std::vector<int>{ 3, 3, 1 }, "work search comparison order changed");
	// 終了
	return;
}

// 原文の行頭表を検査から観測する入口
struct InputNormalizerAccess {
	/**
	 * 原文の変更不能な行頭表の取得関数
	 * O(1)
	 * @param Input 観測する正規化結果
	 * @return 正規化結果が所有する原文の行頭位置
	 */
	static std::span<const uint32_t> GetLineStarts(const InputNormalizer::NormalizedInput &Input) {
		// 正規化結果が所有する行頭表の返戻
		return Input.LineStarts;
	}
};

// 製品の共通走査の回数を観測する入口
struct ParsedTreeAccess {
	/**
	 * 不透明な文字の位置を照合する前の解析失敗の分類の検査関数
	 * 固定数の解析と走査の費用 P に対して O(P)
	 * @throws std::runtime_error 未完了の理由が失われた場合
	 * @throws std::bad_alloc 構文木又はテキストを確保出来ない場合
	 */
	static void CheckOpaqueTrial() {
		// 完了した木だけを位置の適否へ分類し，受理しない位置の不透明な文字は其れを含む最小の名前付のノード（名前）を返す
		// 不透明なバイト 0xFF は字の範囲の先頭 U+0400 から U+047F で表す
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::JavaScript));
		for(const std::string Text : { "const alpha=\"a\xD1\xBF\";", "const a\xD1\xBF=1;" }) {
			std::optional<ParsedTree> Trial;
			const std::vector<std::pair<uint32_t, uint32_t>> Units = InputNormalizer::GetRejectedOpaqueUnits(Profile, Text, 0X400, Trial);
			Check(
				Text.find('"') != std::string::npos ? Units.empty() : Units == std::vector<std::pair<uint32_t, uint32_t>>{ { 6, 9 } },
				"opaque admission changed its permitted positions"
			);
		}
		// 同じ試行解析の入口へ木の取得失敗と期限超過を注入する
		const std::string Text = "const alpha=\"a\";";
		for(const bool IsExpired : { false, true }) {
			std::optional<ParsedTree> Trial(std::in_place, Profile, Text);
			Trial->Syntax.Tree.reset();
			Trial->Syntax.IsParseExpired = IsExpired;
			bool HasThrown = false;
			try {
				InputNormalizer::GetRejectedOpaqueUnits(Profile, Text, 0X400, Trial);
			} catch(const FormatLimitExceeded &Error) {
				HasThrown = true;
				const FailureReason::Kind ExpectedKind = IsExpired ? FailureReason::ParseTimeExceeded : FailureReason::ParserInitFailed;
				const std::string_view ExpectedReason = IsExpired ? "parsing exceeds the time limit" : "parser initialization failed";
				Check(Error.Kind == ExpectedKind && Error.Reason == ExpectedReason, "opaque trial failure lost its cause");
			}
			Check(HasThrown, "an unfinished opaque trial was classified as an encoding mismatch");
		}
		// 終了
		return;
	}

	/**
	 * 親の平坦な記録とインデックスの大きさの取得関数
	 * O(1)
	 * @param Src 観測する解析結果
	 * @return 前順の記録数とスロット数
	 */
	static std::pair<size_t, size_t> GetParentStorage(const ParsedTree &Src) {
		const ParsedTree::ParentTable &Table = Src.Syntax.Relations->Parents;
		return { Table.Records.size(), Table.Slots.size() }; // 平坦な表の大きさの返戻
	}

	/**
	 * 補完済のフィールドの再照会が直接の照会と同じ子を返す事の検査関数
	 * 直接子と其の子の総数 C，フィールド数 F，記録済の種類数 K，補完費用 Q に対し O(C + F log(K + 1) + Q)
	 * @param Src 観測する解析結果
	 * @param Node 親ノード
	 * @param Expected 親子表で確かめた本文のノード
	 * @throws std::runtime_error フィールド又は再照会の結果が異なる場合
	 * @throws std::bad_alloc 補完前の共有表を確保出来ない場合
	 * @throws std::length_error 表の要素数が上限を超える場合
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 */
	static void CheckFieldReads(const ParsedTree &Src, const TSNode Node, const TSNode Expected) {
		// 子のフィールドの準備と直接照会
		Src.PrepareChildFields(Node);
		const std::span<const ParsedChild> Children = Src.GetChildrenOf(Node);
		for(const ParsedChild &Child : Children) {
			const std::span<const ParsedChild> Direct = Src.GetChildrenAt(Child.Relation), Named = Src.GetChildrenOf(Child.Node);
			Check(Direct.size() == Named.size(), "direct child range changed its length");
			for(size_t Idx = 0; Idx < Direct.size(); ++Idx) {
				Check(ts_node_eq(Direct[Idx].Node, Named[Idx].Node), "direct child range changed its order");
			}
		}
		Check(
			Src.Syntax.Relations->Parents.Find(Node.id)->HasInnerFields == std::ranges::any_of(
				Children,
				[](const ParsedChild &Child) -> bool {
					// 最内のフィールドを持つ子かの返戻
					return Child.Field;
				}
			),
			"field presence changed when shared with the cursor"
		);
		// 最内と外側の双方を含む最初の子の解析文脈を，パーサーの独立した照会と比較する
		const ParsedTree::NodeRelation &Parent = *Src.Syntax.Relations->Parents.Find(Node.id);
		for(
			const ParsedTree::FieldChild &Field :
			std::span<const ParsedTree::FieldChild>(Src.Syntax.Relations->FirstFields).subspan(Parent.FieldsBegin, Parent.FieldsCount)
		) {
			const TSNode ExpectedField = ts_node_child_by_field_id(Node, Field.Field);
			const TSNode ActualField = Field.IsStored ? Src.GetNodeAt(Field.Index).Node : Src.Syntax.Relations->FieldNodes[Field.Index];
			Check(
				ExpectedField.id == ActualField.id && ExpectedField.tree == ActualField.tree &&
				std::ranges::equal(ExpectedField.context, ActualField.context),
				"completed fields changed their parser context"
			);
		}
		// 葉のフィールドは必ず空である
		for(const ParsedChild &Child : Children) if(!ts_node_child_count(Child.Node)) {
			Check(ts_node_is_null(Src.GetFieldChild(Child.Node, Core::ChildRole::Body)), "a leaf acquired a body field");
		}
		Src.PrepareChildFields(Node);
		Check(ts_node_eq(Src.GetFieldChild(Node, Core::ChildRole::Body), Expected), "cached fields changed their first child");
		// 終了
		return;
	}

	/**
	 * コメントの共通走査の結果の所在の取得関数
	 * O(1)
	 * @param Src 観測する解析結果
	 * @return 此の木の世代のコメントの表の所在（未収集なら無）
	 * @throws std::runtime_error コメントの表が世代の外のメモリーを使う場合
	 */
	static const void *GetCommentFacts(const ParsedTree &Src) {
		// 未収集の返戻
		if(!Src.Syntax.HasCommentNodes) return nullptr;
		const ParsedTree::CommentFacts &Facts = *Src.Syntax.Comments;
		Check(
			Facts.Ranges.get_allocator().resource() == &Facts.Storage && Facts.Nodes.get_allocator().resource() == &Facts.Storage &&
			Facts.Parents.get_allocator().resource() == &Facts.Storage && Facts.Following.get_allocator().resource() == &Facts.Storage,
			"comment facts allocated outside their generation"
		);
		// 製品の共通走査が作った表の所在の返戻
		return &Facts;
	}

	/**
	 * ノードに為らない隙間のコメントを収集したかの判定関数
	 * 収集済のコメント範囲数 C に対し O(C)
	 * @param Src 観測する解析結果
	 * @return 隙間からのコメント範囲を持てば `true`
	 */
	static bool HasGapComment(const ParsedTree &Src) {
		// 製品の収集結果の出所の返戻
		return Src.Syntax.HasCommentNodes && std::ranges::any_of(
			Src.Syntax.Comments->Ranges,
			[](const ParsedTree::CommentFacts::Range &Range) -> bool {
				// 隙間を出所とするかの返戻
				return Range.IsGap;
			}
		);
	}

	/**
	 * 共有木の並列の名前照会が遅延の表を変更しない事の検査関数
	 * 固定した照会数 K と導入経路の構築費用 Q に対し O(K + Q)
	 * @param Src 対象の木
	 * @param Use 型と値の使用位置
	 * @throws std::runtime_error 束縛又は読取専用の契約が異なる場合
	 * @throws std::bad_alloc 名前の表又は結果を確保出来ない場合
	 * @throws std::length_error 名前又は経路の要素数が上限を超える場合
	 * @throws std::system_error 作業スレッドの合流に失敗した場合
	 * @throws std::out_of_range 照会するノードがノード表に無い場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	static void CheckParallelNameReads(const ParsedTree &Src, const uint32_t Use) {
		// 並列照会の共通の準備
		// 製品と同じ事前構築と遅延構築の停止を通す
		Src.GetRoot();
		std::vector<uint8_t> Results(64);
		{
			const ParsedTree::NameReadGuard Guard(Src);
			Parallel::ForChunks(
				Results.size(),
				2,
				[&](const size_t Begin, const size_t End, size_t) -> void {
					// スレッド毎の担当範囲の照会
					// 各スレッドは其の結果の区間だけを書き換える
					for(size_t Idx = Begin; Idx < End; ++Idx) {
						Results[Idx] = Src.IsDeclaredTypeName("T", Use) && Src.IsDeclaredName("V", Use) && Src.IsNonMacroName("V", Use) &&
						!Src.IsNonMacroName("KEEP", Use);
					}
					// 終了
					return;
				}
			);
			for(const ParsedTree::NamespaceBindings &Owner : Src.NameData->Bindings) {
				Check(Owner.HasRoutes && Owner.PendingRoutes.empty(), "parallel binding queries left an unbuilt route");
			}
		}
		Check(!Src.IsReadingNamesInParallel, "parallel binding queries did not restore serial reading");
		Check(
			std::ranges::all_of(
				Results,
				[](const uint8_t Result) -> bool {
					return Result;
				}
			),
			"parallel bindings differ"
		);
		Check(Src.IsDeclaredTypeName("T", Use), "serial binding queries lost a declared type");
		// 終了
		return;
	}
};

// 本文の文境界判定と所属の読取を観測する入口
struct CommentNormalizerAccess {
	/**
	 * グループの所属の取得関数
	 * 記録数 C に対し O(C log(C + 1))
	 * @param Records 原文順を指定した記録
	 * @return 原文順に並んだグループ
	 * @throws std::bad_alloc 所属のキーとグループのメモリーを確保出来ない場合
	 * @throws std::length_error 記録の列の要素数が上限を超える場合
	 */
	static std::vector<std::vector<size_t>> GetGroups(const std::span<const CommentRecord> Records) {
		// 製品の所属の読取と整列の結果の返戻
		return CommentNormalizer::GetGroupsOf(ReadOnlyCommentView(Records, std::span<const uint8_t>()));
	}

	/**
	 * 文末記号の判定と除去の適用関数
	 * 本文長 N に対し O(N)
	 * @param Text 正規化前の本文
	 * @return 文区切・句点を処理した本文
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error テキスト又はコンテナーの要素数上限を超える場合
	 */
	static std::string Split(std::string Text) {
		// 文境界の収集と本文の分割
		std::vector<unsigned char> Protected(Text.size(), 0), Plain(Text.size(), 0);
		const std::vector<CommentNormalizer::SentenceBoundary> Boundaries =
		CommentNormalizer::FindSentenceBoundaries(nullptr, Text, {}, Protected, true, {});
		CommentNormalizer::SplitSentences(Core::NotationRules(), Text, Boundaries, {}, {}, {}, {}, false, Protected, Plain);
		// 製品と同じ転写結果の返戻
		return Text;
	}

	/**
	 * UTF-8 と読点候補の共通走査の検査関数
	 * 本文長 B に対し O(B)
	 * @param Text 正規化前の本文
	 * @param HasSeparators 区切子の候補の有無の手期待
	 * @param IsValidUtf8 UTF-8 の成立の手期待
	 * @throws std::runtime_error 本文の事実が手期待と異なる場合
	 */
	static void CheckBodyFacts(const std::string_view Text, const bool HasSeparators, const bool IsValidUtf8) {
		// 本文の共通事実の照合
		const CommentNormalizer::BodyFacts Facts = CommentNormalizer::GetBodyFacts(Text);
		Check(
			Facts.HasSeparators == HasSeparators && Facts.IsValidUtf8 == IsValidUtf8,
			"body facts differ from the specified characters"
		);
		// 終了
		return;
	}

	/**
	 * 空白の正規化で本文の領域を保ったかの取得関数
	 * 本文長 B と期待長 E に対し O(B + E)
	 * @param Rules 記法と本文の判定条件
	 * @param Text 正規化前の本文
	 * @param Expected 空白だけを整理した手期待
	 * @param IsProtected 本文全体をコード例として保護するか
	 * @return 正規化の後も本文が元の領域の儘なら `true`
	 * @throws std::runtime_error 本文又は保護標識が手期待と異なる場合
	 * @throws std::bad_alloc 本文又は保護標識を確保出来ない場合
	 * @throws std::length_error 本文又は保護標識の要素数が上限を超える場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	static bool IsSpacingInPlace(
		const Core::NotationRules &Rules,
		std::string Text,
		const std::string_view Expected,
		const bool IsProtected
	) {
		// 保護標識を伴う空白の正規化
		std::vector<unsigned char> Protected(Text.size(), IsProtected);
		const char *const Storage = Text.data();
		const std::vector<unsigned char> Plain(Text.size(), 0);
		CommentNormalizer::NormalizeSpaces(Rules, {}, Text, true, Plain, Protected);
		Check(Text == Expected && Protected.size() == Text.size(), "spacing changed the specified text or mask size");
		if(IsProtected) {
			Check(
				std::ranges::all_of(
					Protected,
					[](const unsigned char Byte) -> bool {
						// 全体の保護が保持されたかの返戻
						return Byte == 1;
					}
				),
				"spacing lost the protection of a code example"
			);
		}
		// 本文の領域を保ったかの返戻
		return Text.data() == Storage;
	}

	/**
	 * 行端の除去で本文中の制御文字を保つ事の検査関数
	 * 本文長 B と期待長 E に対し O(B + E)
	 * @param Text 整理前の論理行
	 * @param Expected 行端だけを除いた手期待
	 * @throws std::runtime_error 本文又は制御文字が変わった場合
	 * @throws std::bad_alloc 保護標識を確保出来ない場合
	 * @throws std::length_error 保護標識の要素数が上限を超える場合
	 */
	static void CheckEdges(std::string Text, const std::string_view Expected) {
		// 行端の正規化と照合
		CommentNormalizer::FinishBody(Text, std::vector<unsigned char>(Text.size(), 0), {}, false);
		Check(Text == Expected, "edge compaction changed interior control characters");
		// 終了
		return;
	}

	/**
	 * コードスパンの無い本文と有る本文が同じ範囲を保護する事の検査関数
	 * 本文長 B と期待長 E に対し O(B + E)
	 * @param Rules 文法のコード例の書式を持つ記法
	 * @param Text バッククォートの有無を指定した本文
	 * @param Expected 手で指定した保護標識
	 * @throws std::runtime_error 保護する範囲が変わった場合
	 * @throws std::bad_alloc 本文構造を確保出来ない場合
	 * @throws std::length_error 本文構造の要素数が上限を超える場合
	 */
	static void CheckCodeMask(
		const Core::NotationRules &Rules,
		const std::string_view Text,
		const std::vector<unsigned char> &Expected
	) {
		// 保護標識の値は保持範囲の種類を持つ為，保護の有無だけを比べる
		const auto IsProtected = [](const unsigned char Mark) -> bool {
			// 保護の有無の返戻
			return Mark;
		};
		// コード領域の保護の照合（本文構造と同じく文区切で行頭に出る囲みのコード例の開きも読む）
		bool IsUnclosed = false;
		std::vector<std::pair<size_t, size_t>> FenceSplits;
		Check(
			std::ranges::equal(
				CommentNormalizer::GetCodeMask(Rules, Text, true, IsUnclosed, &FenceSplits),
				Expected,
				{},
				IsProtected,
				IsProtected
			) && !IsUnclosed,
			"code span correspondence changed the handwritten mask"
		);
		// 終了
		return;
	}
};

namespace Core {
	// 製品の構築経路のフレームの領域と文脈の要約を照合する入口
	struct CanonicalizerAccess {
		/**
		 * フレームの整列と保持中の本文の独立性の検査関数
		 * フレームの数 F と各フレームのバイト数 B に対し O(F * B)
		 * @throws std::runtime_error 通常の `new` の整列又は本文を保てない場合
		 * @throws std::bad_alloc フレーム又は検査用の列を確保出来ない場合
		 * @throws std::length_error 管理用の列の要素数が上限を超える場合
		 */
		static void CheckFrameStorage() {
			// ８バイト刻みの要求でも，通常の `new` と同じ整列を保つ事の照合
			static constexpr size_t Count = 32; // 同時に保持するフレーム数
			for(const size_t FrameSize : { 64U, 72U, 80U }) {
				Canonicalizer::FramePool Pool;
				std::vector<void *> Frames;
				for(size_t Idx = 0; Idx < Count; ++Idx) {
					void *const Frame = Pool.Allocate(FrameSize);
					Check(!(reinterpret_cast<uintptr_t>(Frame) % __STDCPP_DEFAULT_NEW_ALIGNMENT__), "pooled frame lost ordinary new alignment");
					std::fill_n(static_cast<unsigned char *>(Frame), FrameSize, static_cast<unsigned char>(Idx));
					Frames.push_back(Frame);
				}
				for(size_t Idx = 0; Idx < Count; ++Idx) {
					const unsigned char *const Bytes = static_cast<const unsigned char *>(Frames[Idx]);
					for(size_t Byte = 0; Byte < FrameSize; ++Byte) Check(Bytes[Byte] == Idx, "pooled frame contents overlap");
					Canonicalizer::FramePool::Release(Frames[Idx]);
				}
			}
			// 終了
			return;
		}

		/**
		 * 同じ２文本体の文数と存在判定が共有される事の照合関数
		 * ノード数 N と本体の直接の子数の和 C に対し O(N + C)
		 * @param Syntax 読取専用の構文
		 * @return 照合した本体数
		 * @throws std::runtime_error 文数又は存在判定が異なる場合
		 * @throws std::bad_alloc 構築の控えを確保出来ない場合
		 * @throws std::length_error 控えの件数が上限を超える場合
		 * @throws std::out_of_range 構文又は要約の参照先が表に無い場合
		 */
		static size_t CheckBodySummaries(const SyntaxModel &Syntax) {
			// 共通の本体要約の照会
			// 共通走査の完了後，異なる呼出元が同じ本体を読む場合の結果を照合する
			FormatWriter IR(Syntax);
			Canonicalizer::Builder State { Syntax, IR };
			Canonicalizer::PrepareContexts(State);
			size_t Count = 0;
			for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				if(
					!Syntax.Is(Id, Role::ClosureStmts) &&
					!(Syntax.Is(Id, Role::ValStmtSeq) && Syntax.Is(Syntax.GetParentOf(Id), Role::LambdaLiteral))
				) continue;
				Check(Canonicalizer::GetBodyStmtCount(State, Id) == 2, "two-statement body lost its saturated count");
				Check(Canonicalizer::GetBodyStmtCount(State, Id) == 2, "shared body count changed");
				Check(Canonicalizer::HasBodyStmt(State, Id), "shared body existence changed");
				++Count;
			}
			// 照合した本体数の返戻
			return Count;
		}

		/**
		 * 宣言の分割の意味保存の検査関数
		 * 文脈のノード数 N と宣言の部品数 D に対し O(N + D)
		 * @param Syntax 読取専用の構文
		 * @param IsDependent 並列の初期化が前の名前へ依存するか
		 * @throws std::runtime_error 束縛を変える分割を許可するか，対象外の宣言を併記と誤る場合
		 * @throws std::bad_alloc 文脈又は宣言の部品を確保出来ない場合
		 * @throws std::length_error 作業列が最大長を超える場合
		 * @throws std::out_of_range 宣言又は文脈の参照先が表に無い場合
		 */
		static void CheckDeclarationSplit(const SyntaxModel &Syntax, const bool IsDependent) {
			// 宣言分割の構築状態の準備
			FormatWriter IR(Syntax);
			Canonicalizer::Builder State { Syntax, IR };
			Canonicalizer::PrepareContexts(State);
			size_t Count = 0;
			for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				if(
					!Syntax.Is(Id, Role::CommaDecl) || !Syntax.Is(Syntax.GetParentOf(Id), Role::StmtHost) ||
					!Canonicalizer::HasMultipleDeclarators(Syntax, Id)
				) continue;
				const std::optional<CommaDecl> Shape = Syntax.GetCommaDeclOf(Id, false);
				Check(Shape.has_value(), "parallel declaration lost its shape");
				Check(Canonicalizer::CanSplitDecl(Syntax, *Shape) != IsDependent, "declaration splitting changed binding starts");
				++Count;
			}
			Check(Count, "declaration splitting fixture had no parallel declaration");
			// 終了
			return;
		}

		/**
		 * 文脈の共有と空文の限定した照会の検査関数
		 * 文脈のノード・直接の子数 N と空文候補のノード数 E に対し O(N + E)
		 * @param Syntax 読取専用の構文
		 * @throws std::runtime_error セミコロンだけの空文を誤判定する場合
		 * @throws std::bad_alloc 文脈又は走査枠を確保出来ない場合
		 * @throws std::length_error 作業列が最大長を超える場合
		 * @throws std::out_of_range 文脈の参照先が表に無い場合
		 */
		static void CheckLimitedContext(const SyntaxModel &Syntax) {
			// 文脈の準備と空文候補の照会
			FormatWriter IR(Syntax);
			Canonicalizer::Builder State { Syntax, IR };
			Canonicalizer::PrepareContexts(State);
			for(NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				if(!Syntax.Is(Id, Role::ExprStmt)) continue;
				const std::string Text = Syntax.GetText(Id);
				Check(Canonicalizer::IsEmptyStmt(Syntax, Id) == (Text == ";"), "limited empty statement lookup changed its meaning");
			}
			// 終了
			return;
		}
	};

	// 製品のコメント処理を観測する関数
	struct SourceProjectorAccess {
		/**
		 * 分離しないコメントを，投影の既存の訪問で拒否するかの判定関数
		 * 失敗するノード迄の投影費用 Q に対し O(Q)
		 * @param Src 解析済の原文
		 * @param Input 原文の入力条件
		 * @return 分離経路の違反と同じ失敗理由なら `true`
		 */
		static bool IsUnseparatedRejected(const ParsedTree &Src, const ParseInput &Input) {
			// コメント未分離の投影の拒否の照合
			SourceProjector::CommentSeparation Separated;
			try {
				SourceProjector::ProjectNodes(*Input.Profile, Src, Input, Separated);
			} catch(const FormatLimitExceeded &E) {
				// 経路の分離違反の分類と理由の返戻
				return E.Kind == FailureReason::FormatterDefect && E.Reason == "comment nodes reach the core passes";
			}
			// 分離漏を拒否しなかった事の返戻
			return false;
		}

		/**
		 * 埋込ドキュメントのマーカー除去関数
		 * 本文のバイト数 B に対し O(B)
		 * @param Text マーカーを挟んだ本文（除去結果の格納先）
		 * @param Marker 正規の入力経路で選んだ解析用の制御文字
		 * @throws std::bad_alloc 照合する終端記号のメモリーを確保出来ない場合
		 * @throws std::length_error 照合する終端記号の長さが文字列の上限を超える場合
		 */
		static void RestoreEmbeddedDoc(std::string &Text, const unsigned char Marker) {
			// 製品の経路での埋込ドキュメントの復元
			SourceProjector::RestoreEmbeddedDoc(Text, Marker);
			// 終了
			return;
		}

		/**
		 * 分離後の断片の合成の検査関数
		 * 分離・合成の費用 Q と期待の長さ E に対し O(Q + E)
		 * @param Src 解析結果
		 * @param Input 解析用の入力
		 * @param From 対象範囲の始まり
		 * @param To 対象範囲の終わり
		 * @param Expected 分離済のテキストの手期待
		 * @throws std::runtime_error 分離後のテキストが手期待と異なる場合
		 * @throws std::bad_alloc 分離・合成に要るメモリーを確保出来ない場合
		 * @throws std::length_error 分離・合成する列・テキストが上限を超える場合
		 * @throws std::out_of_range 照会するノードがノード表に無い場合
		 * @throws ProcessingInterrupted 処理の中断を要求済の場合
		 * @throws std::system_error 入出力又は並列実行の準備が失敗する場合
		 */
		static void CheckDecodedText(
			const ParsedTree &Src,
			const ParseInput &Input,
			const uint32_t From,
			const uint32_t To,
			const std::string_view Expected
		) {
			// 分離した本文の直接合成の照合
			Check(
				SourceProjector::SeparateComments(Src, Input).GetDecodedText(Src, From, To) == Expected,
				"direct fragment composition changed source text"
			);
			// 終了
			return;
		}

		/**
		 * マーカーと復元データの対象外の断片の検査関数
		 * 断片長 B と復元数 R に対し O(B + log(R + 1))
		 * @param Src マーカー又は復元データを持つ解析結果
		 * @param Begin 対象外の断片の開始
		 * @param Expected 断片の手期待
		 * @throws std::runtime_error 対象外の断片のテキストが異なる場合
		 * @throws std::bad_alloc 断片のメモリーを確保出来ない場合
		 * @throws std::length_error 断片長が格納先の上限を超える場合
		 */
		static void CheckUnaffectedFragment(const ParsedTree &Src, const uint32_t Begin, const std::string_view Expected) {
			// 未変更の断片の直接参照の照合
			const SourceProjector::CommentSeparation Empty;
			Check(
				Empty.GetDecodedText(Src, Begin, Begin + static_cast<uint32_t>(Expected.size())) == Expected,
				"an unrelated analysis marker changed a fragment"
			);
			// 終了
			return;
		}
	};

	// 所属の控えと論理行の範囲を観測する入口
	struct DocCommentReaderAccess {
		/**
		 * 投影と同じくドキュメント化対象の定義から作る所属の控えの取得関数
		 * ノード数 N と定義の判定・控えの作成費用 A に対し O(N + A)
		 * @param Syntax 説明対象の構文
		 * @return 所属の控え
		 * @throws std::bad_alloc 定義の並び又は控えのメモリーを確保出来ない場合
		 * @throws std::length_error 定義の並び又は控えの要素数上限を超える場合
		 * @throws std::out_of_range 読む構文の識別子がノード表に無い場合
		 */
		static DocTargetTables GetTablesOf(const SyntaxModel &Syntax) {
			// 全ノードのドキュメント化対象の定義
			std::vector<DocumentationSite> Sites;
			for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
				if(SignatureExtractor::GetDocumentationFact(Syntax, Node).IsDocumentable) {
					Sites.push_back({ Node, &Syntax.GetRules().Notation });
				}
			}
			// 定義から作った控えの返戻
			return DocCommentReader::TablesOf(Syntax, Sites);
		}

		/**
		 * 宣言呼出のドキュメントの説明対象数の取得関数
		 * ノード数 N と所属・対象の照会費用 A に対し O(N + A)
		 * @param Syntax 説明対象の構文
		 * @return アンカー自身が説明対象である宣言呼出の数
		 * @throws std::bad_alloc 所属の控え又は対象のメモリーを確保出来ない場合
		 * @throws std::length_error 所属の控え又は対象の要素数上限を超える場合
		 * @throws std::out_of_range 説明対象のノードが表に無い場合
		 */
		static size_t GetDeclarationCallCount(const SyntaxModel &Syntax) {
			// ドキュメント対象の宣言の計数
			DocTargetTables Tables = GetTablesOf(Syntax);
			size_t Count = 0;
			for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
				if(Syntax.Is(Node, Role::MemberDeclCall) && DocCommentReader::GetDocTargetOf(Syntax, Node, Tables) == Node) ++Count;
			}
			// 宣言の認識経路で得た説明対象数の返戻
			return Count;
		}

		/**
		 * 関数の定義の説明対象数の取得関数
		 * ノード数 N と所属・対象の照会費用 A に対し O(N + A)
		 * @param Syntax 説明対象の構文
		 * @return 定義のノードから求めた異なる説明対象の数
		 * @throws std::runtime_error 定義の説明対象が無い場合
		 * @throws std::bad_alloc 所属の控え又は対象のメモリーを確保出来ない場合
		 * @throws std::length_error 所属の控え又は対象の要素数上限を超える場合
		 * @throws std::out_of_range 説明対象のノードが表に無い場合
		 */
		static size_t GetDefinitionTargetCount(const SyntaxModel &Syntax) {
			// 定義毎の説明対象の収集
			DocTargetTables Tables = GetTablesOf(Syntax);
			std::vector<NodeId> Targets;
			for(NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) if(Syntax.Is(Node, Role::DocumentedDef)) {
				const NodeId Target = DocCommentReader::GetDocTargetOf(Syntax, Node, Tables);
				Check(Target != NoNode, "a definition lost its documentation target");
				if(std::find(Targets.begin(), Targets.end(), Target) == Targets.end()) Targets.push_back(Target);
			}
			// 異なる説明対象の数の返戻
			return Targets.size();
		}

		/**
		 * ドキュメントの論理行の共有範囲の検査関数
		 * 本文長 B と期待長 E に対し O(B + E)
		 * @param Record 本文を持つドキュメントの記録
		 * @param Expected 記法に従う論理行範囲の手期待
		 * @param Begin 元の本文での開始位置の手期待
		 * @throws std::runtime_error 論理行の範囲又は本文の共有が手期待と異なる場合
		 */
		static void CheckLogicalText(const CommentRecord &Record, const std::string_view Expected, const size_t Begin) {
			// 論理テキストの共有範囲の照合
			const std::string_view Text = DocCommentReader::GetLogicalText(Record);
			Check(
				Text == Expected && Text.data() == CommentRepository::GetOutputTextOf(Record).data() + Begin,
				"logical text is not the specified shared body range"
			);
			// 終了
			return;
		}
	};

	// 埋込ドキュメントの製品の分離経路の観測
	struct DocCommentSynchronizerAccess {
		/**
		 * 埋込ドキュメントの分離関数
		 * 本文構造の確定と製品の分離の総費用 Q に対し O(Q)
		 * @param Comments 正規の投影が分解した埋込ドキュメント
		 * @throws FormatLimitExceeded 記法の定義が無い場合
		 * @throws std::bad_alloc 本文構造又は分離片のメモリーを確保出来ない場合
		 * @throws std::length_error 本文構造又は分離片の要素数が格納先の上限を超える場合
		 */
		static void SplitEmbedded(CommentRepository &Comments) {
			// 埋込ドキュメントの本文構造の確定と分離
			Comments.SetStructure(CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>())));
			DocCommentSynchronizer::SplitEmbedded(Comments);
			// 終了
			return;
		}

		/**
		 * 製品と同じ配置で行うドキュメントの生成と補正の適用関数
		 * 中間表現・行分割・配置の費用 L と製品の生成・補正の費用 Q に対し O(L + Q)
		 * @param Syntax 正規化した構文
		 * @param Comments 同期するコメント
		 * @throws FormatLimitExceeded 中核の工程の上限を超えた場合
		 * @throws std::bad_alloc 記録又は作業表のメモリーを確保出来ない場合
		 * @throws std::length_error 記録又は作業表の要素数上限を超える場合
		 */
		static void SynchronizeRecords(const SyntaxModel &Syntax, CommentRepository &Comments) {
			// 製品と同じ配置の確定と，其の配置での生成と補正の実行
			const LaidOutCode Code = CodeLayout::Materialize(LineBreaker(128).Resolve(Canonicalizer::Build(Syntax)));
			DocCommentSynchronizer::SynchronizeRecords(Syntax, Code, Comments);
			// 終了
			return;
		}
	};

	// 製品の候補抽出を変更せず，検証ツールだけが構文の照会数を観測する関数
	struct CommentPlacerAccess {
		/**
		 * 配置候補の検査関数
		 * 製品の候補抽出の費用 Q に対し O(Q)
		 * @param Code 確定したコードの配置
		 * @param Comments 本文構造を共有する正規化済の記録
		 * @param Count 行末の配置候補の手期待の数
		 * @throws std::runtime_error 本文構造が無いか，候補の数又は種類が手期待と異なる場合
		 * @throws FormatLimitExceeded 配置の条件が製品の不変条件に反する場合
		 * @throws std::bad_alloc 候補抽出に要るメモリーを確保出来ない場合
		 * @throws std::length_error 候補又は作業表の要素数が格納先の上限を超える場合
		 * @throws std::out_of_range 照会する識別子又は位置が範囲の外の場合
		 */
		static void CheckCandidates(const LaidOutCode &Code, const CommentRepository &Comments, const size_t Count) {
			// 本文構造を共有した製品の候補抽出
			Check(Comments.GetStructure() != nullptr, "comment placement lost its shared body structure");
			std::vector<std::pair<uint32_t, uint32_t>> OpaqueRanges;
			std::vector<std::string_view> Reasons;
			const std::vector<CommentPlacer::Candidate> Candidates =
			CommentPlacer::CollectCandidates(Code, Comments, OpaqueRanges, Reasons);
			// 全ての行末コメントが同じ種別の候補に為る事の照合
			Check(Candidates.size() == Count, "nested call comments lost a placement candidate");
			for(const CommentPlacer::Candidate &Candidate : Candidates) {
				Check(Candidate.Where == CommentSlotKind::LineEnd, "a nested call comment changed its placement kind");
			}
			// 終了
			return;
		}
	};

	// 製品の規則と適用順を共有し，テストだけから個別に収集する関数
	struct SyntaxNormalizerAccess {
		using RuleFixture = SyntaxNormalizer::RuleDescriptor; // 製品規則のテスト内の参照型

		// 検査する工程の結果と記録
		struct Result {
			RewriteTrace Trace; // 正規化で生じたアンカーの移譲
		};

		/**
		 * 祖先の直接探索の停止位置と共有表からの独立の検査関数
		 * 構文ノード数 N，照会する祖先の総数 H と優先順位の照会費用 P に対し O(N + H + P)
		 * @param Syntax 最上位の式だけを持つ構文
		 * @param Nodes 探索を始める括弧
		 * @throws std::runtime_error 停止位置が根でないか，共有表を生成した場合
		 * @throws std::bad_alloc 優先順位の照会のメモリーを確保出来ない場合
		 * @throws std::length_error 優先順位の照会の要素数上限を超える場合
		 * @throws std::out_of_range ノードの識別子が範囲外の場合
		 */
		static void CheckDirectParenAncestors(const SyntaxModel &Syntax, const std::span<const NodeId> Nodes) {
			// 直接探索の停止位置の照合
			const SyntaxNormalizer Normalizer;
			Normalizer.PrepareParenAncestors(Syntax);
			for(const NodeId Node : Nodes) {
				const SyntaxNormalizer::ParenAncestorBoundary Found =
				Normalizer.FindParenAncestor(Syntax, Node, SyntaxNormalizer::ParenAncestorKind::BareStatement);
				Check(
					Found.IsKnown && Found.Parent == Syntax.GetRoot() && Syntax.GetParentOf(Found.Child) == Syntax.GetRoot(),
					"direct parenthesis ancestry lost the top-level statement boundary"
				);
			}
			Check(
				Normalizer.ParenAncestors.Tables.empty() && Normalizer.ParenAncestors.Replacements.empty(),
				"direct parenthesis ancestry allocated a whole-model cache"
			);
			// 停止条件を共有する２経路の結果も全区分で照合する
			for(size_t Kind = 0; Kind < static_cast<size_t>(SyntaxNormalizer::ParenAncestorKind::Count); ++Kind) {
				for(const NodeId Node : Nodes) {
					const SyntaxNormalizer::ParenAncestorKind Wanted = static_cast<SyntaxNormalizer::ParenAncestorKind>(Kind);
					const SyntaxNormalizer::ParenAncestorBoundary Direct = Normalizer.FindParenAncestor(Syntax, Node, Wanted);
					const SyntaxNormalizer::ParenAncestorBoundary Shared = Normalizer.GetParenAncestorOf(Syntax, Node, Wanted);
					Check(
						Direct.Child == Shared.Child && Direct.Parent == Shared.Parent && Direct.IsKnown == Shared.IsKnown,
						"direct and shared parenthesis ancestry disagree"
					);
				}
			}
			// 終了
			return;
		}

		/**
		 * 束縛の利用集合の構築数の観測関数
		 * O(1)
		 * @param Syntax 観測する構文
		 * @return 共有する束縛領域の個数
		 */
		static size_t GetBindingRegionCount(const SyntaxModel &Syntax) {
			return Syntax.BindingRegions.Count;
		}

		/**
		 * 呼出先の構造の表の保持数の観測関数
		 * O(1)
		 * @param Syntax 観測する構文
		 * @return 呼出先の表の容量と記録数
		 */
		static std::pair<size_t, size_t> GetCalleeStorage(const SyntaxModel &Syntax) {
			// 葉だけの照会に依る未使用の表の生成の検査
			return { Syntax.Callees.size(), Syntax.LiveCallees };
		}

		/**
		 * 単純な末尾判定と詳細な終端の要約の照合関数
		 * 本体の走査量 S と詳細判定の総費用 Q に対し O(S + Q)
		 * @param Syntax 受理した構文
		 * @param Function 通常関数の候補
		 * @throws std::runtime_error 単純な判定が詳細な判定と異なる場合
		 * @throws std::bad_alloc 判定の作業列又は事実を確保出来ない場合
		 * @throws std::length_error 作業列又は事実の上限を超える場合
		 * @throws std::out_of_range ノード又は事実の番号が表に無い場合
		 */
		static void CheckSimpleEndReach(const SyntaxModel &Syntax, const NodeId Function) {
			// 通常関数の末尾と単純な判定の取得
			const ControlFlow Simple(Syntax);
			const std::optional<FunctionEnd> End = Simple.ClassifyFunction(Function);
			// 単純な判定の対象でない関数の終了
			if(!End || !Simple.GetSimpleEndReach(End->Stmts)) return;
			const EndReachability Actual = Simple.EndReach(Function, *End);
			ControlFlow Detailed(Syntax);
			// 共有表への空の結果で単純な判定だけを省き，通常の詳細合成を使う
			Detailed.SimpleBody = End->Stmts;
			Detailed.SimpleReach = std::nullopt;
			Check(Actual == Detailed.EndReach(Function, *End), "simple reach differs from detailed termination");
			// 終了
			return;
		}

		/**
		 * ノード表と子列の共有メモリーの検査関数
		 * ノード数 N に対し O(N)
		 * @param Syntax 観測する構文モデル
		 * @throws std::runtime_error 子列のリソースがノード表の所有者と異なる場合
		 */
		static void CheckNodeStorage(const SyntaxModel &Syntax) {
			// ノード毎の子列のメモリーの検査
			const std::shared_ptr<SyntaxModel::NodeMemory> Storage = Syntax.Nodes.get_allocator().Storage;
			for(const SyntaxNode &Node : Syntax.Nodes) {
				Check(Node.Children.get_allocator().resource() == &Storage->Children, "projected children escaped pooled storage");
			}
			// 終了
			return;
		}

		/**
		 * 比較名の表が所有するテキスト量の取得関数
		 * 登録した名前数 K に対し O(K)
		 * @param Syntax 名前を投影済の構文
		 * @return 比較名の総バイト数
		 */
		static size_t GetComparisonNameBytes(const SyntaxModel &Syntax) {
			// 比較名の保持量の集計
			size_t Bytes = 0;
			for(const std::string &Name : Syntax.CmpNames) Bytes += Name.size();
			// 共有した名前表の保持量の返戻
			return Bytes;
		}

		/**
		 * 役割の位置列の格納数の観測関数
		 * O(1)
		 * @param Syntax 役割インデックスを構築済の構文
		 * @return 共有する位置列の要素数とノード毎の範囲数
		 */
		static std::pair<size_t, size_t> GetRoleStorage(const SyntaxModel &Syntax) {
			// 平坦な位置列とノード毎の範囲の格納数の返戻
			return { Syntax.IndexedPositions.size(), Syntax.IndexedPositionRanges.size() };
		}

		/**
		 * 規則候補の構文順を直接照合する取得関数
		 * 候補数 K，今回と前回の祖先数 P と追加ノード数 A に対し O(K + P log(P + 1) + A)
		 * @param Syntax 構文モデル
		 * @param Found 重複・除去済の候補を含む列
		 * @param Normalizer 同じ整列の作業枠を再使用する正規化
		 * @return 現在の木に接続する構文順の候補
		 * @throws std::bad_alloc 作業列を確保出来ない場合
		 * @throws std::length_error 作業列の上限を超える場合
		 * @throws std::out_of_range 候補の識別子が表に無い場合
		 */
		static std::vector<NodeId> SortCandidates(
			const SyntaxModel &Syntax,
			const std::vector<NodeId> &Found,
			const SyntaxNormalizer &Normalizer
		) {
			// 現在の規則候補の返戻
			return Normalizer.SortInDocOrder(Syntax, Found);
		}

		/**
		 * 整列の再使用可能な作業枠の観測関数
		 * O(1)
		 * @param Normalizer 整列を実行した正規化
		 * @return ノード枠数と各作業列の容量
		 */
		static std::array<size_t, 4> GetOrderStorage(const SyntaxNormalizer &Normalizer) {
			// 整列の作業枠の格納数と容量の返戻
			return {
				Normalizer.DocOrder.Paths.size(),
				Normalizer.DocOrder.Paths.capacity(),
				Normalizer.DocOrder.Visited.capacity(),
				Normalizer.DocOrder.Missing.capacity()
			};
		}

		/**
		 * 製品規則表の取得関数
		 * 初回は規則数 R に対し O(R)，以後は O(1)
		 * @return 製品規則表
		 * @throws std::bad_alloc 規則表のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 */
		static const std::vector<RuleFixture> &GetFixtureRules() {
			// 製品規則表の返戻
			return SyntaxNormalizer::GetRules();
		}

		/**
		 * 固定識別名に依る製品規則の取得関数
		 * 規則数 R に対し O(R)
		 * @param Name 固定の規則名
		 * @return 製品の規則
		 * @throws std::runtime_error 規則が存在しない場合
		 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 */
		static const RuleFixture &GetFixtureRule(const std::string_view Name) {
			// 一致する規則の返戻
			for(const RuleFixture &Rule : GetFixtureRules()) if(Rule.Name == Name) return Rule;
			throw std::runtime_error("a named normalization rule is missing");
		}

		/**
		 * 呼出の供給値と未確定の状態の観測関数
		 * 呼出先と供給値の照会費用 Q に対し O(Q)
		 * @param Flow 現在の制御の流れ
		 * @param Call 調べる呼出
		 * @return 解決した名前と未確定の有無
		 * @throws std::bad_alloc 呼出先又は名前を確保出来ない場合
		 * @throws std::length_error 呼出先又は名前の要素数上限を超える場合
		 * @throws std::out_of_range 照会するノードがノード表に無い場合
		 */
		static std::pair<std::string, bool> GetCallResolution(const ControlFlow &Flow, const NodeId Call) {
			const std::shared_ptr<const ReferenceFacts> &Reference = Flow.Syntax.GetNode(Call).Facts.GetExtra().Reference;
			return Reference ? std::pair(Reference->Name, Reference->IsUnknown) : std::pair(std::string(), false);
		}

		/**
		 * 単純な通常完了で省略する表の大きさの取得関数
		 * O(1)
		 * @param Flow 調べる制御フロー
		 * @return 終端の要約数と名前の範囲数
		 */
		static std::pair<size_t, size_t> GetDetailedFlowStorage(const ControlFlow &Flow) {
			// 使用済の表の大きさの返戻
			return { Flow.Terminations.Known.Entries.size() + Flow.Terminations.Known.Additional.size(), Flow.Syntax.BindingScopes.Count };
		}

		/**
		 * 名前の位置を必要時だけ収集する表の観測関数
		 * 導入名数 M と選択した名前の宣言数 D に対し O(M + D)
		 * @param Flow 調べる制御フロー
		 * @param Scope 導入を調べる有効範囲
		 * @param Text 位置を読む名前（空なら位置を読まない）
		 * @return 導入名数と構築済の位置の表の数
		 * @throws std::bad_alloc 導入又は位置の表を確保出来ない場合
		 * @throws std::length_error 導入又は位置の表が上限を超える場合
		 * @throws std::out_of_range 参照する名前又は範囲が表に無い場合
		 */
		static std::pair<size_t, size_t> GetCallablePositionDemand(
			const ControlFlow &Flow,
			const NodeId Scope,
			const std::string_view Text
		) {
			// 指定した可視名の照会と共有表の構築
			const ControlFlow::CallableNameOwner Index = Flow.GetCallableNamesOf(Scope);
			if(!Text.empty()) for(const std::pair<const uint32_t, std::vector<ControlFlow::CallableIntroduction>> &Entry : Index->Names) {
				if(Flow.Syntax.GetCmpNameView(Entry.second.front().Name) == Text) {
					Flow.Syntax.GetBindingSourcePositions(*Index, Entry.first);
					break;
				}
			}
			// 導入だけの照会と位置を使う照会を区別した保持数の返戻
			return { Index->Names.size(), Index->Positions.size() };
		}

		/**
		 * 脱出インデックスの共有メモリーと作業列の観測関数
		 * 所有範囲の数 F，判定範囲の数 S，ノード記録数 N に対し O(F + S + N)
		 * @param Flow 調べる制御フロー
		 * @param Identity 単一の所有範囲のインデックス・根の記録・脱出事象列・作業列のアドレスの格納先（不要なら無）
		 * @return 所有範囲数・ノード記録数・作業列容量・集計済の最小深さの数・脱出事象数・判定範囲数
		 * @throws std::runtime_error 表が別のメモリーを使うか，作業列に未処理の要素が残る場合
		 * @throws std::out_of_range 単一の所有範囲の根の記録が無い場合
		 */
		static std::array<size_t, 6> GetLoopExitStorage(const ControlFlow &Flow, std::array<const void *, 4> *Identity = nullptr) {
			// ループの脱出先の共有表と保持量の集計
			std::array<size_t, 6> Result { Flow.LoopExits.size(), 0, 0, 0, 0, 0 };
			if(Identity) Identity->fill(nullptr);
			for(const std::pair<const NodeId, ControlFlow::LoopExitIdx> &Entry : Flow.LoopExits) {
				const ControlFlow::LoopExitIdx &Idx = Entry.second;
				if(Identity && Flow.LoopExits.size() == 1) {
					*Identity = { &Idx, &Idx.Nodes.at(Flow.GetLoopExitPosition(Idx, Idx.Root)), Idx.Events.data(), Idx.Pending.data() };
				}
				const std::pmr::memory_resource *const Storage = &Idx.Storage;
				Check(
					Idx.Nodes.get_allocator().resource() == Storage && Idx.SwitchParents.get_allocator().resource() == Storage &&
					Idx.Events.get_allocator().resource() == Storage && Idx.AdditionalMin.get_allocator().resource() == Storage &&
					Idx.Pending.get_allocator().resource() == Storage,
					"loop exit storage did not share its owner's memory"
				);
				Check(Idx.Pending.empty(), "loop exit scratch retained pending work");
				Result[1] += Idx.Nodes.size();
				Result[2] += Idx.Pending.capacity();
				for(const ControlFlow::LoopExitIdx::NodeRecord &Record : Idx.Nodes) if(Record.PlainMin.has_value()) ++Result[3];
				Result[4] += Idx.Events.size();
				Result[5] += Idx.AdditionalMin.size();
				for(const ControlFlow::LoopExitIdx::NodeRecord &Record : Idx.Nodes) Result[5] += Record.Minimum.has_value();
			}
			// 同じ所有範囲の記録数と再使用する容量の返戻
			return Result;
		}

		/**
		 * 書換通知を製品と共有する制御フローの取得関数
		 * @param Syntax テスト内の構文
		 * @return 当該モデルが所有する制御フロー
		 * @throws std::bad_alloc 共有する制御フローを確保出来ない場合
		 */
		static const ControlFlow &GetSharedFlow(SyntaxModel &Syntax) {
			if(!Syntax.Normalization.FlowFacts) Syntax.Normalization.FlowFacts = std::make_shared<ControlFlow>(Syntax);
			// 書換で失効する事実の返戻
			return *Syntax.Normalization.FlowFacts;
		}

		/**
		 * 同じ側の制御フローへの構造変更通知関数
		 * 変更部分木のノード数 N，祖先深度 H と失効する事実数 F に対し O(N + H + F)
		 * @param Flow 対象モデルの制御フロー
		 * @param Node 変更部分木の根
		 * @throws std::bad_alloc 失効する名前の作業列を確保出来ない場合
		 * @throws std::length_error 作業列の要素数上限を超える場合
		 * @throws std::out_of_range 対象ノードがモデルに無い場合
		 */
		static void InvalidateFlowStructure(const ControlFlow &Flow, const NodeId Node) {
			// 共有する制御フローの無効化
			Flow.Invalidate(Node, true);
			// 終了
			return;
		}

		/**
		 * 実引数の共有要約の未確定性の取得関数
		 * 初回はトークン数 N に対し O(N)，再照会は O(1)
		 * @param Flow 対象の制御フロー
		 * @param Node マクロの実引数のトークン列
		 * @return 未確定な制御移動が有れば `true`
		 * @throws std::bad_alloc 要約又は作業列を確保出来ない場合
		 * @throws std::length_error 要約の列の要素数上限を超える場合
		 * @throws std::out_of_range ノード又は子の要約が表に無い場合
		 */
		static bool HasUnknownMacroArguments(const ControlFlow &Flow, const NodeId Node) {
			// 両方の製品経路が使う要約の返戻
			return static_cast<bool>(Flow.GetMacroArguments(Node).Effects & ControlFlow::UnknownExitEffect);
		}

		/**
		 * 観測が比較する実事実の変更関数
		 * 編集関数の費用 Q に対し O(Q)
		 * @param Syntax テスト内の独立した構文
		 * @param Node 変更するノード
		 * @param Edit 観測の反例を作る編集
		 * @throws std::out_of_range ノードが表に無い場合
		 */
		static void EditObservationFact(SyntaxModel &Syntax, const NodeId Node, const std::function<void(SyntaxFacts &)> &Edit) {
			// 観測が比較する実事実の変更
			Edit(Syntax.Nodes.at(Node).Facts);
			// 終了
			return;
		}

		/**
		 * 観測用の固定契約の取得関数
		 * 固定契約の列の要素数 N に対し O(N)
		 * @param Syntax テスト内の構文
		 * @param Node 契約を取得するノード
		 * @return 構文が参照する固定契約のコピー
		 * @throws std::bad_alloc 固定契約のコピーのメモリーを確保出来ない場合
		 * @throws std::length_error 固定契約の列の要素数上限を超える場合
		 */
		static KindDef GetObservationKind(const SyntaxModel &Syntax, const NodeId Node) {
			// `friend` の入口から取得した固定契約のコピーの返戻
			return *Syntax.GetDefOf(Node);
		}

		/**
		 * 観測用の固定契約の差替関数
		 * O(1)
		 * @param Syntax テスト内の独立した構文
		 * @param Node 契約を変えるノード
		 * @param Def 観測の終了迄生存する固定契約
		 * @throws std::out_of_range ノードが表に無い場合
		 */
		static void SetObservationKind(SyntaxModel &Syntax, const NodeId Node, const KindDef &Def) {
			// テスト内で生存する固定契約の参照の設定
			Syntax.Nodes.at(Node).Kind.Def = &Def;
			// 終了
			return;
		}

		/**
		 * 構造を保つ観測専用のノード番号の移動関数
		 * 未使用のノードを前へ加え，観測が読む親子と導入先の番号だけを合わせる
		 * ノード数 N と子の総数 C に対し O(N + C)
		 * @param Syntax 観測だけに使うテスト内の構文
		 * @throws std::bad_alloc ノード表のメモリーを確保出来ない場合
		 * @throws std::length_error ノード表の要素数上限を超える場合
		 */
		static void ShiftObservationNodes(SyntaxModel &Syntax) {
			// ノード番号の移動と事実の対応の検査
			// 未使用の先頭を加えても，木の前順と事実の構造上の対応は変わらない
			Syntax.Nodes.emplace_front();
			if(!Syntax.InsertedNodes.empty()) Syntax.InsertedNodes.insert(Syntax.InsertedNodes.begin(), false);
			for(size_t Idx = 1; Idx < Syntax.Nodes.size(); ++Idx) {
				SyntaxNode &Node = Syntax.Nodes[Idx];
				if(Node.Parent != NoNode) ++Node.Parent;
				if(Node.Facts.GetExtra().ImportScope != NoNode) ++Node.Facts.EditExtra().ImportScope;
				for(NodeId &Child : Node.Children) ++Child;
			}
			++Syntax.Root;
			// 終了
			return;
		}

		/**
		 * 投影だけで変更ノードの記録を残したかの観測関数
		 * O(1)
		 * @param Syntax 投影直後の構文
		 * @return 変更ノードの記録が空なら `true`
		 */
		static bool HasEmptyProjectionTouches(const SyntaxModel &Syntax) {
			// 投影後の変更記録の空判定の返戻
			return Syntax.LastTouched.empty();
		}

		/**
		 * 根のエラー祖先を独立に設定するテスト関数
		 * O(1)
		 * @param Syntax 正常な子孫を持つ投影済の構文
		 * @param Error 此のテスト中に保持するエラーの種別
		 */
		static void SetErrorAncestor(SyntaxModel &Syntax, const KindDef &Error) {
			// 根のエラー祖先を独立に設定するテスト
			Syntax.Nodes[Syntax.Root].Kind.Def = &Error;
			// 終了
			return;
		}

		/**
		 * 通常関数の返戻計画の収集関数
		 * 制御の流れの判定量 Q に対し O(Q)
		 * @param Syntax 構文モデル
		 * @param Function 対象関数
		 * @return 返戻計画
		 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
		 */
		static RewritePlan CollectExplicitReturns(SyntaxModel &Syntax, const NodeId Function) {
			// 明示的な返戻の補完計画の収集
			SyntaxNormalizer Normalizer;
			RewritePlan Plan;
			Normalizer.CollectExplicitReturnNode(Syntax, Function, Plan);
			// 返戻計画の返戻
			return Plan;
		}

		/**
		 * 不変指定だけの収集関数
		 * 束縛候補と其の判定量 Q に対し O(Q)
		 * @param Syntax 役割インデックスを構築済の構文モデル
		 * @return 不変指定する宣言子と書換計画
		 * @throws std::bad_alloc 候補又は計画のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
		 */
		static std::pair<std::unordered_set<NodeId>, RewritePlan> CollectImmutableCandidates(SyntaxModel &Syntax) {
			// 不変の束縛と書換計画の収集
			SyntaxNormalizer Normalizer;
			RewritePlan Plan;
			// 宣言子と書換計画の返戻
			return { Normalizer.CollectImmutableBindings(Syntax, Plan), std::move(Plan) };
		}

		/**
		 * １つの製品規則の実行関数
		 * 規則の対象選択と収集・適用の総量 Q に対し O(Q)
		 * @param Syntax 構文モデル
		 * @param Rule 実行する規則
		 * @return 適用した書換の有無
		 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
		 * @throws ProcessingInterrupted 処理の中断を要求済の場合
		 */
		static size_t RunIndividualRule(SyntaxModel &Syntax, const RuleFixture &Rule) {
			// １つの製品規則の実行
			Syntax.BuildRoleIdx();
			SyntaxNormalizer Normalizer;
			Syntax.LastTouched.clear();
			RewriteTrace Trace;
			Normalizer.RunRule(Syntax, Rule, true, Trace);
			// 適用した書換の有無の返戻
			return !Trace.Transfers.empty() || !Syntax.LastTouched.empty();
		}

		/**
		 * 型保持条件と型宣言の語の独立を検査する固定定義の差替関数
		 * 呼出側はモデルを破棄する迄固定定義を保持する
		 * @param Syntax 構文モデル
		 * @param Rules 差替後の固定定義
		 */
		static void SetRules(SyntaxModel &Syntax, const SyntaxRules &Rules) {
			// 既存の構文への固定定義の設定
			// 既に投影した構文へ別の固定定義を設定する
			Syntax.Def = &Rules;
			// 終了
			return;
		}

		/**
		 * 製品の１回の正規化の実行関数
		 * 正規化の総費用 Q に対し O(Q)
		 * @param Syntax 構文モデル
		 * @return アンカーの移譲
		 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
		 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
		 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
		 * @throws ProcessingInterrupted 処理の中断を要求済の場合
		 */
		static Result Run(SyntaxModel &Syntax) {
			// アンカーの移譲の返戻
			return { SyntaxNormalizer().Normalize(Syntax) };
		}
	};
} // namespace Core

/**
 * 正規の入力経路での構文の投影関数
 * 入力処理・解析・投影の費用 Q に対し O(Q)
 * @param Lang 原文の言語
 * @param Src 解析・投影する原文
 * @return 原文と解析結果を所有しない独自のノード表と検証データ
 * @throws std::runtime_error 入力を受理出来ない場合
 * @throws FormatLimitExceeded 入力の処理・解析・投影の上限を超えた場合
 * @throws std::bad_alloc 入力・解析結果又は投影する構文表の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static Core::ProjectionResult ProjectWithCtx(const ::Lang Lang, const std::string &Src) {
	// 入力の表現とパーサーの読違の正規化
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
	InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
	Check(Normalized.Reason == FailureReason::None, "valid input was rejected before parsing", Src.c_str());
	ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
	Check(Input.Decision == ParseDecision::Continue, "valid input was rejected during adaptation", Src.c_str());
	// 受理した解析結果から独自の構文表への投影
	const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
	Check(Parsed.GetParseDecision() == ParseDecision::Continue, "valid input was rejected during parsing", Src.c_str());
	// 入力と解析結果の寿命から独立した構文表の取得
	Core::ProjectionResult Projected = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
	Check(
		Core::SyntaxNormalizerAccess::HasEmptyProjectionTouches(Projected.Syntax),
		"projection retained a normalization change record"
	);
	// 投影結果の返戻
	return Projected;
}

/**
 * 診断の手ソースの投影関数
 * 入力処理・修復・投影の総費用 Q に対し O(Q)
 * @param Lang テストケースの言語
 * @param Src 投影する手ソース
 * @return 投影した構文とコメント
 * @throws std::runtime_error 手ソースの読取又は修復が失敗した場合
 * @throws FormatLimitExceeded 入力処理・修復・投影の上限を超えた場合
 * @throws std::bad_alloc テキスト又は投影の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static Core::ProjectionResult ProjectDiagnosticCase(const ::Lang Lang, const std::string &Src) {
	// 診断用の入力の正規化と適応
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
	InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
	Check(Normalized.Reason == FailureReason::None, "a diagnostic fixture failed normalization");
	ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
	Check(Input.Decision == ParseDecision::Continue, "a diagnostic fixture failed reading or repair");
	Input.ShouldLint = true;
	const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
	Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a diagnostic fixture failed parsing");
	// 投影結果の返戻
	return Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
}

// 中核の工程を通した診断の手ソース
struct DiagnosticRun {
	std::shared_ptr<Core::SyntaxModel> Syntax; // 正規化した構文
	std::shared_ptr<const LaidOutCode> Code; // 確定したコード
	Core::CommentRepository Comments; // 同期・本文正規化済のコメント
	CommentPlacementPlan Plan; // 配置計画
	std::string Text; // 最終テキスト
};

/**
 * 手ソースへ製品と同じ中核の工程を適用する関数
 * 静的解析だけが読む事実は製品と同じく投影で記録する
 * 中核の工程の総費用 Q に対し O(Q)
 * @param Lang テストケースの言語
 * @param Src 手ソース
 * @return 構文・コード・コメント・配置計画と最終テキスト
 * @throws std::runtime_error 手ソースの投影が失敗した場合
 * @throws FormatLimitExceeded 中核の工程の上限を超えた場合
 * @throws std::bad_alloc 中核の工程のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static DiagnosticRun RunDiagnosticCase(const ::Lang Lang, const std::string &Src) {
	// 投影・正規化・中間表現・行分割・配置の確定
	Core::ProjectionResult Projection = ProjectDiagnosticCase(Lang, Src);
	Projection.Comments.Remap(Core::SyntaxNormalizer().Normalize(Projection.Syntax));
	std::shared_ptr<Core::SyntaxModel> Syntax = std::make_shared<Core::SyntaxModel>(std::move(Projection.Syntax));
	Core::FormatIR IR = Core::Canonicalizer::Build(*Syntax);
	const std::shared_ptr<const LaidOutCode> Code =
	std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(std::move(IR))));
	// ドキュメントの同期・本文の正規化・配置と最終テキスト
	Core::DocCommentSynchronizer::Synchronize(*Syntax, *Code, Projection.Comments);
	CommentNormalizer::Normalize(*Code, Projection.Comments);
	std::unordered_map<Core::NodeId, std::vector<std::string_view>> DropReasons;
	CommentPlacementPlan Plan = Core::CommentPlacer::Place(*Code, Projection.Comments, DropReasons);
	std::string Text = OutputFinalizer::Finalize(*Code, Plan, OutputEncoding());
	// 各工程の所有結果の返戻
	return { std::move(Syntax), Code, std::move(Projection.Comments), std::move(Plan), std::move(Text) };
}

/**
 * 検証データを要しないテストの構文表の投影関数
 * 入力処理・解析・投影の費用 Q に対し O(Q)
 * @param Lang 原文の言語
 * @param Src 投影する原文
 * @return パーサーから独立した構文表
 * @throws std::runtime_error 入力を受理出来ない場合
 * @throws FormatLimitExceeded 入力の処理・解析・投影の上限を超えた場合
 * @throws std::bad_alloc 入力・解析結果又は投影する構文表の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static Core::SyntaxModel Project(const ::Lang Lang, const std::string &Src) {
	// 検証データを除いた独立したノード表の返戻
	return ProjectWithCtx(Lang, Src).Syntax;
}

/**
 * 公開のノード表からの役割の観測関数
 * 正規化中だけ有効な候補インデックスを使わず，投影直後と正規化後の両方を観測する
 * ノード表の大きさ N に対し期待値 O(N)
 * @param Syntax 観測するノード表
 * @param Role 集めるノードの役割
 * @return 指定した役割を持つ現存ノードの並び
 * @throws std::bad_alloc 現存ノードの並び又は収集中の事実のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
static std::vector<Core::NodeId> GetNodesWithRole(const Core::SyntaxModel &Syntax, const Core::Role Role) {
	// 除かれたノードを除外した全ノードの観測
	std::vector<Core::NodeId> Nodes;
	for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(!Syntax.IsRemovedNode(Id) && Syntax.Is(Id, Role)) {
		Nodes.push_back(Id);
	}
	// 役割を持つ現存ノードの返戻
	return Nodes;
}

// 構文順に対応するノードの双方向の表（投影直後と正規化後は別々に作る）
struct NodeCorrespondence {
	std::unordered_map<Core::NodeId, Core::NodeId> LeftToRight; // 左側から右側へのノードの対応
	std::unordered_map<Core::NodeId, Core::NodeId> RightToLeft; // 右側から左側へのノードの対応

	/**
	 * ノードが登録した対応かの判定関数
	 * O(1)
	 * @param Left 左側のノード（ノード無も可）
	 * @param Right 右側のノード（ノード無も可）
	 * @return 対応が登録済か，両方がノード無なら `true`
	 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
	 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
	 */
	bool IsPaired(const Core::NodeId Left, const Core::NodeId Right) const {
		// ノード無の対応の返戻
		if(Left == Core::NoNode || Right == Core::NoNode) return Left == Right;
		const std::unordered_map<Core::NodeId, Core::NodeId>::const_iterator Found = LeftToRight.find(Left);
		// 番号の偶然の一致を用いない，登録した対応の返戻
		return Found != LeftToRight.end() && Found->second == Right;
	}
};

/**
 * 所有する子の変更不能なコードの比較関数
 * 断片数 F，逐語境界数 V，テキストの長さ B に対し O(F + V + B)
 * @param Left 左側の子のコード
 * @param Right 右側の子のコード
 * @return 子の全断片・逐語境界及び終端契約が一致すれば `true`
 */
static bool IsSameOwnedCode(const LaidOutCode &Left, const LaidOutCode &Right) {
	// 比較する所有領域の断片列の取得
	const std::span<const CodeFragment> First = Left.GetFragments(), Second = Right.GetFragments();
	// 断片数と逐語境界及び終端契約が異なる事の返戻
	if(
		First.size() != Second.size() || Left.GetAnchors().VerbatimBreaks != Right.GetAnchors().VerbatimBreaks ||
		Left.GetAnchors().FragmentTabs != Right.GetAnchors().FragmentTabs ||
		Left.GetEnding().DoesEndWithNewline != Right.GetEnding().DoesEndWithNewline
	) return false;
	for(size_t Idx = 0; Idx < First.size(); ++Idx) {
		// 断片の位置・空行又はテキストが異なる事の返戻
		if(
			First[Idx].Start != Second[Idx].Start || First[Idx].End != Second[Idx].End || First[Idx].IsBlank != Second[Idx].IsBlank ||
			First[Idx].Text != Second[Idx].Text
		) return false;
	}
	// 子の現在のコードの一致の返戻
	return true;
}

/**
 * 構造上対応する名前の束縛事実の比較関数
 * O(1)
 * @param Left 左側の束縛
 * @param Right 右側の束縛
 * @param Nodes 現存する全ノードの構造の対応
 * @return 導入先・範囲・利用の事実が対応して居れば `true`
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static bool IsSameBinding(const Core::BindingFact &Left, const Core::BindingFact &Right, const NodeCorrespondence &Nodes) {
	// 番号の一致に依らない束縛事実の一致の返戻
	return Nodes.IsPaired(Left.Decl, Right.Decl) && Nodes.IsPaired(Left.Scope, Right.Scope) && Left.IsDecl == Right.IsDecl &&
	Left.IsWrite == Right.IsWrite && Left.IsCapture == Right.IsCapture && Left.IsUncertain == Right.IsUncertain &&
	Left.Namespace == Right.Namespace;
}

/**
 * 現在のノード表を比較する関数
 * 書換の控え・要約・候補インデックスを比較元に使わず，現存する値を全て読む
 * 現存ノード数 N とトークン・境界・所有領域のバイト数 B に対し O(N + B)，束縛の収集量を加算する
 * @param Left 左側の構文
 * @param Right 右側の構文
 * @param Correspondence 一致した場合に返す現在のノードの対応（不一致なら空）
 * @return 構文上対応するノードが同じ構造・事実・トークンを持つなら `true`
 * @throws std::bad_alloc ノードの対応・走査列又は束縛の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static bool IsSameSyntax(const Core::SyntaxModel &Left, const Core::SyntaxModel &Right, NodeCorrespondence &Correspondence) {
	// 現在のノード表の比較
	Correspondence = {};
	NodeCorrespondence Cur;
	// 除去履歴を含む表の大きさでなく，根から構文順に対応する現存ノードの比較
	for(std::vector<std::pair<Core::NodeId, Core::NodeId>> Pending { { Left.GetRoot(), Right.GetRoot() } }; !Pending.empty();) {
		const std::pair<Core::NodeId, Core::NodeId> Pair = Pending.back();
		const Core::NodeId LeftId = Pair.first, RightId = Pair.second;
		Pending.pop_back();
		// 除去済のノード又は重複した対応の返戻
		if(
			Left.IsRemovedNode(LeftId) || Right.IsRemovedNode(RightId) || !Cur.LeftToRight.emplace(LeftId, RightId).second ||
			!Cur.RightToLeft.emplace(RightId, LeftId).second
		) return false;
		const Core::SyntaxNode &LeftNode = Left.GetNode(LeftId), &RightNode = Right.GetNode(RightId);
		// 現在の種別・トークン・構造が異なる事の返戻
		if(
			LeftNode.Kind.Def != RightNode.Kind.Def || LeftNode.Fields != RightNode.Fields ||
			!Cur.IsPaired(LeftNode.Parent, RightNode.Parent) || LeftNode.Idx != RightNode.Idx ||
			Left.IsInsertedNode(LeftId) != Right.IsInsertedNode(RightId) || LeftNode.Lexeme != RightNode.Lexeme ||
			LeftNode.Children.size() != RightNode.Children.size()
		) return false;
		const Core::SyntaxFacts &LeftFacts = LeftNode.Facts, &RightFacts = RightNode.Facts;
		// 現在の構文事実が異なる事の返戻
		if(
			LeftFacts.BlankKey != RightFacts.BlankKey || LeftFacts.Constraints != RightFacts.Constraints ||
			LeftFacts.TokenSpacing != RightFacts.TokenSpacing || LeftFacts.DoesDiscardBinding != RightFacts.DoesDiscardBinding ||
			LeftFacts.CanReassignExistingBinding != RightFacts.CanReassignExistingBinding ||
			LeftFacts.HasFalseName != RightFacts.HasFalseName || LeftFacts.HasTrueName != RightFacts.HasTrueName ||
			static_cast<bool>(LeftFacts.NameIdx) != static_cast<bool>(RightFacts.NameIdx) ||
			LeftFacts.NameIdx && Left.GetCmpName(LeftId) != Right.GetCmpName(RightId)
		) return false;
		const std::span<const Core::SemanticBoundary> First = LeftFacts.GetExtra().Boundaries.GetView(),
		Second = RightFacts.GetExtra().Boundaries.GetView();
		// 境界の数が異なる事の返戻
		if(First.size() != Second.size()) return false;
		for(size_t Idx = 0; Idx < First.size(); ++Idx) {
			// 意味境界の値が異なる事の返戻
			if(
				First[Idx].Before != Second[Idx].Before || First[Idx].Kind != Second[Idx].Kind || First[Idx].Gap != Second[Idx].Gap ||
				First[Idx].Src != Second[Idx].Src
			) return false;
		}
		// 所有領域の有無又は現在の値が異なる事の返戻
		if(
			const Core::OwnedRegion *const LeftRegion = Left.GetRegionOf(LeftId), *const RightRegion = Right.GetRegionOf(RightId);
			static_cast<bool>(LeftRegion) != static_cast<bool>(RightRegion) ||
			LeftRegion && !IsSameOwnedCode(*LeftRegion->Code, *RightRegion->Code)
		) return false;
		for(size_t i = LeftNode.Children.size(); i--;) Pending.emplace_back(LeftNode.Children[i], RightNode.Children[i]);
	}
	// 全ノードの対応を定めてから，前方の宣言・範囲の参照する束縛も照合
	for(const std::pair<const Core::NodeId, Core::NodeId> &Pair : Cur.LeftToRight) {
		const Core::NodeId LeftId = Pair.first, RightId = Pair.second;
		// 導入先・捕捉・書込が異なる事の返戻
		if(
			const Core::BindingFact FirstBinding = Left.GetBindingFact(LeftId);
			!IsSameBinding(FirstBinding, Right.GetBindingFact(RightId), Cur) || FirstBinding.IsDecl &&
			(Left.HasBindingWrite(LeftId) != Right.HasBindingWrite(RightId) || Left.HasBindingRef(LeftId) != Right.HasBindingRef(RightId))
		) return false;
	}
	Correspondence = std::move(Cur);
	// 現存する構文の一致の返戻
	return true;
}

/**
 * 修飾した呼出・参照・宣言の名前の保持量と照会を検査する関数
 * 内側の接尾名を別々に保持せず，完全名と単純名の両方を保つ
 * 倍増する各入力の投影と照会の総費用 Q に対し O(Q)
 * @throws std::runtime_error 比較名の保持量が線形の上限を超えるか，完全名を失った場合
 * @throws std::bad_alloc 入力・構文又は観測のメモリーを確保出来ない場合
 * @throws std::length_error 入力又は構文の要素数上限を超える場合
 * @throws std::out_of_range ノード又は名前番号が表に無い場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::system_error 入出力又は並列実行の準備が失敗する場合
 */
static void CheckQualifiedNameProjection() {
	// 定義と参照の記号の違いを除いたラベル名の投影の照合
	struct LabelFixture {
		::Lang::ID Lang; // テストケースの言語
		const char *Src; // 手書の入力
		std::string_view Name; // 記号を除いた名前の手期待
		size_t Count; // 名前を投影するラベルのノード数の手期待
	};
	constexpr LabelFixture Labels[] {
		{ Lang::Rust, "fn alpha(){'outer:loop{break 'outer;}}", "outer", 2 },
		{ Lang::Kotlin, "fun Alpha(){Outer@ while(true){break@Outer}}", "Outer", 2 },
		{ Lang::Swift, "func alpha(){outer:while true{break outer}}", "outer", 1 }
	};
	for(const LabelFixture &Input : Labels) {
		const Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Input.Src);
		size_t Count = 0;
		for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(Syntax.Is(Id, Core::Role::Label)) {
			Check(Syntax.GetCmpNameView(Id) == Input.Name, "a label retained its notation in its comparison name", Input.Src);
			++Count;
		}
		Check(Count == Input.Count, "a label definition or reference lost its comparison name", Input.Src);
	}
	// 修飾した名前の投影の照合
	// 同じ名前経路を通る呼出・値・変数の型・返戻型・仮引数の型を，独立した入力で照合する
	constexpr std::pair<std::string_view, std::string_view> Uses[] {
		{ "void G() {}", "void Test(){@();}" },
		{ "inline int G=1;", "int Test(){return @;}" },
		{ "struct G {};", "void Test(){@ value;}" }
	};
	for(const std::pair<std::string_view, std::string_view> &Use : Uses) {
		size_t PreviousBytes = 0;
		for(const size_t Count : { 128U, 256U, 512U, 1024U }) {
			std::string Name = "A::";
			for(size_t Idx = 0; Idx < Count; ++Idx) Name += "Next::";
			Name += "G";
			std::string Src = "namespace A { namespace Next = ::A; " + std::string(Use.first) + " }\n";
			for(const char Char : Use.second) {
				if(Char == '@') Src += Name;
				else Src += Char;
			}
			Src += "\n";
			const Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
			const size_t Bytes = Core::SyntaxNormalizerAccess::GetComparisonNameBytes(Syntax);
			Check(Bytes < (Src.size() << 1) + 1, "qualified suffixes retained overlapping complete names");
			Check(!PreviousBytes || Bytes < 3 * PreviousBytes + 1, "comparison-name bytes grow quadratically");
			PreviousBytes = Bytes;
			bool HasFound = false, HasFoundSimpleName = false;
			for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				if(Syntax.GetNode(Id).Facts.NameIdx && Syntax.GetCmpNameView(Id) == "Next") HasFoundSimpleName = true;
				if(Syntax.Is(Id, Core::Role::QualifiedIdentifier) && Syntax.Is(Syntax.GetParentOf(Id), Core::Role::QualifiedIdentifier)) {
					Check(!Syntax.IsComparisonName(Id), "qualified suffix became a separate comparison name");
				}
				if(!Syntax.Is(Id, Core::Role::QualifiedIdentifier) || Syntax.Is(Syntax.GetParentOf(Id), Core::Role::QualifiedIdentifier)) {
					continue;
				}
				if(Syntax.GetText(Id) == Name) HasFound = true;
			}
			Check(HasFound && HasFoundSimpleName, "qualified projection lost its complete structure or simple comparison names");
			Core::CoreObservation(Syntax).ObserveSyntax(Syntax, Core::RewriteTrace());
		}
	}
	// 終了
	return;
}

/**
 * 手記述した構文との比較用のトークン列の取得関数
 * 配置文字列を構築せず，根から到達する葉と逐語領域だけを読む
 * 現存ノード数 N とトークン量 B に対し O(N + B)
 * @param Syntax ソース又は書換後の構文
 * @param Root トークンを集める根（ノード無の場合は構文全体の根）
 * @return 構文順のトークン列
 * @throws FormatLimitExceeded 構文の取得の前提を満たさない場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
static std::vector<std::string> GetOracleLexemes(const Core::SyntaxModel &Syntax, const Core::NodeId Root = Core::NoNode) {
	// 比較用のトークン列の収集準備
	std::vector<std::string> Lexemes;
	for(std::vector<Core::NodeId> Pending { Root == Core::NoNode ? Syntax.GetRoot() : Root }; !Pending.empty();) {
		const Core::NodeId Node = Pending.back();
		Pending.pop_back();
		if(Syntax.IsRemovedNode(Node)) continue;
		if(const Core::SyntaxNode &Cur = Syntax.GetNode(Node); !Cur.Lexeme.empty()) Lexemes.push_back(std::string(Cur.Lexeme));
		else Pending.insert(Pending.end(), Cur.Children.rbegin(), Cur.Children.rend());
	}
	// 到達可能なトークンだけの返戻
	return Lexemes;
}

/**
 * 投影のトークンと保持境界を出現順に取得する検査用の関数
 * 配置用の空白は作らず，逐語の内容の一重の所有を手期待と照合する
 * 部分木のノード数 N，境界数 E と保持するテキスト長 B に対し O(N + E + B)
 * @param Syntax 投影直後の構文
 * @param Root 逐語の所有を調べる根
 * @return トークンと意味上の保持境界のテキスト
 * @throws std::bad_alloc 走査又はテキストのメモリーを確保出来ない場合
 * @throws std::length_error 走査又はテキストの上限を超える場合
 * @throws std::out_of_range ノードが構文表に無い場合
 */
static std::string GetPreservedText(const Core::SyntaxModel &Syntax, const Core::NodeId Root) {
	// 反復走査のノードと進行状態
	struct Frame {
		Core::NodeId Node; // 逐語テキストと境界を読むノード
		uint32_t NextChild = 0; // 次に訪れる子の位置
		size_t NextBoundary = 0; // 次に転写する意味境界の位置
	};
	std::string Text;
	std::vector<Frame> Pending { { Root } };
	while(!Pending.empty()) {
		Frame &Cur = Pending.back();
		const Core::SyntaxNode &Node = Syntax.GetNode(Cur.Node);
		const std::span<const Core::SemanticBoundary> Boundaries = Node.Facts.GetExtra().Boundaries.GetView();
		while(Cur.NextBoundary < Boundaries.size() && Boundaries[Cur.NextBoundary].Before == Cur.NextChild) {
			if(const Core::SemanticBoundary &Boundary = Boundaries[Cur.NextBoundary++]; Boundary.Kind == Core::BoundaryKind::Preserved) {
				Text += Boundary.Gap;
			}
		}
		if(Cur.NextChild == Node.Children.size()) {
			Text += Node.Lexeme;
			Pending.pop_back();
			continue;
		}
		Pending.push_back({ Node.Children[Cur.NextChild++] });
	}
	// 所有するテキストの出現順の返戻
	return Text;
}

/**
 * 独立した手期待と比較する構文順の共通種別と子の役割の取得関数
 * 現存ノード数 N に対し O(N)
 * @param Syntax 比較する構文
 * @return 根から構文順に並べた固定の種別と子の役割
 * @throws std::bad_alloc 走査列又は種別の列を確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
static std::vector<std::pair<const Core::KindDef *, uint64_t>> GetOracleStructure(const Core::SyntaxModel &Syntax) {
	// 種別と値の構造比較データの収集準備
	std::vector<std::pair<const Core::KindDef *, uint64_t>> Structure;
	std::vector<Core::NodeId> Pending { Syntax.GetRoot() };
	while(!Pending.empty()) {
		const Core::NodeId Node = Pending.back();
		Pending.pop_back();
		Structure.emplace_back(Syntax.GetNode(Node).Kind.Def, Syntax.GetNode(Node).Fields);
		const std::span<const Core::NodeId> Children = Syntax.GetChildrenOf(Node);
		Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
	}
	// 構文順の共通種別と子の役割の返戻
	return Structure;
}

/**
 * 許容したパーサーの欠落と真の破損の投影事実の検査関数
 * 零幅の仮引数の誤読は許容し，名前の欠落と閉じない構文を正常なモデルへ読み替えない
 * 固定テストケースの適応・解析・投影・分類の総費用 Q に対し O(Q)
 * @throws std::runtime_error 根のエラー事実・診断件数又は受理の区分が独立条件と異なる場合
 * @throws FormatLimitExceeded 適応・解析・投影の上限を超えた場合
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckProjectionErrorFacts() {
	// 言語とファイルの指定経路の照合
	// JSON と JSONC の言語 ID・拡張子・設定のファイル名は，全て同じ読みの文法の定義を共有する
	const GrammarProfile &JsonProfile = GrammarProfile::Resolve(Lang::FromName("json"));
	for(
		const std::optional<Lang> &Entry :
		{
			std::optional(Lang::FromName("jsonc")),
			Lang::FromPath("data.json"),
			Lang::FromPath("data.jsonc"),
			Lang::FromPath(".babelrc")
		}
	) {
		Check(
			Entry && Entry->Id == Lang::JSON && &GrammarProfile::Resolve(*Entry) == &JsonProfile,
			"a JSON entry point did not share its reading"
		);
	}
	// 共有する文法でも，引用とコメントの本文を除いた補間だけを方言で区別する
	struct DialectCase {
		const char *Src; // 手で記述した入力
		bool IsInterpolation; // CSS が受理しない補間を持つか
	};
	constexpr DialectCase DialectInputs[] {
		{ "a{width:alpha-#{$alpha}(1);height:2px;}", true },
		{ ".alpha { font-#{\"size\"}: 16px; }", true },
		{ ".alpha { width: #{$count}; }", true },
		{ ".alpha-#{$count} { color: red; }", true },
		{ ".alpha { color: red; }", false },
		{ ".alpha { content: \"#{$count}\"; }", false },
		{ ".alpha { /* #{$count} */ color: red; }", false }
	};
	for(const char *const Name : { "css", "scss" }) for(const DialectCase &Input : DialectInputs) {
		const Lang Language = Lang::FromName(Name);
		const GrammarProfile &Profile = GrammarProfile::Resolve(Language);
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Input.Src);
		Check(Normalized.Reason == FailureReason::None, "a dialect fixture failed before parsing");
		ParseInput Adapted = ParseAdapter::Adapt(Profile, Normalized);
		Check(Adapted.Decision == ParseDecision::Continue, "a dialect fixture stopped during adaptation");
		const ParsedTree Parsed = SyntaxParser::Parse(*Adapted.Profile, Adapted);
		const bool HasDialectError = Input.IsInterpolation && !Language.IsScss;
		Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a shared grammar rejected a localizable dialect error", Input.Src);
		Check(Parsed.HasOriginalInputError() == HasDialectError, "a shared grammar lost the interpolation dialect boundary", Input.Src);
	}
	// 投影する構文の事実のテストケース
	struct FactCase {
		const char *Lang;
		const char *Src;
		bool HasRootError; // 投影した根の `ContainsError` の手期待
	};
	constexpr FactCase Inputs[] {
		{ "json", "[1,]", false },
		{ "css", ".#{$alpha}{width:1px;}", true },
		{ "css", ".p{background:URL(a/*b*/c.png);}", false },
		{ "css", ".p{background:uRl(a/*b*/c.png);}", false },
		{ "css", "@alpha #{$alpha}{a{width:1px;}}", true },
		{ "css", "a{/* #{alpha} */width:1px;}", false },
		{ "css", "a{background:url(#{$alpha});}", false },
		{ "css", "a{content:\"#{alpha}\";}", false },
		{ "css", "a{font-#{\"size\"}:16px;}", true },
		{ "css", "a{width:#{$alpha};}", true },
		{ "css", "a{width:alpha(#{$alpha});}", true },
		{ "scss", ".#{$alpha}{width:1px;}", false },
		{ "scss", ".p{background:url(a/*b*/c.png);}", false },
		{ "scss", "@alpha #{$alpha}{a{width:1px;}}", false },
		{ "scss", "@mixin m($) {}", true },
		{ "scss", "@mixin m() {}", false },
		{ "scss", "a{font-#{\"size\"}:16px;}", false },
		{ "scss", "a{width:#{$alpha};}", false }
	};
	for(const FactCase &Input : Inputs) {
		const Core::ProjectionResult Projected = ProjectWithCtx(Lang::FromName(Input.Lang), Input.Src);
		const bool HasRootError = Projected.Syntax.GetNode(Projected.Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError);
		std::fprintf(stdout, "projection facts %s %s: root=%d\n", Input.Lang, Input.Src, HasRootError);
		Check(HasRootError == Input.HasRootError, "projection root error differs from its independent classification");
	}
	// 未知のアット規則も，関数名でなくキーワードとして条件から区切る
	for(const std::string_view Language : { "css", "scss" }) {
		const Core::SyntaxModel Syntax = Project(Lang::FromName(Language), "@container (width > 1px){a{width:1px;}}");
		bool HasKeyword = false;
		for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(Syntax.GetLexemeOf(Id) == "@container") {
			HasKeyword = Syntax.Is(Id, Core::Role::NamedKeyword);
		}
		Check(HasKeyword, "an at-rule keyword lost its separation from the condition");
		Check(GetNodesWithRole(Syntax, Core::Role::SpacedValue).size() == 1, "a query lost its separation from the preceding name");
	}
	// 方言が読めない補間は，宣言又は規則の全体を１つのエラーの葉として保つ
	struct ProtectedCase {
		const char *Src; // 正常な構文と共存する入力
		const char *Kept; // 原文の儘保持する最小の構文単位の手期待
		size_t Count = 1; // 独立して識別する保護単位の数
	};
	constexpr ProtectedCase Protected[] {
		{ ".#{$alpha} /* beta */ {width:1px;}", ".#{$alpha} /* beta */ {width:1px;}" },
		{ "/* alpha */ .#{$alpha}{width:1px;} /* beta */", ".#{$alpha}{width:1px;}" },
		{ "@alpha #{$alpha}{a{width:1px;}}", "@alpha #{$alpha}{a{width:1px;}}" },
		{ "@mixin alpha-#{$alpha}{width:1px;}", "@mixin alpha-#{$alpha}{width:1px;}" },
		{ "a{;width:1px;;font-#{\"size\"} /* alpha */ :16px;height:2px;;}", "font-#{\"size\"} /* alpha */ :16px;" },
		{ "a{@include alpha-#{\"}\"};height:2px;}", "@include alpha-#{\"}\"};" },
		{ "a{@include alpha-#{$alpha};height:2px;}", "@include alpha-#{$alpha};" },
		{ "a{@include alpha.beta-#{$alpha};height:2px;}", "@include alpha.beta-#{$alpha};" },
		{ "a{width:#{$alpha};height:2px;}", "width:#{$alpha};" },
		{ "a{width:alpha-#{$alpha};height:2px;}", "width:alpha-#{$alpha};" },
		{ "a{width:3px;.#{$alpha} /* beta */ {height:2px;}height:4px;}", ".#{$alpha} /* beta */ {height:2px;}" },
		{ "a{width:alpha-#{$alpha}(1);height:2px;}", "width:alpha-#{$alpha}(1);" }
	};
	for(const ProtectedCase &Input : Protected) {
		Core::ProjectionResult Projected = ProjectWithCtx(Lang::FromName("css"), ";" + std::string(Input.Src) + ".alpha{width:1px;};");
		const Core::SyntaxModel &Syntax = Projected.Syntax;
		const std::vector<Core::NodeId> Errors = GetNodesWithRole(Syntax, Core::Role::Error);
		Check(Errors.size() == 1, "a dialect error was not localized to its complete syntax unit", Input.Src);
		const Core::SyntaxNode &Kept = Syntax.GetNode(Errors.front());
		Check(Kept.Children.empty() && Kept.Lexeme == Input.Kept, "a protected syntax unit lost or changed its raw bytes");
		Check(Kept.Facts.Has(Core::ConstraintKind::Verbatim), "a protected syntax unit became editable", Input.Src);
		Check(Kept.Facts.IsCompleteErrorUnit, "a complete error unit lost its outer syntax boundary", Input.Src);
		Check(Syntax.GetChildrenOf(Syntax.GetRoot()).size() == 4, "a protected syntax unit consumed its independent sibling");
		Projected.Comments.Remap(Core::SyntaxNormalizer().Normalize(Projected.Syntax));
		Check(
			Syntax.GetChildrenOf(Syntax.GetRoot()).size() == 4,
			"normalization removed an unread outer statement or an independent protected-unit sibling",
			Input.Src
		);
		Check(
			GetNodesWithRole(Projected.Syntax, Core::Role::EmptyStmt).empty(),
			"a complete protected unit kept a readable empty declaration",
			Input.Src
		);
	}
	// 保護した宣言は，識別した単位毎に原文の儘コードへ出す
	for(
		const ProtectedCase &Input :
		{
			ProtectedCase{ "a{font-#{\"size\"} /* alpha */ :16px;height:2px;}", "font-#{\"size\"} /* alpha */ :16px;" },
			ProtectedCase{ "a{;font-#{\"size\"} /* alpha */ :16px;;height:2px;;}", "font-#{\"size\"} /* alpha */ :16px;" },
			ProtectedCase{
				"a{font-#{\"size\"} /* alpha */ :16px;font-#{\"size\"} /* alpha */ :16px;;height:2px;}",
				"font-#{\"size\"} /* alpha */ :16px;",
				2
			},
			ProtectedCase{ "a{@include alpha-#{$alpha};height:2px;}", "@include alpha-#{$alpha};" },
			ProtectedCase{ "a{;@include alpha-#{$alpha};;height:2px;;}", "@include alpha-#{$alpha};" }
		}
	) {
		const std::string_view Kept = Input.Kept;
		Core::ProjectionResult Projection = ProjectWithCtx(Lang::FromName("css"), Input.Src);
		Check(
			GetNodesWithRole(Projection.Syntax, Core::Role::Error).size() == Input.Count,
			"adjacent protected units lost their separate identities"
		);
		Projection.Comments.Remap(Core::SyntaxNormalizer().Normalize(Projection.Syntax));
		const std::shared_ptr<const Core::SyntaxModel> Normalized =
		std::make_shared<const Core::SyntaxModel>(std::move(Projection.Syntax));
		Core::FormatIR Intermediate = Core::Canonicalizer::Build(*Normalized);
		Core::BrokenIR Broken = Core::LineBreaker(128).Resolve(std::move(Intermediate));
		const std::shared_ptr<const LaidOutCode> Code =
		std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(std::move(Broken)));
		const std::string Candidate = OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding());
		Check(Candidate.find(Kept) != std::string::npos, "a protected declaration changed during layout");
	}
	// 異なる括弧や重ねた開括弧は，正常な空引数へ修復せず診断する
	for(const char *const Src : { "@include m((;", "@include m(];" }) {
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::FromName("scss"));
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
		Check(Normalized.Reason == FailureReason::None, "a broken include fixture stopped before its intended phase");
		ParseInput Adapted = ParseAdapter::Adapt(Profile, Normalized);
		Check(Adapted.Decision == ParseDecision::Continue, "a broken include fixture stopped during adaptation");
		const ParsedTree Parsed = SyntaxParser::Parse(*Adapted.Profile, Adapted);
		Check(Parsed.HasOriginalInputError(), "a broken include became a valid empty argument list");
		Check(static_cast<bool>(SyntaxParser::CountBrokenNodes(Parsed, Parsed.GetRoot())), "a broken include lost every diagnostic");
		if(Parsed.GetParseDecision() == ParseDecision::Continue) {
			const Core::ProjectionResult Projection = Core::SourceProjector::Project(*Adapted.Profile, Parsed, Adapted);
			Check(
				Projection.Syntax.GetNode(Projection.Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError),
				"a partial include lost its root error"
			);
			Check(Projection.Issues.FirstError.has_value(), "a partial include lost its broken position");
		} else {
			Check(
				Parsed.GetParseDecision() == ParseDecision::Skip &&
				(Parsed.GetParseFailure() == FailureReason::InputSyntaxError || Parsed.GetParseFailure() == FailureReason::UnrecognizedSyntax),
				"a broken include failed in an unrelated category"
			);
		}
	}
	// 受理しない入力と手期待
	struct RejectedCase {
		const char *Lang;
		const char *Src;
		bool HasMissing; // 拒否した構文木に欠落トークンが有るかの手期待（一般の破損と区別）
	};
	constexpr RejectedCase Rejected[] { { "c", "int A=1", true }, { "scss", "@mixin m( {}", false } };
	for(const RejectedCase &Input : Rejected) {
		// 破損を正常受理と区別し，保護した外側だけを部分整形へ渡す
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::FromName(Input.Lang));
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Input.Src);
		Check(Normalized.Reason == FailureReason::None, "a rejected parse fixture failed before its intended phase");
		ParseInput Adapted = ParseAdapter::Adapt(Profile, Normalized);
		Check(Adapted.Decision == ParseDecision::Continue, "a rejected parse fixture stopped during adaptation");
		const ParsedTree Parsed = SyntaxParser::Parse(*Adapted.Profile, Adapted);
		Check(Parsed.GetParseDecision() != ParseDecision::Fail, "an unreadable fixture failed in another category");
		Check(!Adapted.ProtectedRanges.empty(), "an unreadable fixture has no protected bytes");
		// 引用の未閉でなく，一般の破損だけでは入力のエラーを断定しない
		Check(Parsed.GetParseIssue() == ParseIssue::UnrecognizedSyntax, "an unreadable fixture acquired an unrelated rejection");
		if(Parsed.GetParseDecision() == ParseDecision::Skip) {
			Check(Parsed.GetParseFailure() == FailureReason::UnrecognizedSyntax, "an unreadable fixture lost its skip reason");
		}
		Check(Parsed.HasOriginalInputError(), "a rejected fixture lost its true input error");
		const uint32_t BrokenCount = SyntaxParser::CountBrokenNodes(Parsed, Parsed.GetRoot());
		Check(static_cast<bool>(BrokenCount), "a rejected fixture lost every broken node");
		Check(
			HasDescendantOf(
				Parsed.GetRoot(),
				[](const TSNode Node) -> bool {
					// 欠落トークンの有無の返戻
					return ts_node_is_missing(Node);
				}
			) == Input.HasMissing,
			"a rejection fixture changed its missing-token classification"
		);
		std::fprintf(stdout, "projection rejected %s %s: broken=%u\n", Input.Lang, Input.Src, static_cast<unsigned int>(BrokenCount));
	}
	// 終了
	return;
}

/**
 * 条件・本体・代替枝の所属をトークンの並びと独立に取得する関数
 * ノード番号・生成履歴・括弧だけのラッパーは比較条件へ含めない
 * 構文ノード数 N と各分岐の条件・本体・代替枝のトークン走査量 S に対し O(N + S)
 * @param Syntax 手ソース又は書換後の構文
 * @return 構文順の条件・本体・代替枝のトークン列を其々並べた所属表
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
static std::vector<std::vector<std::string>> GetOracleBranches(const Core::SyntaxModel &Syntax) {
	// 比較用の分岐の所属の収集準備
	std::vector<std::vector<std::string>> Branches;
	for(std::vector<Core::NodeId> Pending { Syntax.GetRoot() }; !Pending.empty();) {
		const Core::NodeId Node = Pending.back();
		Pending.pop_back();
		if(const Core::NodeId Cond = Syntax.GetFieldChild(Node, Core::ChildRole::Cond); Cond != Core::NoNode) {
			Core::NodeId Body = Syntax.GetFieldChild(Node, Core::ChildRole::Body);
			if(Body == Core::NoNode) Body = Syntax.GetFieldChild(Node, Core::ChildRole::Consequence);
			const Core::NodeId Alternative = Syntax.GetFieldChild(Node, Core::ChildRole::Alternative);
			Branches.push_back(GetOracleLexemes(Syntax, Cond));
			Branches.push_back(Body == Core::NoNode ? std::vector<std::string>() : GetOracleLexemes(Syntax, Body));
			Branches.push_back(Alternative == Core::NoNode ? std::vector<std::string>() : GetOracleLexemes(Syntax, Alternative));
		}
		const std::span<const Core::NodeId> Children = Syntax.GetChildrenOf(Node);
		Pending.insert(Pending.end(), Children.rbegin(), Children.rend());
	}
	// 構文順の分岐の所属表の返戻
	return Branches;
}

/**
 * 標準の戻値型と，同名の可視導入・別の供給元の区別の検査関数
 * 固定テストケースの投影・束縛・戻値判定の総費用 Q に対し O(Q)
 * @throws std::runtime_error 戻値の区分が入力の型の手期待と異なる場合
 * @throws std::bad_alloc 構文又は名前表を確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range ノード又はテキストの位置が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckResultTypeBindings() {
	// 標準型の肯定例と，同じ末尾名を持つ利用者型の否定例
	struct Fixture {
		::Lang::ID Lang;
		const char *Src;
		Core::ReturnKind Kind;
		bool IsEmptyVoid = false; // 値を返さない空の本体か（末尾の補完から除く）
	};
	constexpr Fixture Inputs[] {
		{ Lang::C, "int main(void) {}", Core::ReturnKind::Main },
		{ Lang::C, "signed main(void) {}", Core::ReturnKind::Main },
		{ Lang::C, "signed int main(void) {}", Core::ReturnKind::Main },
		{ Lang::C, "int signed main(void) {}", Core::ReturnKind::Main },
		{ Lang::C, "int signed (main)(void) {G();}", Core::ReturnKind::Main },
		{ Lang::C, "#define int void\n#define main F\nint main(void){G();}", Core::ReturnKind::Val },
		{ Lang::C, "#define main F\nint main(void){}", Core::ReturnKind::Val },
		{ Lang::C, "#define main(x) F(x)\nint main(void){G();}", Core::ReturnKind::Val },
		{ Lang::C, "#if FLAG\n#define main F\n#endif\nint main(void){}", Core::ReturnKind::Main },
		{ Lang::C, "#include <external.h>\n#if FLAG\n#define main F\n#endif\nint main(void){}", Core::ReturnKind::Val },
		{ Lang::C, "#define signed unsigned\nint signed main(void){}", Core::ReturnKind::Val },
		{ Lang::C, "#define main F\n#undef main\n#define int void\n#undef int\nint main(void){}", Core::ReturnKind::Main },
		{ Lang::Cpp, "int signed main() {}", Core::ReturnKind::Main },
		{ Lang::Cpp, "signed int (main)() {}", Core::ReturnKind::Main },
		{ Lang::Cpp, "auto main()->int signed {}", Core::ReturnKind::Main },
		{ Lang::Cpp, "#define main F\nint main(){}", Core::ReturnKind::Val },
		{ Lang::Cpp, "#define main(x) F(x)\nint main(){G();}", Core::ReturnKind::Val },
		{ Lang::Cpp, "#if FLAG\n#define main F\n#endif\nint main(){}", Core::ReturnKind::Main },
		{ Lang::Cpp, "#include <external.h>\n#if FLAG\n#define main F\n#endif\nint main(){}", Core::ReturnKind::Val },
		{ Lang::Cpp, "#define signed unsigned\nauto main()->int signed {}", Core::ReturnKind::Val },
		{ Lang::Cpp, "#define main F\n#undef main\nint main(){}", Core::ReturnKind::Main },
		{ Lang::Cpp, "int (main)() {}", Core::ReturnKind::Main },
		{ Lang::Cpp, "auto main()->int {}", Core::ReturnKind::Main },
		{ Lang::Cpp, "namespace N {int (main)() {}}", Core::ReturnKind::Val },
		{ Lang::Cpp, "struct C {auto main()->int {}};", Core::ReturnKind::Val },
		{ Lang::Swift, "struct Void {}\nfunc f()->Void { Void() }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "typealias Void=Int\nfunc f()->Void { 1 }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "typealias Never=Int\nfunc f()->Never { 1 }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f<Void>(_ value:Void)->Void { value }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f<Never>(_ value:Never)->Never { value }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f<Void:AnyObject>(_ value:Void)->Void { value }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f<Never:AnyObject>(_ value:Never)->Never { value }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f<T:AnyObject>(_ value:T)->Void {}\n", Core::ReturnKind::Void, true },
		{ Lang::Swift, "struct Box<Void> {func f(_ value:Void)->Void { value }}\n", Core::ReturnKind::Val },
		{ Lang::Swift, "struct Box<Void> {}\nfunc f()->Void {}\n", Core::ReturnKind::Void, true },
		{ Lang::Kotlin, "fun <Unit> f(value:Unit):Unit=value\n", Core::ReturnKind::Val },
		{ Lang::Swift, "struct Other{struct Void{}}\nfunc f()->Other.Void { Other.Void() }\n", Core::ReturnKind::Val },
		{ Lang::Swift, "func f()->Void { print(1) }\n", Core::ReturnKind::Void },
		{ Lang::Swift, "func f()->Swift.Void { print(1) }\n", Core::ReturnKind::Void },
		{ Lang::Swift, "func f()->Swift.Never { fatalError() }\n", Core::ReturnKind::Never },
		{ Lang::Kotlin, "class Unit\nfun f():Unit { return Unit() }\n", Core::ReturnKind::Val },
		{ Lang::Kotlin, "fun f():kotlin.Unit { println(1) }\n", Core::ReturnKind::Void },
		{ Lang::Kotlin, "import kotlin.Unit\nfun f():Unit { println(1) }\n", Core::ReturnKind::Void },
		{ Lang::Kotlin, "fun f():kotlin.Nothing { error(1) }\n", Core::ReturnKind::Never },
		{ Lang::CSharp, "class Task{} class C{async Task F(){await Work();}}", Core::ReturnKind::Val },
		{ Lang::CSharp, "using System.Threading.Tasks;class C{async Task F(){await Work();}}", Core::ReturnKind::Void },
		{ Lang::CSharp, "class C{async System.Threading.Tasks.Task F(){await Work();}}", Core::ReturnKind::Void },
		{ Lang::CSharp, "class C{async global::System.Threading.Tasks.Task F(){await Work();}}", Core::ReturnKind::Void },
		{ Lang::Python, "class NoReturn: pass\ndef f()->NoReturn:\n return NoReturn()\n", Core::ReturnKind::Val },
		{ Lang::Python, "def f()->typing.NoReturn:\n raise ValueError()\n", Core::ReturnKind::Never },
		{ Lang::Python, "from typing import NoReturn\ndef f()->NoReturn:\n raise ValueError()\n", Core::ReturnKind::Never },
		{ Lang::Python, "from other import NoReturn\ndef f()->NoReturn:\n return NoReturn()\n", Core::ReturnKind::Val },
		{ Lang::Python, "import typing\nfrom typing import NoReturn\ndef f()->NoReturn:\n raise OSError\n", Core::ReturnKind::Never },
		{ Lang::Python, "typing=Other()\ndef f()->typing.NoReturn:\n return typing.NoReturn()\n", Core::ReturnKind::Val }
	};
	for(const Fixture &Input : Inputs) {
		const Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Input.Src);
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::NamedFunctionDef);
		Check(Functions.size() == 1, "a result type fixture lost its function", Input.Src);
		const Core::ControlFlow Flow(Syntax);
		Check(
			Flow.GetReturnShapeOf(Functions.front()).Kind == Input.Kind,
			"a result type spelling was mistaken for standard type evidence",
			Input.Src
		);
		if(Input.IsEmptyVoid) {
			Check(!Flow.ClassifyFunction(Functions.front()).has_value(), "an empty void body became a return completion target", Input.Src);
		}
	}
	// 終了
	return;
}

/**
 * ネストの宣言分割の検査関数
 * 固定テストケースの投影・正規化・構文の走査・行分割の総費用 Q に対し O(Q)
 * @throws std::runtime_error 入力を受理出来ない場合，又は外側と内側の両方の宣言を幅で分けない場合
 * @throws FormatLimitExceeded 構文の取得・更新・比較の前提が不正な場合
 * @throws std::bad_alloc 投影・正規化・比較・行分割又は選択のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckNestedPartitions() {
	// 初期化子の中にも分割対象の宣言を持つ入力
	const std::string Src = R"(function Outer() {
const env = { painting: 1, stage: 2, viewer: { position: { clone: () => 3 }, quaternion: { clone: () => 4 } }, handlers: 5 };
const assembleOverviewImage = () => {
const { painting, stage, viewer, handlers } = env, storedOrigins = viewer.position.clone();
const storedRotations = viewer.quaternion.clone();
return [painting, stage, handlers, storedOrigins, storedRotations];
}, onSnapshotDone = assembleOverviewImage;
console.log(JSON.stringify(onSnapshotDone()));
return 0;
}
Outer();
)";
	for(const ::Lang Lang : { Lang::Get(Lang::JavaScript), Lang::Get(Lang::TypeScript), Lang::FromName("tsx") }) {
		Core::SyntaxModel Input = Project(Lang, Src);
		Core::SyntaxNormalizer().Normalize(Input);
		const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<const Core::SyntaxModel>(std::move(Input));
		Core::FormatIR IR = Core::Canonicalizer::Build(*Normalized);
		const Core::BrokenIR Broken = Core::LineBreaker(64).Resolve(std::move(IR));
		// 外側と内側の両方で複数の出力区分が選ばれた事の確認
		std::vector<Core::NodeId> Partitioned;
		for(Core::NodeId Node = 0; Node + 1 < Broken.DeclRows.Starts.size(); ++Node) if(!Broken.DeclRows.GetRowsOf(Node).empty()) {
			Partitioned.push_back(Node);
		}
		bool HasNestedPartition = false;
		for(const Core::NodeId Outer : Partitioned) for(const Core::NodeId Inner : Partitioned) {
			HasNestedPartition |= Outer != Inner && Normalized->HasNodeWithin(Outer, Inner);
		}
		Check(HasNestedPartition, "the nested declaration test had no nested output partitions");
	}
	// 終了
	return;
}

/**
 * 型問合せを含む呼出の型引数の保持の検査関数
 * 解析・投影・正規化・配置の総費用 Q に対し O(Q)
 * @throws FormatLimitExceeded 解析・投影・正規化・配置の上限又は前提に違反する場合
 * @throws std::bad_alloc 呼出先のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約に違反する場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 呼出先の添字又は識別子が範囲外の場合
 * @throws std::runtime_error 呼出を保護領域にするか，型引数を失う場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckImportTypeCalls() {
	// 同じテキストを型引数と読む２文法と，比較と読む JavaScript の区別
	constexpr std::string_view Call = "f<typeof import(\"x\"), B>(y)";
	for(const ::Lang Lang : { Lang::Get(Lang::JavaScript), Lang::Get(Lang::TypeScript), Lang::FromName("tsx") }) for(
		const auto &[Prefix, Suffix] :
		{
			std::pair<std::string_view, std::string_view>{ "", "(z);" },
			{ "", ".alpha;" },
			{ "", ";" },
			{ "", "[0];" },
			{ "alpha.", ";" },
			{ "await ", ";" },
			{ "function g() { return ", "; }" },
			{ "new ", ";" }
		}
	) {
		const std::string Src = std::string(Prefix) + std::string(Call) + std::string(Suffix);
		Core::ProjectionResult Input = ProjectWithCtx(Lang, Src);
		Check(
			GetNodesWithRole(Input.Syntax, Core::Role::Error).empty(),
			"an import type call was protected instead of parsed",
			Src.c_str()
		);
		Input.Comments.Remap(Core::SyntaxNormalizer().Normalize(Input.Syntax));
		const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<const Core::SyntaxModel>(std::move(Input.Syntax));
		Core::FormatIR IR = Core::Canonicalizer::Build(*Normalized);
		Core::BrokenIR Broken = Core::LineBreaker(128).Resolve(std::move(IR));
		const std::shared_ptr<const LaidOutCode> Code =
		std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(std::move(Broken)));
		const std::string Candidate = OutputFinalizer::Finalize(*Code, CommentPlacementPlan(*Code), OutputEncoding());
		if(Lang.Id == Lang::TypeScript) {
			Check(Candidate.find(Call) != std::string::npos, "an import type call lost its type arguments", Src.c_str());
		}
	}
	// 終了
	return;
}

/**
 * ネストしたリテラルの保持境界と，補間のコメント分離の検査関数
 * 期待は入力の値とコメントの領域から定め，フォーマッターの出力を取得しない
 * 固定したテストケースの投影とトークン・境界の走査の総費用 Q に対し O(Q)
 * @throws std::runtime_error 保持する値又はコメントの件数・種別・本文が手期待と異なる場合
 * @throws FormatLimitExceeded 投影の前提を満たさない場合
 * @throws std::bad_alloc 投影・観測のメモリーを確保出来ない場合
 * @throws std::length_error 投影・観測の要素数又はテキスト長の上限を超える場合
 * @throws std::out_of_range ノードが構文表に無い場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckLiteralProjection() {
	// コードの終端改行と，末尾の地の文の値・終端を区別する手期待
	constexpr std::pair<const char *, const char *> TextEndings[] {
		{ "<b>alpha</b>", "<b>alpha</b>" },
		{ " \t", " \t" },
		{ "<?php echo 1; ?>alpha", "<?php echo 1; ?>alpha" },
		{ "<?php echo 1; ?> ", "<?php echo 1; ?> " },
		{ "<?php echo 1; ?>\t", "<?php echo 1; ?>\t" },
		{ "<?php echo 1; ?>\n  ", "<?php echo 1; ?>\n  " },
		{ "<?php echo 1; ?>\r\nalpha\r\n", "<?php echo 1; ?>\r\nalpha\r\n" },
		{ "<?php echo 1; ?>\n\n", "<?php echo 1; ?>\n\n" },
		{ "<?php echo 1; ?>", "<?php echo 1; ?>\n" },
		{ "<?php echo 1; ?>\n", "<?php echo 1; ?>\n" },
		{ "<?php echo 1; ?>alpha<?php echo 2;", "<?php echo 1; ?>alpha<?php echo 2;\n" }
	};
	for(const std::pair<const char *, const char *> &Input : TextEndings) for(const size_t Width : { 0U, 128U }) {
		const Formatter Shaver { Core::LineBreaker(Width) };
		const FormatResult Result = Shaver.Format(Input.first, Lang::Get(Lang::PHP), false);
		Check(
			Result.Reason == FailureReason::None &&
			(Result.Classification == FormatClassification::Unchanged || Result.Classification == FormatClassification::Changed) &&
			Result.Text == Input.second,
			"PHP formatting changed a literal ending",
			Input.first
		);
		const FormatResult Repeated = Shaver.Format(Result.Text, Lang::Get(Lang::PHP), false);
		Check(
			Repeated.Reason == FailureReason::None && Repeated.Classification == FormatClassification::Unchanged &&
			Repeated.Text == Input.second,
			"a literal ending changed on repeated formatting",
			Input.first
		);
	}
	// `.h` (C++) の生文字列のリテラル境界と，原文から独立した改行・逐語内容の手期待
	const ::Lang Header = Lang::FromName("h");
	const GrammarProfile &HeaderProfile = GrammarProfile::Resolve(Header);
	static constexpr std::pair<const char *, const char *> Prefixes[] {
		{ "LR", "wchar_t" },
		{ "R", "char" },
		{ "UR", "char32_t" },
		{ "u8R", "char8_t" },
		{ "uR", "char16_t" }
	};
	for(const auto &[Prefix, Type] : Prefixes) for(const std::string_view Delimiter : { "", "tag" }) {
		for(const std::string_view Body : { "x", "A\r\n\"\r\nB", "A\r\"\rB" }) for(const bool HasClass : { false, true }) {
			const std::string Literal =
			std::string(Prefix) + "\"" + std::string(Delimiter) + "(" + std::string(Body) + ")" + std::string(Delimiter) + "\"";
			const std::string Gap = Body == "x" ? "" : Body.find('\n') != std::string_view::npos ? "\\\n" : "\\\r\n";
			const std::string InputDecl =
			std::string("const ") + Type + " *alpha = " + Prefix + Gap + Literal.substr(std::string_view(Prefix).size()) + ";";
			const std::string Src = (HasClass ? "class Box {};\r\n" : "") + InputDecl + "\r\n";
			const std::string Expected = (HasClass ? "class Box {};\n" : "") + InputDecl + "\n";
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(HeaderProfile, Src);
			Check(Normalized.Reason == FailureReason::None && Normalized.Text == Expected, "header normalization changed a literal value");
			const ParseInput Read = ParseAdapter::Read(HeaderProfile, Normalized);
			Check(Read.Decision == ParseDecision::Continue && Read.Profile->GetLang() == Lang::Cpp, "header reading lost the C++ grammar");
			for(const size_t Width : { 0U, 10U, 128U }) {
				const Formatter Shaver { Core::LineBreaker(Width) };
				const FormatResult Result = Shaver.Format(Src, Header, false);
				Check(
					Result.Reason == FailureReason::None &&
					(Result.Classification == FormatClassification::Unchanged || Result.Classification == FormatClassification::Changed) &&
					Result.Text.find(Literal) != std::string::npos,
					"header formatting lost a literal boundary or value"
				);
			}
		}
	}
	// 条件付の連結指定に含めた生文字列は，保護済のマーカー内で重ねて置き換えない
	const std::string Guarded =
	"#ifdef __cplusplus\nextern R\"(C)\" {\n#endif\nconst char *alpha = R\"(x)\";\n#ifdef __cplusplus\n}\n#endif\n";
	for(const std::string_view Middle : { "", "#define COUNT 3\n", "#include \"alpha.h\"\n", "#pragma once\n" }) {
		for(const ::Lang Language : { Header, Lang::Get(Lang::Cpp) }) {
			const Formatter Shaver { Core::LineBreaker(128) };
			std::string Input = Guarded;
			Input.insert(Input.find("const char"), Middle);
			const FormatResult Result = Shaver.Format(Input, Language, false);
			Check(
				Result.Reason == FailureReason::None &&
				(Result.Classification == FormatClassification::Unchanged || Result.Classification == FormatClassification::Changed) &&
				Result.Text.find("R\"(C)\"") != std::string::npos && Result.Text.find("R\"(x)\"") != std::string::npos,
				"a raw linkage literal overlapped another preparation"
			);
		}
	}
	// 条件の名前を書き換えた入力を同じ対と見做さない
	for(const std::string_view Middle : { "#define __cplusplus 0\n", "#undef __cplusplus\n" }) {
		const std::string Text =
		"#ifdef __cplusplus\nextern \"C\" {\n#endif\n" + std::string(Middle) + "int alpha(void);\n#ifdef __cplusplus\n}\n#endif\n";
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(HeaderProfile, Text);
		const ParseInput Input = ParseAdapter::Read(HeaderProfile, Normalized);
		Check(Input.Src && std::string_view(*Input.Src) == Normalized.Text, "a redefined linkage condition was treated as invariant");
	}
	// C の接頭辞のマクロが三項式へ展開する場合も，周囲の括弧を残して生文字列とマクロの何方の読みでも結合を保つ
	const std::string MacroHeader = "#define R count ? \"(y)\" :\nconst char *Pick(int count) { return (R\"(x)\") + 1; }\n";
	const Formatter HeaderShaver { Core::LineBreaker(128) };
	const FormatResult MacroResult = HeaderShaver.Format(MacroHeader, Lang::Get(Lang::C), false);
	Check(
		MacroResult.Reason == FailureReason::None && (
			MacroResult.Classification == FormatClassification::Unchanged || MacroResult.Classification == FormatClassification::Changed
		) && MacroResult.Text.find("(R\"(x)\") + 1") != std::string::npos,
		"a protected raw literal lost the C macro's expression boundary"
	);
	// ネストしたリテラルの保持境界と，補間のコメント分離の検査の入力と手期待
	struct Fixture {
		const char *Lang;
		const char *Src;
		const char *Literal; // 内容を保持するリテラルの手期待
		size_t Comments; // 分離するコメント数の手期待
		CommentKind Kind; // 分離するコメント種別の手期待
		Core::Role LiteralRole = Core::Role::StrLikeAll; // 文字列以外の区切付の値も同じ所有規則で照合
	};
	constexpr Fixture Inputs[] {
		{
			"csharp",
			"class C{string F(int x){return $@\"// literal\n{x // note\n}\nend\";}}",
			"$@\"// literal\n{x}\nend\"",
			1,
			CommentKind::Trailing
		}
	};
	for(const Fixture &Input : Inputs) {
		const Core::ProjectionResult Projected = ProjectWithCtx(Lang::FromName(Input.Lang), Input.Src);
		const std::vector<Core::NodeId> Literals = GetNodesWithRole(Projected.Syntax, Input.LiteralRole);
		const std::string Ctx = std::string("literal projection (") + Input.Lang + "): " + Input.Src + ": ";
		Check(!Literals.empty(), (Ctx + "a literal has no shared role").c_str());
		Check(
			GetPreservedText(Projected.Syntax, Literals.front()) == Input.Literal,
			(Ctx + "literal content has overlapping ownership").c_str()
		);
		// 同じ入力のリテラルを共有の判定で区別する
		Check(IsLiteralAnchor(Projected.Syntax, Literals.front()), "a literal anchor lost its protected boundary");
		const std::span<const CommentRecord> Comments = Projected.Comments.GetRecords();
		Check(Comments.size() == Input.Comments, (Ctx + "a code comment was lost or literal text was separated").c_str());
		for(const CommentRecord &Comment : Comments) {
			Check(
				Comment.Kind == Input.Kind && Comment.Text.find("note") != std::string::npos,
				(Ctx + "the code comment changed kind or body").c_str()
			);
		}
	}
	const Core::SyntaxModel PhpSyntax =
	Project(Lang::Get(Lang::PHP), "<?php $s=\"// literal {$x}\"; $h=<<<TXT\n// literal $x\nTXT;\n");
	Check(GetNodesWithRole(PhpSyntax, Core::Role::StrLikeAll).size() == 2, "PHP interpolated literals have no shared literal role");
	// 型・修飾・演算の役割は，葉とラッパーと生成形式の何れからも照会出来る
	const Core::SyntaxModel Tokens =
	Project(Lang::Get(Lang::Cpp), "class C{virtual void F() const final;static constexpr unsigned Value=0;};");
	constexpr std::pair<const char *, Core::Role> Meanings[] {
		{ "const", Core::Role::ImmutableTypeQualifier },
		{ "constexpr", Core::Role::ModifierConstantExpression },
		{ "final", Core::Role::ExplicitVirtualModifier },
		{ "static", Core::Role::StaticLifetimeModifier },
		{ "unsigned", Core::Role::BuiltinArithmeticType },
		{ "unsigned", Core::Role::NonnegativeNumericType }
	};
	for(const std::pair<const char *, Core::Role> &Meaning : Meanings) {
		const std::vector<Core::NodeId> Nodes = GetNodesWithRole(Tokens, Meaning.second);
		Check(!Nodes.empty(), "a projected token lost its semantic role");
		for(const Core::NodeId Node : Nodes) {
			Check(Tokens.GetText(Node) == Meaning.first, "a semantic role leaked to a different token");
		}
	}
	for(Core::NodeId Id = 0; Id < Tokens.GetNodeCount(); ++Id) {
		if(Tokens.Is(Id, Core::Role::TypeQualifier) && Tokens.GetText(Id) == "const") {
			Check(
				Core::SyntaxModel::HasNodeMatching(
					Tokens,
					Id,
					[&Tokens](const Core::NodeId Part) -> bool {
						// 修飾のトークンに投影した役割の返戻
						return Tokens.Is(Part, Core::Role::ImmutableTypeQualifier);
					}
				),
				"a qualifier wrapper lost its projected token meaning"
			);
		}
	}
	// 記号と代替トークンの綴りに依らない排他的論理和代入の役割の照合
	for(const std::string_view Token : { "^=", "xor_eq" }) {
		const Core::SyntaxModel Assignment =
		Project(Lang::Get(Lang::Cpp), "void Alpha(bool IsReady){IsReady " + std::string(Token) + " true;}");
		const std::vector<Core::NodeId> Expressions = GetNodesWithRole(Assignment, Core::Role::AssignmentOperation);
		Check(
			Expressions.size() == 1 && Assignment.HasTokenRoleChild(Expressions.front(), Core::Role::XorAssignmentOperator),
			"an exclusive-or assignment lost its projected meaning"
		);
	}
	const GrammarProfile &Cpp = GrammarProfile::Resolve(Lang::Get(Lang::Cpp));
	Check(
		Cpp.GetRules().TokenDefs.at("const").Def->Roles.test(static_cast<size_t>(Core::Role::ImmutableTypeQualifier)),
		"a generated qualifier lost its semantic role"
	);
	const Core::SyntaxModel Words = Project(Lang::Get(Lang::Cpp), "void F(){while(true){int Value=0;}}\n");
	for(Core::NodeId Id = 0; Id < Words.GetNodeCount(); ++Id) {
		if(Words.GetLexemeOf(Id) == "while") Check(Words.IsWord(Id, Core::Word::While), "a projected loop word lost its meaning");
		if(Words.GetLexemeOf(Id) == "true") Check(Words.IsWord(Id, Core::Word::True), "a projected true word lost its meaning");
		if(Words.GetLexemeOf(Id) == "0") Check(Words.IsWord(Id, Core::Word::IntZero), "a projected zero word lost its meaning");
	}
	Check(Cpp.GetRules().TrueDef.Meanings.test(static_cast<size_t>(Core::Word::True)), "a generated true word lost its meaning");
	Check(Cpp.GetRules().TokenDefs.at(";").TokenDef != nullptr, "a generated terminator lost its token fact");
	Check(Cpp.IsBuiltinCastType("const unsigned long *const"), "a builtin cast type lost its projected fact");
	Check(!Cpp.IsBuiltinCastType("const UserType *"), "a user type became a builtin cast type");
	Check(Cpp.ReadNumericLiteral("1.0f") == Core::NumericLiteralKind::FloatingPoint, "a floating literal lost its projected type");
	Check(Cpp.ReadNumericLiteral("1ULL") == Core::NumericLiteralKind::Integer, "an integer literal lost its projected type");
	Check(Cpp.ReadNumericLiteral("1unknown") == Core::NumericLiteralKind::Other, "an unknown suffix became a numeric type");
	const GrammarProfile &CSharp = GrammarProfile::Resolve(Lang::Get(Lang::CSharp));
	const Core::AccessMeaning Access = CSharp.ReadAccessMeaning("private protected");
	const Core::AccessMeaning Reversed = CSharp.ReadAccessMeaning("protected private");
	Check(Access.Mask == Reversed.Mask && Access.Length == Reversed.Length, "access modifier order changed the projected set");
	Check(Access.ExactRank == 1 && Reversed.ExactRank == -1, "the exact access form was confused with its unordered meaning");
	// 記号の密着とコメントの有無に依らない可視性の事実
	for(const char *const Text : { "pub(crate) struct Entry{}", "pub /* access */ ( crate ) struct Entry{}" }) {
		const Core::SyntaxModel Visibility = Project(Lang::Get(Lang::Rust), Text);
		const std::vector<Core::NodeId> Modifiers = GetNodesWithRole(Visibility, Core::Role::AccessModifier);
		Check(Modifiers.size() == 1, "a restricted visibility lost its modifier");
		const Core::AccessMeaning &Meaning = Visibility.GetNode(Modifiers.front()).Facts.GetAccess();
		Check(Meaning.Length == 10 && Meaning.ExactRank == 3, "restricted visibility changed with trivia or punctuation");
	}
	// 親の補間が，未訪問の子の等号と通常の演算子を区別して表示するテキストを保護する
	constexpr std::pair<const char *, bool> Interpolations[] {
		{ "f\"{a+b}\"", false },
		{ "f\"{a==b}\"", false },
		{ "f\"{a+b:>10}\"", false },
		{ "f\"{ a + b = }\"", true },
		{ "f\"{ a + b = :>10}\"", true },
		{ "f\"{ a + b = !r:>10}\"", true }
	};
	for(const std::pair<const char *, bool> &Input : Interpolations) {
		const Core::SyntaxModel Interpolation = Project(Lang::Get(Lang::Python), Input.first);
		const std::vector<Core::NodeId> Parts = GetNodesWithRole(Interpolation, Core::Role::DebugInterpolation);
		Check(Parts.size() == 1, "an interpolation lost its projected syntax", Input.first);
		Check(
			Interpolation.GetNode(Parts.front()).Facts.DoesObserveText == Input.second,
			"a parent read an unprepared interpolation token fact",
			Input.first
		);
	}
	const Core::SyntaxModel Ordinary = Project(Lang::Get(Lang::Cpp), "void F(){unsignedValue();finalValue();}");
	Check(GetNodesWithRole(Ordinary, Core::Role::NonnegativeNumericType).empty(), "an ordinary name became a numeric type");
	Check(GetNodesWithRole(Ordinary, Core::Role::ExplicitVirtualModifier).empty(), "an ordinary name became a virtual modifier");
	// 終了
	return;
}

/**
 * 個別規則の発火と反例を手記述したソースと照合する関数
 * 期待ソースは仕様と入力から定め，整形の実出力を取得しない
 * 手記述した各組の投影・収集・書換・構文・トークン・束縛比較の総費用 Q に対し O(Q)
 * @throws std::runtime_error 対象が無いか，所定の発火・反例又はトークンが手期待と異なる場合
 * @throws FormatLimitExceeded 投影・収集・書換・比較の前提を満たさない場合
 * @throws std::bad_alloc 投影・計画・期待トークン又は比較データの確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckIndividualRuleContracts() {
	// 個別規則の発火と反例の手記述したソースと照合
	CheckProjectionErrorFacts();
	// 型の宣言の語を反転しても，不変指定は束縛の意味上の条件に従う
	constexpr std::pair<std::string_view, std::string_view> LexicalInputs[] {
		{ "javascript", "function f(){const n=1;return n;}" },
		{ "javascriptreact", "function f(){const n=1;return n;}" },
		{ "typescript", "function f(){let n=1;return n;}" },
		{ "typescriptreact", "function f(){let n=1;return n;}" }
	};
	for(const std::pair<std::string_view, std::string_view> &Input : LexicalInputs) {
		const ::Lang Lang = Lang::FromName(Input.first);
		Core::SyntaxRules Rules = GrammarProfile::Resolve(Lang).GetRules();
		const bool HasTypeDecl = !Rules.GetSpelling(Core::Word::TypeDecl).empty();
		Rules.Words[static_cast<size_t>(Core::Word::TypeDecl)] =
		HasTypeDecl ? std::vector<std::string_view>{} : std::vector<std::string_view>{ "type" };
		Rules.WordMaxLengths[static_cast<size_t>(Core::Word::TypeDecl)] = HasTypeDecl ? 0 : 4;
		Core::SyntaxModel Syntax = Project(Lang, "function f(){let n=1;return n;}");
		Core::SyntaxNormalizerAccess::SetRules(Syntax, Rules);
		Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("Declarations"));
		Check(
			GetOracleLexemes(Syntax) == GetOracleLexemes(Project(Lang, std::string(Input.second))),
			"type declaration spelling changed binding type preservation"
		);
	}
	// 規則毎の入力と手期待
	struct RuleCase {
		const char *Rule; // 製品の固定規則名
		const char *Lang;
		const char *Input;
		const char *Ref; // 条文から手で定めた正規化後のソース
		const char *Counterexample; // 正規化の適用条件を満たさない入力
	};
	constexpr RuleCase Inputs[] {
		{
			"Declarations",
			"go",
			"package p\nfunc f(){const a=1;const b=2;const c=3;return;}\n",
			"package p\nfunc f(){const a,b,c=1,2,3;return;}\n",
			"package p\nfunc f(){const a=1;use(a);const b=2;return;}\n"
		},
		{
			"ExplicitReturn",
			"python",
			"def f():\n from other import sys\n sys.exit()\n",
			"def f():\n from other import sys\n sys.exit()\n return\n",
			"def f():\n import sys\n sys.exit()\n"
		},
		{ "Increment", "cpp", "void f(){size_t a;a++;int b;b++;}", "void f(){size_t a;a++;int b;++b;}", "void f(){size_t a;a++;}" },
		{
			"Braces",
			"kotlin",
			"fun f(){if(a){while(b){g()}}else z()}",
			"fun f(){if(a)while(b)g() else z()}",
			"fun f(){if(a)while(b)g() else z()}"
		},
		{
			"TailReturn",
			"ruby",
			"def self.f\n1\nrescue\n2\nelse\n3\nensure\nh()\nend\n",
			"def self.f\n1\nrescue\nreturn 2\nelse\nreturn 3\nensure\nh()\nend\n",
			"def self.f\n1\nrescue\nreturn 2\nelse\nreturn 3\nensure\nh()\nend\n"
		},
		{ "OptionalParentheses", "python", "f((((x for x in values))))\n", "f(x for x in values)\n", "f((x for x in values),other)\n" },
		{ "Parentheses", "python", "z=((x:=1),)\n", "z=(x:=1,)\n", "z=(x:=1)\n" },
		{
			"Terminator",
			"typescript",
			"interface I{x:number\ny:number\nz:number;}",
			"interface I{x:number,y:number,z:number}",
			"interface I{x:number,y:number,z:number}"
		},
		{ "StatementForms", "ruby", "if ready\nwork()\nend\n", "work() if ready\n", "if ready\nwork()\nmore()\nend\n" },
		{ "TrailingComma", "javascript", "const a=[1,2,];", "const a=[1,2];", "const a=[1,,];" },
		{
			"LoopTerminator",
			"php",
			"<?php while ($ready): break; endwhile ?>",
			"<?php while ($ready): break; endwhile; ?>",
			"<?php while ($ready){break;} ?>"
		},
		{ "Number", "cpp", "int n=0xab;", "int n=0XAB;", "int n=0XAB;" },
		{ "Style", "scss", "@mixin m() {}", "@mixin m {}", "@mixin m($x) {}" },
		{ "Style", "scss", "@mixin m ( ) {}", "@mixin m {}", "@mixin m($x:()) {}" },
		{ "Style", "scss", "@include m();", "@include m;", "@include m(());" },
		{ "Style", "scss", "@include ns.m( );", "@include ns.m;", "@function f(){@return 1;}" },
		{ "Quote", "javascript", "const s='cat';", "const s=\"cat\";", "const s=\"cat\";" },
		{ "BareNotation", "ruby", "def f()\n1\nend\n", "def f\n1\nend\n", "f=1\nf()\n" },
		{ "TypeQuery", "javascript", "typeof x==\"number\";", "typeof x===\"number\";", "typeof x==1;" },
		{
			"ImportOrder",
			"javascript",
			"import {z,a as b} from \"m\";",
			"import {a as b,z} from \"m\";",
			"import {a as b,z} from \"m\";"
		},
		{ "Loop", "cpp", "void f(){for(;;){break;}}", "void f(){while(true){break;}}", "void f(){for(int i=0;i<2;++i){break;}}" },
		{
			"CondLiteral",
			"cpp",
			"void f(){while(1){break;}if(0){}}",
			"void f(){while(true){break;}if(false){}}",
			"void f(){for(;;){break;}while(2){break;}}"
		},
		{ "BooleanInitializer", "cpp", "void f(){bool b=1;}", "void f(){bool b=true;}", "void f(){int b=1;}" },
		{ "ConstPosition", "cpp", "int const x=1;", "const int x=1;", "int *const p=0;" },
		{ "FusedPrefix", "cpp", "int f(int x){return - -x;}", "int f(int x){return -(-x);}", "int f(int x){return - +x;}" },
		{
			"Separator",
			"c",
			";struct Box{int count;};;void alpha(){;;if(ready){;;}else{;;}while(ready){;;}for(;;);tag:;}",
			"struct Box{int count;};void alpha(){if(ready){;}else{;}while(ready){;}for(;;);tag:;}",
			"struct Box{int count;};void alpha(){if(ready);for(;;);tag:;}"
		},
		{
			"Separator",
			"cpp",
			"struct Box{void alpha(){};;void beta(){call();}int count;void gamma(){};};",
			"struct Box{void alpha(){}void beta(){call();}int count;void gamma(){}};",
			"struct Box{int(*count)(){};};"
		},
		{
			"Separator",
			"cpp",
			"void alpha(){switch(count){case 0:;;case 1:beta();;}}",
			"void alpha(){switch(count){case 0:;case 1:beta();}}",
			"void alpha(){switch(count){case 0:[[fallthrough]];case 1:;}}"
		},
		{
			"Separator",
			"csharp",
			";;class Box{void Alpha(){;;Call();;}};",
			"class Box{void Alpha(){Call();}}",
			"class Box{void Alpha(){if(ready);for(;;);tag:;}}"
		},
		{
			"Separator",
			"java",
			"enum Box{Alpha;;;void beta(){};;}",
			"enum Box{Alpha;void beta(){}}",
			"enum Box{Alpha;void beta(){if(ready);for(;;);tag:;}}"
		},
		{
			"Separator",
			"go",
			"package main\nfunc f(){\nx:=1;\n_ = x;\n}\n",
			"package main\nfunc f(){x:=1\n_ = x\n}\n",
			"package main\nfunc f(){for i:=0;i<1;i++{}}\n"
		},
		{
			"Separator",
			"rust",
			"fn alpha(){};mod beta{fn gamma(){};}fn delta(){;;match count{0=>alpha(),_=>beta()};;let count=1;;}",
			"fn alpha(){}mod beta{fn gamma(){}}fn delta(){match count{0=>alpha(),_=>beta()};let count=1;}",
			"struct Box;fn alpha(){let count={1};match count{0=>beta(),_=>gamma()};}"
		},
		{
			"Separator",
			"php",
			"<?php ;function alpha(){};;alpha();;",
			"<?php function alpha(){}alpha();",
			"<?php if($ready);for(;;);tag:;"
		},
		{
			"Separator",
			"javascript",
			"class Box{;alpha(){};count=1;;}alpha();;(beta)();",
			"class Box{alpha(){}count=1;}alpha();(beta)();",
			"class Box{count=1;}if(ready);for(;;);tag:;"
		},
		{
			"Separator",
			"typescript",
			"class Box{;alpha():void{};count=1;;}alpha();;[beta].map(alpha);",
			"class Box{alpha():void{}count=1;}alpha();[beta].map(alpha);",
			"class Box{count=1;}if(ready);for(;;);tag:;"
		},
		{ "Separator", "ruby", ";;alpha();;", "alpha()", "alpha()" },
		{ "Separator", "css", ".alpha{;color:red;;}", ".alpha{color:red;}", ";.alpha{color:red;}" },
		{
			"Separator",
			"css",
			"@FONT-FACE{;font-family:alpha;;}",
			"@FONT-FACE{font-family:alpha;}",
			"@media alpha{;.beta{color:red;}}"
		},
		{ "Separator", "scss", "@mixin alpha{;;};", "@mixin alpha{}", "@mixin alpha{}" },
		{
			"Separator",
			"scss",
			".alpha{;color:red;;};;@include alpha;;$count:1;;",
			".alpha{color:red;}@include alpha;$count:1;",
			".alpha{color:red;}@include alpha;$count:1;"
		},
		{ "TypeAssociation", "typescript", "type T=|number|string;", "type T=number|string;", "type T=number&(string&{});" },
		{ "Tuple", "python", "x=(1,2)\n", "x=1,2\n", "f((1,2))\n" }
	};
	for(const RuleCase &Input : Inputs) {
		if(
			std::string_view(Input.Rule) == "ExplicitReturn" || std::string_view(Input.Rule) == "TailReturn" ||
			std::string_view(Input.Rule) == "StatementForms"
		) {
			Core::SyntaxModel Protected = Project(Lang::FromName(Input.Lang), Input.Input);
			const std::vector<std::string> ProtectedLexemes = GetOracleLexemes(Protected);
			Core::KindDef Error = *Protected.GetNode(Protected.GetRoot()).Kind.Def;
			Error.Roles.set(static_cast<size_t>(Core::Role::Error));
			Error.InitRoleList();
			Core::SyntaxNormalizerAccess::SetErrorAncestor(Protected, Error);
			Check(
				!Core::SyntaxNormalizerAccess::RunIndividualRule(Protected, Core::SyntaxNormalizerAccess::GetFixtureRule(Input.Rule)),
				"a rule crossed an error ancestor"
			);
			Check(GetOracleLexemes(Protected) == ProtectedLexemes, "an error ancestor permitted a token change");
		}
		std::fprintf(stdout, "individual contract %s\n", Input.Rule);
		const ::Lang Lang = Lang::FromName(Input.Lang);
		const Core::SyntaxModel Oracle = Project(Lang, Input.Ref);
		Check(!Oracle.GetNode(Oracle.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError), "a handwritten oracle is unreadable");
		const std::vector<std::string> Expected = GetOracleLexemes(Oracle);
		for(const bool IsCounterexample : { false, true }) {
			const char *const Src = IsCounterexample ? Input.Counterexample : Input.Input;
			Core::SyntaxModel Syntax = Project(Lang, Src);
			Check(
				!Syntax.GetNode(Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError),
				"an individual rule source is unreadable"
			);
			const Core::SyntaxModel Original = Syntax;
			std::fprintf(stdout, "individual rule %s %s\n", Input.Rule, IsCounterexample ? "negative" : "positive");
			const size_t Applied =
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule(Input.Rule));
			const std::string Ctx = std::string(Input.Rule) + " (" + Input.Lang + "): " + Src;
			if(IsCounterexample) {
				NodeCorrespondence Nodes;
				Check(IsSameSyntax(Syntax, Original, Nodes), (Ctx + ": a counterexample changed structure, lexemes or binding").c_str());
			} else {
				Check(Applied, (Ctx + ": a rule did not fire").c_str());
				Check(GetOracleLexemes(Syntax) == Expected, (Ctx + ": individual rule lexemes differ from the independent oracle").c_str());
				Check(GetOracleBranches(Syntax) == GetOracleBranches(Oracle), "a rule changed condition or body ownership");
				if(std::string_view(Input.Rule) == "Declarations") {
					Check(
						GetOracleStructure(Syntax) == GetOracleStructure(Oracle),
						(Ctx + ": generated declaration kinds or child roles differ from the oracle").c_str()
					);
				}
			}
		}
	}
	// 終了
	return;
}

/**
 * 後置ラムダの呼出先を保持した括弧の照合関数
 * 固定テストケースの整形の総費用 Q に対し O(Q)
 * @throws std::bad_alloc モデル又は対応表の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノード又は対応先が表に無い場合
 * @throws std::runtime_error 必要な括弧の喪失又は冗長な外層の残存が有る場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 */
static void CheckTrailingLambdaCalls() {
	// 冗長な外層だけを除き，波括弧を外せないラムダの文の本体を展開した手期待（内側の呼出へラムダを渡す形にしない）
	for(const Lang::ID Id : { Lang::Kotlin, Lang::Swift }) {
		const std::string Binding = Id == Lang::Kotlin ? "val" : "let";
		const FormatResult Result = Formatter{ Core::LineBreaker(128) }.Format(Binding + " x = ((f())) { 42 }\n", Lang::Get(Id), false);
		Check(
			Result.Reason == FailureReason::None && Result.Text == Binding + " x = (f()) {\n\t42\n}\n",
			"a trailing lambda lost its parenthesized receiver or moved into the receiver call"
		);
	}
	// 終了
	return;
}

enum class WorkScaleKind : uint8_t {
	CSharpCallChain,
	CallArgParens,
	JavaBracedCallBranches,
	JavaCallBranches,
	LeadingUnion,
	LongMixedDecl,
	MixedDecls,
	NestedBindingRefs,
	NestedParens,
	NestedStmt,
	NestedUnchangedStmt,
	PhpBracedCallBranches,
	PhpCallBranches,
	PostfixIncrement,
	PrefixIncrement,
	RustForeignMacros,
	RustLocalMacros,
	RustMethodReturns,
	SplitDecls
}; // 入力規模を同じ倍率で増やす正規化のソースの種類

/**
 * 作業量の反例と手期待のソースの構築関数
 * 出力のトークン長 B に対し O(B)
 * @param Kind ソースの種類
 * @param Count 増やすノード又は宣言の数
 * @return 言語，製品の規則名，入力及び手期待のソース
 * @throws std::bad_alloc ソースのメモリーを確保出来ない場合
 * @throws std::length_error ソースの長さが上限を超える場合
 */
static std::tuple<Lang::ID, const char *, std::string, std::string> WorkScaleSrc(const WorkScaleKind Kind, const size_t Count) {
	// 作業量を照合する入力と手期待の準備
	std::string Src, Expected;
	Lang::ID Lang = Lang::Cpp;
	const char *Rule = "Increment";
	switch(Kind) {
	case WorkScaleKind::CSharpCallChain:
		Lang = Lang::CSharp;
		Rule = "ExplicitReturn";
		Src = "class C{void F(){var x=a";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += ".F()";
		Expected = Src + ";return;}}";
		Src += ";}}";
		break;
	case WorkScaleKind::CallArgParens:
		Rule = "Parentheses";
		Src = Expected = "void f(){";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += "(g(";
			Expected += "g(";
		}
		Src += "1";
		Expected += "1";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += "))";
			Expected += ")";
		}
		Src += ";}";
		Expected += ";}";
		break;
	case WorkScaleKind::JavaBracedCallBranches:
	case WorkScaleKind::JavaCallBranches:
	case WorkScaleKind::PhpBracedCallBranches:
	case WorkScaleKind::PhpCallBranches:
		{
			const bool IsJava = Kind == WorkScaleKind::JavaBracedCallBranches || Kind == WorkScaleKind::JavaCallBranches;
			const bool IsBraced = Kind == WorkScaleKind::JavaBracedCallBranches || Kind == WorkScaleKind::PhpBracedCallBranches;
			Lang = IsJava ? Lang::Java : Lang::PHP;
			Rule = "ExplicitReturn";
			Src = IsJava ? "class C{void f(){" : "<?php function f(){";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Src += IsJava ? "if(x)" : "if($x)";
				Src += IsBraced ? "{g();g();}else " : "g();else ";
			}
			Src += IsBraced ? "{h();h();}" : "h();";
			Expected = Src + (IsJava ? "return;}}" : "return;}");
			Src += IsJava ? "}}" : "}";
			break;
		}
	case WorkScaleKind::LeadingUnion:
		Lang = Lang::TypeScript;
		Rule = "TypeAssociation";
		Src = "type T=|";
		Expected = "type T=";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			if(Idx) {
				Src += "|";
				Expected += "|";
			}
			const std::string Name = "A" + std::to_string(Idx);
			Src += Name;
			Expected += Name;
		}
		Src += ";";
		Expected += ";";
		break;
	case WorkScaleKind::PostfixIncrement:
	case WorkScaleKind::PrefixIncrement:
		Src = Expected = "void f(){int i=0;";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += Kind == WorkScaleKind::PostfixIncrement ? "i++;" : "++i;";
			Expected += "++i;";
		}
		Src += "return;}";
		Expected += "return;}";
		break;
	case WorkScaleKind::RustLocalMacros:
	case WorkScaleKind::RustForeignMacros:
		Lang = Lang::Rust;
		Rule = "Declarations";
		if(Kind == WorkScaleKind::RustForeignMacros) for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Function = "fn h" + std::to_string(Idx) + "(){println!(\"x\");}\n";
			Src += Function;
			Expected += Function;
		}
		Src += "fn f(){\n";
		Expected += "fn f(){\n";
		if(Kind == WorkScaleKind::RustLocalMacros) for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += "println!(\"x\");\n";
			Expected += "println!(\"x\");\n";
		}
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Item = "a" + std::to_string(Idx) + "=0;\n";
			Src += "let mut " + Item;
			Expected += "let " + Item;
		}
		Src += "g(a0);}";
		Expected += "g(a0);}";
		break;
	case WorkScaleKind::NestedBindingRefs:
		Lang = Lang::JavaScript;
		Rule = "Declarations";
		Src = "function f(y){let x=";
		Expected = "function f(y){const x=";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += "y+(";
			Expected += "y+(";
		}
		Src += "y" + std::string(Count, ')') + ";}";
		Expected += "y" + std::string(Count, ')') + ";}";
		break;
	case WorkScaleKind::NestedParens:
		Lang = Lang::C;
		Rule = "Parentheses";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += Idx % 2 ? "b*(" : "a+(";
		Src += "x";
		Src.append(Count, ')');
		Src = "int f(int a,int b,int x){return " + Src + ";}";
		// 加算の右項の乗算は括弧を要さず，乗算の右項の加算は要する
		for(size_t Idx = 0; Idx < Count; ++Idx) Expected += !(Idx % 2) ? "a+" : Idx + 1 < Count ? "b*(" : "b*";
		Expected += "x";
		Expected.append(Count - 1 >> 1, ')');
		Expected = "int f(int a,int b,int x){return " + Expected + ";}";
		break;
	case WorkScaleKind::NestedStmt:
	case WorkScaleKind::NestedUnchangedStmt:
		Lang = Lang::Ruby;
		Rule = "StatementForms";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "if ready\n";
		Src += Kind == WorkScaleKind::NestedStmt ? "g\n" : "g\nh\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "end\n";
		if(Kind == WorkScaleKind::NestedUnchangedStmt) Expected = Src;
		else {
			// 後置形式は左結合なので，内側の条件から同じ順に並ぶ
			Expected = "g";
			for(size_t Idx = 0; Idx < Count; ++Idx) Expected += " if ready";
			Expected += "\n";
		}
		break;
	case WorkScaleKind::RustMethodReturns:
		Lang = Lang::Rust;
		Rule = "ExplicitReturn";
		Src = Expected = "struct Box { count:u32 }\nimpl Box {\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Head = "fn alpha" + std::to_string(Idx) + "(&mut self) -> u32 {let value=self.count;";
			Src += Head + "value.alpha()}\n";
			Expected += Head + "return value.alpha();}\n";
		}
		Src += "}\n";
		Expected += "}\n";
		break;
	case WorkScaleKind::SplitDecls:
		Lang = Lang::C;
		Rule = "Declarations";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Num = std::to_string(Idx);
			Src += "int a" + Num + ",b" + Num + ";\n";
			Expected += "int a" + Num + ";int b" + Num + ";\n";
		}
		break;
	case WorkScaleKind::MixedDecls:
	case WorkScaleKind::LongMixedDecl:
		Lang = Lang::TypeScript;
		Rule = "Declarations";
		Src = Expected = "function f(){";
		if(Kind == WorkScaleKind::LongMixedDecl) Src += "let ";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Num = std::to_string(Idx);
			if(Kind == WorkScaleKind::MixedDecls) Src += "let ";
			else if(Idx) Src += ",";
			Src += "a" + Num + ":number=1,b" + Num + ":number=2";
			Expected += "const a" + Num + ":number=1;let b" + Num + ":number=2;";
			if(Kind == WorkScaleKind::MixedDecls) {
				Src += ";b" + Num + "=0;";
				Expected += "b" + Num + "=0;";
			}
		}
		if(Kind == WorkScaleKind::LongMixedDecl) {
			Src += ";";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				const std::string Write = "b" + std::to_string(Idx) + "=0;";
				Src += Write;
				Expected += Write;
			}
		}
		Src += "return;}";
		Expected += "return;}";
		break;
	}
	// 独立に構築した入力と手期待の返戻
	return { Lang, Rule, std::move(Src), std::move(Expected) };
}

/**
 * 構文の事実を含む観測の取得関数
 * 構文・固定定義・テキストの総量 Q に対し O(Q)
 * @param Syntax 観測する構文
 * @return 比較可能な観測
 * @throws std::bad_alloc 観測のメモリーを確保出来ない場合
 * @throws std::length_error 観測の長さが上限を超える場合
 * @throws std::out_of_range 照会するノードがノード表に無い場合
 */
static std::string ObservationOf(const Core::SyntaxModel &Syntax) {
	// 作業状態の準備
	Core::CoreObservation Observation(Syntax);
	Observation.ObserveSyntax(Syntax, Core::RewriteTrace());
	// 観測の返戻
	return Observation.Take();
}

/**
 * 入力を倍増する個別の正規化規則の意味と作業量の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckNormalizationWorkScale() {
	// 長い型の組直と，返戻式の括弧の除去で収集済に為った束縛の失効を同時に検査する
	{
		for(const size_t Count : { 300U, 600U, 1200U }) {
			std::string Types;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				if(Idx) Types += "|";
				Types += "\"n" + std::to_string(Idx) + "\"";
			}
			const std::string Src = "type Alpha=|" + Types + ";function alpha(index:string,other:string){"
			"if(flag){return(box[index]=get(other) as Alpha);}return(box[index]=value as Alpha);}";
			const std::string Expected = "type Alpha=" + Types + ";function alpha(index:string,other:string){"
			"if(flag)return box[index]=get(other) as Alpha;return box[index]=value as Alpha;}";
			Core::SyntaxModel Syntax = Project(Lang::Get(Lang::TypeScript), Src);
			const Core::SyntaxModel Oracle = Project(Lang::Get(Lang::TypeScript), Expected);
			Core::SyntaxNormalizer().Normalize(Syntax);
			Check(GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle), "a long union changed its terms or return expressions");
			Check(GetOracleBranches(Syntax) == GetOracleBranches(Oracle), "a long union changed return ownership");
			const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<const Core::SyntaxModel>(std::move(Syntax));
			const Core::FormatIR IR = Core::Canonicalizer::Build(*Normalized);
			Check(!IR.Sequence.empty(), "a long union did not reach the intermediate representation");
		}
	}
	// 固定の深さの反復と，１照会の祖先の深さを別に倍増させる
	for(const Lang::ID Language : { Lang::JavaScript, Lang::TypeScript }) for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "g(alpha / (beta * gamma));\n";
		const Core::SyntaxModel Statements = Project(Lang::Get(Language), Src);
		const std::vector<Core::NodeId> Parens = GetNodesWithRole(Statements, Core::Role::GroupingParen);
		Check(Parens.size() == Count, "parenthesis ancestry fixture lost a grouping parenthesis");
		Core::SyntaxNormalizerAccess::CheckDirectParenAncestors(Statements, Parens);
		const Core::SyntaxModel Nested =
		Project(Lang::Get(Language), "g(" + std::string(Count, '(') + "alpha" + std::string(Count, ')') + ");\n");
		const std::vector<Core::NodeId> Layers = GetNodesWithRole(Nested, Core::Role::GroupingParen);
		Check(Layers.size() == Count, "parenthesis ancestry fixture lost a nested layer");
		Core::SyntaxNormalizerAccess::CheckDirectParenAncestors(Nested, std::span<const Core::NodeId>(Layers).last(1));
	}
	// 正規化規則毎の作業量の倍増検査
	for(
		const WorkScaleKind Kind :
		{
			WorkScaleKind::CSharpCallChain,
			WorkScaleKind::CallArgParens,
			WorkScaleKind::JavaBracedCallBranches,
			WorkScaleKind::JavaCallBranches,
			WorkScaleKind::LeadingUnion,
			WorkScaleKind::LongMixedDecl,
			WorkScaleKind::MixedDecls,
			WorkScaleKind::NestedBindingRefs,
			WorkScaleKind::NestedParens,
			WorkScaleKind::NestedStmt,
			WorkScaleKind::NestedUnchangedStmt,
			WorkScaleKind::PhpBracedCallBranches,
			WorkScaleKind::PhpCallBranches,
			WorkScaleKind::PostfixIncrement,
			WorkScaleKind::PrefixIncrement,
			WorkScaleKind::RustForeignMacros,
			WorkScaleKind::RustLocalMacros,
			WorkScaleKind::RustMethodReturns,
			WorkScaleKind::SplitDecls
		}
	) {
		const bool IsBranchScale = Kind == WorkScaleKind::JavaBracedCallBranches || Kind == WorkScaleKind::JavaCallBranches ||
		Kind == WorkScaleKind::PhpBracedCallBranches || Kind == WorkScaleKind::PhpCallBranches;
		// 分岐連鎖の費用と呼出の深さに合わせ，手期待と倍増時の比を保つ小規模の入力にする
		const std::vector<size_t> Counts = IsBranchScale || Kind == WorkScaleKind::CallArgParens ?
		std::vector<size_t>{ 32, 64, 128 } :
		Kind == WorkScaleKind::CSharpCallChain ? std::vector<size_t>{ 256, 512, 1024, 2048 } : std::vector<size_t>{ 200, 400 };
		for(const size_t Count : Counts) {
			const std::tuple<Lang::ID, const char *, std::string, std::string> Input = WorkScaleSrc(Kind, Count);
			const ::Lang Lang = Lang::Get(std::get<0>(Input));
			Core::SyntaxModel Syntax = Project(Lang, std::get<2>(Input));
			const Core::SyntaxModel Oracle = Project(Lang, std::get<3>(Input));
			Check(
				!Syntax.GetNode(Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError) &&
				!Oracle.GetNode(Oracle.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError),
				"a review scale source or hand oracle was unreadable"
			);
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule(std::get<1>(Input)));
			Check(GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle), "a review scale result differs from its handwritten oracle");
			Check(GetOracleBranches(Syntax) == GetOracleBranches(Oracle), "a review scale result changed condition or body ownership");
		}
	}
	// 既知の計数を持つ木で，接続・切離・種別の名前付の変化を確認する
	{
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::JSON), "[1,2]\n");
		const Core::NodeId Array = Syntax.GetNamedChild(Syntax.GetRoot(), 0);
		const Core::NodeId First = Syntax.GetNamedChild(Array, 0), Second = Syntax.GetNamedChild(Array, 1);
		const Core::FormPart Number = Syntax.GetGenerationPartOf(First);
		const Core::FormPart Punctuation = Syntax.GetGenerationPartOf(Syntax.GetChild(Array, 2));
		const auto CheckCounts = [&] -> void {
			// 編集後の名前付の子数の照合
			for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				uint32_t Expected = 0;
				for(const Core::NodeId Child : Syntax.GetChildrenOf(Id)) Expected += static_cast<uint32_t>(Syntax.IsNamed(Child));
				Check(Syntax.GetNamedChildCount(Id) == Expected, "an edit left a stale named child count");
			}
			// 終了
			return;
		};
		CheckCounts();
		for(const bool IsNamed : { false, true }) {
			Core::RewriteStep Change { Core::RewriteKind::Reshape, First };
			Change.EditInserted().Def = IsNamed ? Number : Punctuation;
			Change.EditInserted().IsNamed = IsNamed;
			Change.EditInserted().Lexeme = IsNamed ? "1" : ",";
			Core::RewritePlan Plan;
			Plan.Steps.push_back(Change);
			Syntax.Apply(Plan);
			CheckCounts();
		}
		for(const Core::NodeId Parent : { Syntax.GetRoot(), Array }) {
			Core::RewriteStep Move { Core::RewriteKind::Move, Second };
			Move.Dst = Parent;
			Move.Idx = Syntax.GetChildCount(Parent) - static_cast<uint32_t>(Parent == Array);
			Core::RewritePlan Plan;
			Plan.Steps.push_back(Move);
			Syntax.Apply(Plan);
			CheckCounts();
		}
		Core::RewriteStep Insert { Core::RewriteKind::Insert, Array };
		Insert.Idx = 0;
		Insert.EditInserted().Def = Number;
		Insert.EditInserted().IsNamed = true;
		Insert.EditInserted().Lexeme = "3";
		Core::RewritePlan Plan;
		Plan.Steps.push_back(Insert);
		Syntax.Apply(Plan);
		CheckCounts();
		const Core::NodeId Added = Syntax.GetChild(Array, 0);
		Core::RewriteStep Wrap { Core::RewriteKind::Wrap, Added };
		Wrap.EditInserted().Def = Syntax.GetGenerationPartOf(Array);
		Wrap.EditInserted().IsNamed = true;
		Wrap.EditInserted().Children = { Core::GeneratedNode{ .Existing = Added } };
		Plan.Steps = { Wrap };
		Syntax.Apply(Plan);
		CheckCounts();
		Plan.Steps = { { Core::RewriteKind::Unwrap, Syntax.GetChild(Array, 0) } };
		Syntax.Apply(Plan);
		CheckCounts();
		Core::RewriteStep Rebuild { Core::RewriteKind::RebuildChildren, Array };
		Rebuild.EditInserted().Children = {
			Core::GeneratedNode{ .Existing = First },
			Core::GeneratedNode{ .Existing = Second },
			Core::GeneratedNode{ .Existing = Added }
		};
		Plan.Steps = { Rebuild };
		Syntax.Apply(Plan);
		CheckCounts();
		Core::RewriteStep Remove { Core::RewriteKind::RemoveSiblings, Array };
		Remove.EditExtra().RemovedSiblings = { { First, {}, {}, {} }, { Second, {}, {}, {} } };
		Plan.Steps = { Remove };
		Syntax.Apply(Plan);
		CheckCounts();
		Plan.Steps = { { Core::RewriteKind::Remove, Added } };
		Syntax.Apply(Plan);
		CheckCounts();
	}
	// 引用符の正規化と，同じ親で繰り返す計数を文字列の配列で倍増して照合する
	for(const Lang::ID Language : { Lang::JavaScript, Lang::TypeScript, Lang::Ruby, Lang::Python }) {
		for(const size_t Count : { 250, 500, 1000, 2000 }) {
			std::string Src = Language == Lang::JavaScript || Language == Lang::TypeScript ? "const H=[\n" : "H=[\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				if(Idx) Src += ",\n";
				Src += "\"a" + std::to_string(Idx) + "\"";
			}
			Src += "];\n";
			Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
			Core::NodeId Widest = Syntax.GetRoot();
			for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
				if(Syntax.GetChildCount(Id) > Syntax.GetChildCount(Widest)) Widest = Id;
			}
			Check(Syntax.GetNamedChildCount(Widest) == Count, "a string array lost a named element");
			#if !defined(ShaveFormatRefFacts)
			for(size_t Idx = 0; Idx < Count; ++Idx) Check(Syntax.GetNamedChildCount(Widest) == Count, "a repeated child count changed");
			#endif
			Core::SyntaxNormalizerAccess::Run(Syntax);
			Check(Syntax.GetNamedChildCount(Widest) == Count, "quote normalization changed the array's named child count");
			#if !defined(ShaveFormatRefFacts)
			#else
			static_cast<void>(Previous);
			#endif
		}
	}
	// 終了
	return;
}

/**
 * ネストした関数の宣言・返戻と可視名の共有の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckVisibleScopes() {
	// 可視スコープの照合
	// ネストした本体は自身の宣言だけを収集し，呼出又はローカル変数の条件は外側の表を要しない
	for(const Lang::ID Language : { Lang::CSharp, Lang::Java }) {
		for(const bool UsesLocal : { false, true }) for(const size_t Count : { 8U, 16U, 32U, 64U, 128U }) {
			const bool IsJava = Language == Lang::Java;
			const std::string Type = IsJava ? "boolean" : "bool";
			std::string Src = "class C { " + Type + " Get(){return false;} void Use(){} void F0(){";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				const std::string Name = "c" + std::to_string(Idx);
				if(UsesLocal) Src += Type + " " + Name + "=Get();while(" + Name + "){}";
				else Src += "while(Get()){}";
				if(IsJava) Src += "class L" + std::to_string(Idx) + "{";
				Src += "void F" + std::to_string(Idx + 1) + "(){";
			}
			Src += "Use();" + std::string((IsJava ? Count << 1 : Count) + 2, '}');
			Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
			Syntax.BuildRoleIdx();
			const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::ExplicitResultFunction);
			Check(Functions.size() == Count + 3, "nested declarations lost their independent functions");
			const Core::ControlFlow Flow(Syntax);
			for(const Core::NodeId Function : Functions) {
				if(!Syntax.GetLexemeOf(Syntax.GetFieldChild(Function, Core::ChildRole::Name)).starts_with("F")) continue;
				const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
				Check(End.has_value(), "a nested function lost its return shape");
				Check(Flow.EndReach(Function, *End) == Core::EndReachability::Reachable, "a nonconstant loop closed the nested function");
			}
			Core::SyntaxNormalizerAccess::Run(Syntax);
			if(IsJava && UsesLocal) {
				const std::vector<Core::NodeId> Declarations = GetNodesWithRole(Syntax, Core::Role::FinalizableLocal);
				Check(Declarations.size() == Count, "nested local declarations lost their expected count");
				for(const Core::NodeId Declaration : Declarations) {
					const Core::NodeId Modifiers = Syntax.GetFirstNamedChildWithRole(Declaration, Core::Role::ModifierSeq);
					Check(Syntax.HasWordChild(Modifiers, Core::Word::ImmutableBinding), "a nested unchanged binding lost its final modifier");
				}
			}
		}
	}
	// 終了
	return;
}

/**
 * 呼出先の表の所有と，独立・ネストした関数の束縛の検査関数
 * 固定した規模の投影・照会・規則適用の総費用 Q に対し O(Q)
 * @throws std::runtime_error 呼出の数又は返戻の補完が手期待と異なる場合
 * @throws std::bad_alloc ソース・構文又は照会のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error ソース又は構文の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::system_error 入出力又は並列実行の準備が失敗する場合
 */
static void CheckCallableScopes() {
	// 呼出スコープ毎の呼出の解決の倍増検査
	for(const Lang::ID Language : { Lang::Cpp, Lang::JavaScript, Lang::TypeScript, Lang::Python }) {
		for(const size_t Count : { 64U, 128U, 256U, 512U }) {
			std::string Src;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				const std::string Name = "F" + std::to_string(Idx);
				Src += Language == Lang::Python ?
				"def " + Name + "(x):\n x = G(x)\n return x\n" :
				(Language == Lang::Cpp ? "int " : "function ") + Name + (Language == Lang::Cpp ? "(int x)" : "(x)") + "{x=G(x);return x;}\n";
			}
			const Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
			const std::vector<Core::NodeId> Calls = GetNodesWithRole(Syntax, Core::Role::CallNode);
			Check(Calls.size() == Count, "a callable scope fixture lost its assignments or calls");
			for(const Core::NodeId Call : Calls) Core::SyntaxNormalizerAccess::GetCallResolution(Core::ControlFlow(Syntax), Call);
		}
	}
	for(const Lang::ID Language : { Lang::JavaScript, Lang::TypeScript }) for(const size_t Count : { 32U, 64U, 128U, 256U }) {
		std::string Src = "function Outer(){", Expected = Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Head = "function F" + std::to_string(Idx) + "(x){x=G(x);H(x);";
			Src += Head + "}";
			Expected += Head + "return;}";
		}
		Src += "H();}";
		Expected += "H();return;}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
		const Core::SyntaxModel Oracle = Project(Lang::Get(Language), Expected);
		Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("ExplicitReturn"));
		Check(GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle), "nested return completion changed its hand oracle");
	}
	// 終了
	return;
}

/**
 * Rust の末尾の名前を，束縛先の場所と一時値に区別する検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 末尾の補完が寿命保存の手期待と異なる場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error ソース又は構文の要素数上限を超える場合
 * @throws std::out_of_range 照会する識別子が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::system_error 入出力・同期又は並列実行の準備が失敗する場合
 */
static void CheckTailBindingTemps() {
	// 返戻する一時値の寿命の照合
	const std::string Prelude = "struct D(u8);impl Drop for D{fn drop(&mut self){return;}}struct Unit;const TEMP:D=D(1);"
	"const ARRAY:[D;1]=[D(1)];enum E{Unit}impl D{const ASSOCIATED:D=D(1);}mod m{pub const "
	"TEMP:super::D=super::D(1);}use m::TEMP as ALIAS;fn Use<T>(_:&T)->i32{return 0;}";
	for(
		const std::string_view Value :
		{ "ALIAS", "ARRAY[0]", "D::ASSOCIATED", "E::Unit", "TEMP", "TEMP.0", "UNKNOWN", "Unit", "m::TEMP" }
	) for(const size_t Layers : { 0U, 1U, 2U }) {
		const std::string Val = std::string(Layers, '(') + std::string(Value) + std::string(Layers, ')');
		const std::string Src = Prelude + "fn F(arg:D)->i32{let guard=arg;Use(&" + Val + ")}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Rust), Src);
		const Core::SyntaxModel Oracle = Project(Lang::Get(Lang::Rust), Src);
		Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("ExplicitReturn"));
		Check(
			GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle),
			"a constant or unresolved path certified tail temporary lifetime",
			Src.c_str()
		);
	}
	for(const std::string_view Value : { "arg", "guard", "guard.0", "guard[0]" }) {
		const std::string Head =
		Prelude + "fn F(arg:" + (Value == "arg" ? "&D" : Value == "guard[0]" ? "[D;1]" : "D") + ")->i32{let guard=arg;";
		const std::string Src = Head + "Use(&" + std::string(Value) + ")}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Rust), Src);
		const Core::SyntaxModel Oracle = Project(Lang::Get(Lang::Rust), Head + "return Use(&" + std::string(Value) + ");}");
		Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("ExplicitReturn"));
		Check(
			GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle),
			"a resolved local place lost safe tail return completion",
			Src.c_str()
		);
	}
	// 文法が見逃す成立条件も，入力と完成候補の各々から同じ手期待で確かめる
	struct AdmissionCase {
		const char *Lang;
		const char *Src;
		bool IsAccepted;
	};
	constexpr AdmissionCase Admissions[] {
		{ "c", "int F { return 1; }", false },
		{ "c", "int (*F) {return 1;}", false },
		{ "c", "int F[2] {return 1;}", false },
		{ "c", "class A {int x;};", false },
		{ "c", "int F(void){return 1;}", true },
		{ "c", "int (*F(void))(void){return 0;}", true },
		{ "c", "#define F f()\nint F {return 1;}", true },
		{ "c", "#define F 1\nint F {return 1;}", false },
		{ "c", "#define G f()\n#define F G\nint F {return 1;}", true },
		{ "cpp", "int &F {return 1;}", false },
		{ "cpp", "struct C{operator int(){return 1;} C(){} ~C(){}};", true },
		{ "h", "int F {return 1;}", false },
		{ "h", "class A {int x;};", true },
		{ "json", "// c\n{\"a\":1}", true },
		{ "json", "[1,]", true },
		{ "json", "{\"a\":\"// c /* c */\"}", true },
		{ "css", ".a{content:\"\v\";}", true },
		{ "css", ".a{\vcontent:\"x\";}", false },
		{ "scss", ".a{content:\"\v\";}", true },
		{ "scss", ".a{\vcontent:\"x\";}", false }
	};
	for(const AdmissionCase &Fixture : Admissions) {
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::FromName(Fixture.Lang));
		const std::string Src = Fixture.Src;
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
		ParseInput Input = ParseAdapter::Read(Profile, Normalized);
		Check(Input.Decision == ParseDecision::Continue, "an admission fixture stopped before parsing", Fixture.Src);
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		Check(
			Parsed.GetParseDecision() != ParseDecision::Fail && Parsed.HasOriginalInputError() != Fixture.IsAccepted &&
			(!Fixture.IsAccepted || Parsed.GetParseDecision() == ParseDecision::Continue),
			"declarator or dialect admission differs",
			Fixture.Src
		);
		if(!Fixture.IsAccepted) {
			Check(
				Parsed.GetParseIssue() == ParseIssue::InputSyntax && !Input.ProtectedRanges.empty(),
				"a malformed definition or dialect lost its input error",
				Fixture.Src
			);
		}
	}
	// 公式の文法の形でない HTML 標準の構文エラーの形（引用符の無い属性値の中の `=`）は，受理せずに保護領域として部分整形する（整形仕様 5.4，5.5）
	{
		constexpr std::string_view Fixture = "<a href=alpha?count=1%20&#038;beta’ data-alpha=gamma>alpha</a>\n<p>beta</p>";
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::HTML));
		const std::string Src(Fixture);
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
		ParseInput Input = ParseAdapter::Read(Profile, Normalized);
		Check(Input.Decision == ParseDecision::Continue, "an unquoted attribute value fixture stopped before parsing", Src.c_str());
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		Check(
			Parsed.GetParseDecision() == ParseDecision::Continue && Parsed.HasOriginalInputError() && !Input.ProtectedRanges.empty(),
			"an unquoted attribute value with an equals sign was not protected for partial formatting",
			Src.c_str()
		);
	}
	// 終了
	return;
}

/**
 * 構文受理の事実と文の改行の共通走査の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckParseAdmission() {
	// 前置型の開始語が無い正常な木を，修復せずに受理する
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::TypeScript));
		for(const size_t Count : { 32U, 64U, 128U }) {
			std::string Text;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Text += "function alpha" + std::to_string(Idx) + "(count: number): number { return count + 1; }\n";
			}
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
			const ParsedTree Parsed = SyntaxParser::Parse(Profile, Input);
			Check(
				Parsed.IsParsed() && Parsed.GetParseDecision() == ParseDecision::Continue && !ts_node_has_error(Parsed.GetRoot()),
				"valid prefix-free code was rejected or acquired a syntax error"
			);
		}
	}
	// コメントの個数に依らず，閉じない実引数を構文エラーとして残す
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::FromName("scss"));
		for(const size_t Count : { 0U, 64U, 128U }) {
			std::string Text;
			for(size_t Idx = 0; Idx < Count; ++Idx) Text += "/* alpha */\n";
			Text += "@include alpha(\n";
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
			const ParsedTree Parsed = SyntaxParser::Parse(Profile, Input);
			Check(ts_node_has_error(Parsed.GetRoot()), "the unclosed argument case lost its parser error");
		}
	}
	// 受理時の構文走査と改行判定の照合
	// 受理の事実は親子表の同じ訪問で求め，改行の判定は原文順の葉を使う
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Python));
		for(const size_t Count : { 16U, 32U, 64U }) {
			std::string Text;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Text += "def f" + std::to_string(Idx) + "():\n    x = (1 +\n         2)\n    return x\n";
			}
			ParseInput Input;
			Input.Profile = &Profile;
			Input.Src.emplace(Profile, Text);
			Input.SrcText = Text;
			const ParsedTree Parsed = SyntaxParser::Parse(Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "cached admission rejected a valid multiline statement");
		}
	}
	// 宣言子の受理を繰り返しても木を再走査せず，候補数に比例する作業を保つ
	for(const Lang Lang : { Lang::Get(Lang::C), Lang::Get(Lang::Cpp) }) {
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
		for(const size_t Count : { 16U, 32U, 64U, 128U }) {
			std::string Text;
			for(size_t Idx = 0; Idx < Count; ++Idx) Text += "int F" + std::to_string(Idx) + "(void){return 1;}\n";
			const ParsedTree Parsed(Profile, Text);
			Check(!SyntaxParser::CountMalformedCDefs(Parsed), "declarator admission rejected ordinary functions", Text.c_str());
			Check(!SyntaxParser::CountMalformedCDefs(Parsed), "cached declarator facts changed their result", Text.c_str());
		}
	}
	// コメント末尾のバックスラッシュと，正規のコードの行継続を区別する
	struct BreakFixture {
		const char *Text; // 調べる論理行と見出
		bool IsAccepted; // 処理系が受理するか
	};
	constexpr BreakFixture Fixtures[] = {
		{ "x = # c\\\n1\n", false },
		{ "x = 1 + # c\\\n2\n", false },
		{ "x = - # c\\\n2\n", false },
		{ "if True # c\\\n:\n    pass\n", false },
		{ "while True # c\\\n:\n    break\n", false },
		{ "for x in # c\\\nxs:\n    pass\n", false },
		{ "def f # c\\\n():\n    pass\n", false },
		{ "class C # c\\\n:\n    pass\n", false },
		{ "import # c\\\nos\n", false },
		{ "from os # c\\\nimport path\n", false },
		{ "assert True, # c\\\n'message'\n", false },
		{ "def f():\n    return 1 + # c\\\n    2\n", false },
		{ "x = 1 + # c\\\n# other\\\n2\n", false },
		{ "x = 1 + \\\n2\n", true },
		{ "x = (1 + # c\\\n2)\n", true }
	};
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Python));
	for(const BreakFixture &Fixture : Fixtures) for(const bool IsCrLf : { false, true }) {
		std::string Text;
		for(const char Ch : std::string_view(Fixture.Text)) {
			if(IsCrLf && Ch == '\n') Text += '\r';
			Text += Ch;
		}
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
		ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
		ParseDecision Decision = Input.Decision;
		if(Decision == ParseDecision::Continue) Decision = SyntaxParser::Parse(*Input.Profile, Input).GetParseDecision();
		Check(
			Decision == ParseDecision::Continue == Fixture.IsAccepted,
			"statement admission confused comment text with a code continuation",
			Text.c_str()
		);
	}
	// 不正な所属の１９形と，コメント・引用・継続・深さの正規の対照を同じ受理経路で確かめる
	constexpr BreakFixture Indentation[] {
		{ "x = 1, \\\n        2\n", true },
		{ "for x in 1, \\\n        2:\n    pass\n", true },
		{ "    x=1\n", false },
		{ "x=1\n    y=2\n", false },
		{ "if True:\n    x=1\n  y=2\n", false },
		{ "if True:\n    x=1\n     y=2\n", false },
		{ "if True:\n\tx=1\n        y=2\n", false },
		{ "if True:\n    x=1\n\ty=2\n", false },
		{ "def F():\n x=1\n  return x\n", false },
		{ "class A:\n x=1\n  y=2\n", false },
		{ "for x in X:\n    f()\n     g()\n", false },
		{ "while P:\n    f()\n     g()\n", false },
		{ "with M():\n    f()\n     g()\n", false },
		{ "try:\n    f()\n     g()\nexcept E:\n    h()\n", false },
		{ "try:\n    f()\nexcept E:\n    g()\n     h()\n", false },
		{ "try:\n    f()\nfinally:\n    g()\n     h()\n", false },
		{ "if P:\n    f()\nelse:\n    g()\n     h()\n", false },
		{ "if P:\n    f()\nelif Q:\n    g()\n     h()\n", false },
		{ "match x:\n    case 1:\n        f()\n         g()\n", false },
		{ "async def F():\n    f()\n     g()\n", false },
		{ "if P:\n    f()\n    # anchor\n     g()\n", false },
		{ "if True:\n    x=1\n    y=2\nz=3\n", true },
		{ "if True:\n\tx=1\n\tif True:\n\t\ty=2\n\tz=3\n", true },
		{ "if True:\n x=1\n if True:\n       y=2\n z=3\nif True:\n           x=4\n", true },
		{ "    # first\nif True:\n# shallow\n    x=1\n              # deep\n    y=2\n", true },
		{ "if True:\n    x=1\n \t \n\n    y=2\n", true },
		{ "if True:\n    x=(1+\n        2)\n    y=[\n1,\n    2]\n", true },
		{ "if True:\n    x=1+\\\n2\n    y=2\n", true },
		{ "if True:\n    \\\nx=1\n    y=2\n", true },
		{ "if True:\n\\\n    x=1\n    y=2\n", true },
		{ "if True:\n  \\\n       \\\nx=1\n  y=2\n", true },
		{ "if True:\n    x=1\n\t\f    y=2\n", true },
		{ "if True:\n\t x=1\n\t if True:\n\t\t y=2\n\t z=3\n", true },
		{ "if True: x=1; y=2\nif False: z=3\n", true },
		{ "if True:\n    x=\"\"\"first\n    second\nzero\n\"\"\"\n    y=2\n", true },
		{ "if True:\n    x=\"\"\"first\n\\n\nlast\"\"\"\n    y=2\n", true },
		{ "if True:\n    x=\"\"\"first\n\\n\nlast\"\"\"\n     y=2\n", false },
		{ "x=f\"\"\"first\n\v\\n\n{1+\n2}\nlast\"\"\"\n", true },
		{ "x=f\"\"\"first\n{1\v+2}\nlast\"\"\"\n", false },
		{ "if True:\n    x=f\"\"\"first {\n1+2\n} last\"\"\"\n    y=2\n", true },
		{ "match x:\n  case 1:\n      x=1\n  case 2:\n      x=2\n", true },
		{ "@decorator\ndef f():\n  pass\n", true },
		{ "if (\nTrue\n):\n    pass\n", true },
		{ "if \\\n True:\n    pass\n", true },
		{ "\t\fx=1\n", true },
		{ "if True:\n\tx=1\n\tif True:\n\t\ty=2\n        z=3\n", false },
		{ "x=lambda:\n    1\n", false }
	};
	for(const BreakFixture &Fixture : Indentation) for(const bool IsCrLf : { false, true }) {
		std::string Text;
		for(const char Char : std::string_view(Fixture.Text)) {
			if(IsCrLf && Char == '\n') Text += '\r';
			Text += Char;
		}
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
		ParseInput Input = ParseAdapter::Read(Profile, Normalized);
		Check(Input.Decision == ParseDecision::Continue, "an indentation fixture failed before admission", Fixture.Text);
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		Check(
			Parsed.GetParseDecision() != ParseDecision::Fail && Parsed.HasOriginalInputError() != Fixture.IsAccepted &&
			(!Fixture.IsAccepted || Parsed.GetParseDecision() == ParseDecision::Continue),
			"indentation admission differs from the hand expectation",
			Fixture.Text
		);
		if(!Fixture.IsAccepted) {
			Check(
				Parsed.GetParseIssue() == ParseIssue::InputSyntax && !Input.ProtectedRanges.empty(),
				"invalid indentation lost its input-syntax classification",
				Fixture.Text
			);
		}
	}
	// 終了
	return;
}

/**
 * 空白・コメントの共有事実と入力側・検証側の投影の作業量の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckProjectionWork() {
	// 標準の供給元・呼出効果・未確定な再定義の投影
	{
		struct Fixture {
			::Lang::ID Language; // 入力の言語
			const char *Src; // 最初から書いた最小の入力
			const char *Call; // 空白を除いた呼出のトークン列又は引数無呼出の名前
			const char *Target; // 束縛を反映した標準の対象
			bool HasEffect = true; // 非復帰又は未確定な効果を持つか
			bool IsUnknown = false; // 再定義の効果を確定出来ないか
			std::optional<Core::EndReachability> Reach = std::nullopt; // 呼出後の捕捉を合成した到達可能性（無ければ呼出効果から定める）
		};
		constexpr Fixture Inputs[] {
			{ Lang::Go, "package alpha\nimport \"os\"\nfunc alpha() { os.Exit(0) }\n", "os.Exit(0)", "os.Exit" },
			{ Lang::Go, "package alpha\nimport beta \"os\"\nfunc alpha() { beta.Exit(0) }\n", "beta.Exit(0)", "os.Exit" },
			{ Lang::Go, "package alpha\nimport . \"os\"\nfunc alpha() { Exit(0) }\n", "Exit(0)", "os.Exit" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Fatal(1) }\n", "log.Fatal(1)", "log.Fatal" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Fatalf(\"%d\", 1) }\n", "log.Fatalf(\"%d\",1)", "log.Fatalf" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Fatalln(1) }\n", "log.Fatalln(1)", "log.Fatalln" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Panic(1) }\n", "log.Panic(1)", "log.Panic" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Panicf(\"%d\", 1) }\n", "log.Panicf(\"%d\",1)", "log.Panicf" },
			{ Lang::Go, "package alpha\nimport \"log\"\nfunc alpha() { log.Panicln(1) }\n", "log.Panicln(1)", "log.Panicln" },
			{ Lang::Go, "package alpha\nimport \"runtime\"\nfunc alpha() { runtime.Goexit() }\n", "runtime.Goexit()", "runtime.Goexit" },
			{ Lang::Go, "package alpha\nimport \"os\"\nfunc alpha(os Box) { os.Exit(0) }\n", "os.Exit(0)", "", false },
			{ Lang::Ruby, "def alpha; raise 1; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha; raise; end\n", "raise", "Kernel.raise" },
			{ Lang::Ruby, "def alpha; raise(1); end\n", "raise(1)", "Kernel.raise" },
			{ Lang::Ruby, "def alpha; raise.to_s; end\n", "raise", "Kernel.raise" },
			{ Lang::Ruby, "def alpha(flag); if flag then raise 1 else fail 2 end; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha(flag); unless flag then raise 1 else fail 2 end; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha(flag); if flag then raise 1 else observe; fail 2 end; end\n", "raise1", "Kernel.raise" },
			{
				Lang::Ruby,
				"def alpha(flag); if flag then raise 1; elsif other then fail 2; else abort; end; end\n",
				"raise1",
				"Kernel.raise"
			},
			{
				Lang::Ruby,
				"def alpha(flag); if flag then raise 1; elsif other then fail 2; end; end\n",
				"raise1",
				"Kernel.raise",
				true,
				false,
				Core::EndReachability::Reachable
			},
			{
				Lang::Ruby,
				"def alpha(flag); if flag then raise 1; elsif other then observe; else abort; end; end\n",
				"raise1",
				"Kernel.raise",
				true,
				false,
				Core::EndReachability::Reachable
			},
			{
				Lang::Ruby,
				"class Box; case flag; when 1; observe; else; def raise(value); value; end; end; def alpha; raise 1; end; end\n",
				"raise1",
				"",
				true,
				true
			},
			{
				Lang::Ruby,
				"def alpha(flag); if flag then raise 1 else 2 end; end\n",
				"raise1",
				"Kernel.raise",
				true,
				false,
				Core::EndReachability::Reachable
			},
			{ Lang::Ruby, "def alpha(flag); case flag; when true then raise 1; else fail 2; end; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha(flag); case flag; in true then raise 1; else fail 2; end; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "class Box; def alpha; raise 1; end; end\n", "raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha; Kernel.raise 1; end\n", "Kernel.raise1", "Kernel.raise" },
			{ Lang::Ruby, "def alpha; fail 1; end\n", "fail1", "Kernel.fail" },
			{ Lang::Ruby, "def alpha; fail; end\n", "fail", "Kernel.fail" },
			{ Lang::Ruby, "def alpha; throw :alpha; end\n", "throw:alpha", "Kernel.throw" },
			{ Lang::Ruby, "def alpha; exit(0); end\n", "exit(0)", "Kernel.exit" },
			{ Lang::Ruby, "def alpha; exit; end\n", "exit", "Kernel.exit" },
			{ Lang::Ruby, "def alpha; exit!(0); end\n", "exit!(0)", "Kernel.exit!" },
			{ Lang::Ruby, "def alpha; exit!; end\n", "exit!", "Kernel.exit!" },
			{ Lang::Ruby, "def alpha; abort; end\n", "abort", "Kernel.abort" },
			{ Lang::Ruby, "def alpha; yield; observe(); end\n", "observe()", "observe", false },
			{ Lang::Ruby, "def alpha; alias beta raise; 1; end\n", "raise", nullptr, false },
			{ Lang::Ruby, "def raise; 1; end\ndef alpha; raise; end\n", "raise", "", false },
			{ Lang::Ruby, "def raise(value); value; end\ndef alpha; raise 1; end\n", "raise1", "", false },
			{ Lang::Ruby, "def fail(value); value; end\ndef alpha; fail 1; end\n", "fail1", "", false },
			{ Lang::Ruby, "def throw(value); value; end\ndef alpha; throw :alpha; end\n", "throw:alpha", "", false },
			{ Lang::Ruby, "def exit(value); value; end\ndef alpha; exit(0); end\n", "exit(0)", "", false },
			{ Lang::Ruby, "def exit!(value); value; end\ndef alpha; exit!(0); end\n", "exit!(0)", "", false },
			{ Lang::Ruby, "def abort; 1; end\ndef alpha; abort; end\n", "abort", "", false },
			{ Lang::Ruby, "def alpha; exit(0); rescue; 1; end\n", "exit(0)", "Kernel.exit" },
			{
				Lang::Ruby,
				"def alpha; exit(0); rescue Exception; 1; end\n",
				"exit(0)",
				"Kernel.exit",
				true,
				false,
				Core::EndReachability::Reachable
			},
			{
				Lang::Ruby,
				"def alpha; exit(0); rescue SystemExit; 1; end\n",
				"exit(0)",
				"Kernel.exit",
				true,
				false,
				Core::EndReachability::Reachable
			},
			{ Lang::Ruby, "def alpha; catch(:alpha) { 1 }; end\n", "catch(:alpha){1}", "Kernel.catch", false },
			{ Lang::Ruby, "module Kernel; def raise(value); value; end; end\ndef alpha; raise 1; end\n", "raise1", "", true, true },
			{ Lang::Ruby, "class Box; define_method(:raise) { |value| value }; def alpha; raise 1; end; end\n", "raise1", "", true, true },
			{
				Lang::Ruby,
				"class Box; if ready; observe; def raise(value); value; end; end; def alpha; raise 1; end; end\n",
				"raise1",
				"",
				true,
				true
			},
			{ Lang::Python, "import sys as alpha\ndef beta():\n alpha.exit(1)\n", "alpha.exit(1)", "sys.exit" }
		};
		for(const Fixture &Input : Inputs) {
			Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Input.Language), Input.Src);
			const std::vector<Core::NodeId> Functions = GetNodesWithRole(Projection.Syntax, Core::Role::NamedFunctionDef);
			Check(!Functions.empty(), "a terminal call fixture lost its function", Input.Src);
			const Core::NodeId Function = Functions.back();
			const Core::NodeId Body = Projection.Syntax.GetFieldChild(Function, Core::ChildRole::Body);
			Check(Body != Core::NoNode, "a terminal call fixture lost its body", Input.Src);
			Core::NodeId Call = Core::NoNode;
			for(Core::NodeId Id = 0; Id < Projection.Syntax.GetNodeCount(); ++Id) if(
				Projection.Syntax.HasNodeWithin(Body, Id) && (
					Projection.Syntax.Is(Id, Core::Role::CallNode) ||
					Projection.Syntax.Is(Id, Core::Role::ImplicitCallName) && !Projection.Syntax.HasField(Id, Core::ChildRole::Name)
				) && Projection.Syntax.GetText(Id) == Input.Call
			) {
				Call = Id;
				break;
			}
			Check(Call != Core::NoNode, "a terminal call fixture lost its call", Input.Src);
			const Core::SyntaxFacts &Facts = Projection.Syntax.GetNode(Call).Facts;
			const bool HasExpectedReference = Input.Target ?
			Facts.GetExtra().Reference && Facts.GetExtra().Reference->Name == Input.Target &&
			Facts.GetExtra().Reference->IsUnknown == Input.IsUnknown :
			!Facts.GetExtra().Reference;
			Check(
				HasExpectedReference && static_cast<bool>(Facts.CallEffects) == Input.HasEffect,
				"projection lost the terminal call target or effects",
				Input.Src
			);
			const Core::ControlFlow Flow(Projection.Syntax);
			const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
			Check(End.has_value(), "a terminal call fixture lost its ordinary body", Input.Src);
			const Core::EndReachability Expected = Input.IsUnknown ?
			Core::EndReachability::Unknown :
			Input.HasEffect ? Core::EndReachability::Unreachable : Core::EndReachability::Reachable;
			Check(
				Flow.EndReach(Function, *End) == Input.Reach.value_or(Expected),
				"call effects were lost by the reachability shortcut or handler",
				Input.Src
			);
			// 投影の効果が末尾値の規則へ届き，独自定義の通常復帰も保たれる事を確かめる
			if(
				Input.Language == Lang::Ruby && !Core::SyntaxModel::HasNodeMatching(
					Projection.Syntax,
					Body,
					[&](const Core::NodeId Node) -> bool {
						// 通常経路と別に値を返す節の有無の返戻
						return Projection.Syntax.Is(Node, Core::Role::ExceptionSection);
					}
				)
			) {
				Core::SyntaxNormalizer Normalizer;
				Normalizer.Normalize(Projection.Syntax);
				const std::vector<Core::NodeId> NormalizedFunctions = GetNodesWithRole(Projection.Syntax, Core::Role::NamedFunctionDef);
				const Core::NodeId NormalizedBody = Projection.Syntax.GetFieldChild(NormalizedFunctions.back(), Core::ChildRole::Body);
				const bool HasValueReturn = Core::SyntaxModel::HasNodeMatching(
					Projection.Syntax,
					NormalizedBody,
					[&](const Core::NodeId Node) -> bool {
						// 明示された返戻かの返戻
						return Core::ControlFlow::IsReturn(Projection.Syntax, Node);
					}
				);
				Check(
					HasValueReturn == (Input.Reach.value_or(Expected) == Core::EndReachability::Reachable),
					"tail return completion ignored the bound call effects",
					Input.Src
				);
			}
		}
	}
	// 救済・代替・後始末を通常の文列に混ぜず，非復帰の後の返戻だけを報告する
	{
		struct Fixture {
			const char *Src; // 最初から書いた最小の入力
			size_t Count; // 通常経路の到達不能な返戻を含む文の数
		};
		constexpr Fixture Inputs[] {
			{ "def alpha; raise 1; return; end\n", 1 },
			{ "def alpha; raise; return; end\n", 1 },
			{ "def alpha; return observe; rescue; return 1; end\n", 0 },
			{ "def alpha; return observe; rescue; return 1; ensure; observe; end\n", 0 },
			{ "def alpha; raise 1; return; rescue; return 2; end\n", 1 }
		};
		for(const Fixture &Input : Inputs) {
			Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Lang::Ruby), Input.Src);
			const Core::SyntaxModel &Syntax = Projection.Syntax;
			const Core::NodeId Function = GetNodesWithRole(Syntax, Core::Role::NamedFunctionDef).back();
			Check(Syntax.Is(Function, Core::Role::OrdinaryFunctionDef), "a method was excluded from ordinary lint", Input.Src);
			const Core::ControlFlow Flow(Syntax);
			const Core::FunctionEnd End = *Flow.ClassifyFunction(Function);
			Check(
				Flow.GetReturningStmtsAfterTermination(End.Stmts, Flow.CollectGotoTargets(End.Stmts)).size() == Input.Count,
				"unreachable returns confused normal statements and handlers",
				Input.Src
			);
		}
	}
	// 本体ノードと開始キーワードを区別し，評価した本体だけを脱出の集計が参照する
	for(
		const char *const Src :
		{ "def alpha(flag); begin; return; end while flag; end\n", "def alpha(flag); begin; return; end until flag; end\n" }
	) {
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Ruby), Src);
		for(Core::NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) if(Syntax.Is(Node, Core::Role::CatchableBody)) {
			Check(Syntax.IsNamed(Node), "a keyword acquired a catchable body", Src);
		}
		const Core::NodeId Function = GetNodesWithRole(Syntax, Core::Role::NamedFunctionDef).back();
		const Core::ControlFlow Flow(Syntax);
		Check(
			Flow.EndReach(Function, *Flow.ClassifyFunction(Function)) == Core::EndReachability::Unreachable,
			"a post condition loop read an unvisited body or lost its return",
			Src
		);
	}
	// 保護した代入先を呼出へ変えず，正常な末尾値を明示し，エラーを越える末尾値は補完しない（整形仕様 5.4，6.6.1）
	{
		struct Fixture {
			const char *Src; // 最初から書いた最小の入力
			size_t Count; // 明示する返戻の数
		};
		constexpr Fixture Inputs[] {
			{ "def alpha\n count = 1\n value = = 2\n count\nend\n", 0 },
			{ "def alpha(count); count; end\n", 1 },
			{ "def alpha; count = 1; count; end\n", 1 }
		};
		for(const Fixture &Input : Inputs) {
			Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Ruby), Input.Src);
			const Core::NodeId Function = GetNodesWithRole(Syntax, Core::Role::NamedFunctionDef).back();
			const Core::NodeId Body = Syntax.GetFieldChild(Function, Core::ChildRole::Body);
			const Core::SyntaxFacts &Tail = Syntax.GetNode(Syntax.GetLastStmt(Body)).Facts;
			Check(!Tail.GetExtra().Reference && !Tail.CallEffects, "a local value read acquired call effects", Input.Src);
			for(Core::NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) {
				if(!Syntax.Is(Node, Core::Role::ImplicitCallName)) continue;
				const Core::BindingFact Binding = Syntax.GetBindingFact(Node);
				if(Binding.IsDecl || Binding.IsWrite) {
					Check(!Syntax.GetNode(Node).Facts.CallEffects, "a write target acquired call effects", Input.Src);
				}
			}
			Core::SyntaxNormalizer Normalizer;
			Normalizer.Normalize(Syntax);
			Check(
				GetNodesWithRole(Syntax, Core::Role::FlowReturn).size() == Input.Count,
				"tail return completion crossed an error or lost a normal value",
				Input.Src
			);
		}
	}
	// ネストした末尾の本体でも，同じ所有者の終端要約を使い，値の補完を１回だけ行う
	{
		for(const size_t Count : { 16U, 32U, 64U }) {
			std::string Src = "def alpha\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += "begin\n";
			Src += "observe()\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += "end\n";
			Src += "end\n";
			Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Ruby), Src);
			Core::SyntaxNormalizerAccess::Run(Syntax);
			const std::vector<Core::NodeId> Returns = GetNodesWithRole(Syntax, Core::Role::ArgReturn);
			const size_t ReturnCount = static_cast<size_t>(
				std::count_if(
					Returns.begin(),
					Returns.end(),
					[&](const Core::NodeId Node) -> bool {
						// 生成した返戻文だけを数え，無名の語のトークンは含めない
						return Syntax.IsNamed(Node);
					}
				)
			);
			Check(ReturnCount == 1, "nested tail completion duplicated or lost its value return");
		}
	}
	// コメントの無い木は世代毎に１度だけ調べ，其の後の分離・ディレクティブ収集では表を作り直さない
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::JSON));
		for(const size_t Count : { 32U, 64U, 128U }) {
			std::string Src = "{\"items\":[";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				if(Idx) Src += ',';
				Src += "{\"name\":\"// text /* text */\",\"values\":[\"left\",\"right\"]}";
			}
			Src += "]}\n";
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
			ParseInput Input = ParseAdapter::Read(Profile, Normalized);
			Input.SrcText = Normalized.Text;
			Check(Input.Decision == ParseDecision::Continue && ParseAdapter::CanRepair(Input), "comment-free input failed adaptation");
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "comment-free input failed parsing");
			const uint32_t End = ParseAdapter::GetOuterTextBounds(Parsed).second;
			Check(Parsed.CollectCommentRanges(End).empty(), "string contents were collected as gap comments");
			const void *const Facts = ParsedTreeAccess::GetCommentFacts(Parsed);
			const auto [Records, Slots] = ParsedTreeAccess::GetParentStorage(Parsed);
			Check(
				Records && Records < static_cast<size_t>(ts_node_descendant_count(Parsed.GetRoot())) + 2 && Slots >= Records << 1 &&
				Slots < Records << 2,
				"parent storage lost a node or exceeded its flat capacity"
			);
			Check(Facts, "comment-free input skipped the comment fact scan");
			Core::ProjectionResult Projection = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			Core::SyntaxNormalizerAccess::CheckNodeStorage(Projection.Syntax);
			Check(Projection.Comments.GetRecords().empty(), "comment-free projection manufactured comments");
			Check(Parsed.CollectCommentRanges(End).empty(), "repeated collection changed comment-free ranges");
			Check(ParsedTreeAccess::GetCommentFacts(Parsed) == Facts, "projection repeated the comment fact scan");
		}
	}
	// 改行を跨ぐ呼出の前のコメントはノードの範囲で保持し，未回収の隙間として重複登録しない
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Kotlin));
		const std::string Src = "val x = a\n/* block */\n// line\n.foo()\n";
		{
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
			ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
			Check(Input.Decision == ParseDecision::Continue, "gap comment input failed adaptation");
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "gap comment input failed parsing");
			const uint32_t End = ParseAdapter::GetOuterTextBounds(Parsed).second;
			const std::vector<std::pair<uint32_t, uint32_t>> Ranges = Parsed.CollectCommentRanges(End);
			Check(!ParsedTreeAccess::HasGapComment(Parsed), "recovered Kotlin comments were counted as unparsed gaps");
			const void *const Facts = ParsedTreeAccess::GetCommentFacts(Parsed);
			std::string Bodies;
			for(const std::pair<uint32_t, uint32_t> &Range : Ranges) Bodies.append(Parsed, Range.first, Range.second - Range.first);
			Check(Bodies.find("/* block */") != std::string::npos, "a swallowed block comment was lost");
			Check(Bodies.find("// line") != std::string::npos, "a swallowed line comment was lost");
			const Core::ProjectionResult Projection = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			Check(Parsed.CollectCommentRanges(End) == Ranges, "projection changed the shared gap comment ranges");
			Check(ParsedTreeAccess::GetCommentFacts(Parsed) == Facts, "gap comments caused a second fact scan");
			std::string ProjectedBodies;
			for(const CommentRecord &Record : Projection.Comments.GetRecords()) ProjectedBodies += Record.Text;
			for(Core::NodeId Id = 0; Id < Projection.Syntax.GetNodeCount(); ++Id) ProjectedBodies += Projection.Syntax.GetNode(Id).Lexeme;
			Check(ProjectedBodies.find("block") != std::string::npos, "projection lost the swallowed block comment body");
			Check(ProjectedBodies.find("line") != std::string::npos, "projection lost the swallowed line comment body");
		}
	}
	// 終了
	return;
}

/**
 * コメントの文境界と句点・クォートの正規化の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 */
static void CheckSentenceBoundaries() {
	// 文末記号とクォートの判定の照合
	// 文末記号の数を倍増し，クォートの有無と非句点の点列を同じ本文規則で確認する
	for(const bool HasQuote : { false, true }) for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Text, Expected, Plain, PlainExpected;
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Text += HasQuote ? "('a.'b.'x.'c). Next.\n" : "Read... Return..?! Next.\n";
			Expected += HasQuote ? "('a 'b.'x 'c)\nNext\n" : "Read\nReturn..?!\nNext\n";
			if(!HasQuote) {
				Plain += "Read... Return..?! Next.\n";
				PlainExpected += "Read\nReturn..?!\nNext\n";
			}
			Text += HasQuote ? "(Read!　。Next)\n" : "設定を読む。.NET を使う。\n";
			Expected += HasQuote ? "(Read!　Next)\n" : "設定を読む\n.NET を使う\n";
			if(!HasQuote) {
				Text += "１２. First. Next.\n𝟙𝟚. First. Next.\nＡ. First. Next.\n";
				Expected += "１２. First\nNext\n𝟙𝟚. First\nNext\nＡ. First\nNext\n";
			}
			if(HasQuote) {
				Text += "('café's result. Return.'). Next.\n𝔄'𝔅 result. Next.\n";
				Expected += "('café's result Return')\nNext\n𝔄'𝔅 result\nNext\n";
			}
		}
		Check(CommentNormalizerAccess::Split(Text) == Expected, "sentence fixture changed the specified body");
		// 和文の括弧候補を含めない ASCII の本文
		Check(HasQuote || CommentNormalizerAccess::Split(Plain) == PlainExpected, "plain sentence fixture changed the specified body");
	}
	// 終了
	return;
}

/**
 * コメントの本文・コードスパン・空白・論理行の共有走査の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 */
static void CheckCommentBodies() {
	// 長いコメント本文の正規化の照合
	// 長い Ruby の説明で，通常の字の括弧照合・行端整理・コードスパン対応付の結果を確かめる
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Ruby));
		CommentNormalizerAccess::CheckBodyFacts("a, b，c、d", true, true);
		CommentNormalizerAccess::CheckBodyFacts(std::string("a\xFF", 2), false, false);
		const Core::NotationRules &SpaceRules = Profile.GetRules().Notation;
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "@return （甲）", "@return （甲）", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第1章 説明", "第 1 章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第 1 章 説明", "第 1 章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第１章 説明", "第１章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第١٢章 説明", "第١٢章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第 ١٢ 章 説明", "第١٢章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第1２章 説明", "第 1 ２章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "第章 説明", "第章説明", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "Read  @return （甲）", "Read @return（甲）", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "甲abc", "甲 abc", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "𐐀と𐐁 A҂B", "𐐀 と 𐐁 A ҂ B", false);
		CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, "記号҂を使う 記号᠀を使う", "記号҂を使う記号᠀を使う", false);
		for(const size_t Count : { 32U, 64U, 128U }) {
			std::string Prose, Sentences, Edges, ExpectedEdges, Spans, PlainSpacing, ChangedSpacing, ExpectedSpacing;
			std::vector<unsigned char> SpanMask;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Prose += "Read the operator and return the value. Next.\n";
				PlainSpacing += "Read a\tb\rc\fd value\n";
				ChangedSpacing += "Read  the value\n𐐀と𐐁 A҂B\n";
				ExpectedSpacing += "Read the value\n𐐀 と 𐐁 A ҂ B\n";
				Sentences += "Read the operator and return the value\nNext\n";
				Edges += " \ta\tb\rc\fd 　\r\n";
				ExpectedEdges += "a\tb\rc\fd\n";
				Spans += "Read `x` once\n";
				SpanMask.insert(SpanMask.end(), { 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0 });
				// Ruby に登録の無い Doxygen の数式と Javadoc のインラインコードは，本文として保護しない
				Spans += "Read @f$ a. b. @f$ once\nRead {@code a. b.} once\n";
				SpanMask.insert(SpanMask.end(), 48, 0);
				// 呼出の括弧の中の引用も，クォートは対応を取る囲みだけで値として保護しない（整形仕様 8.3.3）
				Spans += "café('a. Return.'); Next.\n";
				SpanMask.insert(SpanMask.end(), 27, 0);
			}
			ExpectedEdges.pop_back();
			Check(CommentNormalizerAccess::Split(Prose) == Sentences, "Ruby prose changed sentence boundaries");
			CommentNormalizerAccess::CheckEdges(Edges, ExpectedEdges);
			CommentNormalizerAccess::CheckCodeMask(Profile.GetRules().Notation, Spans, SpanMask);
			CommentNormalizerAccess::CheckCodeMask(Profile.GetRules().Notation, Prose, std::vector<unsigned char>(Prose.size(), 0));
			CommentNormalizerAccess::CheckBodyFacts(PlainSpacing, false, true);
			Check(
				CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, PlainSpacing, PlainSpacing, false),
				"unchanged spacing replaced the body"
			);
			CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, ChangedSpacing, ExpectedSpacing, false);
			Check(
				CommentNormalizerAccess::IsSpacingInPlace(SpaceRules, ChangedSpacing, ChangedSpacing, true),
				"protected spacing replaced the body"
			);
			CommentRecord LogicalRecord { "\n" + PlainSpacing, { CommentPlacement::Before } };
			LogicalRecord.Notation = CommentNotation::RubyEmbeddedDocument;
			Core::CommentRepository::AttachRules(SpaceRules, LogicalRecord);
			Core::DocCommentReaderAccess::CheckLogicalText(LogicalRecord, std::string_view(LogicalRecord.Text), 0);
			CommentRecord BlockLogicalRecord { "\n" + PlainSpacing, { CommentPlacement::Before } };
			BlockLogicalRecord.Notation = CommentNotation::Block;
			Core::CommentRepository::AttachRules(GrammarProfile::Resolve(Lang::Get(Lang::Cpp)).GetRules().Notation, BlockLogicalRecord);
			Core::DocCommentReaderAccess::CheckLogicalText(
				BlockLogicalRecord,
				std::string_view(PlainSpacing).substr(0, PlainSpacing.size() - 1),
				1
			);
			const Core::CommentRepository::RegisteredLineForm Form = Core::CommentRepository::RegisteredLineFormOf(
				Profile.GetRules().Notation.OutputForms.Conditions,
				"# " + Prose,
				std::nullopt,
				std::nullopt
			);
			Check(!Form.IsEncoding, "plain prose became an encoding declaration");
		}
	}
	// 終了
	return;
}

/**
 * コメントの分離とドキュメントの判定・説明対象の投影の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckDocumentationProjectionWork() {
	// コメントの分離と構文投影の境界の照合
	// 独立したコメントの分離を故意に省いた入力を，検査用指定を使わず投影自身が拒否する
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Cpp));
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, "// body\nint x;\n");
		ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		Parsed.CollectCommentRanges(ParseAdapter::GetOuterTextBounds(Parsed).second);
		Check(Core::SourceProjectorAccess::IsUnseparatedRejected(Parsed, Input), "projection accepted an unseparated comment node");
	}
	// 中間表現と同期が使う構文の判定は，正規化の一時表の解放で失わない
	{
		Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Lang::Cpp), "void f(int x) {}\n");
		Core::SyntaxModel &Syntax = Projection.Syntax;
		const Core::NodeId Function = GetNodesWithRole(Syntax, Core::Role::DocumentedDef).front();
		const Core::DocumentationFact Fact = Core::SignatureExtractor::GetDocumentationFact(Syntax, Function);
		Check(Fact.IsDocumentable && Fact.Anchor == Function, "ordinary definition changed documentation eligibility");
		Syntax.ReleaseFacts();
		const Core::DocumentationFact Reused = Core::SignatureExtractor::GetDocumentationFact(Syntax, Function);
		Check(Reused.IsDocumentable && Reused.Anchor == Fact.Anchor, "released temporary facts changed documentation eligibility");
		// 別のモデルの本体を除いても，元のモデルの判定へ影響させない
		Core::SyntaxModel Changed = Syntax;
		const Core::NodeId Body = Changed.GetFirstNamedChildWithRole(Function, Core::Role::FunctionBodyContainer);
		Check(Body != Core::NoNode, "definition fixture has no implementation body");
		Core::RewritePlan Plan;
		Plan.Steps.push_back({ Core::RewriteKind::Remove, Body });
		Changed.Apply(Plan);
		Check(
			!Core::SignatureExtractor::GetDocumentationFact(Changed, Function).IsDocumentable,
			"removed body retained stale documentation eligibility"
		);
		Check(
			Core::SignatureExtractor::GetDocumentationFact(Syntax, Function).IsDocumentable,
			"independent models shared mutable documentation eligibility"
		);
	}
	// ドキュメント化対象の定義・式本体・ラッパーと，実装を持たない宣言の選別
	struct SiteFixture {
		::Lang::ID Lang; // 検査する言語
		const char *Src; // 定義又は本体を持たない宣言
		bool IsDocumentable; // ドキュメント化の対象かの手期待
	};
	constexpr SiteFixture SiteInputs[] {
		{ Lang::CSharp, "class C { int F(int x) => x; }", true },
		{ Lang::CSharp, "int Local(int x) => x;", true },
		{ Lang::CSharp, "class C { ~C() {} }", true },
		{ Lang::CSharp, "class C { public static implicit operator int(C x) => 1; }", true },
		{ Lang::CSharp, "interface C { int F(int x); }", false },
		{ Lang::Java, "record C(int x) { C {} }", true },
		{ Lang::Swift, "class C { deinit {} }", true }
	};
	for(const SiteFixture &Input : SiteInputs) {
		const Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Input.Src);
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::DocumentedDef);
		Check(Functions.size() == 1, "documentation site fixture lost its named definition", Input.Src);
		Check(
			Core::SignatureExtractor::GetDocumentationFact(Syntax, Functions.front()).IsDocumentable == Input.IsDocumentable,
			"definition body or enclosing sequence changed documentation eligibility",
			Input.Src
		);
	}
	// 同じ本体の定義数を倍増しても，各定義が自身を説明対象とする
	for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "void f" + std::to_string(Idx) + "(int x){}\n";
		const Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Lang::Cpp), Src);
		Check(
			Core::DocCommentReaderAccess::GetDefinitionTargetCount(Projection.Syntax) == Count,
			"document target table lost a definition"
		);
	}
	// 同じ外側の領域の IIFE は，構造の失効で供給値の逆引を繰り返さない
	for(const Lang::ID Language : { Lang::JavaScript, Lang::TypeScript }) for(const size_t Count : { 16U, 32U, 64U, 128U }) {
		std::string Src = "(function(){";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += "var S" + std::to_string(Idx) + "=(function(){var alias=G;function Inner(x){if(x){alias(x);}}return Inner;})();";
		}
		Src += "})();";
		Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
		Core::SyntaxNormalizerAccess::Run(Syntax);
		Check(GetNodesWithRole(Syntax, Core::Role::CallNode).size() == (Count << 1) + 1, "IIFE normalization lost its calls");
		Check(GetNodesWithRole(Syntax, Core::Role::FlowReturn).size() == Count << 1, "IIFE normalization changed return completion");
	}
	// 終了
	return;
}

/**
 * ドキュメントの所属・同期・インデックス更新と断片の合成の作業量の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckDocumentationCompositionWork() {
	// 内側の記法を説明する本体の中へ置き，外側の説明と同じ配置を通す
	for(const std::string_view Inner : { "/*! Inner */\n", "//! Inner\n" }) for(const uint32_t Width : { 0U, 12U, 128U }) {
		const std::string Src = "mod m {\n" + std::string(Inner) + "/** Outer */\nfn f() {}\n}\n";
		const FormatResult Result = Formatter{ Core::LineBreaker(Width) }.Format(Src, Lang::Get(Lang::Rust), false);
		Check(
			Result.Reason == FailureReason::None &&
			Result.Text == "mod m {\n\t/*!\n\t * Inner\n\t */\n\t/**\n\t * Outer\n\t */\n\tfn f() {}\n}\n",
			"inner documentation moved before its containing declaration"
		);
	}
	// 返戻のラッパーの前後へ移譲し，値の内部のアンカーは其の値に保つ
	struct ReturnAnchorFixture {
		Lang::ID Language; // 返戻を明示する言語
		const char *Src; // 値の直前の独立コメントを持つ関数
	};
	constexpr ReturnAnchorFixture ReturnAnchors[] {
		{ Lang::Rust, "fn f(x: i32) -> i32 {\n// Leading\nx\n}\n" },
		{ Lang::Swift, "func f(_ x: Int) -> Int {\n// Leading\nx\n}\n" },
		{ Lang::Ruby, "def f(x)\n# Leading\nx\nend\n" }
	};
	for(const ReturnAnchorFixture &Input : ReturnAnchors) {
		Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Input.Language), Input.Src);
		const Core::NodeId Anchor = Projection.Comments.GetRecords().front().Anchor;
		// 本体の先行コメントは本体へ残し，ラッパーで包む末尾の値の移譲だけを検査する
		const Core::NodeId Original =
		Projection.Syntax.Is(Anchor, Core::Role::StmtSeq) ? Projection.Syntax.GetLastNamedChild(Anchor) : Anchor;
		const Core::RewriteTrace Trace = Core::SyntaxNormalizer().Normalize(Projection.Syntax);
		for(const Core::AnchorSide Side : { Core::AnchorSide::After, Core::AnchorSide::Before, Core::AnchorSide::Inside }) {
			const uint64_t Key = Core::RewriteTrace::GetMoveKey(Original, Side, false);
			Check(Trace.Moves.contains(Key), "a generated return wrapper did not transfer its anchors", Input.Src);
			const Core::AnchorMove &Move = Trace.Moves.at(Key);
			Check(Move.Side == Side, "a generated return wrapper changed an anchor side", Input.Src);
			if(Side == Core::AnchorSide::Inside) {
				Check(Move.Node == Original, "a return wrapper moved a value's interior anchor", Input.Src);
			} else {
				Check(
					Projection.Syntax.GetLexemeOf(Projection.Syntax.GetFirstEdge(Move.Node).Leaf) == "return",
					"a return wrapper left an exterior anchor on its value",
					Input.Src
				);
			}
		}
		Projection.Comments.Remap(Trace);
		Check(
			Projection.Comments.GetRecords().front().Anchor ==
			(Anchor == Original ? Trace.Moves.at(Core::RewriteTrace::GetMoveKey(Original, Core::AnchorSide::Before, false)).Node : Anchor),
			"a return wrapper lost the original comment anchor",
			Input.Src
		);
	}
	// 内側のドキュメントは，末尾式の明示化でも同じ関数の説明として同期・配置する
	for(const std::string_view Inner : { "/*! Value */\n", "//! Value\n" }) {
		for(const std::string_view Tail : { "return x;\n", "x\n" }) {
			const std::string Src = "fn f(x: i32) -> i32 {\n" + std::string(Inner) + std::string(Tail) + "}\n";
			for(const uint32_t Width : { 0U, 40U, 128U }) {
				const FormatResult Result = Formatter{ Core::LineBreaker(Width) }.Format(Src, Lang::Get(Lang::Rust), false);
				Check(
					Result.Reason == FailureReason::None && Result.Text == "fn f(x: i32) -> i32 {\n\t/*!\n\t * Value\n\t */\n\treturn x;\n}\n",
					"a tail return changed inner documentation"
				);
			}
		}
	}
	// 名前迄を開始記号に含む記法は，名前毎の記法の値の開始記号で分解・合成する（整形仕様 4.2）
	for(
		const auto &[Raw, Expected] :
		{
			std::pair<std::string_view, CommentNotation>("//go:build linux", CommentNotation::GoBuildLine),
			std::pair<std::string_view, CommentNotation>("//go:generate stringer -type=T", CommentNotation::GoGenerateLine),
			std::pair<std::string_view, CommentNotation>("//line a.go:1", CommentNotation::GoLineLine),
			std::pair<std::string_view, CommentNotation>("//export F", CommentNotation::CgoExportLine),
			std::pair<std::string_view, CommentNotation>("/*line a.go:1 */", CommentNotation::GoLineBlock)
		}
	) {
		const Core::NotationRules &GoRules = GrammarProfile::Resolve(Lang::Get(Lang::Go)).GetRules().Notation;
		CommentRecord Record { std::string(Raw), { CommentPlacement::Before }, 0 };
		Record.Notation = Core::CommentRepository::NotationOf(GoRules, Raw, false);
		Core::CommentRepository::AttachRules(GoRules, Record);
		Core::CommentRepository::Decompose(Record);
		Check(Record.Notation == Expected && Core::CommentRepository::Compose(Record) == Raw, "a named directive lost its opener");
	}
	// 記録数を倍増した所属の読取・同期の表・空行の転写・断片の合成の検査
	for(const size_t Count : { 16U, 32U, 64U }) {
		// 比較毎に同じ所属を読み直さず，原文順を保ち，整形仕様 5.3 の記法の記録も通常コメントと同じ所属に入れる
		CommentRecordList Records(Count + 2);
		const Core::NotationRules &GoRules = GrammarProfile::Resolve(Lang::Get(Lang::Go)).GetRules().Notation;
		for(CommentRecord &Record : Records) Core::CommentRepository::AttachRules(GoRules, Record);
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Records[Idx].Format.Group = 0;
			Records[Idx].OriginalOrder = Count - (Idx >> 1);
		}
		Records[Count].Format.Group = 0;
		Records[Count].OriginalOrder = Count + 1;
		Records[Count].Notation = CommentNotation::GoBuildLine;
		const std::vector<std::vector<size_t>> Groups = CommentNormalizerAccess::GetGroups(Records);
		Check(
			Groups.size() == 2 && Groups[0].size() == Count + 1 && Groups[0].back() == Count &&
			Groups[1] == std::vector<size_t>{ Count + 1 },
			"group sorting changed membership"
		);
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Check(Groups[0][Idx] == Count - 1 - (Idx ^ 1), "group sorting changed stable source order");
		}
		// 同期の表を共有した説明対象の照会
		std::string Docs;
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Docs += "/** Summary\n * @param x Value\n */\nvoid f" + std::to_string(Idx) + "(int x){}\n";
		}
		DiagnosticRun Run = RunDiagnosticCase(Lang::Get(Lang::Cpp), Docs);
		// 同期が作った表を，所属の検査と静的解析の対応付も共有する
		const std::vector<Core::NodeId> Definitions = Core::DocCommentReader::GetDocDefinitionTargets(*Run.Syntax, Run.Comments);
		for(const Core::NodeId Definition : Definitions) Check(Definition != Core::NoNode, "a document lost its function definition");
		const std::vector<Core::NodeId> Targets = Core::DocCommentReader::GetDocTargets(*Run.Syntax, Run.Comments);
		for(const Core::NodeId Target : Targets) Check(Target != Core::NoNode, "synchronized docs lost their definition");
		// 本文世代だけの更新とアンカーを変えた更新の何方でも，アンカー毎の記録が揃う
		Core::CommentRepository &Comments = Run.Comments;
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>()), Comments.GetStructure())
		);
		const Core::NodeId OldAnchor = Comments.GetRecords().front().Anchor, NewAnchor = Comments.GetRecords().back().Anchor;
		Check(OldAnchor != NewAnchor, "index fixture did not contain distinct definitions");
		const size_t OldCount = Comments.Get(OldAnchor).size(), NewCount = Comments.Get(NewAnchor).size();
		Comments.EditRecords().front().Anchor = NewAnchor;
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>()), Comments.GetStructure())
		);
		Check(
			Comments.Get(OldAnchor).size() == OldCount - 1 && Comments.Get(NewAnchor).size() == NewCount + 1,
			"reindexing did not move a record between its definition anchors"
		);
		Comments.EditRecords().front().Anchor = OldAnchor;
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>()), Comments.GetStructure())
		);
		Comments.Remap(Core::RewriteTrace{});
		Check(
			Comments.Get(OldAnchor).size() == OldCount && Comments.Get(NewAnchor).size() == NewCount,
			"an empty transfer discarded the anchor index"
		);
		// 無効化と追加を続けても，追加分だけの不完全なインデックスを確定済と扱わない
		Comments.Add(CommentRecord(Comments.EditRecords().front()));
		Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Comments.GetRecords(), std::span<const uint8_t>()), Comments.GetStructure())
		);
		Check(Comments.Get(OldAnchor).size() == OldCount + 1, "appending lost existing records at the same anchor");
		// 空の記録と同期する定義の無い木も，共有する本文構造を持つ
		std::string Json = "[";
		for(size_t Idx = 0; Idx < Count; ++Idx) Json += Idx ? ",1" : "1";
		Json += "]\n";
		Core::ProjectionResult Empty = ProjectWithCtx(Lang::Get(Lang::JSON), Json);
		Core::DocCommentSynchronizerAccess::SynchronizeRecords(Empty.Syntax, Empty.Comments);
		Check(static_cast<bool>(Empty.Comments.GetStructure()), "empty docs lost their shared structure");
		// 本文途中のタブ・単独 CR・書式送を保ち，空行だけを同じバッファーで詰める
		std::string Text, Expected, Plain;
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Text += "a\tb\rc\fd\n\n";
			Expected += Idx ? "\na\tb\rc\fd" : "a\tb\rc\fd";
			Plain += "int v" + std::to_string(Idx) + ";\n";
		}
		CommentNormalizerAccess::CheckEdges(Text, Expected);
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Cpp));
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Plain);
		const std::span<const uint32_t> LineStarts = InputNormalizerAccess::GetLineStarts(Normalized);
		ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		Core::SourceProjectorAccess::CheckDecodedText(Parsed, Input, 0, static_cast<uint32_t>(Parsed.size()), Plain);
		const std::span<const uint32_t> Kept = InputNormalizerAccess::GetLineStarts(Normalized);
		Check(
			Kept.data() == LineStarts.data() && !Kept.front() && Kept.back() == Plain.size(),
			"adapting the input lost the line table storage or final input offset"
		);
	}
	// 埋込の有無に従う分解の経路でも，記録数を倍増した分離後の本文の合成を保つ
	for(const bool IsEmbedded : { false, true }) for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src = IsEmbedded ? "=begin\nx =end x\n" : "", Tail;
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			Src += IsEmbedded ? "Read\n" : "# Read\n";
			Tail += "x = 1\n";
		}
		if(!IsEmbedded) Tail = "x = 1\n";
		Src += IsEmbedded ? "=end\n" + Tail : Tail;
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Ruby));
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
		ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		if(IsEmbedded) Check(Parsed.GetAnalysisMark(), "embedded text did not request marker decoding");
		const uint32_t End = static_cast<uint32_t>(Parsed.size());
		Core::SourceProjectorAccess::CheckDecodedText(Parsed, Input, End - static_cast<uint32_t>(Tail.size()), End, Tail);
	}
	// 埋込ドキュメント内の `=end` 毎に末尾を移動しない事と，正規の投影で本文が戻る事の検査
	{
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Ruby));
		for(const size_t Count : { 128U, 256U, 512U, 1024U }) {
			std::string Src = "=begin\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += "x =end ";
			Src += "\n=end\nx = 1\n";
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
			Check(Normalized.Reason == FailureReason::None, "embedded marker input was rejected before parsing");
			ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
			Check(
				Input.Decision == ParseDecision::Continue && Input.Src && Input.Src->GetAnalysisMark(),
				"embedded marker input did not reach its prepared form"
			);
			std::string Restored(Input.Src->GetCodeText());
			Core::SourceProjectorAccess::RestoreEmbeddedDoc(Restored, Input.Src->GetAnalysisMark());
			Check(Restored == Src, "embedded marker removal changed the original body or code");
			// 同じ入力の正規の投影で，本文の記録に解析用マーカーが残らない事の照合
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "embedded marker input was rejected during parsing");
			Core::SourceProjectorAccess::CheckUnaffectedFragment(Parsed, static_cast<uint32_t>(Parsed.find("x = 1\n")), "x = 1\n");
			const Core::ProjectionResult Projection = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			size_t BodyCount = 0;
			for(const CommentRecord &Record : Projection.Comments.GetRecords()) if(!Record.IsEmbeddedEdge) {
				Check(Record.Text == std::string_view(Src).substr(7, 7 * Count), "projected embedded text retained a marker");
				++BodyCount;
			}
			Check(BodyCount == 1, "embedded marker input changed its body count");
		}
	}
	// 埋込ドキュメントの各文境界での製品の分離経路の検査
	// 実行時設定の形の後続文も通常コメントの本文として分けない（整形仕様 5.1 はエンコーディング宣言だけをデコードの為に読む）
	for(const std::string_view Tail : { "Finish.", "warn_indent: true" }) for(const size_t Count : { 1024U, 2048U, 4096U, 8192U }) {
		std::string Src = "=begin\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "Read. ";
		Src.append(Tail).append("\n=end\nx = 1\n");
		Core::ProjectionResult Projection = ProjectWithCtx(Lang::FromName("ruby"), Src);
		Core::DocCommentSynchronizerAccess::SplitEmbedded(Projection.Comments);
		std::vector<std::string_view> Bodies;
		for(const CommentRecord &Record : Projection.Comments.GetRecords()) if(!Record.IsEmbeddedEdge) Bodies.push_back(Record.Text);
		Check(Bodies.size() == 1, "embedded prose changed its handwritten partition count");
		Check(Bodies.front() == std::string_view(Src).substr(7, 6 * Count + Tail.size()), "unsplit embedded prose changed its body");
	}
	// 終了
	return;
}

/**
 * 正準化のフレームの領域・保持した区切のアンカーと候補列の中間表現の大きさの検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は大きさの条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckCanonicalCandidates() {
	Core::CanonicalizerAccess::CheckFrameStorage();
	// エラー境界の前で保持した区切は，文の並びの末尾でも元のノードの出力位置を持つ
	struct Fixture {
		::Lang::ID Lang;
		const char *Src;
	}; // 保持する区切を持つ入力
	constexpr Fixture Inputs[] {
		{ Lang::Go, "package alpha\nfunc alpha(count int) int {\nbeta := count\nreturn beta ;\n@\n}\n" },
		{ Lang::Swift, "if alpha {\nbeta()\nbeta() ;\n@\n}\n" },
		{ Lang::Python, "def alpha(count):\n beta = count\n return beta ;\n @\n" }
	};
	for(const Fixture &Input : Inputs) {
		Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Input.Src);
		Core::SyntaxNormalizerAccess::Run(Syntax);
		const LaidOutCode Code = Core::CodeLayout::Materialize(Core::LineBreaker(128).Resolve(Core::Canonicalizer::Build(Syntax)));
		const AnchorPositionMap &Anchors = Code.GetAnchors();
		size_t Terminators = 0;
		for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) {
			if(Syntax.IsRemovedNode(Id) || !Syntax.IsTokenRole(Id, Core::Role::StmtTerminatorToken)) continue;
			++Terminators;
			Check(Id < Anchors.Nodes.size() && Anchors.Nodes[Id].IsPlaced, "a preserved terminator lost its original output anchor");
		}
		Check(Terminators, "the preserved terminator fixture lost its separator");
	}
	// ネストした候補列を持つ兄弟の倍増時に，中間表現の要素数が線形に収まる事の照合
	size_t PrevCandidateElements = 0;
	for(const size_t CandidateCount : { 16U, 32U, 64U }) {
		std::string CandidateSrc = "void f(){";
		for(size_t Candidate = 0; Candidate < CandidateCount; ++Candidate) CandidateSrc += "g(1,h(2,3),4);";
		CandidateSrc += "}";
		Core::SyntaxModel CandidateSyntax = Project(Lang::Get(Lang::Cpp), CandidateSrc);
		Core::SyntaxNormalizerAccess::Run(CandidateSyntax);
		const std::shared_ptr<const Core::SyntaxModel> CandidateModel =
		std::make_shared<const Core::SyntaxModel>(std::move(CandidateSyntax));
		const size_t CandidateElements = Core::Canonicalizer::Build(*CandidateModel).GetSize();
		Check(
			!PrevCandidateElements || CandidateElements < (PrevCandidateElements << 1) + 65,
			"sibling candidates exceeded linear intermediate growth"
		);
		PrevCandidateElements = CandidateElements;
	}
	// 終了
	return;
}

/**
 * 宣言の分割に依る束縛と依存の照会の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckDeclarationSplits() {
	// 宣言分割の束縛の照合
	// 並列の束縛の開始を変える分割と，独立した初期化の分割を正誤対として照合する
	for(const bool IsDependent : { false, true }) for(const size_t SplitCount : { 16U, 32U, 64U }) {
		std::string SplitSrc = "package p\nfunc f(value int){\n";
		for(size_t Idx = 0; Idx < SplitCount; ++Idx) {
			SplitSrc +=
			IsDependent ? "{var value, other = 7, value; println(value,other)}\n" : "{var value, other = 7, 4; println(value,other)}\n";
		}
		SplitSrc += "}\n";
		Core::CanonicalizerAccess::CheckDeclarationSplit(Project(Lang::Get(Lang::Go), SplitSrc), IsDependent);
	}
	// 終了
	return;
}

/**
 * 正準化で使う文脈の共通準備と限定した照会の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckCanonicalContexts() {
	// エラー領域と通常の式の文脈準備の照合
	// エラーの兄弟・空文・長い通常の式に就いて，共通の文脈準備と限定した照会の結果を照合する
	for(const bool HasErrors : { false, true }) for(const size_t ContextCount : { 16U, 32U, 64U }) {
		std::string ContextSrc = "void f(){";
		for(size_t Idx = 0; Idx < ContextCount; ++Idx) ContextSrc += HasErrors ? "; g(1, @, 2);" : "; g(alpha + beta + gamma);";
		ContextSrc += "}";
		Core::CanonicalizerAccess::CheckLimitedContext(Project(Lang::Get(Lang::Cpp), ContextSrc));
	}
	// 終了
	return;
}

/**
 * 役割インデックス・捕捉集合・メンバー区切と中間表現の構築の作業量の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckRoleAndCaptureWork() {
	// 役割インデックス・捕捉集合・メンバー区切の作業量の検査の入力と手期待
	struct Fixture {
		::Lang::ID Lang;
		const char *Rule;
		const char *Header;
		const char *Body;
		const char *Tail;
	};
	constexpr Fixture Inputs[] {
		{ Lang::Cpp, nullptr, "void f(){", "if(x) g();", "}" },
		{ Lang::Cpp, nullptr, "void f(){", "while(x){g();}", "}" },
		{ Lang::Go, nullptr, "package p\nfunc f(){", "if x{g()}\n", "}\n" },
		{ Lang::Kotlin, nullptr, "", "val f = { if(a) first else second; if(b) third else fourth }\n", "" },
		{ Lang::JavaScript, nullptr, "function f(){", "var a=1;", "}" },
		{ Lang::JavaScript, nullptr, "function f(){", "if(x) g(a,b,c);", "}" },
		{ Lang::JavaScript, "Declarations", "", "", "" },
		{ Lang::TypeScript, "Terminator", "interface I{\n", "", "}\n" },
		{ Lang::Ruby, nullptr, "", "foo { first; second }\n", "" }
	};
	for(const Fixture &Input : Inputs) {
		size_t PrevItems = 0;
		// 規模は小さい入力から倍々にし，中間表現迄構築して増加の比を照合する
		static constexpr size_t AllCounts[] { 250U, 500U, 1000U, 2000U, 4000U };
		const std::span<const size_t> Counts =
		&Input < Inputs + 2 ? std::span<const size_t>(AllCounts) : std::span<const size_t>(AllCounts).subspan(2, 2);
		for(const size_t Count : Counts) {
			std::string Src = Input.Header, Expected = Input.Header;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				const std::string Num = std::to_string(Idx);
				if(!Input.Rule) Src += Input.Body;
				else if(Input.Lang == Lang::JavaScript) {
					const std::string Val = "x" + Num + "=\"" + std::string(256, 'a') + "\";\n";
					Src += "export let " + Val;
					Expected += "export const " + Val;
				} else {
					const std::string Member = "x" + Num + "_" + std::string(128, 'a') + ":number\n";
					Src += Member;
					if(Idx) Expected += ",";
					Expected += Member;
				}
			}
			if(Input.Rule && Input.Lang == Lang::JavaScript) for(size_t Idx = 0; Idx < Count; ++Idx) {
				const std::string Function = "function f" + std::to_string(Idx) + "(){}\n";
				Src += Function;
				Expected += Function;
			}
			Src += Input.Tail;
			Expected += Input.Tail;
			const ::Lang Lang = Lang::Get(Input.Lang);
			Core::SyntaxModel Syntax = Project(Lang, Src);
			if(Input.Lang == Lang::Kotlin || Input.Lang == Lang::Ruby) {
				Check(Core::CanonicalizerAccess::CheckBodySummaries(Syntax), "body summary fixture had no two-statement body");
			}
			if(Input.Rule) {
				const Core::SyntaxModel Oracle = Project(Lang, Expected);
				Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule(Input.Rule));
				Check(GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle), "a fifth review result differs from its handwritten oracle");
				Check(GetOracleBranches(Syntax) == GetOracleBranches(Oracle), "a fifth review result changed branch ownership");
			} else {
				Core::SyntaxNormalizerAccess::Run(Syntax);
				if(&Input < Inputs + 2) {
					// 任意の本体の呼出を保ち，単一文の波括弧を除き，到達する無値の末尾へ返戻だけを補う
					Expected = Input.Header;
					for(size_t Idx = 0; Idx < Count; ++Idx) Expected += &Input == Inputs ? Input.Body : "while(x)g();";
					Expected += "return;";
					Expected += Input.Tail;
					const Core::SyntaxModel Oracle = Project(Lang, Expected);
					Check(GetOracleLexemes(Syntax) == GetOracleLexemes(Oracle), "conditional body return completion changed tokens");
					Check(GetOracleBranches(Syntax) == GetOracleBranches(Oracle), "conditional body return completion changed branches");
					#if !defined(ShaveFormatRefFacts)
					Check(!Core::SyntaxNormalizerAccess::GetBindingRegionCount(Syntax), "unbound calls built a binding use region");
					Check(
						Core::SyntaxNormalizerAccess::GetCalleeStorage(Syntax) == std::pair<size_t, size_t>(0, 0),
						"leaf call targets built a subtree table"
					);
					#endif
				}
				const std::shared_ptr<const Core::SyntaxModel> Normalized = std::make_shared<const Core::SyntaxModel>(std::move(Syntax));
				const Core::FormatIR Intermediate = Core::Canonicalizer::Build(*Normalized);
				Check(!PrevItems || Intermediate.GetSize() < (PrevItems << 1) + 65, "canonical IR exceeded linear growth");
				PrevItems = Intermediate.GetSize();
				continue;
			}
		}
	}
	// 終了
	return;
}

/**
 * 深い呼出の行末コメントの配置の検査関数
 * 固定した規模の投影・規則適用・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待又は計数の条件と異なる場合
 * @throws FormatLimitExceeded 呼出先の解析の前提を満たさない場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckTrailingComments() {
	// 呼出の各閉じに行末コメントを持つ深い構文の配置
	for(const char *const LangName : { "cpp", "tsx" }) {
		for(const size_t Chars : { 0U, 40U }) for(const size_t Count : { 128U, 256U, 512U, 1024U }) {
			std::string Src = std::string(LangName) == "cpp" ? "int X=" : "const X=<div>{";
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += "F(\n";
			Src += "1\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += ") /* c */\n";
			Src += std::string(LangName) == "cpp" ? ";\n" : "}</div>;\n";
			// 正規の投影・同期・本文正規化を通した配置候補の照合
			Core::ProjectionResult Projection = ProjectWithCtx(Lang::FromName(LangName), Src);
			Projection.Comments.Remap(Core::SyntaxNormalizer().Normalize(Projection.Syntax));
			const std::shared_ptr<const Core::SyntaxModel> Syntax = std::make_shared<Core::SyntaxModel>(std::move(Projection.Syntax));
			Core::FormatIR IR = Core::Canonicalizer::Build(*Syntax);
			const std::shared_ptr<const LaidOutCode> Code =
			std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(Core::LineBreaker(Chars).Resolve(std::move(IR))));
			Core::DocCommentSynchronizer::Synchronize(*Syntax, *Code, Projection.Comments);
			CommentNormalizer::Normalize(*Code, Projection.Comments);
			Core::CommentPlacerAccess::CheckCandidates(*Code, Projection.Comments, Count);
			// 行末の種別・記法・本文は配置後も保持し，個数だけの検査で脱落や移動を見逃さない
			std::unordered_map<Core::NodeId, std::vector<std::string_view>> DropReasons;
			const CommentPlacementPlan Plan = Core::CommentPlacer::Place(*Code, Projection.Comments, DropReasons);
			Check(Plan.GetInsertions().size() == Count, "nested call comments lost an insertion");
			for(const CommentInsertion &Insertion : Plan.GetInsertions()) {
				Check(Insertion.GetSlot().Kind == CommentSlotKind::LineEnd, "a nested call comment moved away from the line end");
				const std::span<const std::string> Lines = Insertion.GetComment().GetLines();
				Check(Lines.size() == 1 && Lines.front() == " // c", "a nested call comment changed its notation or body");
			}
		}
	}
	// 終了
	return;
}

/**
 * 不変指定候補が空の時の未使用要約の省略の検査関数
 * 固定した束縛１つに，判定と無関係な本文を倍増して追加する
 * 固定した倍増規模の投影・役割インデックス構築の総費用 Q に対し O(Q)
 * @throws std::runtime_error 候補が空でないか，無関係な本文の増加で収集作業が増える場合
 * @throws std::bad_alloc ソース又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckEmptyImmutableWork() {
	// 前の規模で使った領域の記録準備
	size_t PreviousSlots = 0;
	for(const size_t Count : { 128U, 256U }) {
		std::string Src = "fn f(){let x=1;";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "consume(1);";
		Src += "}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Rust), Src);
		Syntax.BuildRoleIdx();
		const std::pair<size_t, size_t> Storage = Core::SyntaxNormalizerAccess::GetRoleStorage(Syntax);
		Check(Storage.second == Syntax.GetNodeCount(), "role ranges did not cover the node table");
		Check(Storage.first && (!PreviousSlots || Storage.first <= 3 * PreviousSlots), "flat role storage exceeded linear growth");
		PreviousSlots = Storage.first;
		const std::pair<std::unordered_set<Core::NodeId>, Core::RewritePlan> Candidates =
		Core::SyntaxNormalizerAccess::CollectImmutableCandidates(Syntax);
		Check(Candidates.first.empty() && Candidates.second.Steps.empty(), "an immutable binding produced a mutable candidate");
	}
	// 終了
	return;
}

/**
 * 通常・被覆・悲観の仮定を混同しない末尾判定の検査関数
 * 固定テストケースの投影・終端判定の総費用 Q に対し O(Q)
 * @throws std::runtime_error 到達可能性が手期待と異なる場合
 * @throws std::bad_alloc 構文又は判定のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckTerminationModes() {
	// 反復形と脱出の有無に依る到達可能性の照合
	// 同じリテラルの真偽を，各言語の反復形と脱出の有無で共有する
	for(const Lang::ID Language : { Lang::C, Lang::Cpp, Lang::PHP, Lang::JavaScript, Lang::TypeScript, Lang::Python }) {
		for(const std::string_view Condition : { "\"\"", "\"0\"", "\"x\"", "((2))", "-1", "0", "0x2", "1.0", "2" }) {
			const bool IsTrue = Condition != "0" && (Condition != "\"\"" || Language == Lang::C || Language == Lang::Cpp) &&
			(Condition != "\"0\"" || Language != Lang::PHP);
			for(const unsigned Form : { 0U, 1U, 2U }) {
				if(Language == Lang::Python && Form) continue;
				for(const bool HasBreak : { false, true }) {
					std::string Source;
					if(Language == Lang::Python) {
						Source = "def f():\n\twhile " + std::string(Condition) + ":\n\t\t" + (HasBreak ? "break" : "pass") + "\n";
					} else {
						// 反復を包む言語毎の関数定義の選択
						const auto GetPrefix = [](const Lang::ID Language) -> const char * {
							// 反復を包む関数定義の接頭部の選択
							switch(Language) {
							case Lang::PHP:
								return "<?php function f(): void{";
							case Lang::JavaScript:
								return "function f(){";
							case Lang::TypeScript:
								return "function f(): void{";
							default:
								return "void f(){";
							}
						};
						Source = GetPrefix(Language);
						const std::string Body = HasBreak ? "{break;}" : "{}";
						Source += !Form ?
						"while(" + std::string(Condition) + ")" + Body :
						Form == 1 ? "for(;" + std::string(Condition) + ";)" + Body : "do" + Body + "while(" + std::string(Condition) + ");";
						Source += "}";
					}
					Core::SyntaxModel Syntax = Project(Lang::Get(Language), Source);
					Syntax.BuildRoleIdx();
					const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef);
					Check(Functions.size() == 1, "a constant-condition input lost its function");
					Core::SyntaxNormalizerAccess::CheckSimpleEndReach(Syntax, Functions.front());
					const Core::ControlFlow Flow(Syntax);
					const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Functions.front());
					Check(
						End && Flow.EndReach(Functions.front(), *End) ==
						(IsTrue && !HasBreak ? Core::EndReachability::Unreachable : Core::EndReachability::Reachable),
						(std::string("a literal condition changed loop reachability: ") + Source).c_str()
					);
				}
			}
		}
	}
	// 評価位置の雛形へ終端を１つ差し込み，言語の外枠と期待を独立して組み立てる
	struct EvaluationLanguage {
		::Lang::ID Lang;
		std::string_view Prefix;
		std::string_view Exit; // 評価位置へ差し込む終端の式
		std::string_view Suffix;
	};
	constexpr EvaluationLanguage Languages[] { { Lang::Cpp, "[[noreturn]] int stop();void f(int x){", "stop()", "}" } };
	// 終端の差込位置と評価の手期待
	struct EvaluationPosition {
		::Lang::ID Lang;
		std::string_view Pattern; // 終端の差込位置を持つ雛形
		Core::EvaluationClass Class; // 終端の評価の有無の手期待
		std::string_view Setup {}; // 外枠より前の導入条件
	};
	using Eval = Core::EvaluationClass;
	constexpr EvaluationPosition Positions[] {
		{ Lang::Cpp, "g(@exit@);", Eval::Required },
		{ Lang::Cpp, "x && @exit@;", Eval::Conditional },
		{ Lang::Cpp, "sizeof(@exit@);", Eval::Unevaluated },
		{ Lang::Cpp, "auto g=[] { @exit@; };", Eval::Deferred },
		{ Lang::Cpp, "new(std::nothrow) int(@exit@);", Eval::Unknown },
		{ Lang::Cpp, "g(@exit@);", Eval::Unknown, "#include <new>\n#undef stop\n" }
	};
	for(const EvaluationPosition &Position : Positions) {
		const EvaluationLanguage *const Language = std::ranges::find(Languages, Position.Lang, &EvaluationLanguage::Lang);
		Check(Language != std::end(Languages), "an evaluation position lost its language envelope");
		std::string Body(Position.Pattern);
		const size_t Marker = Body.find("@exit@");
		Check(Marker != std::string::npos, "an evaluation position lost its terminal marker");
		Body.replace(Marker, 6, Language->Exit);
		const std::string Src = std::string(Position.Setup) + std::string(Language->Prefix) + Body + std::string(Language->Suffix);
		Core::SyntaxModel Syntax = Project(Lang::Get(Position.Lang), Src);
		Syntax.BuildRoleIdx();
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef);
		Check(!Functions.empty(), "an evaluation position lost its function");
		const Core::NodeId Function = Functions.front();
		const Core::ControlFlow Flow(Syntax);
		const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
		// 静的解析と同じ順で先に文列を照会し，末尾の判定の契約が共用後も変わらない事を確かめる
		if(End) Flow.GetReturningStmtsAfterTermination(End->Stmts, Flow.CollectGotoTargets(End->Stmts));
		const bool IsRequired = Position.Class == Eval::Required, IsUnknown = Position.Class == Eval::Unknown;
		const Core::EndReachability Expected =
		IsUnknown ? Core::EndReachability::Unknown : IsRequired ? Core::EndReachability::Unreachable : Core::EndReachability::Reachable;
		Check(
			End && Flow.EndReach(Function, *End) == Expected,
			(std::string("an evaluation position changed reachability: ") + Src).c_str()
		);
		if(End->Kind == Core::ReturnKind::Void) {
			const Core::RewritePlan Plan = Core::SyntaxNormalizerAccess::CollectExplicitReturns(Syntax, Function);
			Check(
				Plan.Steps.empty() == (IsRequired || IsUnknown),
				(std::string("an evaluation position changed tail completion: ") + Src).c_str()
			);
		}
	}
	// 同じ祖先・連鎖の右辺・導入時の供給値を，全ての別名の照会で共有する
	const Formatter AliasShaver { Core::LineBreaker(0) };
	for(const bool IsChain : { false, true }) {
		for(const bool IsModule : { false, true }) for(const size_t Count : { 32U, 64U, 128U, 256U, 512U }) {
			std::string Text = "import sys\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Text += "g" + std::to_string(Idx) + " = ";
				if(!IsChain) Text += Idx ? "g" + std::to_string(Idx - 1) + "\n" : IsModule ? "sys\n" : "sys.exit\n";
			}
			if(IsChain) Text += IsModule ? "sys\n" : "sys.exit\n";
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Text += "def f" + std::to_string(Idx) + "():\n g" + std::to_string(Idx) + (IsModule ? ".exit()\n" : "()\n");
			}
			const Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Python), Text);
			const std::vector<Core::NodeId> Calls = GetNodesWithRole(Syntax, Core::Role::CallNode);
			Check(Calls.size() == Count, "an alias fixture lost its calls");
			const Core::ControlFlow Flow(Syntax);
			for(const Core::NodeId Call : Calls) {
				const std::pair<std::string, bool> Result = Core::SyntaxNormalizerAccess::GetCallResolution(Flow, Call);
				Check(Result.first == "sys.exit" && !Result.second, "alias sharing changed a confirmed supply value");
			}
			const FormatResult Formatted = AliasShaver.Format(Text, Lang::Get(Lang::Python), true);
			Check(
				Formatted.Classification == FormatClassification::Changed || Formatted.Classification == FormatClassification::Unchanged,
				"a shared alias chain was not formatted"
			);
		}
	}
	// 同じ根の無関係なメンバー代入を，独立した関数の照会毎に再走査しない
	for(const size_t Count : { 64U, 128U, 256U, 512U }) {
		std::string Text = "import sys\nclass O: pass\no = O()\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Text += "o.data = " + std::to_string(Idx) + "\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Text += "def f" + std::to_string(Idx) + "():\n sys.exit()\n";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Python), Text);
		const std::vector<Core::NodeId> Calls = GetNodesWithRole(Syntax, Core::Role::CallNode);
		Check(Calls.size() == Count + 1, "a member-work fixture lost its constructor or standard calls");
		const Core::ReferenceProjection Flow(GrammarProfile::Resolve(Lang::Get(Lang::Python)), Syntax);
	}
	// 終了
	return;
}

/**
 * テキストを保って構文事実を変えた反例の観測の検査関数
 * 固定した反例の観測の総量 Q に対し O(Q)
 * @throws std::runtime_error 構文事実の違いを観測が見落とした場合
 * @throws std::bad_alloc 構文又は観測のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckObservationFacts() {
	// 観測の保持を照合する原文の投影
	// ノード表の移動と所有者の破棄を跨いでも，複写した子列は独立して生存する
	Core::SyntaxNode DetachedNode;
	const Core::SyntaxModel Original = [&DetachedNode] -> Core::SyntaxModel {
		// 所有者の移動とノードの寿命の検査
		Core::SyntaxModel Pooled = Project(Lang::Get(Lang::C), "int value=1;\n");
		const Core::SyntaxModel Moved = std::move(Pooled);
		DetachedNode = Moved.GetNode(Moved.GetRoot());
		// 所有者の異なる構文の返戻
		return Core::SyntaxModel(Moved);
	}();
	Check(
		std::ranges::equal(DetachedNode.Children, Original.GetChildrenOf(Original.GetRoot())),
		"copied children outlived their storage"
	);
	const std::string Expected = ObservationOf(Original);
	const Core::NodeId Scope = Original.GetNamedChild(Original.GetRoot(), 0);
	for(const size_t Idx : { 0U, 1U, 2U, 3U, 4U, 5U, 6U }) {
		Core::SyntaxModel Changed = Original;
		Core::SyntaxNormalizerAccess::EditObservationFact(
			Changed,
			Changed.GetRoot(),
			[Idx, Scope](Core::SyntaxFacts &Facts) -> void {
				// 対象の種類に従う処理の選択
				switch(Idx) {
				case 0:
					++Facts.BlankKey;
					break;
				case 1:
					Facts.Add(Core::ConstraintKind::NoOptionalBreak);
					break;
				case 2:
					Facts.HasTrueName ^= true;
					break;
				case 3:
					Facts.EditExtra().Boundaries.Edit().push_back({ 0, Core::BoundaryKind::RequiredSpace });
					break;
				case 4:
					Facts.HasFalseName ^= true;
					break;
				case 5:
					Facts.NeedsAngleParens ^= true;
					break;
				case 6:
					Facts.EditExtra().ImportScope = Scope;
					break;
				}
				// 終了
				return;
			}
		);
		Check(ObservationOf(Changed) != Expected, "syntax observation ignored a changed fact");
	}
	// 導入先の対応を保つ番号の移動は観測を変えない
	Core::SyntaxModel Scoped = Original;
	Core::SyntaxNormalizerAccess::EditObservationFact(
		Scoped,
		Scoped.GetRoot(),
		[Scope](Core::SyntaxFacts &Facts) -> void {
			Facts.EditExtra().ImportScope = Scope;
			// 終了
			return;
		}
	);
	const std::string ScopeObservation = ObservationOf(Scoped);
	Core::SyntaxNormalizerAccess::ShiftObservationNodes(Scoped);
	Check(ObservationOf(Scoped) == ScopeObservation, "syntax observation compared raw import scope identifiers");
	// 評価契約だけを変える反例の基準
	Core::KindDef BaseDef = Core::SyntaxNormalizerAccess::GetObservationKind(Original, Original.GetRoot());
	BaseDef.Evaluation = Core::EvaluationDef();
	BaseDef.Evaluation.Inputs.emplace_back();
	Core::SyntaxModel Base = Original;
	Core::SyntaxNormalizerAccess::SetObservationKind(Base, Base.GetRoot(), BaseDef);
	const std::string BaseObservation = ObservationOf(Base);
	// 各フィールドを１つだけ変え，任意値の無指定と値０，列の要素数も区別する
	for(size_t Idx = 0; Idx < 29; ++Idx) {
		Core::KindDef Def = BaseDef;
		Core::EvaluationDef &Evaluation = Def.Evaluation;
		Core::EvaluationInput &Input = Evaluation.Inputs.front();
		// 反例で変える１つの契約の選択
		switch(Idx) {
		case 0:
			Evaluation.Rule = Core::EvaluationRule::Branch;
			break;
		case 1:
			Evaluation.Children = Core::EvaluationClass::Required;
			break;
		case 2:
			Evaluation.Invocation = Core::EvaluationClass::Unknown;
			break;
		case 3:
			Evaluation.FirstInput = Core::ChildRole::Target;
			break;
		case 4:
			Evaluation.CatchInput = Core::ChildRole::Body;
			break;
		case 5:
			Evaluation.ConditionField = Core::ChildRole::Val;
			break;
		case 6:
			Evaluation.ConditionIndex = 0;
			break;
		case 7:
			Evaluation.UnevaluatedHead = "sizeof";
			break;
		case 8:
			Evaluation.UnknownHead = "typeid";
			break;
		case 9:
			Evaluation.HasDeferredArguments = true;
			break;
		case 10:
			Evaluation.DoesEvaluateChildInputs = true;
			break;
		case 11:
			Evaluation.HasEntry = true;
			break;
		case 12:
			Evaluation.IsContainer = true;
			break;
		case 13:
			Evaluation.IsOrdered = true;
			break;
		case 14:
			Evaluation.MaySkipInputs = true;
			break;
		case 15:
			Evaluation.IsRequiredFirst = true;
			break;
		case 16:
			Evaluation.ThrowBeforeField = Core::ChildRole::Body;
			break;
		case 17:
			Evaluation.ConditionalOperators.push_back("&&");
			break;
		case 18:
			Evaluation.Inputs.emplace_back();
			break;
		case 19:
			Input.Field = Core::ChildRole::Val;
			break;
		case 20:
			Input.NamedIndex = 1;
			break;
		case 21:
			Input.Class = Core::EvaluationClass::Deferred;
			break;
		case 22:
			Input.WhenPresent = Core::ChildRole::Body;
			break;
		case 23:
			Input.ChildKind = Core::Role::Identifier;
			break;
		case 24:
			Input.WhenToken = "?";
			break;
		case 25:
			Input.AfterToken = ":";
			break;
		case 26:
			Input.UnlessKind = Core::Role::Identifier;
			break;
		case 27:
			Input.WhenSiblingKind = Core::Role::Identifier;
			break;
		case 28:
			Evaluation.ConditionIndex = 1;
			break;
		}
		Core::SyntaxModel Changed = Original;
		Core::SyntaxNormalizerAccess::SetObservationKind(Changed, Changed.GetRoot(), Def);
		Check(ObservationOf(Changed) != BaseObservation, "syntax observation ignored a changed evaluation contract");
	}
	// 終了
	return;
}

// 診断検査の１度の事実収集で共有参照とドキュメント属性を照合する型
struct LintFactsVerification {
	/**
	 * 共有参照と先行する属性を照合し，既存の警告の検査を進める関数
	 * 静的解析の費用 Q と期待属性の位置の探索費用 B に対し O(Q + B)
	 * @param Run 中核の工程を通した構文・コード・コメント・配置計画と最終テキスト
	 * @param ExpectedAttribute 手期待の属性の綴り（空なら属性の位置を照合しない）
	 * @return 正規化した構文に対する警告
	 * @throws std::runtime_error 共有参照又は属性の位置が契約と異なる場合
	 * @throws std::bad_alloc 事実又は警告のメモリーを確保出来ない場合
	 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
	 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	static std::vector<LintWarning> Analyze(const DiagnosticRun &Run, const std::string_view ExpectedAttribute) {
		// 静的解析が共有する出力事実の照合
		const std::span<const uint32_t> LineStarts = Run.Plan.GetLineTable().GetLineStarts();
		std::vector<const Core::PlacedComment *> Placed;
		for(const Core::PlacedComment &Comment : Run.Plan.GetLineTable().GetComments()) {
			if(Run.Plan.GetInsertions()[Comment.Insertion].GetRecord().Region == Core::NoNode) Placed.push_back(&Comment);
		}
		const StaticLint::OutputFacts Facts = LintAnalyzer::ReadFacts(*Run.Syntax, *Run.Code, Run.Comments, Run.Plan, nullptr, Placed);
		Check(
			Facts.LineStarts.data() == LineStarts.data() && Facts.LineStarts.size() == LineStarts.size(),
			"diagnostic facts copied the line starts"
		);
		if(!ExpectedAttribute.empty()) {
			Check(Facts.Functions.size() == 1, "an attribute fixture lost its function");
			const StaticLint::FunctionFacts &Function = Facts.Functions.begin()->second;
			Check(Function.HasDocAttribute, "a leading documentation attribute was lost");
			Check(
				Facts.Positions[Function.DocAttribute].Start == Run.Text.find(ExpectedAttribute),
				"a later attribute replaced the first documentation attribute"
			);
		}
		// 既存の各入力の解析だけで，ノード番号の表が１つの固定容量を保つ事を照合する
		LintAnalyzer Analyzer(*Run.Syntax, *Run.Code, Run.Comments, Facts, Run.Plan);
		std::vector<LintWarning> Warnings = Analyzer.Run();
		Check(
			Run.Syntax->GetRoot() == Core::NoNode || Analyzer.BindingRefs.size() == Run.Syntax->GetNodeCount(),
			"binding tables did not use the syntax node range"
		);
		// 埋込の作業列は，所有するコードとコメントの物理行の数に収まる
		for(const OwnedRegionSpan &Region : Run.Code->GetAnchors().OwnedRegions) {
			const Core::SyntaxModel *const Syntax = Run.Syntax->GetRegionSyntaxOf(Region.Node);
			const Core::CommentRepository *const Comments = Run.Comments.GetOwnedChild(Region.Node);
			if(!Syntax || !Comments || !Region.Placement) continue;
			std::vector<const Core::PlacedComment *> Owned;
			size_t Rows = Region.Placement->GetFragments().size() + 1;
			for(const Core::PlacedComment &Comment : Run.Plan.GetLineTable().GetComments()) {
				if(Run.Plan.GetInsertions()[Comment.Insertion].GetRecord().Region != Region.Node) continue;
				Owned.push_back(&Comment);
				Rows += Run.Plan.GetInsertions()[Comment.Insertion].GetComment().GetLines().size();
			}
			const StaticLint::OutputFacts Child = LintAnalyzer::ReadFacts(*Syntax, *Run.Code, *Comments, Run.Plan, &Region, Owned);
			Check(Child.FirstTokens.size() <= Rows && Child.RowTabs.size() <= Rows, "embedded facts included unrelated parent rows");
			Check(Child.Comments.size() == Owned.size(), "embedded facts lost an owned comment");
		}
		// １度収集した事実を使う警告の返戻
		return Warnings;
	}

	/**
	 * 静的解析の訪問数の観測関数（整形仕様 9.2，10.2）
	 * 共通走査が訪れたノード・行頭のトークン・最終テキストのコメントと警告を静的解析の結果から，ドキュメントの論理行を其の入力の記録から読取専用で数える
	 * 静的解析の費用 Q に対し O(Q)
	 * @param Run 中核の工程を通した構文・コード・コメント・配置計画と最終テキスト
	 * @return 静的解析の訪問数
	 * @throws std::bad_alloc 事実又は警告のメモリーを確保出来ない場合
	 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
	 * @throws std::length_error 作業列の要素数上限を超える場合
	 * @throws std::out_of_range 照会するノードが表に無い場合
	 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
	 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
	 * @throws ProcessingInterrupted 処理の中断を要求済の場合
	 */
	static size_t CountVisits(const DiagnosticRun &Run) {
		// 製品と同じ事実の収集と解析
		std::vector<const Core::PlacedComment *> Placed;
		for(const Core::PlacedComment &Comment : Run.Plan.GetLineTable().GetComments()) {
			if(Run.Plan.GetInsertions()[Comment.Insertion].GetRecord().Region == Core::NoNode) Placed.push_back(&Comment);
		}
		const StaticLint::OutputFacts Facts = LintAnalyzer::ReadFacts(*Run.Syntax, *Run.Code, Run.Comments, Run.Plan, nullptr, Placed);
		const std::vector<LintWarning> Warnings = LintAnalyzer(*Run.Syntax, *Run.Code, Run.Comments, Facts, Run.Plan).Run();
		// ドキュメントの照合が読む論理行の数
		size_t DocLines = 0;
		for(const CommentRecord &Record : Run.Comments.GetRecords()) if(Record.Format.InputDocument) {
			DocLines += static_cast<size_t>(std::ranges::count(Record.Text, '\n')) + 1;
		}
		// 事実・警告・ドキュメントの論理行の数の返戻
		return Facts.Nodes.size() + Facts.FirstTokens.size() + Facts.Comments.size() + Warnings.size() + DocLines;
	}
};

/**
 * 手ソースを中核の工程で整形した最終テキストに対する読取専用の警告の取得関数
 * 中核の工程・位置の取得・静的解析の総費用 Q に対し O(Q)
 * @param Lang テストケースの言語
 * @param Src 手ソース（警告の位置は整形後の最終テキストの位置）
 * @param ExpectedAttribute 手期待の属性の綴り（空なら属性の位置を照合しない）
 * @return 正規化した構文に対する警告
 * @throws std::runtime_error 手ソースの投影が失敗した場合
 * @throws FormatLimitExceeded 中核の工程又は静的解析の上限を超えた場合
 * @throws std::bad_alloc 中核の工程・診断位置又は警告の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static std::vector<LintWarning> AnalyzeDiagnosticCase(
	const ::Lang Lang,
	const std::string &Src,
	const std::string_view ExpectedAttribute = std::string_view()
) {
	// 中核の工程を通した手ソースと静的解析だけの事実
	DiagnosticRun Run = RunDiagnosticCase(Lang, Src);
	// 整形後の手ソースの警告の返戻
	return LintFactsVerification::Analyze(Run, ExpectedAttribute);
}

// 工程毎の訪問数と入力の大きさ（整形仕様 10.2 の工程の順）
struct StageScale {
	std::array<size_t, 7> Visits {}; // 投影・構文正規化・中間表現の構築・行分割・コード配置・コメント配置・静的解析の訪問数
	std::array<size_t, 7> Inputs {}; // 同じ順の工程の入力の大きさ
};

/**
 * 観測の記録の数の取得関数
 * 観測の長さ L に対し O(L)
 * @param Records 中核の読取専用な観測
 * @param Tag 行頭の記録の種類（`[syntax]` 等）
 * @return 指定した種類の記録の数
 */
static size_t CountRecords(const std::string_view Records, const std::string_view Tag) {
	// 行頭の種類の照合
	size_t Count = 0;
	for(size_t Pos = 0; Pos < Records.size();) {
		if(!Records.compare(Pos, Tag.size(), Tag)) ++Count;
		const size_t End = Records.find('\n', Pos);
		if(End == std::string_view::npos) break;
		Pos = End + 1;
	}
	// 記録の数の返戻
	return Count;
}

/**
 * 手ソースの各工程の訪問数と入力の大きさの観測関数（整形仕様 10.2，12.1）
 * 工程の間で読取専用の観測 (`CoreObservation`) と各工程の結果を読み，製品の経路に計数を置かない
 * 訪問数は各工程が訪れたノード・要素・記録の観測の記録と，読んだテキストのバイトの和とする
 * 中核の工程と観測の総費用 Q に対し O(Q)
 * @param Lang 原文の言語
 * @param Src 手ソース
 * @param Width 行幅
 * @return 工程毎の訪問数と入力の大きさ
 * @throws std::runtime_error 手ソースを受理出来ない場合
 * @throws FormatLimitExceeded 中核の工程の上限を超えた場合
 * @throws std::bad_alloc 中核の工程又は観測のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static StageScale ObserveStages(const ::Lang Lang, const std::string &Src, const size_t Width) {
	// 投影の入力（構文木のノード数と原文のバイト数）
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
	InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
	Check(Normalized.Reason == FailureReason::None, "a scale fixture failed normalization");
	ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
	Check(Input.Decision == ParseDecision::Continue, "a scale fixture failed reading or repair");
	Input.ShouldLint = true;
	const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
	Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a scale fixture failed parsing");
	StageScale Scale;
	Scale.Inputs[0] = static_cast<size_t>(ts_node_descendant_count(Parsed.GetRoot())) + Src.size();
	// 投影の訪問（ノード・コメントの記録とトークン・コメントの本文のバイト）
	Core::ProjectionResult Projection = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
	size_t CommentBytes = 0;
	for(const CommentRecord &Record : Projection.Comments.GetRecords()) CommentBytes += Record.Text.size();
	const auto GetLeafBytes = [](const Core::SyntaxModel &Syntax) -> size_t {
		// 現存するトークンの葉のバイトの和
		size_t Bytes = 0;
		for(Core::NodeId Id = 0; Id < Syntax.GetNodeCount(); ++Id) if(!Syntax.IsRemovedNode(Id) && Syntax.GetChildrenOf(Id).empty()) {
			Bytes += Syntax.GetLexemeOf(Id).size();
		}
		// 葉のバイトの和の返戻
		return Bytes;
	};
	const size_t ProjectedNodes = Projection.Syntax.GetNodeCount(), Records = Projection.Comments.GetRecords().size();
	Scale.Visits[0] = ProjectedNodes + Records + GetLeafBytes(Projection.Syntax) + CommentBytes;
	// 構文正規化（入力は投影直後のノード数）
	Core::CoreObservation Observation(Projection.Syntax);
	const Core::RewriteTrace Trace = Core::SyntaxNormalizer().Normalize(Projection.Syntax);
	Observation.ObserveSyntax(Projection.Syntax, Trace);
	Projection.Comments.Remap(Trace);
	Scale.Inputs[1] = ProjectedNodes;
	// 中間表現の構築（入力は正規化後のノード数とトークンのバイト）
	const std::shared_ptr<Core::SyntaxModel> Syntax = std::make_shared<Core::SyntaxModel>(std::move(Projection.Syntax));
	Scale.Inputs[2] = Syntax->GetNodeCount() + GetLeafBytes(*Syntax);
	Core::FormatIR IR = Core::Canonicalizer::Build(*Syntax);
	Observation.ObserveFormat(IR);
	const size_t Elements = IR.GetSize(), Texts = IR.Texts.size();
	// 行分割（入力は要素数と，行幅が正の場合のテキストのバイト）
	Scale.Inputs[3] = Elements + (Width ? Texts : 0);
	Core::BrokenIR Broken = Core::LineBreaker(Width).Resolve(std::move(IR));
	Observation.ObserveBroken(Broken);
	// コード配置（入力は要素数とコードのバイト）
	const std::shared_ptr<const LaidOutCode> Code =
	std::make_shared<const LaidOutCode>(Core::CodeLayout::Materialize(std::move(Broken)));
	Observation.ObserveLayout(*Syntax, *Code);
	Scale.Inputs[4] = Elements + Code->GetCodeByteCount();
	size_t FragmentBytes = 0;
	for(const CodeFragment &Fragment : Code->GetFragments()) FragmentBytes += Fragment.Text.size();
	// ドキュメントの同期・本文の正規化・コメントの配置（入力は記録数と本文のバイト）
	Core::DocCommentSynchronizer::Synchronize(*Syntax, *Code, Projection.Comments);
	CommentNormalizer::Normalize(*Code, Projection.Comments);
	CommentBytes = 0;
	for(const CommentRecord &Record : Projection.Comments.GetRecords()) CommentBytes += Record.Text.size();
	Scale.Inputs[5] = Projection.Comments.GetRecords().size() + CommentBytes;
	std::unordered_map<Core::NodeId, std::vector<std::string_view>> DropReasons;
	CommentPlacementPlan Plan = Core::CommentPlacer::Place(*Code, Projection.Comments, DropReasons);
	size_t PlacedBytes = 0;
	for(const CommentInsertion &Insertion : Plan.GetInsertions()) for(const std::string &Line : Insertion.GetComment().GetLines()) {
		PlacedBytes += Line.size() + 1;
	}
	Scale.Visits[5] = Plan.GetInsertions().size() + PlacedBytes;
	// 静的解析（入力はノード数と記録数）
	std::string Text = OutputFinalizer::Finalize(*Code, Plan, OutputEncoding());
	Scale.Inputs[6] = Syntax->GetNodeCount() + Projection.Comments.GetRecords().size();
	const DiagnosticRun Run { Syntax, Code, std::move(Projection.Comments), std::move(Plan), std::move(Text) };
	Scale.Visits[6] = LintFactsVerification::CountVisits(Run);
	// 観測の記録から数える構文正規化・中間表現の構築・行分割・コード配置の訪問
	const std::string Observed = Observation.Take();
	Scale.Visits[1] = CountRecords(Observed, "[syntax]") + CountRecords(Observed, "[anchors]");
	Scale.Visits[2] = CountRecords(Observed, "[format]") + Texts;
	Scale.Visits[3] =
	CountRecords(Observed, "[selection]") + CountRecords(Observed, "[partition]") + CountRecords(Observed, "[broken]");
	Scale.Visits[4] =
	CountRecords(Observed, "[laidout]") + CountRecords(Observed, "[placement]") + CountRecords(Observed, "[fragment]") +
	CountRecords(Observed, "[piece]") + FragmentBytes;
	// 工程毎の訪問数と入力の大きさの返戻
	return Scale;
}

/**
 * 規模を倍増した訪問数が入力の大きさの定数倍に収まるかの判定関数（整形仕様 12.1）
 * 固定の費用を除く為，１倍から２倍と２倍から４倍の増分の比を，訪問数と入力の大きさで比べる
 * 入力の大きさが増えない工程は，訪問数も増えない事を求める
 * O(1)
 * @param Visits １倍・２倍・４倍の訪問数
 * @param Inputs 同じ規模の入力の大きさ
 * @return 訪問数の増分の比が入力の大きさの増分の比を超えなければ `true`
 */
static bool IsProportional(const std::array<size_t, 3> &Visits, const std::array<size_t, 3> &Inputs) {
	// 入力の大きさが変わらない工程の訪問数の不変
	if(Inputs[0] == Inputs[1] && Inputs[1] == Inputs[2]) return Visits[0] == Visits[1] && Visits[1] == Visits[2];
	// 増分の比の照合の返戻
	return Inputs[0] < Inputs[1] && Inputs[1] < Inputs[2] && Visits[0] <= Visits[1] && Visits[1] <= Visits[2] &&
	(Visits[2] - Visits[1]) * (Inputs[1] - Inputs[0]) <= (Visits[1] - Visits[0]) * (Inputs[2] - Inputs[1]);
}

/**
 * 固定長の名前の取得関数
 * O(1)
 * @param Idx 名前の番号（２６の４乗未満）
 * @return 英小文字４字の名前
 */
static std::string GetFixedName(size_t Idx) {
	// 番号の２６進の４桁
	std::string Name(4, 'a');
	for(size_t Pos = Name.size(); Pos--; Idx /= 26) Name[Pos] = static_cast<char>('a' + Idx % 26);
	// 名前の返戻
	return Name;
}

/**
 * 工程毎の訪問数の規模拡大の検査関数（整形仕様 10.2，12.1）
 * 入力規模・ネスト・宣言数・埋込深さ・コメント数を其々１倍・２倍・４倍にした最小の入力で，各工程の訪問数が入力の大きさに比例する事を観測で確かめる
 * 各入力の中核の工程と観測の総費用 Q に対し O(Q)
 * @throws std::runtime_error 訪問数が入力の大きさに比例しない場合，又は入力を受理出来ない場合
 * @throws FormatLimitExceeded 中核の工程の上限を超えた場合
 * @throws std::bad_alloc 入力・中核の工程又は観測のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckStageVisitScale() {
	// 埋込の所有領域毎の静的解析の照合
	Check(
		AnalyzeDiagnosticCase(
			Lang::Get(Lang::HTML),
			"<script>/* note */ alpha();</script>\n<script type=module>beta();</script>\n"
			"<style>alpha { color: red }</style>\n<script type=application/json>{\"alpha\":1}</script>\n"
			"<script type=importmap>{\"alpha\":1}</script>\n<script type=speculationrules>{\"alpha\":1}</script>\n"
		).empty(),
		"valid embedded bodies produced a diagnostic"
	);
	// 規模の次元毎の入力
	struct Fixture {
		const char *Name; // 増やす量
		::Lang::ID Language; // 入力の言語
		size_t Width; // 行幅（決定が規模毎に揃う値）
		std::function<std::string(const size_t)> Make; // 単位数から作る入力
	};
	static constexpr size_t Unit = 12; // １倍の単位数（宣言の区分が行幅４０で揃う３の倍数）
	const Fixture Inputs[] {
		{
			"size",
			Lang::Cpp,
			128,
			[](const size_t Count) -> std::string {
				// 同じ形の関数の並び
				std::string Src;
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "int " + GetFixedName(Idx) + "(int x) { return x + 1; }\n";
				// 入力の返戻
				return Src;
			}
		},
		{
			"nesting",
			Lang::Cpp,
			0,
			[](const size_t Count) -> std::string {
				// 呼出のネスト
				std::string Src = "int f() { return ";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "g(";
				Src += '0';
				Src.append(Count, ')');
				// 入力の返戻
				return Src + "; }\n";
			}
		},
		{
			"declarations",
			Lang::Cpp,
			40,
			[](const size_t Count) -> std::string {
				// 統合する宣言の並び
				std::string Src = "void f() {\n";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "int " + GetFixedName(Idx) + " = 1;\n";
				// 入力の返戻
				return Src + "g(aaaa);\n}\n";
			}
		},
		{
			"embedding",
			Lang::JavaScript,
			0,
			[](const size_t Count) -> std::string {
				// テンプレートリテラルの補間のネスト
				std::string Src = "const s = ";
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "`a${";
				Src += 'x';
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "}`";
				// 入力の返戻
				return Src + ";\n";
			}
		},
		{
			"comments",
			Lang::Cpp,
			128,
			[](const size_t Count) -> std::string {
				// 説明を持つ関数の並び
				std::string Src;
				for(size_t Idx = 0; Idx < Count; ++Idx) Src += "// Note " + GetFixedName(Idx) + "\nvoid " + GetFixedName(Idx) + "() {}\n";
				// 入力の返戻
				return Src;
			}
		}
	};
	static constexpr std::array<const char *, 7> Stages {
		"projection",
		"normalization",
		"construction",
		"wrapping",
		"layout",
		"comments",
		"lint"
	};
	for(const Fixture &Input : Inputs) {
		std::array<StageScale, 3> Scales;
		for(size_t Idx = 0; Idx < Scales.size(); ++Idx) {
			Scales[Idx] = ObserveStages(Lang::Get(Input.Language), Input.Make(Unit << Idx), Input.Width);
		}
		for(size_t Stage = 0; Stage < Stages.size(); ++Stage) {
			const std::array<size_t, 3> Visits { Scales[0].Visits[Stage], Scales[1].Visits[Stage], Scales[2].Visits[Stage] };
			const std::array<size_t, 3> Sizes { Scales[0].Inputs[Stage], Scales[1].Inputs[Stage], Scales[2].Inputs[Stage] };
			std::fprintf(
				stdout,
				"stage visits %s %s visits=%zu/%zu/%zu inputs=%zu/%zu/%zu\n",
				Input.Name,
				Stages[Stage],
				Visits[0],
				Visits[1],
				Visits[2],
				Sizes[0],
				Sizes[1],
				Sizes[2]
			);
			Check(IsProportional(Visits, Sizes), "stage visits exceeded the growth of the stage input");
		}
	}
	// 終了
	return;
}

/**
 * 括弧・宣言・静的解析の倍増検査関数
 * 各入力の投影・正規化の総量 Q に対し O(Q)
 * @throws std::runtime_error 手期待と異なる場合
 * @throws std::bad_alloc 入力又は構文のメモリーを確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckNormalizationRegressionScale() {
	// 末尾の返戻が明示された本体は，補完しない子孫の分類・到達可能性の判定を要しない
	for(const Lang::ID Language : { Lang::Go, Lang::Kotlin, Lang::JavaScript }) for(const size_t Count : { 64U, 128U, 256U }) {
		// 末尾の返戻を持つ関数の外枠の選択
		const auto GetPrefix = [](const Lang::ID Language) -> const char * {
			// 言語毎の関数定義の接頭部の選択
			switch(Language) {
			case Lang::Go:
				return "package p\nfunc F(){\n";
			case Lang::Kotlin:
				return "fun F(): Unit {\n";
			default:
				return "function F(){\n";
			}
		};
		std::string Src = GetPrefix(Language);
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "G();\n";
		Src += "return\n}\n";
		Core::SyntaxModel Syntax = Project(Lang::Get(Language), Src);
		Check(
			!Syntax.GetNode(Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError),
			"explicit return scale source is unreadable"
		);
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::ExplicitResultFunction);
		Check(Functions.size() == 1, "explicit return scale source lost its function");
		Syntax.BuildRoleIdx();
		const Core::RewritePlan Plan = Core::SyntaxNormalizerAccess::CollectExplicitReturns(Syntax, Functions.front());
		Check(Plan.Steps.empty(), "an explicit terminal return acquired a completion plan");
		#if !defined(ShaveFormatRefFacts)
		#else
		static_cast<void>(Previous);
		#endif
	}
	// 長い YARD の説明文も，形式と説明が揃えば説明不足の警告を出さない
	const ::Lang Ruby = Lang::Get(Lang::Ruby);
	for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src = "# Summary\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "# More context\n";
		Src += "# @param x explanation\n# @return [Object] value\ndef f(x)\n  x\nend\n";
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Ruby, Src)) {
			Check(
				Warning.Rule != LintRule::DocumentationSummary && Warning.Rule != LintRule::DocumentationParameter &&
				Warning.Rule != LintRule::DocumentationReturn,
				"complete YARD docs acquired a missing-description warning"
			);
		}
		// 未変更の本文は，公開する保護マスクを前の構造と共有する
		Core::ProjectionResult Projection = ProjectWithCtx(Ruby, Src);
		Core::DocCommentSynchronizerAccess::SynchronizeRecords(Projection.Syntax, Projection.Comments);
		Projection.Comments.SetStructure(
			CommentNormalizer::Inspect(ReadOnlyCommentView(Projection.Comments.GetRecords(), std::span<const uint8_t>()))
		);
		const CommentStructure &Previous = Projection.Comments.GetOutputStructure();
		const CommentStructure Shared =
		CommentNormalizer::Inspect(ReadOnlyCommentView(Projection.Comments.GetRecords(), std::span<const uint8_t>()), &Previous);
		for(size_t Idx = 0; Idx < Projection.Comments.GetRecords().size(); ++Idx) {
			Check(
				Shared.GetCodeMask(Idx).data() == Previous.GetCodeMask(Idx).data(),
				"unchanged document structure did not share its read-only facts"
			);
		}
		std::vector<std::string> Lines(Count + 1, "More context");
		Lines.front() = "Summary";
		const std::vector<Core::DocItem> Items { { 0, Lines.size(), Core::DocItemKind::Summary, std::string_view() } };
		Check(
			Core::DocCommentReader::HasSummary(Projection.Syntax.GetRules().Notation, Lines, Items, "f"),
			"an existing YARD summary was lost"
		);
		// 閉じの無い本文と括弧で囲んだ本文の文末の判定
		std::string Plain;
		for(size_t Idx = 0; Idx < Count; ++Idx) Plain += "More context ";
		Check(CommentNormalizerAccess::Split(Plain) == Plain, "unmarked prose changed");
		const std::string Bracketed = "(" + Plain + ")";
		Check(CommentNormalizerAccess::Split(Bracketed) == Bracketed, "enclosed prose changed");
	}
	// 標準の出力マクロの実引数は，終端と補完の不確定性の両経路で共有する
	for(const char *const Name : { "println" }) for(const size_t Count : { 8U, 16U, 32U }) {
		std::string Src = std::string("fn f(){") + Name + "!(\"{:?}\", [1";
		for(size_t Idx = 1; Idx < Count; ++Idx) Src += ",1";
		Src += "]);}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Rust), Src);
		Syntax.BuildRoleIdx();
		const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef);
		const std::vector<Core::NodeId> Macros = GetNodesWithRole(Syntax, Core::Role::MacroCall);
		Check(Functions.size() == 1 && Macros.size() == 1, "macro reuse fixture lost its function or invocation");
		const Core::NodeId Function = Functions.front(), Args = Syntax.GetLastNamedChild(Macros.front());
		const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
		Check(End.has_value(), "macro reuse fixture lost its body");
		Check(Flow.EndReach(Function, *End) == Core::EndReachability::Reachable, "ordinary output macro changed fallthrough");
		Check(!Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, Args), "literal macro arguments became unknown");
		std::unordered_map<Core::NodeId, bool> Attributes;
		const bool IsSingle = Flow.IsSingleImplicitReturnBody(Function, *End);
		Check(
			!Flow.IsReturnCompletionUncertain(
				Function,
				*End,
				IsSingle,
				Flow.CanMakeImplicitReturnExplicit(Function, *End, IsSingle),
				Attributes
			),
			"ordinary macro lost completion evidence"
		);
		// トークンの変更は外側の要約だけを失効し，変更の無い配列の要約は保持する
		Core::NodeId Literal = Syntax.GetNamedChild(Args, 0);
		while(Syntax.GetChildCount(Literal)) Literal = Syntax.GetNamedChild(Literal, 0);
		Core::RewritePlan Plan;
		Core::RewriteStep Change { Core::RewriteKind::SetLexeme, Literal };
		Change.Text = Syntax.GetLexemeOf(Literal) == "{:?}" ? "value {:?}" : "\"value {:?}\"";
		Plan.Steps.push_back(std::move(Change));
		Syntax.Apply(Plan);
		Check(!Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, Args), "macro argument edit changed literal evidence");
	}
	// ネストした呼出名の遮蔽を変えた場合は，可視範囲を共有する要約も失効する
	{
		Core::SyntaxModel Syntax = Project(
			Lang::Get(Lang::Rust),
			"macro_rules! panic { () => {} } fn f(){println!(\"{:?}\", panic!());} fn g(){println!(\"ok\");}"
		);
		const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
		const std::vector<Core::NodeId> Macros = GetNodesWithRole(Syntax, Core::Role::MacroCall);
		Check(Macros.size() == 2, "macro scope fixture lost its invocations");
		const Core::NodeId BoundArgs = Syntax.GetLastNamedChild(Macros.front()), PlainArgs = Syntax.GetLastNamedChild(Macros.back());
		Check(
			Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, BoundArgs),
			"shadowed nested macro acquired a standard contract"
		);
		Check(!Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, PlainArgs), "literal macro unexpectedly used bindings");
		const Core::NodeId Definition = GetNodesWithRole(Syntax, Core::Role::MacroRuleDef).front();
		for(const char *const Name : { "other", "panic" }) {
			Core::RewritePlan RenamePlan;
			Core::RewriteStep Rename { Core::RewriteKind::SetLexeme, Syntax.GetFieldChild(Definition, Core::ChildRole::Name) };
			Rename.Text = Name;
			RenamePlan.Steps.push_back(std::move(Rename));
			Syntax.Apply(RenamePlan);
			Check(
				Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, BoundArgs) == (std::string_view(Name) == "panic"),
				"nested macro retained a renamed binding"
			);
		}
		Core::RewritePlan Plan;
		Plan.Steps.push_back({ Core::RewriteKind::Remove, Definition });
		Syntax.Apply(Plan);
		Check(!Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, BoundArgs), "nested macro retained a removed binding");
		Check(!Core::SyntaxNormalizerAccess::HasUnknownMacroArguments(Flow, PlainArgs), "unrelated literal arguments changed");
	}
	// 戻値の推論は同じ本体の２度目の照会で文の列を辿らず，返戻の除去で失効する
	for(const size_t Count : { 8U, 16U, 32U }) {
		std::string Src = "def f():\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += " g()\n";
		Src += " return 1\ndef generator():\n yield 1\n";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Python), Src);
		Syntax.BuildRoleIdx();
		const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
		const Core::NodeId Function = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef).front();
		Check(Flow.ClassifyFunction(Function)->Kind == Core::ReturnKind::Val, "return inference lost its value");
		Check(Flow.ClassifyFunction(Function)->Kind == Core::ReturnKind::Val, "shared return inference changed its value");
		Core::RewritePlan Plan;
		Plan.Steps.push_back({ Core::RewriteKind::Remove, GetNodesWithRole(Syntax, Core::Role::FlowReturn).front() });
		Syntax.Apply(Plan);
		Check(Flow.ClassifyFunction(Function)->Kind == Core::ReturnKind::Void, "return inference retained a removed value return");
	}
	// `goto` のジャンプ先と範囲は本体毎に共有し，ラベルの除去で再構築する
	for(const size_t Count : { 8U, 16U, 32U }) {
		std::string Src = "void f(){goto Done;";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "g();";
		Src += "Done:g();}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
		Syntax.BuildRoleIdx();
		const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
		const Core::NodeId Body = Flow.GetStmtsOf(GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef).front());
		Check(!Flow.CollectGotoTargets(Body).HasUnresolvedTarget, "goto reuse lost its label");
		Check(!Flow.CollectGotoTargets(Body).HasUnresolvedTarget, "shared goto facts changed their target");
		Core::RewritePlan Plan;
		Plan.Steps.push_back({ Core::RewriteKind::Remove, GetNodesWithRole(Syntax, Core::Role::Labeled).front() });
		Syntax.Apply(Plan);
		Check(Flow.CollectGotoTargets(Body).HasUnresolvedTarget, "goto facts retained a removed target");
	}
	// 構文順の再利用と移動・除去後の修復を同じ候補列で照合する
	for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "void f" + std::to_string(Idx) + "(){int n=0;n++;}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
		const std::span<const Core::NodeId> Children = Syntax.GetChildrenOf(Syntax.GetRoot());
		std::vector<Core::NodeId> Expected(Children.begin(), Children.end());
		Check(Expected.size() == Count, "order fixture lost a function");
		std::vector<Core::NodeId> Found(Expected.rbegin(), Expected.rend());
		Found.push_back(Expected.front());
		Found.push_back(Core::NoNode);
		const Core::SyntaxNormalizer OrderNormalizer;
		Check(
			Core::SyntaxNormalizerAccess::SortCandidates(Syntax, Found, OrderNormalizer) == Expected,
			"unprimed candidate sorting changed source order"
		);
		Check(!Syntax.GetNode(Syntax.GetRoot()).OrderFirst, "candidate sorting numbered unrelated subtrees");
		Check(Syntax.IsBefore(Expected.front(), Expected.back()), "numbered order lost the first function");
		Check(Syntax.IsBefore(Expected.front(), Expected.back()), "repeated numbered order changed");
		Check(
			Core::SyntaxNormalizerAccess::SortCandidates(Syntax, Found, OrderNormalizer) == Expected,
			"candidate sorting changed source order"
		);
		const std::array<size_t, 4> OrderStorage = Core::SyntaxNormalizerAccess::GetOrderStorage(OrderNormalizer);
		Check(
			Core::SyntaxNormalizerAccess::SortCandidates(Syntax, Found, OrderNormalizer) == Expected,
			"reused candidate order changed"
		);
		Check(
			Core::SyntaxNormalizerAccess::GetOrderStorage(OrderNormalizer) == OrderStorage,
			"repeated candidate sorting grew its scratch buffers"
		);
		Core::RewritePlan MovePlan;
		Core::RewriteStep Move { Core::RewriteKind::Move, Expected.back() };
		Move.Dst = Syntax.GetRoot();
		MovePlan.Steps.push_back(std::move(Move));
		Syntax.Apply(MovePlan);
		std::rotate(Expected.begin(), Expected.end() - 1, Expected.end());
		Check(Syntax.IsBefore(Expected.front(), Expected.back()), "numbered order retained a moved position");
		Check(
			Core::SyntaxNormalizerAccess::SortCandidates(Syntax, Found, OrderNormalizer) == Expected,
			"candidate order retained a moved position"
		);
		Core::RewritePlan RemovePlan;
		RemovePlan.Steps.push_back({ Core::RewriteKind::Remove, Expected.front() });
		Syntax.Apply(RemovePlan);
		Expected.erase(Expected.begin());
		Check(Syntax.IsBefore(Expected.front(), Expected.back()), "numbered order retained a removed position");
		Check(
			Core::SyntaxNormalizerAccess::SortCandidates(Syntax, Found, OrderNormalizer) == Expected,
			"detached candidates retained their old order"
		);
		Check(
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("Increment")) == 1,
			"scalar bindings lost prefix normalization"
		);
		const Core::ControlFlow Flow(Syntax);
		for(const Core::NodeId Function : Expected) {
			const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
			Check(End.has_value(), "reused termination storage lost a function");
			Check(Flow.EndReach(Function, *End) == Core::EndReachability::Reachable, "termination storage retained another body");
		}
	}
	// 同じ本体の静的解析と末尾照会で，既知の終端を再走査しない（整形仕様 10.2）
	struct FlowScaleCase {
		::Lang::ID Lang;
		const char *Prefix;
		const char *Part;
		const char *Suffix;
		Core::EndReachability Expected = Core::EndReachability::Reachable;
	};
	constexpr FlowScaleCase FlowInputs[] {
		{ Lang::Cpp, "void f(int x){", "g(h(x));", "}" },
		{ Lang::Cpp, "void f(int x){", "g(h(x));", "return;}", Core::EndReachability::Unreachable },
		{ Lang::Go, "package p;func f(x bool) bool{", "for {if x {break}};", "}" },
		{ Lang::Python, "def f(self):\n", " self.assertEqual(1, 1)\n", "" }
	};
	for(const FlowScaleCase &Input : FlowInputs) {
		size_t PreviousExitRecords = 0;
		for(const size_t Count : { 16U, 32U, 64U }) {
			std::string Src = Input.Prefix;
			for(size_t Idx = 0; Idx < Count; ++Idx) Src += Input.Part;
			Src += Input.Suffix;
			Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Src);
			Syntax.BuildRoleIdx();
			const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef);
			Check(Functions.size() == 1, "flow scale input lost its function");
			const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
			const Core::NodeId Function = Functions.front();
			const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
			Check(End.has_value(), "flow scale input lost its body");
			// 値を作れない返戻補完では，既存の倍々の本体を評価せず計画を空に保つ
			if(Input.Lang == Lang::Go) {
				Check(End->Kind == Core::ReturnKind::Val, "Go value return case lost its declared result");
				const Core::RewritePlan GoValueReturnPlan = Core::SyntaxNormalizerAccess::CollectExplicitReturns(Syntax, Function);
				Check(GoValueReturnPlan.Steps.empty(), "Go value return completion invented a result");
				Check(!Core::SyntaxNormalizerAccess::GetLoopExitStorage(Flow)[0], "value return completion built an unused loop exit index");
			}
			const Core::GotoIdx Gotos = Flow.CollectGotoTargets(End->Stmts);
			if(Input.Lang == Lang::Python) {
				const std::pair<size_t, size_t> Storage = Core::SyntaxNormalizerAccess::GetDetailedFlowStorage(Flow);
				Check(!Storage.first && !Storage.second, "member body classification built detailed flow tables");
			}
			Check(Flow.GetReturningStmtsAfterTermination(End->Stmts, Gotos).empty(), "ordinary calls became unreachable");
			Check(Flow.EndReach(Function, *End) == Input.Expected, "shared evaluation changed fallthrough");
			const std::pair<size_t, size_t> FirstFlowStorage = Core::SyntaxNormalizerAccess::GetDetailedFlowStorage(Flow);
			if(Input.Lang == Lang::Cpp) Check(FirstFlowStorage.first, "first tail lookup discarded the body summary");
			std::array<const void *, 4> ExitIdentity;
			const std::array<size_t, 6> ExitStorage = Core::SyntaxNormalizerAccess::GetLoopExitStorage(Flow, &ExitIdentity);
			Check(Flow.EndReach(Function, *End) == Input.Expected, "repeated tail lookup changed fallthrough");
			Check(
				Core::SyntaxNormalizerAccess::GetDetailedFlowStorage(Flow) == FirstFlowStorage,
				"repeated tail lookup changed the retained body storage"
			);
			std::array<const void *, 4> TailExitIdentity;
			Check(
				Core::SyntaxNormalizerAccess::GetLoopExitStorage(Flow, &TailExitIdentity) == ExitStorage && TailExitIdentity == ExitIdentity,
				"tail lookup rebuilt exit records or scratch"
			);
			if(Input.Lang == Lang::Go) {
				Check(ExitStorage[0] == 1 && ExitStorage[1], "Go loops did not share one exit index");
				Check(ExitStorage[1] <= Syntax.GetNodeCount(), "Go exit index duplicated node records");
				Check(ExitStorage[3] == ExitStorage[1], "Go exit index lost plain subtree minima");
				Check(ExitStorage[4] == Count, "Go exit index lost or duplicated break events");
				Check(!ExitStorage[2] && !ExitStorage[5], "Go plain exits rebuilt subtree minima or scratch");
				Check(!PreviousExitRecords || ExitStorage[1] <= 3 * PreviousExitRecords, "loop exit records grew quadratically");
				PreviousExitRecords = ExitStorage[1];
			}
			if(Input.Lang == Lang::Python) {
				const std::pair<size_t, size_t> Storage = Core::SyntaxNormalizerAccess::GetDetailedFlowStorage(Flow);
				Check(!Storage.first && !Storage.second, "ordinary members built detailed termination or binding tables");
			}
			if(Input.Lang == Lang::Cpp && Input.Expected == Core::EndReachability::Reachable) {
				Check(Flow.GetReturningStmtsAfterTermination(End->Stmts, Gotos).empty(), "body reevaluation changed unreachable returns");
				Core::SyntaxNormalizerAccess::InvalidateFlowStructure(Flow, End->Stmts);
				Check(
					!Core::SyntaxNormalizerAccess::GetDetailedFlowStorage(Flow).first,
					"structure invalidation retained the active body summary"
				);
				Check(Flow.EndReach(Function, *End) == Input.Expected, "structure invalidation changed fallthrough");
			}
			if(Input.Expected == Core::EndReachability::Unreachable) {
				Core::RewritePlan RemoveTail;
				RemoveTail.Steps.push_back({ Core::RewriteKind::Remove, End->Last });
				Syntax.Apply(RemoveTail);
				const std::optional<Core::FunctionEnd> ChangedEnd = Flow.ClassifyFunction(Function);
				Check(ChangedEnd.has_value(), "tail removal lost the function body");
				Check(
					Flow.EndReach(Function, *ChangedEnd) == Core::EndReachability::Reachable,
					"tail removal retained unreachable fallthrough"
				);
			}
		}
	}
	// 導入が無い呼出も探索を終え，再照会では可視範囲を辿り直さない
	struct UnboundCallCase {
		::Lang::ID Lang;
		const char *Prefix;
		const char *Part;
		const char *Suffix;
	};
	constexpr UnboundCallCase UnboundCalls[] { { Lang::Cpp, "void f(){", "do{g();}while(false);", "}" } };
	for(const UnboundCallCase &Input : UnboundCalls) for(const size_t Count : { 16U, 32U, 64U }) {
		std::string Src = Input.Prefix;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += Input.Part;
		Src += Input.Suffix;
		Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Src.c_str());
		Syntax.BuildRoleIdx();
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef);
		Check(Functions.size() == 1, "unbound call input lost its function", Src.c_str());
		const Core::ControlFlow &Flow = Core::SyntaxNormalizerAccess::GetSharedFlow(Syntax);
		const Core::NodeId Function = Functions.front();
		const std::optional<Core::FunctionEnd> End = Flow.ClassifyFunction(Function);
		Check(End.has_value(), "unbound call input lost its body", Src.c_str());
		Core::NodeId Call = Core::NoNode;
		for(Core::NodeId Node = 0; Node < Syntax.GetNodeCount(); ++Node) if(Syntax.GetNode(Node).Lexeme == "g") {
			Call = Node;
			break;
		}
		Check(Call != Core::NoNode, "unbound call input lost its name", Src.c_str());
		Check(!Syntax.GetBindingFact(Call, std::string_view()).Source, "unbound call acquired a source", Src.c_str());
		Check(!Syntax.GetBindingFact(Call, std::string_view(), true).Source, "unbound global call acquired a source", Src.c_str());
		Check(Flow.EndReach(Function, *End) == Core::EndReachability::Reachable, "unbound call lost fallthrough", Src.c_str());
		Check(Flow.EndReach(Function, *End) == Core::EndReachability::Reachable, "reused unbound call lost fallthrough", Src.c_str());
	}
	// 別関数への補完で候補集合を全体から作り直さず，変更部分木だけを確認する
	for(const size_t Count : { 4U, 8U, 16U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "def f" + std::to_string(Idx) + "(self):\n self.assertEqual(1, 1)\n";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Python), Src);
		Check(
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Core::SyntaxNormalizerAccess::GetFixtureRule("ExplicitReturn")) == 1,
			"ordinary member bodies lost tail returns"
		);
		Check(GetNodesWithRole(Syntax, Core::Role::FlowReturn).size() == Count, "ordinary member functions lost explicit returns");
	}
	// 保持済の繰返の後で別関数へ返戻を挿入しても，無関係な所有者を照合し直さない
	const Core::SyntaxNormalizerAccess::RuleFixture &Returns = Core::SyntaxNormalizerAccess::GetFixtureRule("ExplicitReturn");
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "#define FULL 1\n#define EMPTY\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "void a" + std::to_string(Idx) + "(){while(true) tick();}";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "void b" + std::to_string(Idx) + "(){tick();}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
		// 同じ倍増入力で，共有子列から空・有値マクロを区別する経路も通す
		const Core::NodeId Full = Syntax.GetNamedChild(Syntax.GetRoot(), 0), Empty = Syntax.GetNamedChild(Syntax.GetRoot(), 1);
		Check(
			Syntax.GetNode(Full).Facts.Has(Core::ConstraintKind::ValuedMacro) && Syntax.Is(Empty, Core::Role::MacroDef) &&
			!Syntax.GetNode(Empty).Facts.Has(Core::ConstraintKind::ValuedMacro),
			"shared child roles changed the macro body distinction"
		);
		Check(Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Returns) == 1, "reachable functions lost explicit returns");
		Check(GetNodesWithRole(Syntax, Core::Role::FlowReturn).size() == Count, "loop functions acquired unreachable returns");
	}
	// リテラル内の `) // ` は修復候補でなく，本文の長さで行末の再探索を増やさない（整形仕様 10.2）
	const GrammarProfile &CSharp = GrammarProfile::Resolve(Lang::Get(Lang::CSharp));
	for(const size_t Count : { 256U, 512U, 1024U }) {
		std::string Src = "class C{string S=\"";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += ") // ";
		Src += "\";int F(int d,int a){return (d)-a;}}";
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(CSharp, Src);
		ParseInput Input = ParseAdapter::Adapt(CSharp, Normalized);
		const ParsedTree Parsed = SyntaxParser::Parse(CSharp, Input);
		Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a literal was read as a cast candidate");
		Check(
			Parsed.find(std::string_view(Src).substr(Src.find('"'), 5 * Count + 2)) != std::string::npos,
			"cast repair changed literal bytes"
		);
		const Core::ProjectionResult Projection = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
		Check(
			GetNodesWithRole(Projection.Syntax, Core::Role::CastExpr).empty() &&
			GetNodesWithRole(Projection.Syntax, Core::Role::BinaryOperation).size() == 1,
			"値の括弧をキャストとして投影した"
		);
	}
	const Core::SyntaxNormalizerAccess::RuleFixture &Parens = Core::SyntaxNormalizerAccess::GetFixtureRule("Parentheses");
	// 型引数と紛れる比較の引数列の規模倍増（閉じの有無を同じ部分木の事実から読む）
	struct AngleCase {
		const char *Prefix;
		const char *Suffix;
		::Lang::ID Lang;
	};
	constexpr AngleCase AngleInputs[] { { "void f(){g(", "(c > d));}", Lang::Cpp } };
	for(const AngleCase &Input : AngleInputs) for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = Input.Prefix;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "(a < b),";
		Src += Input.Suffix;
		Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Src);
		Check(
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Parens) == 1,
			"a later angle close lost necessary comparison parentheses"
		);
		Check(
			GetNodesWithRole(Syntax, Core::Role::GroupingParen).size() == Count,
			"comparison parentheses differ from the expected count"
		);
	}
	// 重なる括弧の規模倍増でも，非マクロの仮引数を包む全てのラッパーを除く
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "int f(int x){return ";
		Src.append(Count, '(');
		Src += "x";
		Src.append(Count, ')');
		Src += ";}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
		Check(Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Parens) == 1, "a parenthesis chain lost its removable shape");
		Check(GetNodesWithRole(Syntax, Core::Role::GroupingParen).empty(), "a nonmacro parameter retained a parenthesis wrapper");
	}
	for(const size_t Count : { 128U, 256U }) {
		std::string Src = "int f(int a){return a";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "-(a";
		Src += "-a";
		Src.append(Count, ')');
		Src += ";}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::Cpp), Src);
		Check(
			!Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Parens),
			"right nested subtraction lost a necessary parenthesis"
		);
		Check(
			GetOracleLexemes(Syntax) == GetOracleLexemes(Project(Lang::Get(Lang::Cpp), Src)),
			"necessary parentheses changed their hand structure"
		);
	}
	// 単一実引数の呼出の祖先を共有し，返戻・初期化子・式の文の括弧の採否を保つ
	struct DeclChainCase {
		::Lang::ID Lang;
		const char *Decl;
		const char *Callee;
	};
	constexpr DeclChainCase DeclChainInputs[] { { Lang::Cpp, "int f(int x);", "f" } };
	for(const DeclChainCase &Input : DeclChainInputs) {
		for(const size_t Context : { 0U, 2U }) for(const size_t Count : { 64U, 128U, 256U, 512U }) { // 返戻・式の文の順
			std::string Src = std::string(Input.Decl) + "int g(int x){";
			if(!Context) Src += "return ";
			std::string Expected = Src;
			for(size_t Idx = 0; Idx < Count; ++Idx) {
				Src += std::string(Input.Callee) + "((";
				Expected += std::string(Input.Callee) + "(";
				// 式の文の最初の実引数だけ，宣言と読ませないラッパーを保つ
				if(Context == 2 && !Idx) Expected += "(";
			}
			Src += "x";
			Src.append(Count << 1, ')');
			Expected += "x";
			Expected.append(Count + static_cast<size_t>(Context == 2), ')');
			const char *const Suffix = !Context ? ";}" : ";return x;}";
			Src += Suffix;
			Expected += Suffix;
			Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Src);
			Check(
				Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Parens) == 1,
				"a declaration-call chain lost removable parentheses"
			);
			Check(
				GetOracleLexemes(Syntax) == GetOracleLexemes(Project(Lang::Get(Input.Lang), Expected)),
				"a declaration-call chain differs from its hand-specified parentheses"
			);
			Check(
				GetNodesWithRole(Syntax, Core::Role::GroupingParen).size() == static_cast<size_t>(Context == 2),
				"a declaration-call chain changed the required wrapper count"
			);
		}
	}
	const Core::SyntaxNormalizerAccess::RuleFixture &Lexical = Core::SyntaxNormalizerAccess::GetFixtureRule("Declarations");
	for(const size_t Count : { 100U, 200U, 400U }) {
		std::string Src = "function f(){", Expected = "function f(){const ";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			const std::string Item = "x" + std::to_string(Idx) + "=" + std::to_string(Idx);
			Src += "let " + Item + ";";
			if(Idx) Expected += ",";
			Expected += Item;
		}
		Src += "}";
		Expected += ";}";
		Core::SyntaxModel Syntax = Project(Lang::Get(Lang::JavaScript), Src);
		Check(
			Core::SyntaxNormalizerAccess::RunIndividualRule(Syntax, Lexical) == 1,
			"lexical declarations did not reach their final form in one plan"
		);
		Check(
			GetOracleLexemes(Syntax) == GetOracleLexemes(Project(Lang::Get(Lang::JavaScript), Expected)),
			"lexical declarations differ from the specified single const group"
		);
		if(Count == 100) {
			const Core::LineBreaker Breaking(128); // 規約の最大行幅
			const FormatResult Result = Formatter(Breaking).Format(Src, Lang::Get(Lang::JavaScript), false);
			Check(
				Result.Reason == FailureReason::None &&
				(Result.Classification == FormatClassification::Changed || Result.Classification == FormatClassification::Unchanged),
				"the hundred-declaration public input was not formatted"
			);
		}
	}
	// ラベルの共有，短い本体の共有，統合相手の無い分岐の読取の規模倍増（整形が関数の末尾へ補う返戻も説明を要する返戻文に数える）
	struct LintScaleCase {
		::Lang::ID Lang;
		const char *Prefix;
		const char *Part;
		const char *Suffix;
		LintRule Rule;
	};
	constexpr LintScaleCase LintInputs[] {
		{ Lang::Cpp, "void F(int X){", "if(X) return;", "}", LintRule::MissingReturnComment },
		{ Lang::Rust, "fn f(x:f32){", "consume(x>=1f32);consume(x<=1_0f64);", "}", LintRule::ComparisonBoundary },
		{ Lang::Cpp, "void F(){const char *S=R\"(", "\n\t\t\t\ttext", "\n)\";}", LintRule::NestingDepth }
	};
	for(const LintScaleCase &Input : LintInputs) for(const size_t Count : { 100U, 200U, 400U }) {
		std::string Src = Input.Prefix;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += Input.Part;
		Src += Input.Suffix;
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Input.Lang), Src, std::string_view());
		Check(
			static_cast<size_t>(
				std::ranges::count_if(
					Warnings,
					[&](const LintWarning &Warning) -> bool {
						return Warning.Rule == Input.Rule;
					}
				)
			) == (Input.Rule == LintRule::MissingReturnComment ? Count + 1 : 0),
			"a scaled syntactic candidate changed its hand expectation"
		);
	}
	// 前処理の条件内の名前だけを除外し，長い条件でも定数マクロの警告を１件だけ出す（整形仕様 9.2）
	for(const Lang::ID Language : { Lang::Cpp }) for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "#define OUTSIDE_CONDITION 1\n";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "#define LONG_CONDITION_NAME_" + std::to_string(Idx) + " 1\n";
		Src += "#if ";
		for(size_t Idx = 0; Idx < Count; ++Idx) {
			if(Idx) Src += " && ";
			Src += "defined(LONG_CONDITION_NAME_" + std::to_string(Idx) + ")";
		}
		Src += "\nvoid F(){Consume(OUTSIDE_CONDITION); }\n#endif\n";
		size_t Constants = 0;
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Language), Src, std::string_view());
		for(const LintWarning &Warning : Warnings) {
			if(Warning.Rule != LintRule::ConstantMacro) continue;
			++Constants;
			Check(!Warning.Row && Warning.Column == 8, "a condition changed the constant warning's position");
			Check(
				Warning.Msg == "Review: Replace this constant macro with a language constant",
				"a preprocessor condition changed the constant warning's text"
			);
		}
		Check(Constants == 1, "a condition name was missed or an ordinary use suppressed a constant warning");
	}
	// 関数のラベルのインデックスを小さい規模から倍増する
	for(const Lang::ID Language : { Lang::Cpp }) for(const size_t Count : { 50U, 100U, 200U }) {
		std::string Src = "void F(int X){";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "if(X)goto L" + std::to_string(Idx) + ";";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "L" + std::to_string(Idx) + ":G();";
		Src += "}";
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Language), Src, std::string_view());
		const size_t Jumps = std::ranges::count_if(
			Warnings,
			[](const LintWarning &Warning) -> bool {
				return Warning.Rule == LintRule::JumpUsage;
			}
		);
		Check(Jumps == Count, "a function label index changed the jump-warning count");
	}
	// 分岐毎に別の代替節を持つ為，統合候補は無い（整形仕様 9.2）
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "function f(x:boolean):void{";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "if(x){g();";
		Src += "h();";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "}else{k();}";
		Src += "}";
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Lang::TypeScript), Src, std::string_view());
		Check(
			std::ranges::none_of(
				Warnings,
				[](const LintWarning &Warning) -> bool {
					return Warning.Rule == LintRule::MergeIf;
				}
			),
			"a branch without a merge partner acquired a merge warning"
		);
	}
	// 関数の末尾へ補う返戻の説明の検査と分け，最上位の文のネストしたラベルだけを倍増する
	for(const size_t Count : { 64U, 128U, 256U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "L" + std::to_string(Idx) + ":";
		Src += "G();";
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Lang::TypeScript), Src, std::string_view());
		Check(
			std::ranges::none_of(
				Warnings,
				[](const LintWarning &Warning) -> bool {
					return Warning.Rule == LintRule::JumpUsage;
				}
			),
			"labels without a jump acquired a jump warning"
		);
	}
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "<?php function F($x){";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "while($x){";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "if($x)break " + std::to_string(Count) + ";";
		Src.append(Count + 1, '}');
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Lang::PHP), Src, std::string_view());
		Check(
			std::ranges::none_of(
				Warnings,
				[](const LintWarning &Warning) -> bool {
					return Warning.Rule == LintRule::JumpUsage;
				}
			),
			"a numeric jump lost the multiple-loop exception"
		);
	}
	// ネストした型は各本体の唯一のメンバーなので，役割の順位の後退は無い
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src;
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "class C" + std::to_string(Idx) + "{";
		Src += "int Value;";
		Src.append(Count, '}');
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Lang::Java), Src, std::string_view());
		Check(
			std::ranges::none_of(
				Warnings,
				[](const LintWarning &Warning) -> bool {
					return Warning.Rule == LintRule::MemberOrder;
				}
			),
			"a single member acquired a role-order warning"
		);
	}
	// 値を返す脱出の式全体を，ラベル名のインデックスへ入れない
	for(const size_t Count : { 32U, 64U, 128U }) {
		std::string Src = "fn f(){'a:loop{";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "break {";
		Src += "break 0;";
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += "};";
		Src += "};}";
		const std::vector<LintWarning> Warnings = AnalyzeDiagnosticCase(Lang::Get(Lang::Rust), Src, std::string_view());
		Check(
			std::ranges::none_of(
				Warnings,
				[](const LintWarning &Warning) -> bool {
					return Warning.Rule == LintRule::JumpUsage;
				}
			),
			"an unlabeled value exit acquired a label warning"
		);
	}
	// 終了
	return;
}

/**
 * 検証の位置データと保護原文の所有の検査関数
 * 固定テストケースの投影・静的解析・項目構造化・同期の総費用 Q に対し O(Q)
 * @throws std::runtime_error 位置・原文所有・ディレクティブの範囲・ドキュメントの構造・同期の結果が要求と異なる場合
 * @throws FormatLimitExceeded 投影又は照合の上限を超えた場合
 * @throws std::bad_alloc 投影又は照合データの確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckDiagnosticProjection() {
	// 解決した名前に依る診断の照合
	// 名前の一致でなく，確認した解決先だけがメンバーの順位を決める
	struct MemberBindingCase {
		::Lang::ID Lang; // テストケースの言語
		const char *Src; // 手書の入力
		size_t Warnings; // メンバーの順位の警告数の手期待
	};
	static constexpr MemberBindingCase MemberBindings[] {
		{ Lang::Kotlin, "object C{fun f(){}\n @JvmStatic fun g(){}\n}", 1 },
		{ Lang::Kotlin, "import kotlin.jvm.JvmStatic as S\nobject C{fun f(){}\n @S fun g(){}\n}", 1 },
		{ Lang::Kotlin, "object C{fun f(){}\n @kotlin.jvm.JvmStatic fun g(){}\n}", 1 },
		{ Lang::Kotlin, "annotation class JvmStatic\nobject C{fun f(){}\n @JvmStatic fun g(){}\n}", 0 },
		{ Lang::Kotlin, "import other.JvmStatic\nobject C{fun f(){}\n @JvmStatic fun g(){}\n}", 0 },
		{ Lang::Kotlin, "object C{fun f(){}\n @JvmField val x=1\n}", 1 },
		{ Lang::Ruby, "class C\ndef f; 1; end\ninclude M\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef self.include(x); x; end\ninclude M\nend\n", 0 },
		{ Lang::Ruby, "class C\ndef f; 1; end\nattr_reader :a\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef self.attr_reader(x); x; end\nattr_reader :a\nend\n", 0 },
		{ Lang::Ruby, "class C\ndef f; 1; end\nself.include M\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef f; 1; end\nself.extend M\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef f; 1; end\nself.prepend M\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef f; 1; end\nself.attr_reader :a\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef f; 1; end\n(self).attr_reader :a\nend\n", 1 },
		{ Lang::Ruby, "class C\ndef self.include(x); x; end\nself.include M\nend\n", 0 },
		{ Lang::Ruby, "class C\ndef self.attr_reader(x); x; end\nself.attr_reader :a\nend\n", 0 },
		{ Lang::Python, "class C:\n def f(self):\n  pass\n @staticmethod\n def g(x):\n  pass\n", 1 },
		{ Lang::Python, "from builtins import staticmethod as s\nclass C:\n def f(self):\n  pass\n @s\n def g(x):\n  pass\n", 1 },
		{ Lang::Python, "import builtins as b\ns=b.staticmethod\nclass C:\n def f(self):\n  pass\n @s\n def g(x):\n  pass\n", 1 },
		{ Lang::Python, "def staticmethod(f):\n return f\nclass C:\n def f(self):\n  pass\n @staticmethod\n def g(x):\n  pass\n", 0 },
		{
			Lang::Python,
			"s=staticmethod\nstaticmethod=custom\nclass C:\n def f(self):\n  pass\n @staticmethod\n def g(x):\n  pass\n",
			0
		},
		{
			Lang::Python,
			"import builtins as b\nb.staticmethod=custom\nclass C:\n def f(self):\n  pass\n @b.staticmethod\n def g(x):\n  pass\n",
			0
		},
		{ Lang::Python, "class C:\n def f(self):\n  pass\n @classmethod\n def g(cls):\n  pass\n", 1 },
		{ Lang::Python, "class C:\n def f(self):\n  pass\n @property\n def g(self):\n  pass\n", 1 },
		{ Lang::Python, "property=custom\nclass C:\n def f(self):\n  pass\n @property\n def g(self):\n  pass\n", 0 }
	};
	for(const MemberBindingCase &Input : MemberBindings) {
		Check(
			static_cast<size_t>(
				std::ranges::count_if(
					AnalyzeDiagnosticCase(Lang::Get(Input.Lang), Input.Src),
					[](const LintWarning &Warning) -> bool {
						return Warning.Rule == LintRule::MemberOrder; // メンバーの順位の警告かの返戻
					}
				)
			) == Input.Warnings,
			"member ordering used an unresolved standard name",
			Input.Src
		);
	}
	// ドキュメントの対象も同じ投影を読み，利用者の操作や未知の受手を宣言へ昇格しない
	struct DeclarationBindingCase {
		const char *Src; // 手書の入力
		size_t Declarations; // ドキュメント化対象数の手期待
	};
	static constexpr DeclarationBindingCase DeclarationBindings[] {
		{ "class C\nattr_reader :a\nattr_writer :b\nattr_accessor :c\nattr :d\nend\n", 4 },
		{ "class C\ndef self.attr_reader(x); x; end\nattr_reader :a\nend\n", 0 },
		{ "class C\nother.attr_reader :a\nend\n", 0 },
		{ "attr_reader :a\n", 0 },
		{ "class C\ndef self.attr_reader(x); x; end\nself.attr_reader :a\nend\n", 0 },
		{ "class C\nself.attr_reader :a\nend\n", 1 },
		{ "class C\nself.attr_reader :a\nself.attr_writer :b\nself.attr_accessor :c\nself.attr :d\nend\n", 4 },
		{ "class C\n(self).attr_reader :a\nend\n", 1 },
		{ "class C\ndef self.attr_reader(x); x; end\n(self).attr_reader :a\nend\n", 0 },
		{ "class C\n(other).attr_reader :a\nend\n", 0 }
	};
	for(const DeclarationBindingCase &Input : DeclarationBindings) {
		const Core::ProjectionResult Projection = ProjectWithCtx(Lang::Get(Lang::Ruby), Input.Src);
		const size_t Declarations = Core::DocCommentReaderAccess::GetDeclarationCallCount(Projection.Syntax);
		Check(Declarations == Input.Declarations, "documentation used an unresolved declaration call", Input.Src);
	}
	const Formatter Shaver { Core::LineBreaker(128) };
	// エンコーディングの値・別名・成立する位置を入力で確定し，対応外の読みを原文の儘見送る
	const std::string MetaAtLimit =
	std::string(1024 - std::string_view("<meta charset=Shift_JIS>").size(), ' ') + "<meta charset=Shift_JIS>";
	const std::string MetaAfterLimit = " " + MetaAtLimit;
	const std::string CharsetAtLimit =
	"@charset \"" + std::string(1024 - std::string_view("@charset \"Shift_JIS\";").size(), ' ') + "Shift_JIS\";";
	const std::string CharsetAfterLimit =
	"@charset \"" + std::string(1025 - std::string_view("@charset \"Shift_JIS\";").size(), ' ') + "Shift_JIS\";";
	// エンコーディングの受理条件と診断・出力の手期待
	struct EncodingCase {
		::Lang Lang;
		std::string_view Text;
		FailureReason::Kind Reason;
		std::optional<Core::OutputPoint> Point = std::nullopt; // 診断位置の手期待，無指定なら位置を照合しない
		std::optional<std::string_view> Expected = std::nullopt; // 出力の手期待，無指定なら出力を照合しない
	};
	const EncodingCase EncodingInputs[] {
		{ Lang::Get(Lang::Ruby), "\n# coding: Shift_JIS\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "\xEF\xBB\xBF# encoding: ISO-8859-1\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "# -*- coding: Shift_JIS; encoding: \"UTF-8\" -*-\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "# -*- coding: UTF-8; encoding: \"Shift_JIS\" -*-\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "# coding: EUC-JP\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "# encoding: UTF_8\nx=1\n", FailureReason::UnsupportedEncodingDeclaration },
		{ Lang::Get(Lang::Ruby), "# encoding: nonexistent-encoding\nx=1\n", FailureReason::UnsupportedEncodingDeclaration },
		{ Lang::Get(Lang::Ruby), "# other: Shift_JIS\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "#!/usr/bin/env ruby\n# coding: cp932\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "x=1\n# encoding: Shift_JIS\n", FailureReason::None },
		{ Lang::Get(Lang::Ruby), "#!/usr/bin/env ruby\r\n# coding: cp932\r\nx=1\r\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "# coding: utf-7\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "# coding: UTF_8\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "# coding: latin-1\nx=1\n", FailureReason::None },
		{
			Lang::Get(Lang::Python),
			"# coding: windows-1252\nalpha=\"\xE9\x80\"\n",
			FailureReason::None,
			std::nullopt,
			"# coding: windows-1252\nalpha = \"\xE9\x80\"\n"
		},
		{
			Lang::Get(Lang::Python),
			"# coding: CP1252\r\nalpha=\"\xC3\xA9\"\r\n",
			FailureReason::None,
			std::nullopt,
			"# coding: CP1252\nalpha = \"\xC3\xA9\"\n"
		},
		{
			Lang::Get(Lang::Python),
			"# coding: 1252\nalpha=\"\xE9\"\n",
			FailureReason::None,
			std::nullopt,
			"# coding: 1252\nalpha = \"\xE9\"\n"
		},
		{
			Lang::Get(Lang::Python),
			"# coding: l1\nalpha=\"\xE9\"\n",
			FailureReason::None,
			std::nullopt,
			"# coding: l1\nalpha = \"\xE9\"\n"
		},
		{
			Lang::Get(Lang::Python),
			"# coding: hz\nalpha=\"a~~b\"\n",
			FailureReason::None,
			std::nullopt,
			"# coding: hz\nalpha = \"a~~b\"\n"
		},
		{ Lang::Get(Lang::Python), "# coding: hz\nalpha=\"~{VR~\n~}\"\n", FailureReason::UnsupportedEncoding },
		{
			Lang::Get(Lang::Python),
			"# coding: iso2022_kr\n# \x1B$)C\x0E" "0!\nalpha=1\n",
			FailureReason::None,
			std::nullopt,
			"# coding: iso2022_kr\n# \x1B$)C\x0E" "0!\nalpha = 1\n"
		},
		{ Lang::Get(Lang::Python), "# coding: iso2022_jp\nalpha=\"\x1B$A0!\x1B(B\"\n", FailureReason::UnsupportedEncoding },
		{
			Lang::Get(Lang::Python),
			"#!/usr/bin/env python3\r\n# -*- encoding: windows_1252 -*-\r\nalpha=\"\xE9\"\r\n",
			FailureReason::None,
			std::nullopt,
			"#! /usr/bin/env python3\n# -*- encoding: windows_1252 -*-\nalpha = \"\xE9\"\n"
		},
		{ Lang::Get(Lang::Python), "# coding: windows-1252\nalpha=\"\x81\"\n", FailureReason::UnsupportedEncoding },
		// 宣言として読まない行の後の UTF-8 として不正なバイトは，不透明なバイトとして受理する（整形仕様 5.1.1）
		{ Lang::Get(Lang::Python), "# coding : windows-1252\nalpha=\"\xE9\"\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "alpha=\"\xE9\"\n# coding: windows-1252\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: windows-1252\nalpha=\"\xE9\"\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: latin-1\nx=1\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: utf8\nx=1\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: cp65001\nx=1\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: UTF_8\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: utf-8-extra\nx=1\n", FailureReason::None },
		{
			Lang::Get(Lang::Python),
			"\xEF\xBB\xBF#!/usr/bin/env python\r\n# coding: latin-1\r\nx=1\r\n",
			FailureReason::UnsupportedEncoding
		},
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF\n# coding: latin-1", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# coding: latin-1", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBFx=1\n# coding: latin-1\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBF# note\n# note\n# coding: latin-1\nx=1\n", FailureReason::None },
		{ Lang::Get(Lang::Python), "\xEF\xBB\xBFx=1\n", FailureReason::None },
		{
			Lang::Get(Lang::HTML),
			"<meta charset=Shift_JIS><script>// note\xE2\x80\xA8globalThis.hit=true;\n</script>\n",
			FailureReason::UnsupportedEncoding
		},
		{ Lang::Get(Lang::HTML), "<meta charset=' ISO-8859-1 '><p>x</p>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "\xEF\xBB\xBF<meta charset=latin1><p>x</p>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "\xEF\xBB\xBF<meta charset=UTF8><p>x</p>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "\xEF\xBB\xBF<meta charset=UTF-16BE><p>x</p>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<META/CHARSET='x-sjis'><p>x</p>\n", FailureReason::UnsupportedEncoding },
		{
			Lang::Get(Lang::HTML),
			"<meta content='text/html; CHARSET=Shift_JIS' HTTP-EQUIV=Content-Type>\n",
			FailureReason::UnsupportedEncoding
		},
		{ Lang::Get(Lang::HTML), "<meta content='text/html; charset=Shift_JIS'><p>x</p>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<meta http-equiv=' content-type ' content='charset=Shift_JIS'>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<!--<meta charset=Shift_JIS>--><meta charset=utf-8>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<div title='<meta charset=Shift_JIS>'></div><meta charset=utf-8>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<!--><meta charset=Shift_JIS>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "<meta charset=utf-8 charset=Shift_JIS>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<meta charset=Shift_JIS charset=utf-8>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "<meta http-equiv=wrong http-equiv=content-type content='charset=Shift_JIS'>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<meta charset=unknown><meta charset=Shift_JIS>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "<meta charset=utf-8><meta charset=Shift_JIS>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<meta content='charset=Shift_JIS' http-equiv=content-type charset=utf-8>\n", FailureReason::None },
		{
			Lang::Get(Lang::HTML),
			"<meta charset=unknown http-equiv=content-type content='charset=Shift_JIS'>\n",
			FailureReason::UnsupportedEncoding
		},
		{ Lang::Get(Lang::HTML), "<meta charset='&#117;tf-8'><meta charset=Shift_JIS>\n", FailureReason::UnsupportedEncoding },
		{
			Lang::Get(Lang::HTML),
			"<meta http-equiv=content-type content='charset wrong; charset = \"x-sjis\"'>\n",
			FailureReason::UnsupportedEncoding
		},
		{ Lang::Get(Lang::HTML), "<meta charset=x-user-defined>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), "<meta charset=euc-kr>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "<?xml encoding='Shift_JIS'?><p>x</p>\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), "<?xml encoding='Shift_JIS'?><meta charset=utf-8>\n", FailureReason::None },
		{ Lang::Get(Lang::HTML), MetaAtLimit, FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::HTML), MetaAfterLimit, FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), "@charset \"Shift_JIS\";a{content:\"x\"}\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), "@charset \"iso-8859-1\";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), "@charset \" UTF8 \";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), "@charset \"utf-16le\";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), "@charset \"x-euc-jp\";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), "@charset \"gb2312\";a{color:red}\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), "@charset \"replacement\";a{color:red}\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), "\xEF\xBB\xBF@charset \"iso-8859-1\";a{color:red}\n", FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), "\xEF\xBB\xBF@charset \"UTF8\";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), "@CHARSET \"Shift_JIS\";a{color:red}\n", FailureReason::None },
		{
			Lang::Get(Lang::CSS),
			" @charset \"Shift_JIS\";a{color:red}\n",
			FailureReason::None,
			std::nullopt,
			" @charset \"Shift_JIS\";\n\na {\n\tcolor: red;\n}\n"
		},
		{ Lang::Get(Lang::CSS), "/*note*/@charset \"Shift_JIS\";a{color:red}\n", FailureReason::None },
		{
			Lang::Get(Lang::CSS),
			"@charset 'Shift_JIS';a{color:red}\n",
			FailureReason::None,
			std::nullopt,
			"@charset 'Shift_JIS';\n\na {\n\tcolor: red;\n}\n"
		},
		{
			Lang::Get(Lang::CSS),
			"@charset  \"Shift_JIS\";a{color:red}\n",
			FailureReason::None,
			std::nullopt,
			"@charset  \"Shift_JIS\";\n\na {\n\tcolor: red;\n}\n"
		},
		{
			Lang::Get(Lang::CSS),
			"@charset \"Shift_JIS\" ;a{color:red}\n",
			FailureReason::None,
			std::nullopt,
			"@charset \"Shift_JIS\" ;\n\na {\n\tcolor: red;\n}\n"
		},
		{ Lang::Get(Lang::CSS), "@charset \"unknown\";a{color:red}\n", FailureReason::None },
		{ Lang::Get(Lang::CSS), CharsetAtLimit, FailureReason::UnsupportedEncoding },
		{ Lang::Get(Lang::CSS), CharsetAfterLimit, FailureReason::None },
		{ Lang::FromName("scss"), "@charset \"Shift_JIS\";a{color:red}\n", FailureReason::None }
	};
	for(const EncodingCase &Input : EncodingInputs) {
		const std::string Text(Input.Text);
		Check(
			InputNormalizer::Normalize(GrammarProfile::Resolve(Input.Lang), Text).Reason == Input.Reason,
			"encoding admission ignored a codec, an alias, or a header position",
			Text.c_str()
		);
		if(Input.Expected) {
			const FormatResult Result = Shaver.Format(Text, Input.Lang, false);
			Check(
				Result.Classification == FormatClassification::Changed && Result.Reason == FailureReason::None &&
				Result.Text == *Input.Expected,
				"encoding normalization changed a value or a declaration position"
			);
		} else if(Input.Reason != FailureReason::None) {
			const FormatResult Result = Shaver.Format(Text, Input.Lang, false);
			if(Input.Point) {
				Check(
					Result.ReasonPoint && Result.ReasonPoint->Row == Input.Point->Row && Result.ReasonPoint->Column == Input.Point->Column,
					"an unsupported encoding declaration lost its original position"
				);
			}
			Check(
				Result.Classification == FormatClassification::Skipped && Result.Reason == Input.Reason && Result.Text == Input.Text,
				"a rejected encoding declaration was formatted or lost its original bytes"
			);
		}
	}
	// デコードと改行の正規化を合成した原文の診断座標の手期待
	for(const std::string_view Label : { "1252", "CP1252", "l1", "latin_1", "windows-1252", "windows_1252" }) {
		const std::string Text = "# coding: " + std::string(Label) + "\r\nalpha=\"\xE9\";count=1\r\n";
		InputNormalizer::NormalizedInput Normalized =
		InputNormalizer::Normalize(GrammarProfile::Resolve(Lang::Get(Lang::Python)), Text);
		Check(
			Normalized.Reason == FailureReason::None && Normalized.IsFormChanged &&
			Normalized.Text == "# coding: " + std::string(Label) + "\nalpha=\"é\";count=1\n",
			"a declared source encoding was not decoded before parsing"
		);
		if(Normalized.Reason != FailureReason::None) continue;
		const std::optional<Core::OutputPoint> Point = Normalized.GetPoint(static_cast<uint32_t>(Normalized.Text.find("count")));
		Check(Point && Point->Row == 1 && Point->Column == 10, "decoding changed the original byte coordinate");
	}
	// 親がデコードした内容へバイト列の読みを重ねない事の検査
	{
		const std::string Text = "# coding: windows-1252\nalpha=\"é\"\n";
		const InputNormalizer::NormalizedInput Normalized =
		InputNormalizer::Normalize(GrammarProfile::Resolve(Lang::Get(Lang::Python)), Text, false);
		Check(
			Normalized.Reason == FailureReason::None && Normalized.Text == Text && !Normalized.IsFormChanged,
			"an already decoded input was decoded as source bytes again"
		);
	}
	// 親のエンコーディングでデコード済の埋込スタイルでは，バイト列の宣言を適用しない
	Check(
		InputNormalizer::Normalize(GrammarProfile::Resolve(Lang::Get(Lang::CSS)), "@charset \"Shift_JIS\";a{color:red}\n", false)
		.Reason == FailureReason::None,
		"a decoded embedded stylesheet selected its own byte encoding"
	);
	// 診断座標の入力と手期待
	struct PosFixture {
		::Lang Lang;
		const char *Src;
		uint32_t Row; // 診断の０始りの行の手期待
		uint32_t Column; // 診断の０始りの行内のバイト位置の手期待
	};
	const PosFixture PosInputs[] {
		{ Lang::FromName("css"), "a {\r  color: red;\r}\r// x\rb { color: blue; }\r", 3, 0 },
		{ Lang::FromName("css"), "a {\r\n  color: red;\r\n}\r\n// x\r\nb { color: blue; }\r\n", 3, 0 },
		{ Lang::Get(Lang::C), "#define A 1 + \\\n\t2\nconst char *s = \"abc;\n", 2, 0 },
		{ Lang::Get(Lang::CSharp), "class C {\u2028string S = \"bad;\u2028}\n", 1, 0 },
		{ Lang::Get(Lang::Python), "def f():\ng()\n", 0, 8 }
	};
	for(const PosFixture &Input : PosInputs) {
		const GrammarProfile &Profile = GrammarProfile::Resolve(Input.Lang);
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Input.Src);
		ParseInput Adapted = ParseAdapter::Adapt(Profile, Normalized);
		const ParsedTree Parsed = SyntaxParser::Parse(*Adapted.Profile, Adapted);
		const std::optional<Core::OutputPoint> Point = Normalized.GetPoint(Parsed.GetIssueOffset());
		Check(Parsed.HasOriginalInputError(), "an erroneous diagnostic fixture was accepted as valid");
		const FormatResult Result = Shaver.Format(Input.Src, Input.Lang, false);
		if(Result.Classification == FormatClassification::Skipped) {
			Check(Result.Text == Input.Src, "a rejected input changed bytes");
			Check(
				Result.ReasonPoint && Result.ReasonPoint->Row == Input.Row && Result.ReasonPoint->Column == Input.Column,
				"a skipped diagnostic used prepared text instead of the input coordinates"
			);
		} else {
			Check(Result.Classification == FormatClassification::Partial, "an erroneous input lost partial formatting");
			Check(!Adapted.ProtectedRanges.empty(), "a partial diagnostic fixture has no protected bytes");
			size_t End = 0;
			for(const auto &[From, To] : Adapted.ProtectedRanges) {
				const std::string Body = ParseAdapter::DecodeLexeme(Parsed, std::string(Parsed.GetCodeText().substr(From, To - From)), From);
				const size_t Start = Result.Text.find(Body, End);
				Check(Start != std::string::npos, "partial formatting changed protected diagnostic bytes");
				End = Start + Body.size();
			}
		}
		if(Input.Lang == Lang::Python) {
			Check(Result.InputIssue == ParseIssue::InputSyntax, "a missing Python body became a parser limitation");
		}
		Check(
			Point && Point->Row == Input.Row && Point->Column == Input.Column,
			"a parse diagnostic used prepared text instead of the input coordinates"
		);
	}
	// 解析用の連結指定と宣言のマクロを，全体を読める正当な構文として検証する
	const std::string Headers[] {
		"#if defined(__cplusplus)\nextern \"C\" {\n#endif\nint CALL_MODE api(int value);\n" "#if defined(__cplusplus)\n}\n#endif\n",
		"#if defined(__cplusplus)\nextern \"C\" { // linkage\n#endif\nint CALL_MODE api(int value);\n"
		"#if defined(__cplusplus)\n}\n#endif\n",
		"#if defined(__cplusplus)\nextern \"C\" {\n#endif\n// declaration\nint CALL_MODE api(int value);\n"
		"#if defined(__cplusplus)\n}\n#endif\n",
		"#if defined(__cplusplus)\nextern \"C\" { // open\n#endif\nint f(int value);\n"
		"#if defined(__cplusplus)\n} /* close */\n#endif\n"
		"#if defined(__cplusplus)\nextern \"C\" {\n#endif\nint CALL_MODE api(int value);\n"
		"#if defined(__cplusplus)\n} // close again\n#endif\n   "
	};
	for(const std::string &Header : Headers) {
		for(const ::Lang Language : { Lang::Get(Lang::C), Lang::Get(Lang::Cpp), Lang::FromName("h") }) {
			for(const size_t Width : { 0U, 20U, 128U }) {
				const FormatResult Result = Formatter{ Core::LineBreaker(Width) }.Format(Header, Language, false);
				Check(
					Result.Classification == FormatClassification::Changed || Result.Classification == FormatClassification::Unchanged,
					"a guarded declaration macro was not fully formatted",
					Header.c_str()
				);
				Check(Result.Text.find("CALL_MODE") != std::string::npos, "formatting lost the calling convention", Header.c_str());
				std::string Broken = Header;
				Broken.insert(Broken.find("int CALL_MODE"), "int alpha = ;\n");
				const FormatResult Partial = Formatter{ Core::LineBreaker(Width) }.Format(Broken, Language, false);
				Check(
					Partial.Classification == FormatClassification::Partial && Partial.Text.find("int alpha = ;") != std::string::npos,
					"a guarded input error was changed or rejected",
					Broken.c_str()
				);
			}
		}
	}
	// 宣言の区切で範囲を限定した欠落と，境界を欠く入力を区別し，正常な宣言も引き続き受理する
	for(const ::Lang Language : { Lang::Get(Lang::C), Lang::Get(Lang::Cpp), Lang::FromName("h") }) {
		const char *const Text = "int alpha= ;\nint beta = ;\nint gamma(void);\n";
		const FormatResult Partial = Shaver.Format(Text, Language, false);
		Check(
			Partial.Classification == FormatClassification::Partial && Partial.Text.find("alpha= ;") != std::string::npos &&
			Partial.Text.find("beta = ;") != std::string::npos,
			"missing initializers lost their local error boundaries",
			Text
		);
		const Core::ProjectionResult Projected = ProjectWithCtx(Language, Text);
		Check(
			Projected.Syntax.GetNode(Projected.Syntax.GetRoot()).Facts.Has(Core::ConstraintKind::ContainsError),
			"missing initializers have no error region"
		);
		const char *const Open = "int alpha = 1";
		const FormatResult Rejected = Shaver.Format(Open, Language, false);
		Check(
			Rejected.Classification == FormatClassification::Skipped && Rejected.Text == Open,
			"a missing declaration boundary was changed"
		);
		const FormatResult Valid = Shaver.Format("int alpha = 1;\nint gamma(void);\n", Language, false);
		Check(
			Valid.Classification == FormatClassification::Changed || Valid.Classification == FormatClassification::Unchanged,
			"a complete initializer was treated as a missing value"
		);
	}
	const FormatResult PresentBody = Shaver.Format("def f():\n\tg()\n", Lang::Get(Lang::Python), false);
	Check(
		PresentBody.Classification == FormatClassification::Changed || PresentBody.Classification == FormatClassification::Unchanged,
		"an indented Python body was rejected with the missing body"
	);
	// 終了
	return;
}

/**
 * 仮引数・捕捉型の不足の固定テストケースの検査関数
 * 固定テストケースの投影・静的解析・照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 手期待の警告の個数又は区分と異なる場合
 * @throws FormatLimitExceeded 投影又は静的解析の上限を超えた場合
 * @throws std::bad_alloc 投影又は警告の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckParamAndDocDiagnostics() {
	// 仮引数・捕捉型の不足の固定テストケースの検査の入力と手期待
	struct Fixture {
		::Lang::ID Lang;
		const char *Src;
		LintRule Rule;
		size_t Warnings; // 指定した規則の警告数の手期待
		const char *Msg; // 警告が含む固定文の手期待
		std::string_view Attribute = std::string_view(); // 先行するドキュメント属性の手期待（指定しなければ空）
	};
	constexpr Fixture Inputs[] {
		{ Lang::C, "int f(int x){return x;}", LintRule::ParameterType, 0, "" },
		{ Lang::Cpp, "auto f()->int; auto (*p)()->int=f; template<class T> auto g(T x)->T{return x;}", LintRule::InferredType, 0, "" },
		{ Lang::Cpp, "auto f()->decltype(auto){return 1;} decltype(auto) g(){return 1;} auto x=1;", LintRule::InferredType, 3, "" },
		{ Lang::CSharp, "class C{System.Func<int,int> f=x=>x; System.Func<int,int> g=(x)=>x;}", LintRule::ParameterType, 2, "" },
		{ Lang::CSharp, "class C{System.Func<int,int> f=(int x)=>x;}", LintRule::ReturnType, 1, "" },
		{ Lang::CSharp, "class C{System.Func<int,int> f=int (int x)=>x;}", LintRule::ReturnType, 0, "" },
		{ Lang::Go, "package p\nvar x=1\nvar y,z=2,3\nfunc f(){a,b:=1,2;_=a;_=b;}", LintRule::DeclarationType, 4, "" }, // `var y, z` は宣言毎に分ける
		{ Lang::Go, "package p\nvar x,y int=1,2\nconst(a int=1;b;c=2;d)\n", LintRule::DeclarationType, 1, "" },
		{ Lang::Rust, "fn f(){let c=|mut x|();}", LintRule::ParameterType, 1, "Review: Add an explicit type to parameter 'x'" },
		{ Lang::Rust, "fn f(){let c=|&(x,y)|();}", LintRule::ParameterType, 1, "Review: Add an explicit type to parameter #1" },
		{ Lang::Rust, "fn f(){let c=|x|x+1; let d=|x:i32|{x};}", LintRule::ReturnType, 3, "" },
		{ Lang::Rust, "fn f()->(){let x:i32=1;let c=|x:i32|->i32{x};}", LintRule::DeclarationType, 0, "" },
		{ Lang::Swift, "let f={x in x+1}", LintRule::ParameterType, 1, "" },
		{ Lang::TypeScript, "function f(...xs){}", LintRule::ParameterType, 1, "Review: Add an explicit type to parameter 'xs'" },
		{ Lang::Python, "def f(x):\n\treturn x\n", LintRule::MissingDocumentation, 0, "" },
		{ Lang::Python, "def f(x):\n\t\"\"\"\"\"\"\n\treturn x\n", LintRule::DocumentationSummary, 0, "" },
		{ Lang::Python, "def f(x):\n\t\"\"\"Summary\"\"\"\n\treturn x\n", LintRule::DocumentationParameter, 0, "" },
		{ Lang::Python, "def f(x):\n\t\"\"\"Summary\"\"\"\n\treturn x\n", LintRule::DocumentationReturn, 0, "" },
		{ Lang::Python, "def f(x):\n\t'Summary'\n\treturn x\n", LintRule::DocumentationNotation, 0, "" },
		{
			Lang::CSharp,
			"class C {\n/** <summary></summary><param name=\"x\"></param><returns></returns> */\nint F(int x) => x; }\n",
			LintRule::DocumentationSummary,
			1,
			""
		},
		{
			Lang::CSharp,
			"class C {\n/** <summary></summary><param name=\"x\"></param><returns></returns> */\nint F(int x) => x; }\n",
			LintRule::DocumentationParameter,
			1,
			""
		},
		{
			Lang::CSharp,
			"class C {\n/** <summary></summary><param name=\"x\"></param><returns></returns> */\nint F(int x) => x; }\n",
			LintRule::DocumentationReturn,
			1,
			""
		},
		{ Lang::Go, "package p\n// F\nfunc F(a,b int,xs ...int)(int,int){return a,b}\n", LintRule::DocumentationParameter, 3, "" },
		{
			Lang::Cpp,
			"void F() { Consume((int) Value); }\n",
			LintRule::CStyleCast,
			1,
			"Violation: Replace the C-style cast with the appropriate C++ cast"
		},
		{ Lang::Cpp, "void F() { Consume((Widget *) Value); }\n", LintRule::CStyleCast, 0, "" },
		{
			Lang::JavaScript,
			"/** Card\n * @param {Object} props Properties\n * @param {string} props.title Title\n * "
			"@return Title\n */\nfunction card({title,body}) { return title; }\n",
			LintRule::DocumentationParameter,
			0,
			""
		},
		{
			Lang::JavaScript,
			"/** Card\n * @param {Object} props\n * @param {string} props.title Title\n * @return Title\n"
			" */\nfunction card({title,body}) { return title; }\n",
			LintRule::DocumentationParameter,
			1,
			"Violation: Documentation is missing a description for parameter #1"
		},
		{
			Lang::JavaScript,
			"/** f\n * @param renamed Description\n */\nfunction f({key: renamed, ...rest}) {}\n",
			LintRule::DocumentationParameter,
			1,
			"Violation: Documentation is missing a description for parameter #1"
		},
		{
			Lang::TypeScript,
			"/** Card\n * @param {Object} root0 Properties\n * @param {string} root0.title Title\n * "
			"@return Title\n */\nfunction card({title,body}: {title:string;body:string}): string { "
			"return title; }\n",
			LintRule::DocumentationParameter,
			0,
			""
		}
	};
	for(const Fixture &Input : Inputs) {
		size_t Count = 0;
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Lang::Get(Input.Lang), Input.Src, Input.Attribute)) {
			if(Warning.Rule != Input.Rule) continue;
			++Count;
			Check(std::string_view(Input.Msg).empty() || Warning.Msg == Input.Msg, "review-six diagnostic text differs", Input.Src);
		}
		if(Count != Input.Warnings) {
			Check(
				false,
				(
					std::string("review-six diagnostic count differs from the hand expectation: lang=") +
					std::to_string(static_cast<size_t>(Input.Lang)) + " rule=" + std::to_string(static_cast<size_t>(Input.Rule)) + " expected=" +
					std::to_string(Input.Warnings) + " actual=" + std::to_string(Count)
				).c_str(),
				Input.Src
			);
		}
	}
	// 無名の仮引数の序数と，ラッパー内の名前の診断位置の手期待
	struct ParamFixture {
		::Lang Lang;
		const char *Src; // 整形済の形で書いた入力
		uint32_t Row; // 仮引数の診断行の手期待
		std::array<uint32_t, 2> Columns; // 仮引数の診断列の手期待
		std::array<const char *, 2> Subjects; // 診断対象の名前の手期待
		size_t Count; // 照合する診断数
	};
	const ParamFixture ParamInputs[] {
		{ Lang::Get(Lang::Rust), "/**\n *\n */\nfn f() {\n\tlet g = |_, (x, y)|();\n\treturn;\n}\n", 4, { 10, 13 }, { "#1", "#2" }, 2 },
		{
			Lang::Get(Lang::Rust),
			"/**\n *\n */\nfn f() {\n\tlet g = |x: i32, _, (a, b)|();\n\treturn;\n}\n",
			4,
			{ 18, 21 },
			{ "#2", "#3" },
			2
		},
		{ Lang::Get(Lang::Rust), "/**\n *\n */\nfn f() {\n\tlet g = |&x|();\n\treturn;\n}\n", 4, { 11, 0 }, { "'x'", "" }, 1 },
		{ Lang::Get(Lang::TypeScript), "const f = (...xs) => xs;\n", 0, { 14, 0 }, { "'xs'", "" }, 1 },
		{ Lang::Get(Lang::TypeScript), "const f = (x: number, [y]) => y;\n", 0, { 22, 0 }, { "#2", "" }, 1 }
	};
	for(const ParamFixture &Input : ParamInputs) {
		size_t Count = 0;
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Input.Lang, Input.Src)) {
			if(Warning.Rule != LintRule::ParameterType) continue;
			Check(Count < Input.Count, "a parameter emitted extra type warnings", Input.Src);
			Check(
				Warning.Row == Input.Row && Warning.Column == Input.Columns[Count] &&
				Warning.Msg == "Review: Add an explicit type to parameter " + std::string(Input.Subjects[Count]),
				"a parameter lost its name, ordinal or position",
				Input.Src
			);
			++Count;
		}
		Check(Count == Input.Count, "a parameter lost its type warning", Input.Src);
	}
	// 後置戻値型は矢印でも定義名でもなく，明示された型の開始位置へ警告を結び付ける
	struct ResultFixture {
		const char *Src;
		uint32_t Column; // 後置戻値型の位置の手期待
	};
	constexpr ResultFixture ResultInputs[] {
		{ "/**\n * Summary\n * @return\n */\nauto f() -> int { return 1; }\n", 12 },
		{ "/**\n * Summary\n * @return\n */\nauto f() -> /* Type */ int { return 1; }\n", 23 }
	};
	for(const ResultFixture &Input : ResultInputs) {
		size_t ReturnDescriptions = 0;
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Lang::Get(Lang::Cpp), Input.Src)) {
			if(Warning.Rule == LintRule::DocumentationReturn) {
				++ReturnDescriptions;
				Check(Warning.Row == 4 && Warning.Column == Input.Column, "a trailing return type lost its explicit type position", Input.Src);
			}
		}
		Check(ReturnDescriptions == 1, "a trailing return type changed the return description count", Input.Src);
	}
	// 終了
	return;
}

/**
 * 静的解析の候補形と警告本文の固定部分の検査関数
 * 固定テストケースの投影・静的解析・警告本文照合の総費用 Q に対し O(Q)
 * @throws std::runtime_error 候補形・警告本文の固定部分又は件数が手期待と異なる場合
 * @throws FormatLimitExceeded 投影又は静的解析の上限を超えた場合
 * @throws std::bad_alloc 投影又は警告の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckReviewFacts() {
	// 同じ規則の候補形・対象外の形と警告本文の固定部分の検査
	struct Fixture {
		::Lang::ID Lang;
		LintRule Rule;
		const char *Src;
		size_t Count; // 指定した規則の警告数の手期待
		const char *Msg; // 警告が含む固定文の手期待
	};
	constexpr Fixture Inputs[] {
		{
			Lang::Python,
			LintRule::UnreachableReturn,
			"def f():\n import sys\n try:\n  sys.exit()\n except (BaseException, sys.exit()):\n  pass\n return\n",
			1,
			"Violation: Remove the unreachable trailing `return`"
		},
		{
			Lang::Python,
			LintRule::UnreachableReturn,
			"def f():\n import sys\n try:\n  sys.exit()\n except BaseException:\n  pass\n return\n",
			0,
			""
		},
		{
			Lang::Java,
			LintRule::ComparisonBoundary,
			"class C{int x;boolean b=x\\u003e\\u003d0;}\n",
			1,
			"Review: Use a strict inequality with an equivalent adjusted boundary"
		},
		{ Lang::Java, LintRule::ComparisonBoundary, "class C{int x,bound;boolean b=x>=bound\\u002b\\u0032;}\n", 0, "" },
		{
			Lang::Java,
			LintRule::UnitAssignment,
			"class C{float x;void f(){x+=1\\u002e0f;}}\n",
			1,
			"Review: Use the increment or decrement form required for this target"
		},
		{ Lang::Java, LintRule::UnitAssignment, "class C{float x;void f(){x+=1\\u002e5f;}}\n", 0, "" },
		{
			Lang::C,
			LintRule::JumpUsage,
			"void f(int x){again:;while(x){while(x){goto again;}}}",
			1,
			"Review: Replace this jump with structured control flow"
		},
		{ Lang::Cpp, LintRule::JumpUsage, "void f(int x){while(x){while(x){goto next;}next:;}}", 0, "" },
		{ Lang::Java, LintRule::JumpUsage, "class Box{void Alpha(){Outer:while(true){break \\u004futer;}}}", 1, "" },
		{ Lang::TypeScript, LintRule::JumpUsage, "function alpha():void{outer:while(true){break \\u006futer;}}", 1, "" },
		{
			Lang::TypeScript,
			LintRule::JumpUsage,
			"function f(x:boolean):void{a:while(x){if(x)break a;}a:while(x){if(x)break a;}}",
			2,
			"Review: Replace this jump with structured control flow"
		},
		{
			Lang::Cpp,
			LintRule::UsingNamespace,
			"using /* x */ namespace std;\n",
			1,
			"Review: Avoid `using namespace`; qualify names explicitly"
		},
		{ Lang::Cpp, LintRule::UsingNamespace, "using /* using namespace */ std::string;\nusing enum E;\n", 0, "" },
		{
			Lang::Cpp,
			LintRule::UnusedPostfix,
			"void F(){Thing V;V++;for(;;V--){}Consume(V++);}\n",
			2,
			"Review: Use prefix increment or decrement when the old value is unused"
		},
		{
			Lang::Go,
			LintRule::UnitAssignment,
			"package p\nfunc F(i int){i+=1;i-=(1);i+=2}\n",
			2,
			"Review: Use the increment or decrement form required for this target"
		},
		{ Lang::Cpp, LintRule::InferredType, "void F(){auto V=[]{};}\n", 0, "" },
		{
			Lang::Cpp,
			LintRule::BooleanNegation,
			"void F(){x=!x;x=x^true;x^=true;}\n",
			2,
			"Review: Use the boolean-negation assignment required for this target"
		},
		{ Lang::Cpp, LintRule::BooleanNegation, "void F(){o.x=!o.x;x=!y;}\n", 0, "" },
		{ Lang::Cpp, LintRule::MergeIf, "void F(){if(a)if(int b=Get();b)if(c)G();}\n", 0, "" },
		{
			Lang::Cpp,
			LintRule::MergeIf,
			"void F(){if(a)G();if(b)G();if(c)G();if(d)H();if(e)H();}\n",
			2,
			"Review: Merge the conditions of these identical branch bodies"
		},
		{
			Lang::Cpp,
			LintRule::MergeIf,
			"void F(){if(a)G();else if(b)G();else if(c)G();}\n",
			1,
			"Review: Merge the conditions of these identical branch bodies"
		},
		{
			Lang::JavaScript,
			LintRule::NullishComparison,
			"function f(x){return x==null||undefined===x||x===null;}\n",
			1,
			"Review: Combine the `null` and `undefined` checks"
		},
		{
			Lang::JavaScript,
			LintRule::NullishComparison,
			"function f(x,y){return x==null||x==undefined||work()||y==null||y==undefined;}\n",
			2,
			"Review: Combine the `null` and `undefined` checks"
		},
		{ Lang::JavaScript, LintRule::NullishComparison, "function f(o){return o.x==null||o.x==undefined;}\n", 0, "" },
		{
			Lang::Cpp,
			LintRule::ConstantMacro,
			"#define A ((-0x2U))\n#define B 2+3\n#define C Name\n#define D 1\n#if D\n#endif\n",
			1,
			"Review: Replace this constant macro with a language constant"
		},
		{ Lang::Cpp, LintRule::ConstantMacro, "#define A 1\n#ifdef A\n#endif\n", 0, "" },
		{ Lang::Python, LintRule::ParameterType, "class S:\n\tdef f(self,*args,**kwargs):pass\n", 3, "" },
		{
			Lang::Rust,
			LintRule::ParameterType,
			"impl S { fn f(self) {} fn g(self: Box<Self>) {} }\n",
			1,
			"Review: Add an explicit type to parameter 'self'"
		},
		{
			Lang::Ruby,
			LintRule::ZeroComparison,
			"consume(x==0)\nconsume(0==x)\nconsume(x==(0))\nconsume(x!=0)\nconsume(x>0)\n",
			3,
			"Review: Use the zero-test form required for this numeric type"
		},
		{
			Lang::Cpp,
			LintRule::ZeroComparison,
			"void F(){Consume(-1>0);Consume(0<-1);Consume(x!=0.0);}\n",
			1,
			"Review: Use the zero-test form required for this numeric type"
		},
		{ Lang::Cpp, LintRule::ZeroComparison, "void F(){int d=0;d+=Delta();Consume(d>0);Consume(0<d);}", 0, "" },
		{ Lang::Cpp, LintRule::ZeroComparison, "void F(){int d=-1;Consume(d>0);Consume(d!=0);}", 1, "" },
		{
			Lang::Cpp,
			LintRule::ComparisonBoundary,
			"void F(){Consume(x>=0);Consume(x<=60);Consume(x>=b+1);}\n",
			3,
			"Review: Use a strict inequality with an equivalent adjusted boundary"
		},
		{
			Lang::Kotlin,
			LintRule::ComparisonBoundary,
			"fun f(x:Int){consume(x>=-1);consume(x<=+1);consume(-1<=x);consume(+1>=x);consume(x>=(-1));consume((+1)<=x);}",
			6,
			""
		},
		{ Lang::Python, LintRule::ZeroComparison, "consume(x==0j)\nconsume(x>0j)\nconsume(x==0.0j)\nconsume(x>0E0j)\n", 4, "" },
		{ Lang::PHP, LintRule::MemberOrder, "<?php class C{function __Construct(){} function f():void{}}", 1, "" },
		{ Lang::PHP, LintRule::MemberOrder, "<?php class C{function f():void{} function __Construct(){}}", 0, "" },
		{ Lang::Rust, LintRule::JumpUsage, "fn f(flag:bool,xs:[i32;1])->(){'outer:{side();break 'outer;}}", 1, "" },
		{ Lang::TypeScript, LintRule::AccessOrder, "class C{public a:number=1;#b:number=2;}", 1, "" },
		{ Lang::TypeScript, LintRule::AccessOrder, "class C{#b:number=2; public a:number=1;}", 0, "" },
		{ Lang::Kotlin, LintRule::BooleanNegation, "fun f(){x=x /* name */ xor true;x=true xor /* value */ x}\n", 2, "" }
	};
	for(const Fixture &Input : Inputs) {
		size_t Count = 0;
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Lang::Get(Input.Lang), Input.Src)) {
			if(Warning.Rule != Input.Rule) continue;
			++Count;
			// 到達不能な返戻は違反，其の他の表の候補は要確認
			Check(
				Warning.Msg.starts_with(Input.Rule == LintRule::UnreachableReturn ? "Violation: " : "Review: "),
				(std::string("a candidate changed its category: ") + Input.Src).c_str()
			);
			if(*Input.Msg) Check(Warning.Msg == Input.Msg, "a review candidate changed its fixed message", Input.Src);
		}
		Check(
			Count == Input.Count,
			(
				std::string("a syntactic candidate differed from the hand expectation: rule=") +
				std::to_string(static_cast<size_t>(Input.Rule)) + " expected=" + std::to_string(Input.Count) + " actual=" +
				std::to_string(Count) + " input=" + Input.Src
			).c_str()
		);
	}
	// 隣接する比較の演算子の位置の手期待（診断用の内部座標は０始まり）
	struct BoundaryCase {
		const char *Lang;
		const char *Src; // 整形済の形で書いた入力
		std::vector<std::pair<uint32_t, uint32_t>> Points; // 比較の演算子に結び付く診断の行と列の手期待
	};
	const BoundaryCase Boundaries[] {
		{ "java", "class C {\n\tint x;\n\tboolean b = x >= 0;\n}\n", { { 2, 15 } } },
		{ "python", "consume(len(a) < 60 <= b)\n", { { 0, 20 } } },
		{ "python", "consume(len(a) <= 60 <= len(b) <= 70)\n", { { 0, 15 }, { 0, 21 }, { 0, 31 } } },
		{ "python", "consume(a <= b - 1 <= n)\n", { { 0, 10 } } },
		{
			"cpp",
			"/**\n *\n */\nvoid F() {\n\tuse(a <= b - 1);\n\tuse(a >= b + 1);\n\tuse(b - 1 >= a);\n\tuse(b + 1 <= a);\n\treturn;\n}\n",
			{ { 4, 7 }, { 5, 7 }, { 6, 11 }, { 7, 11 } }
		},
		{ "python", "use(a <= b + 1)\nuse(a >= b - 1)\n", {} },
		{ "scss", "a {\n\tv: $a <= ($b-1);\n\tw: $a >= ($b + 1);\n\tx: ($b-1) >= $a;\n\ty: ($b + 1) <= $a;\n\tz: $a <= 10;\n}\n", {} },
		{ "cpp", "/**\n *\n */\nvoid F() {\n\tuse(a <= b /* bound */ - 1);\n\treturn;\n}\n", { { 4, 7 } } }
	};
	for(const BoundaryCase &Input : Boundaries) {
		std::vector<std::pair<uint32_t, uint32_t>> Points;
		for(const LintWarning &Warning : AnalyzeDiagnosticCase(Lang::FromName(Input.Lang), Input.Src)) {
			if(Warning.Rule == LintRule::ComparisonBoundary) Points.emplace_back(Warning.Row, Warning.Column);
		}
		std::string Actual;
		for(const auto &[Row, Column] : Points) Actual += " " + std::to_string(Row) + ":" + std::to_string(Column);
		Check(
			Points == Input.Points,
			(std::string("a chained boundary lost an adjacent literal or its operator position: points=") + Actual + " input=" + Input.Src)
			.c_str()
		);
	}
	// 終了
	return;
}

/**
 * 表示前の警告の位置・構文順・置換値の整列の検査関数（整形仕様 9.2）
 * 固定件数の警告と置換値長 B に対し O(B)
 * @throws std::runtime_error 位置・識別子・構文順・整数又は Unicode の値の順が異なる場合
 * @throws std::bad_alloc テストケース又は整列の作業域の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
static void CheckWarningOrder() {
	// 順序を照合する警告のテストケースの構築
	std::vector<LintWarning> Warnings {
		{ 0, 0, "ten", LintRule::DocumentationParameter, 7, { int64_t{ 10 } } },
		{ 0, 0, "unicode", LintRule::DocumentationParameter, 8, { "é" } },
		{ 0, 0, "first notice", LintRule::Other },
		{ 1, 0, "later row", LintRule::NestingDepth },
		{ 0, 0, "two", LintRule::DocumentationParameter, 7, { int64_t{ 2 } } },
		{ 0, 0, "later notice", LintRule::Other },
		{ 0, 0, "ascii", LintRule::DocumentationParameter, 8, { "z" } },
		{ 0, 0, "earlier target", LintRule::DocumentationParameter, 6, { "z" } },
		{ 0, 0, "earlier rule", LintRule::NestingDepth }
	};
	std::stable_sort(Warnings.begin(), Warnings.end());
	constexpr std::string_view Expected[] {
		"earlier rule",
		"earlier target",
		"two",
		"ten",
		"ascii",
		"unicode",
		"first notice",
		"later notice",
		"later row"
	};
	for(size_t Idx = 0; Idx < Warnings.size(); ++Idx) {
		Check(Warnings[Idx].Msg == Expected[Idx], "warning order used rendered messages or the wrong syntax order");
	}
	// 終了
	return;
}

/**
 * 関連付の正規表現の照合をフラグ無の JavaScript の `RegExp` の意味と比べる検査関数
 * テストケース数 C と最大の入力長 L に対し O(CL)
 * @throws std::runtime_error 照合の結果又は未対応の記法の拒否が期待と異なる場合
 * @throws std::bad_alloc 状態又は照合の領域を確保出来ない場合
 * @throws std::invalid_argument 照合する正規表現に未対応又は不正な記法が在る場合
 * @throws std::system_error 正規表現の状態の組立を待てない場合
 */
static void CheckAssociationRegex() {
	// 期待はフラグ無の JavaScript の `RegExp` の `test` の値（`$` は入力の終端だけ，桁の揃わない `\x`，`\u` は其の字自体，文字集合の `\b` は後退，最上位の選択・繰返・括弧は必ず含む字の並びに数えない）
	struct RegexCase {
		std::string_view Pattern; // 正規表現の原文
		std::string_view Text; // 照合する入力
		bool IsMatched; // 一致するか
	};
	static constexpr RegexCase Cases[] = {
		{ "a$", "a", true },
		{ "a$", "a\n", false },
		{ "^\\x41$", "A", true },
		{ "^\\u0041$", "A", true },
		{ "^\\xZ$", "xZ", true },
		{ "^\\u00$", "u00", true },
		{ "^[\\b]$", "\b", true },
		{ "^\\bA", "A", true },
		{ "a\\Bb", "ab", true },
		{ "^a\\B$", "a", false },
		{ "^\\0$", std::string_view("\0", 1), true },
		{ "^[\\x30-\\x39]+$", "42", true },
		{ "ab|cd$", "abx", true },
		{ "ab|cd$", "xcd", true },
		{ "ab$c", "abc", false },
		{ "(?:^|/)x\\.json$", "a/x.json", true },
		{ "(?:^|/)x\\.json$", "a/x.json/b", false },
		{ "(?:^|/)x\\.json$", "ax.json", false },
		{ "ab?c$", "ac", true },
		{ "ab?c$", "abcd", false },
		{ "x(?:a|b)c$", "xbc", true },
		{ "[a]b$", "ab", true }
	};
	for(const RegexCase &Case : Cases) {
		Check(
			AssociationRegex(Case.Pattern).IsMatched(Case.Text) == Case.IsMatched,
			"an association regex differed from JavaScript",
			Case.Pattern.data()
		);
	}
	// 照合するバイト列で表せない字と，未対応の後方参照・制御文字のエスケープと，JavaScript が拒む逆順の範囲は構築で拒む
	for(const std::string_view Pattern : { "\\x80", "\\u00e9", "\\1", "\\cA", "\\01", "[b-a]" }) {
		bool IsRejected = false;
		try {
			const AssociationRegex Rejected(Pattern);
		} catch(const std::invalid_argument &) {
			IsRejected = true;
		}
		Check(IsRejected, "an unsupported association escape was accepted", Pattern.data());
	}
	// 終了
	return;
}

/**
 * 行差分の検査関数
 * テストケース数 C と最大行数 L に対し O(CL²)
 * @throws std::runtime_error 最短編集数又は行の対応が期待と異なる場合
 * @throws std::bad_alloc テストケース・比較表又は差分の領域を確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckLineDiff() {
	// 共通行が無い列と，一致が１行だけの列の手期待（全変更行の削除と追加）
	for(const bool HasCommon : { false, true }) {
		std::string Original, Candidate;
		for(size_t Idx = 0; Idx < 4000; ++Idx) {
			if(HasCommon && Idx == 2000) {
				Original += "common\n";
				Candidate += "common\n";
			} else {
				Original += "old" + std::to_string(Idx) + "\n";
				Candidate += "new" + std::to_string(Idx) + "\n";
			}
		}
		const std::vector<LineChange> Changes = CompareLines(Original, Candidate);
		Check(Changes.size() == (HasCommon ? 7998 : 8000), "sparse LCS retained a changed line");
		for(const LineChange &Change : Changes) {
			Check(Change.Text != "common\n", "sparse LCS lost its only common line");
			Check(
				Change.Text == (Change.IsInsertion ? "new" : "old") + std::to_string(Change.Line) + "\n",
				"sparse LCS changed a source row"
			);
		}
	}
	// 多数の重複一致の列でも，探索を打ち切った差分が双方の行の対応を失わない
	{
		std::vector<std::string_view> Old(8000), New(8000);
		std::string Original, Candidate;
		for(size_t Idx = 0; Idx < Old.size(); ++Idx) {
			Old[Idx] = Idx < 4000 ? "a\n" : "b\n";
			New[Idx] = Idx < 4000 ? "b\n" : "a\n";
			Original += Old[Idx];
			Candidate += New[Idx];
		}
		std::vector<bool> Removed(Old.size()), Added(New.size());
		for(const LineChange &Change : CompareLines(Original, Candidate)) {
			if(Change.IsInsertion) {
				Check(Change.Line < New.size() && !Added[Change.Line] && Change.Text == New[Change.Line], "dense insertion differs");
				Added[Change.Line] = true;
			} else {
				Check(Change.Line < Old.size() && !Removed[Change.Line] && Change.Text == Old[Change.Line], "dense deletion differs");
				Removed[Change.Line] = true;
			}
		}
		std::vector<std::string_view> OldCommon, NewCommon;
		for(size_t Idx = 0; Idx < Old.size(); ++Idx) if(!Removed[Idx]) OldCommon.push_back(Old[Idx]);
		for(size_t Idx = 0; Idx < New.size(); ++Idx) if(!Added[Idx]) NewCommon.push_back(New[Idx]);
		Check(OldCommon == NewCommon, "bounded dense diff changed a retained line");
	}
	// 終了
	return;
}

/**
 * 倍々の規模で区間探索と共有する導入関係の作業量を計測する検査関数
 * 入力長 B，宣言数 N に対し O(B + N log(N + 1)) を検査する
 * @throws std::bad_alloc テスト又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error テストの文字列の要素数上限を超える場合
 * @throws std::runtime_error 名前の解決又は作業量の上限が期待と異なる場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::out_of_range 照会するノードがノード表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::system_error 入出力又は並列実行の準備が失敗する場合
 */
static void CheckNameScopesScale() {
	// 名前の位置と束縛の共有の照合
	const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Lang::Cpp));
	// 照会して居ない名前の位置を作らず，照会した名前だけを同じ表で共有する
	const Core::SyntaxModel PositionSyntax = Project(Lang::Get(Lang::Cpp), "int spare;int selected;");
	const Core::ControlFlow PositionFlow(PositionSyntax);
	const Core::NodeId PositionScope = PositionSyntax.GetRoot();
	Check(
		Core::SyntaxNormalizerAccess::GetCallablePositionDemand(PositionFlow, PositionScope, std::string_view()) ==
		std::pair<size_t, size_t>(2, 0),
		"a scope-only name query eagerly built declaration positions"
	);
	Check(
		Core::SyntaxNormalizerAccess::GetCallablePositionDemand(PositionFlow, PositionScope, "selected") ==
		std::pair<size_t, size_t>(2, 1),
		"a selected name query built positions for unrelated names"
	);
	Check(
		Core::SyntaxNormalizerAccess::GetCallablePositionDemand(PositionFlow, PositionScope, "selected") ==
		std::pair<size_t, size_t>(2, 1),
		"a repeated name query did not share its declaration positions"
	);
	// 規模の倍増順は作業量の増加率を比較する順である
	for(const size_t Cnt : { 64, 128, 256, 512, 1024 }) {
		std::string Closed = "using T=int;void F(){";
		for(size_t Idx = 0; Idx < Cnt; ++Idx) Closed += "{int T;}";
		Closed += "T *p;}";
		ParsedTree Parsed(Profile, Closed);
		const TSNode Root = Parsed.GetRoot();
		// 候補でないノードの拒否は，入力規模に依らず親子表を構築しない
		Check(!Parsed.ReadParenthesizedDecl(Root), "a translation unit became a declaration");
		const std::span<const ParsedChild> Children = Parsed.GetChildrenOf(Root);
		Check(Children.size() == 2, "cached root lost the type alias or function");
		Check(
			ts_node_eq(Children[1].Node, ts_node_child(Root, 1)) && Children[1].Symbol == ts_node_symbol(Children[1].Node),
			"cached child lost its node or symbol"
		);
		const std::span<const ParsedChild> FunctionChildren = Parsed.GetChildrenOf(Children[1].Node);
		Check(
			FunctionChildren.size() == 3 && Profile.GetChildRoleOf(FunctionChildren.back().Field) == Core::ChildRole::Body,
			"cached child lost its body field"
		);
		ParsedTreeAccess::CheckFieldReads(Parsed, Children[1].Node, FunctionChildren.back().Node);
		Check(!Parsed.HasCollectedNames(), "parent and child queries eagerly collected names");
		// 最初の型の照会だけで束縛を収集する
		Check(
			Parsed.IsDeclaredTypeName("T", static_cast<uint32_t>(Parsed.find("T *p") + 1)) && Parsed.HasCollectedNames(),
			"lazy collection lost the outer type"
		);
		const uint32_t Use = static_cast<uint32_t>(Parsed.find("T *p") + 1);
		for(size_t Idx = 0; Idx < Cnt; ++Idx) {
			Check(Parsed.IsDeclaredTypeName("T", Use), "expired local hid T");
			Check(Parsed.GetChildrenOf(Root).data() == Children.data(), "cached children were copied or rebuilt");
		}
		// 導入名を持たない長い式の部分木を，宣言収集で辿り直さない
		std::string LongVal = "using T=int;int F(){int x=0;return x";
		for(size_t Idx = 0; Idx < Cnt; ++Idx) LongVal += "+1";
		LongVal += ";}";
		const ParsedTree WithLongVal(Profile, LongVal);
		WithLongVal.CollectDeclaredNames();
		const uint32_t ReturnUse = static_cast<uint32_t>(WithLongVal.find("return x") + 7);
		Check(
			WithLongVal.IsDeclaredName("x", ReturnUse) && WithLongVal.IsDeclaredTypeName("T", ReturnUse),
			"name pruning lost a declaration visible inside a skipped value"
		);
		std::string Imported = "#define FLAG 1\n";
		for(size_t Idx = 0; Idx < Cnt; ++Idx) {
			const std::string Suffix = std::to_string(Idx);
			Imported += "namespace N" + Suffix + "{";
			if(Idx) Imported += "using namespace N" + std::to_string(Idx - 1) + ";";
			Imported += "using T" + Suffix + "=int;}";
		}
		for(size_t Idx = 0; Idx < Cnt; ++Idx) Imported += "using namespace N" + std::to_string(Idx) + ";";
		Imported += "void F(){}";
		Parsed = ParsedTree(Profile, Imported);
		Parsed.CollectDeclaredNames();
		// 収集中の名前空間の解決でも，導入先全体を繰り返し走査しない
		for(size_t Idx = 0; Idx < Cnt; ++Idx) {
			Check(
				Parsed.IsDeclaredTypeName("T" + std::to_string(Idx), static_cast<uint32_t>(Imported.size() - 2)),
				"imported type was not resolved"
			);
		}
		// 名前毎に全ての導入先を走査する２乗の退行を検出する
		// 導入済の所属から次の導入先を解決する，成長中の経路の退行を検出する
		std::string Growing = "namespace A{";
		for(size_t Idx = 0; Idx < Cnt; ++Idx) {
			const std::string Suffix = std::to_string(Idx);
			Growing += "namespace B" + Suffix + "{using T" + Suffix + "=int;}";
		}
		Growing += "}using namespace A;";
		for(size_t Idx = 0; Idx < Cnt; ++Idx) Growing += "using namespace B" + std::to_string(Idx) + ";";
		Growing += "void F(){}";
		Parsed = ParsedTree(Profile, Growing);
		Parsed.CollectDeclaredNames();
		for(size_t Idx = 0; Idx < Cnt; ++Idx) {
			Check(
				Parsed.IsDeclaredTypeName("T" + std::to_string(Idx), static_cast<uint32_t>(Growing.size() - 2)),
				"an incrementally imported type was lost"
			);
		}
	}
	// 型・値・マクロと間接の名前空間の導入を同じ共有木から照会
	const ParsedTree Shared(
		Profile,
		"#define KEEP(x) #x\nnamespace A{using T=int;int V;}namespace B{using namespace A;}" "using namespace B;void F(){T *p;V;}"
	);
	ParsedTreeAccess::CheckParallelNameReads(Shared, static_cast<uint32_t>(Shared.find("T *p") + 1));
	// 終了
	return;
}

/**
 * リソース不足と内部の不具合の失敗分類の検査関数
 * O(1)
 * @throws std::bad_alloc テスト用の例外の本文を確保出来ない場合
 * @throws std::runtime_error 原因に対応しない理由又は対処を返す場合
 */
static void CheckExceptionFailures() {
	// メモリー・保持領域と，スレッドの起動に要るリソースの不足
	Check(FailureReason::FromException(std::bad_alloc()) == FailureReason::ResourceFailure, "allocation failure lost its cause");
	Check(
		FailureReason::FromException(std::length_error("storage limit")) == FailureReason::ResourceFailure,
		"storage limit lost its cause"
	);
	Check(
		FailureReason::FromException(std::system_error(std::make_error_code(std::errc::not_enough_memory))) ==
		FailureReason::ResourceFailure &&
		FailureReason::FromException(std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again))) ==
		FailureReason::ResourceFailure,
		"execution resource failure lost its cause"
	);
	// 論理エラー・同期の不具合・未分類の例外をリソース不足と案内しない
	Check(
		FailureReason::FromException(std::logic_error("invariant")) == FailureReason::FormatterDefect &&
		FailureReason::FromException(std::runtime_error("unknown")) == FailureReason::FormatterDefect &&
		FailureReason::FromException(std::exception()) == FailureReason::FormatterDefect &&
		FailureReason::FromException(std::system_error(std::make_error_code(std::errc::resource_deadlock_would_occur))) ==
		FailureReason::FormatterDefect &&
		FailureReason::FromException(std::system_error(std::make_error_code(std::errc::permission_denied))) ==
		FailureReason::FormatterDefect,
		"internal failure was reported as resource exhaustion"
	);
	// 終了
	return;
}

/**
 * 工程の開始時に中断を受け付ける事の検査関数
 * 中断の要求は取り消せない為，独立した検査入口だけで実行する
 * 固定した入力の投影の費用 Q に対し O(Q)
 * @throws std::bad_alloc 構文モデルのメモリーを確保出来ない場合
 * @throws std::runtime_error 工程が中断を受け付けない場合
 * @throws FormatLimitExceeded 固定した入力の投影が不変条件に反する場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 入力又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノードがノード表に無い場合
 * @throws std::system_error 入出力又は並列実行の準備が失敗する場合
 */
static void CheckStageInterruption() {
	// 中断の要求前に投影を終えた構文
	Core::SyntaxModel Syntax = Project(Lang::Get(Lang::JSON), "[1]\n");
	ParserAllocator::RequestInterruption();
	bool WasInterrupted = false;
	try {
		Core::SyntaxNormalizer().Normalize(Syntax);
	} catch(const ProcessingInterrupted &) {
		WasInterrupted = true;
	}
	Check(WasInterrupted, "the normalization stage ignored a requested interruption");
	// 終了
	return;
}

/**
 * 仮引数の導入の照会と利用集合の照会の一致の検査関数
 * 既存のゴールデンテストの名前付の葉を全て照合し，単純なシグネチャの利用集合の不要な生成も検出する
 * 全入力の読取・投影・照会の総費用 Q に対し O(Q)
 * @throws std::runtime_error 判定・導入名が契約と異なる場合
 * @throws std::bad_alloc 入力・構文・作業列を確保出来ない場合
 * @throws std::length_error 入力又は作業列の要素数上限を超える場合
 * @throws std::out_of_range 照会するノードが表に無い場合
 * @throws std::filesystem::filesystem_error ゴールデンテストの入力を列挙出来ない場合
 * @throws FormatterDefect 呼出先がフォーマッターの不変条件に反する場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 * @throws std::system_error 入出力・同期又は並列実行の準備が失敗する場合
 */
static void CheckParamBindingIntroductions() {
	// シグネチャの導入名と手期待の照合
	// 期待はシグネチャの構造から手で定め，出力テキストの期待を増やさない
	struct Fixture {
		::Lang::ID Lang; // 検査する言語
		const char *Prefix; // 関数の前の構造
		const char *Head; // 関数の名前より前
		const char *Tail; // 仮引数と本体
		const char *Suffix; // 関数の後の構造
	};
	constexpr Fixture Fixtures[] {
		{ Lang::C, "", "int F", "(int a, int b) { return a+b; }\n", "" },
		{ Lang::Cpp, "", "int F", "(int a, int b) { return a+b; }\n", "" },
		{ Lang::CSharp, "class Box {}\nclass C {\n", "int F", "(Box a, Box b) { return 0; }\n", "}\n" },
		{ Lang::Java, "class C {\n", "int F", "(int a, int b) { return a+b; }\n", "}\n" },
		{ Lang::JavaScript, "", "function F", "(a, b) { return a+b; }\n", "" }
	};
	#if !defined(ShaveFormatRefFacts)
	for(const Fixture &Input : Fixtures) for(const size_t Count : { 16, 32, 64 }) {
		std::string Src(Input.Prefix);
		for(size_t Idx = 0; Idx < Count; ++Idx) Src += std::string(Input.Head) + std::to_string(Idx) + Input.Tail;
		Src += Input.Suffix;
		const Core::SyntaxModel Syntax = Project(Lang::Get(Input.Lang), Src);
		const std::vector<Core::NodeId> Functions = GetNodesWithRole(Syntax, Core::Role::DocumentedDef);
		Check(Functions.size() == Count, "a signature work fixture lost a function");
		const Core::ControlFlow Flow(Syntax);
		for(const Core::NodeId Function : Functions) {
			Check(
				Core::SignatureExtractor::Extract(Syntax, Flow, Function).Params == std::vector<std::string>{ "a", "b" },
				"simple parameter names changed"
			);
		}
		Check(!Core::SyntaxNormalizerAccess::GetBindingRegionCount(Syntax), "signature extraction built a binding use region");
	}
	#else
	static_cast<void>(Fixtures);
	#endif
	// 全ゴールデンテストの受理した構文の葉で，必要な３項目を完全な束縛と照合する
	const std::filesystem::path Root = std::filesystem::path(__FILE__).parent_path().parent_path() / "test_data/golden";
	Check(std::filesystem::is_directory(Root), "golden parameter binding inputs are missing");
	std::vector<std::filesystem::path> Paths;
	for(const std::filesystem::directory_entry &Entry : std::filesystem::recursive_directory_iterator(Root)) {
		if(Entry.is_regular_file() && Entry.path().extension() == ".in") Paths.push_back(Entry.path());
	}
	std::sort(Paths.begin(), Paths.end());
	size_t Inputs = 0, Leaves = 0;
	for(const std::filesystem::path &Path : Paths) {
		const std::string Language = Path.parent_path().filename().string();
		const ::Lang Lang = ::Lang::FromName(Language == "javascriptreact" ? "jsx" : Language == "typescriptreact" ? "tsx" : Language);
		Check(Lang.Id != ::Lang::Unknown, "a golden language has no parameter binding coverage", Language.c_str());
		std::ifstream File(Path, std::ios::binary);
		Check(static_cast<bool>(File), "a golden parameter binding input cannot be read");
		const std::string Src { std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>() };
		Check(!File.bad(), "a golden parameter binding input failed reading");
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang);
		InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Src);
		if(Normalized.Reason != FailureReason::None) continue;
		ParseInput Input = ParseAdapter::Adapt(Profile, Normalized);
		if(Input.Decision != ParseDecision::Continue) continue;
		const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
		if(Parsed.GetParseDecision() != ParseDecision::Continue) continue;
		std::optional<Core::ProjectionResult> Projected;
		try {
			Projected.emplace(Core::SourceProjector::Project(*Input.Profile, Parsed, Input));
		} catch(const FormatLimitExceeded &Error) {
			std::filesystem::path FailurePath = Path;
			FailurePath.replace_extension(".fail");
			std::ifstream FailureFile(FailurePath);
			std::string ExpectedReason;
			std::getline(FailureFile, ExpectedReason);
			Check(
				FailureFile && Error.Kind == FailureReason::FormatterDefect && Error.Reason == ExpectedReason,
				"a golden projection failed without its expected formatter defect",
				Path.string().c_str()
			);
			continue;
		}
		const Core::SyntaxModel &Syntax = Projected->Syntax;
		++Inputs;
		for(const Core::NodeId Function : GetNodesWithRole(Syntax, Core::Role::OrdinaryFunctionDef)) {
			Core::SyntaxNormalizerAccess::CheckSimpleEndReach(Syntax, Function);
		}
		for(Core::NodeId Name = 0; Name < Syntax.GetNodeCount(); ++Name) {
			if(!Syntax.IsNamed(Name) || Syntax.GetNamedChildCount(Name)) continue;
			const Core::BindingIntroduction Introduction = Syntax.GetBindingIntroduction(Name);
			const Core::BindingFact Complete = Syntax.GetBindingFact(Name);
			Check(
				Introduction.IsDecl == Complete.IsDecl && Introduction.Namespace == Complete.Namespace &&
				Introduction.IsUncertain == Complete.IsUncertain,
				"parameter introduction differs from complete binding",
				Path.string().c_str()
			);
			++Leaves;
		}
	}
	std::printf("golden parameter introductions inputs=%zu leaves=%zu\n", Inputs, Leaves);
	// 終了
	return;
}

/**
 * テストグループの実行関数
 * 失敗を報告して返し，呼出側が残りのテストグループを続けれる様にする
 * テストグループの総費用 Q に対し O(Q)
 * @param Group 実行するテストグループ
 * @return テストグループの全ての条件が成り立てば真
 */
static bool IsGroupPassed(const std::function<void()> &Group) {
	// テストグループの実行と失敗の報告
	try {
		Group();
	} catch(const FormatLimitExceeded &E) {
		std::fprintf(stderr, "syntax model: %.*s\n", static_cast<int>(E.Reason.size()), E.Reason.data());
		// 構文表の処理の失敗の返戻
		return false;
	} catch(const std::exception &E) {
		std::fprintf(stderr, "syntax model: %s\n", E.what());
		// 失敗の返戻
		return false;
	}
	// 成功の返戻
	return true;
}

/**
 * 幅指定を名前の導入から分離する投影と束縛の検査関数
 * 固定入力の投影と束縛照会の総費用 Q に対し O(Q)
 * @throws std::runtime_error フィールド又は導入名が手期待と異なる場合
 * @throws std::bad_alloc 構文又は名前の列を確保出来ない場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error テキスト又は作業列の要素数上限を超える場合
 * @throws std::out_of_range ノード又はテキストの位置が表に無い場合
 * @throws std::system_error 呼出先の入出力又は同期が失敗した場合
 * @throws ProcessingInterrupted 処理の中断を要求済の場合
 */
static void CheckBitfieldBindings() {
	// 幅が単独の名前でも，名前付のフィールドだけを導入する
	for(const ::Lang::ID Language : { Lang::C, Lang::Cpp }) {
		const Core::SyntaxModel Syntax =
		Project(Lang::Get(Language), "enum { Count = 2 }; struct Box { unsigned : Count, alpha : Count, : 0; int beta; };");
		const std::vector<Core::NodeId> Fields = GetNodesWithRole(Syntax, Core::Role::FieldDef);
		Check(Fields.size() == 2, "bitfield projection lost a field declaration");
		const std::vector<Core::NodeId> Names = Syntax.GetBindingNames(Fields[0]);
		Check(Names.size() == 1 && Syntax.GetCmpNameView(Names[0]) == "alpha", "a bitfield width introduced a name");
		const std::vector<Core::NodeId> OrdinaryNames = Syntax.GetBindingNames(Fields[1]);
		Check(OrdinaryNames.size() == 1 && Syntax.GetCmpNameView(OrdinaryNames[0]) == "beta", "an ordinary field lost its binding");
		const std::optional<Core::CommaDecl> Parts = Syntax.GetCommaDeclOf(Fields[0]);
		Check(
			Parts && Parts->Lists.size() == 1 && Parts->Lists[0].Items.size() == 3,
			"an unnamed bitfield was excluded from declaration splitting"
		);
		// 属性付の無名宣言子も，属性と幅を混ぜずに同じ宣言子の経路へ渡す
		if(Language == Lang::Cpp) for(
			const char *const Src :
			{
				"struct Box { unsigned : 1, [[maybe_unused]] : 2; };",
				"struct Box { unsigned [[maybe_unused]]: 2; };",
				"struct Box { unsigned : 1, [[maybe_unused]] [[deprecated]] : 2; };",
				"struct Box { unsigned [[maybe_unused]] [[deprecated]]: 2; };"
			}
		) {
			const Core::SyntaxModel Attributed = Project(Lang::Get(Language), Src);
			const std::vector<Core::NodeId> Wrappers = GetNodesWithRole(Attributed, Core::Role::UnfieldedDeclarator);
			Check(
				Wrappers.size() == 1 &&
				Attributed.Is(Attributed.GetFieldChild(Wrappers[0], Core::ChildRole::Declarator), Core::Role::SizedDeclarator),
				"an attributed unnamed bitfield lost its declarator"
			);
			const Core::NodeId Clause = Attributed.GetFieldChild(Wrappers[0], Core::ChildRole::Declarator);
			Check(
				Attributed.GetLexemeOf(Attributed.GetFieldChild(Clause, Core::ChildRole::Length)) == "2" &&
				Attributed.GetBindingNames(Wrappers[0]).empty(),
				"an attributed unnamed bitfield lost its width or introduced a name"
			);
			// 分離後の先頭位置でも，全ての属性が幅を持つ宣言子に属する
			const std::vector<Core::NodeId> Attributes = GetNodesWithRole(Attributed, Core::Role::ContractAttributeGroup);
			Check(!Attributes.empty(), "an unnamed bitfield lost all attributes");
			for(const Core::NodeId Attribute : Attributes) {
				Check(Attributed.GetParentOf(Attribute) == Wrappers[0], "an unnamed bitfield attribute moved to shared specifiers");
			}
		}
	}
	// 終了
	return;
}

/**
 * 宣言のマクロの範囲を限定した読取と，正常な構文の保持の検査関数
 * 入力の総長 B と解析・投影の費用 P に対し O(B + P)
 * @throws std::runtime_error 読取・投影・意味保存の契約が成立しない場合
 * @throws std::bad_alloc 検査の入力又は構文を確保出来ない場合
 * @throws std::length_error 入力又は構文の上限を超える場合
 * @throws std::out_of_range 構文の番号が表に無い場合
 * @throws ProcessingInterrupted 処理の中断を要求された場合
 */
static void CheckDeclarationMacros() {
	// 正常な木と，宣言の文脈を持たないエラーの不変性
	for(const ::Lang::ID Language : { Lang::C, Lang::Cpp }) {
		const GrammarProfile &Profile = GrammarProfile::Resolve(Lang::Get(Language));
		const std::pair<const char *, bool> Cases[] {
			{ "int (alpha *beta)(count +);\n", false },
			{ "int alpha; void beta(int count) { alpha * count; (void)count; beta(count); }\n", true },
			{ "int beta(,) alpha_beta_gamma;\n", false },
			{ "int beta(void) + alpha_beta_gamma;\n", false },
			{ "int beta_long() + alpha_beta_gamma;\n", false },
			{ "typedef int T; void alpha(T count) { T *beta; count * count; (T)count; alpha(count); }\n", true },
			{ "void alpha(void) { beta + ; }\n", false }
		};
		for(const auto &[Text, HasValueProduct] : Cases) {
			// C では宣言の呼出規約と仮引数の破損が分離済なので，式からの回復の負例は C++ だけで確認する
			if(Language == Lang::C && std::string_view(Text).starts_with("int (")) continue;
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Read(Profile, Normalized);
			Check(Input.Src.has_value(), "a declaration macro fixture has no tree");
			const TSNode Root = Input.Src->GetRoot();
			Check(ParseAdapter::CanRepair(Input), "an ordinary fixture was rejected by declaration repair");
			Check(
				ts_node_eq(Root, Input.Src->GetRoot()) != HasValueProduct,
				"declaration repair changed an unrelated tree or blocked value repair",
				Text
			);
			Check(Input.Src->GetLexemeRestorations().empty(), "an ordinary token acquired a macro restoration");
			if(HasValueProduct) {
				const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
				const Core::ProjectionResult Result = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
				Check(GetNodesWithRole(Result.Syntax, Core::Role::BinaryOperation).size() == 1, "value repair lost a product");
			}
		}
		// 文法が修飾語として読む形を分け，残る修復は名前の大小と標準属性名への一致に依存しない
		for(
			const char *const Name :
			{
				"A",
				"ALPHA",
				"Alpha",
				"alpha",
				"alpha_beta",
				"alpha_beta_",
				"alpha_beta_gamma",
				"alpha_beta_gamma_delta_epsilon",
				"deprecated",
				"noreturn"
			}
		) for(
			const char *const Pattern :
			{ "@ Box *beta(void);\n", "@ int beta(void);\n", "int beta(void) @;\n", "struct Box { void *(@ *beta)(int count); };\n" }
		) {
			std::string Text = Pattern;
			Text.replace(Text.find('@'), 1, Name);
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Read(Profile, Normalized);
			// C++ は C の前置修飾語を継承し，関数宣言子の後にも同じ修飾語を許す
			const bool IsGrammarQualifier = std::string_view(Name) == "noreturn" &&
			(Pattern[0] == '@' || Language == Lang::Cpp && std::string_view(Pattern).starts_with("int "));
			if(IsGrammarQualifier) {
				Check(Input.Src && !ts_node_has_error(Input.Src->GetRoot()), "a grammar qualifier acquired a parser error", Text.c_str());
				const TSNode Root = Input.Src->GetRoot();
				Check(ParseAdapter::CanRepair(Input), "a grammar qualifier was rejected");
				Check(ts_node_eq(Root, Input.Src->GetRoot()), "a grammar qualifier unnecessarily reparsed its tree");
				Check(Input.Src->GetLexemeRestorations().empty(), "a grammar qualifier acquired a macro restoration");
				const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
				Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a grammar qualifier was rejected after parsing");
				const Core::ProjectionResult Result = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
				const std::vector<Core::NodeId> Qualifiers = GetNodesWithRole(Result.Syntax, Core::Role::TypeQualifier);
				Check(Qualifiers.size() == 1, "a grammar qualifier lost its qualifier role");
				Check(Result.Syntax.GetText(Qualifiers.front()) == Name, "a grammar qualifier changed its spelling");
				Check(
					!Result.Syntax.GetNode(Qualifiers.front()).Facts.Has(Core::ConstraintKind::MacroBinding),
					"a grammar qualifier acquired unknown macro effects"
				);
				continue;
			}
			Check(
				Input.Src && ts_node_has_error(Input.Src->GetRoot()),
				"a declaration macro fixture no longer exercises recovery",
				Text.c_str()
			);
			// 文法の予約語が許されない位置も，未知の宣言マクロへ読み替えない
			if(std::string_view(Name) == "noreturn") {
				const TSNode Root = Input.Src->GetRoot();
				Check(ParseAdapter::CanRepair(Input), "a misplaced grammar qualifier was rejected before error handling");
				Check(ts_node_eq(Root, Input.Src->GetRoot()), "a misplaced grammar qualifier was rewritten as a macro");
				Check(Input.Src->GetLexemeRestorations().empty(), "a misplaced grammar qualifier acquired a macro restoration");
				continue;
			}
			Check(ParseAdapter::CanRepair(Input), "a declaration macro failed recovery");
			Check(
				!ts_node_has_error(Input.Src->GetRoot()),
				Language == Lang::C ? "a C declaration macro retained a parser error" : "a C++ declaration macro retained a parser error",
				Text.c_str()
			);
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a declaration macro was rejected after recovery");
			const Core::ProjectionResult Result = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			const std::vector<Core::NodeId> Modifiers = GetNodesWithRole(Result.Syntax, Core::Role::Modifier);
			Check(Modifiers.size() == 1, "a declaration macro lost its modifier role");
			const Core::NodeId Modifier = Modifiers.front();
			Check(Result.Syntax.GetLexemeOf(Modifier) == Name, "a declaration macro changed its spelling");
			Check(
				Result.Syntax.GetNode(Modifier).Facts.Has(Core::ConstraintKind::MacroBinding),
				"a declaration macro lost its unknown effects"
			);
			Check(
				GetNodesWithRole(Result.Syntax, Core::Role::ContractAttributeList).empty(),
				"a declaration macro acquired an attribute contract"
			);
		}
		// 後置語を宣言子へ読違える回復を，フィールド・ポインター・参照の経路でも確認する
		for(const char *const Name : { "alpha_beta", "alpha_beta_", "alpha_beta_gamma" }) for(
			const char *const Pattern :
			{
				"Box &&beta(void) @;\n",
				"Box &beta(void) @;\n",
				"Box **beta(void) @;\n",
				"Box *beta(void) @;\n",
				"Box *const beta(void) @;\n",
				"Box *volatile beta(void) @;\n",
				"int beta(void) /* alpha */ @;\n",
				"int beta_long() @;\n",
				"int beta_long(void) @;\n",
				"struct Box { int beta(void) @; };\n"
			}
		) {
			if(Language == Lang::C && std::string_view(Pattern).starts_with("Box ")) continue;
			std::string Text = Pattern;
			Text.replace(Text.find('@'), 1, Name);
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Read(Profile, Normalized);
			Check(
				Input.Src && ts_node_has_error(Input.Src->GetRoot()),
				"a suffix macro fixture no longer exercises recovery",
				Text.c_str()
			);
			Check(ParseAdapter::CanRepair(Input), "a suffix macro failed recovery", Text.c_str());
			Check(!ts_node_has_error(Input.Src->GetRoot()), "a suffix macro retained a parser error", Text.c_str());
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			Check(Parsed.GetParseDecision() == ParseDecision::Continue, "a suffix macro was rejected after recovery", Text.c_str());
			const Core::ProjectionResult Result = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			const std::vector<Core::NodeId> Modifiers = GetNodesWithRole(Result.Syntax, Core::Role::Modifier);
			Check(Modifiers.size() == 1, "a suffix macro lost its modifier role", Text.c_str());
			Check(Result.Syntax.GetLexemeOf(Modifiers.front()) == Name, "a suffix macro changed its spelling", Text.c_str());
			Check(
				Result.Syntax.GetNode(Modifiers.front()).Facts.Has(Core::ConstraintKind::MacroBinding),
				"a suffix macro lost its unknown effects",
				Text.c_str()
			);
			Check(
				GetNodesWithRole(Result.Syntax, Core::Role::ContractAttributeList).empty(),
				"a suffix macro acquired an attribute contract",
				Text.c_str()
			);
		}
		// C のエラーの内側の後置語を先に見付けても，内側の呼出規約を同じ読直で修復する
		if(Language == Lang::C) {
			const char *const Text = "int (alpha *beta(void))(int) gamma;\nint delta(void) epsilon zeta;\n";
			InputNormalizer::NormalizedInput Normalized = InputNormalizer::Normalize(Profile, Text);
			ParseInput Input = ParseAdapter::Read(Profile, Normalized);
			Check(Input.Src && ParseAdapter::CanRepair(Input), "nested declaration macros failed recovery");
			Check(!ts_node_has_error(Input.Src->GetRoot()), "nested declaration macros retained a parser error");
			const ParsedTree Parsed = SyntaxParser::Parse(*Input.Profile, Input);
			const Core::ProjectionResult Result = Core::SourceProjector::Project(*Input.Profile, Parsed, Input);
			const std::vector<Core::NodeId> Modifiers = GetNodesWithRole(Result.Syntax, Core::Role::Modifier);
			const std::string_view Names[] { "alpha", "gamma", "epsilon", "zeta" }; // 原文での出現順
			Check(Modifiers.size() == std::size(Names), "nested declaration macros lost a modifier");
			for(size_t Idx = 0; Idx < Modifiers.size(); ++Idx) {
				Check(Result.Syntax.GetLexemeOf(Modifiers[Idx]) == Names[Idx], "nested declaration macros changed source order");
			}
		}
		// 長さの変わる呼出規約の後でも，型マクロの使用位置は同じ宣言子の範囲へ戻る
		for(const char *const Name : { "A", "alpha_beta_gamma_delta_epsilon" }) for(const char *const Type : { "ALPHA_TYPE", "PTR" }) {
			const std::string Text = "#define " + std::string(Type) + " int *\nint (" + Name + " *beta)(" + Type + " count);\n";
			const Core::ProjectionResult Result = ProjectWithCtx(Lang::Get(Language), Text);
			const std::vector<Core::NodeId> Declarators = GetNodesWithRole(Result.Syntax, Core::Role::FunctionDeclarator);
			Check(Declarators.size() == 1, "a restored calling convention changed the function declarator", Text.c_str());
			Check(
				Result.Syntax.GetNode(Declarators.front()).Facts.Has(Core::ConstraintKind::DeclaratorMacro),
				"a restored calling convention shifted a following macro use outside its declarator"
			);
		}
	}
	// 終了
	return;
}

/**
 * 独自の構文表の投影と書換のテスト関数
 * 各検査の総費用 Q に対し O(Q)
 * @param Argc 実引数の数
 * @param Argv 名前・中断・仮引数の個別の検査の指定又は空
 * @return 検査の成否に応じた終了状態
 */
int main(const int Argc, char **const Argv) {
	// 指定した検査入口の選択
	// 指定した名前の検査の結果の返戻
	if(Argc == 2 && std::string_view(Argv[1]) == "--name-scopes") return IsGroupPassed(CheckNameScopesScale) ? 0 : 1;
	// 指定した中断の検査の結果の返戻
	if(Argc == 2 && std::string_view(Argv[1]) == "--stage-interruption") return IsGroupPassed(CheckStageInterruption) ? 0 : 1;
	// 仮引数の導入の検査の結果の返戻
	if(Argc == 2 && std::string_view(Argv[1]) == "--param-bindings") return IsGroupPassed(CheckParamBindingIntroductions) ? 0 : 1;
	// 失敗したテストグループの後も残りを流し，全ての失敗を１回の実行で出す
	bool HasFailed = false;
	for(
		void (*const Group)() :
		{
			CheckWorkSort,
			ParsedTreeAccess::CheckOpaqueTrial,
			CheckParamBindingIntroductions,
			CheckExceptionFailures,
			CheckNameScopesScale,
			CheckQualifiedNameProjection,
			CheckBitfieldBindings,
			CheckDeclarationMacros,
			CheckResultTypeBindings,
			CheckNestedPartitions,
			CheckImportTypeCalls,
			CheckLiteralProjection,
			CheckIndividualRuleContracts,
			CheckTrailingLambdaCalls,
			CheckNormalizationRegressionScale,
			CheckNormalizationWorkScale,
			CheckVisibleScopes,
			CheckCallableScopes,
			CheckTailBindingTemps,
			CheckParseAdmission,
			CheckProjectionWork,
			CheckSentenceBoundaries,
			CheckCommentBodies,
			CheckDocumentationProjectionWork,
			CheckDocumentationCompositionWork,
			CheckStageVisitScale,
			CheckCanonicalCandidates,
			CheckDeclarationSplits,
			CheckCanonicalContexts,
			CheckRoleAndCaptureWork,
			CheckTrailingComments,
			CheckEmptyImmutableWork,
			CheckObservationFacts,
			CheckTerminationModes,
			CheckDiagnosticProjection,
			CheckParamAndDocDiagnostics,
			CheckReviewFacts,
			CheckWarningOrder,
			CheckLineDiff,
			CheckAssociationRegex,
			CheckStageInterruption // 中断の要求は以後の検査へ残さない為，最後に照合する
		}
	) HasFailed = !IsGroupPassed(Group) || HasFailed;
	// 失敗したテストグループが有る場合の返戻
	if(HasFailed) return 1;
	// 全てのテストグループの成功の返戻
	return 0;
}
