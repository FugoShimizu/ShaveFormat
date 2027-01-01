#pragma once

#include "BindingSources.hpp"
#include "NodeId.hpp"
#include "NodeStorage.hpp"
#include "SyntaxRole.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// レイアウトの前方宣言
class LaidOutCode;

namespace Core {
	class SyntaxModel;

	enum class BoundaryKind : uint8_t {
		Glued,
		NoBreak,
		NoInlineSpace,
		Preserved,
		RequiredSpace,
		Separated,
		Spaced,
		TokenGlued,
		TokenSpaced
	}; // 子の間の意味を持つ境界の種類（整形仕様 4.2）

	enum class PreservedSrc : uint8_t {ErrorBoundary, ErrorContent, HiddenContent, LiteralContent, RenderedLineEdges}; // 原文の間隙をコピーする理由（トークン値・エラー領域の内部の間隙は完全一致，エラー領域の外縁と JSX の行端はインデントを通常の配置へ委ねる）
	enum class TokenSpacingMode : uint8_t {None, Punctuation, Tokens, Whitespace}; // トークン列で保持する境界の意味

	// 子の間の意味を持つ境界（表示桁・コメント本文を持たず，`Preserved` の領域だけ原文の間隙を持つ）
	struct SemanticBoundary {
		uint32_t Before = 0; // 境界の後に続く子の番号
		BoundaryKind Kind = BoundaryKind::Glued; // 境界の種類
		PreservedSrc Src = PreservedSrc::ErrorBoundary; // 保持する間隙の由来
		std::string Gap{}; // コピーする原文の間隙（`Preserved` だけ，空白とパーサーが読み飛ばしたトークン）
		int BracketBalance = 0; // 間隙のコメントを除くトークンの，開きの括弧の数から閉じの括弧の数を引いた数
		bool IsErrorLineEdge = false; // エラー領域に接さず，間隙の改行が領域の行を区切る為だけに保つか
		bool DoesStartErrorLine = false; // 其の改行が，間隙に接しないエラー領域の最初の行を始めるだけか
		bool IsPreformatted = false; // 空白保持要素の本文の間隙か

		// 意味境界の生成
		SemanticBoundary(const uint32_t Before, const BoundaryKind Kind); // テキストを持たない境界のコンストラクター

		SemanticBoundary(
			const uint32_t Before,
			const BoundaryKind Kind,
			std::string Gap,
			const PreservedSrc Src = PreservedSrc::ErrorBoundary
		); // 保持するテキストと由来を持つ境界のコンストラクター

		SemanticBoundary() = default; // 空の境界のコンストラクター
	};

	enum class ConstraintKind : uint8_t {
		ContainsError, // 投影で修復しなかったパーサーのエラーを部分木に含むノード
		AmbiguousDecl, // 式と区別出来ない型名と宣言子を持つ宣言と，別の宣言へ分けると，宣言と読めないか，古典スクリプトとモジュールの一方の読みを変える宣言子
		DeclaratorMacro, // 宣言子の記号へ展開するマクロか，指定子・属性と確定しない名前を含む型（宣言子の間での共有と，前への指定子の移動で適用先が変わる）
		DetachedElse, // 離れた `else` の所属する分岐を波括弧の無い末尾の本体に持つ構文，枝の文の数が構成に依って変わる条件のブロックを本体に持つ制御構文，古典スクリプトとモジュールで読みの分かれる範囲を持つ文を本体に持つ制御構文，其れ等の構文の波括弧の在る本体（波括弧の増減で `else`・本体の結付が変わる）
		DirectiveZone, // プリプロセッサーディレクティブで始まるエラー領域（条件のブロックの境界を保つ為に隣の文との間を改行する）
		EndsCode, // 後の原文を処理系がデータとして読む文（終端のトークンを補うと保持するデータが変わる）
		CallArguments, // 呼出の実引数を囲む括弧（外せない）
		ValueSequence, // 型引数ではなく値をカンマで区切る並びと，型引数を受けない値と確定した名前の後の `<` の比較
		MacroBinding, // 入力の定義・取消と条件枝からマクロ置換が介在し得る
		ReadingSensitiveParen, // 前処理の展開後又は他の文法の読み（古典スクリプトとモジュール）でも意味を保つ為に外せない括弧
		NeedsArgParens, // 区切の無い実引数の先頭で演算子と紛れるトークン
		NoOptionalBreak, // 構文内の任意の改行で読みが変わるノード
		StmtMacro, // 複数の文や開いた `if` へ展開するマクロの呼出の文（単一の文の本体に置くと先頭の文だけが本体に為る）
		ValuedMacro, // 置換本体を持つマクロの定義（静的解析が定数の候補として読む）
		Verbatim, // 子へ降りずテキストを其の儘保つ領域
		UncertainMacroArguments, // 未読のインクルード等に依って実引数の評価が未確定の呼出先と，増減の対象の先頭で関数と確定しない呼出先
		Count // 種類の数（番兵）
	}; // ノードの意味上の制約の種類（整形仕様 4.2，5.2） // （各値が制約の集合のビット位置を表す為，順を保つ）

	static_assert(static_cast<uint8_t>(ConstraintKind::Count) < 17); // 制約の集合は２バイトに収める

	// 子の番号順に並ぶ意味を持つ境界の並び（大半のノードが持たない為，持つノードだけが領域を確保する）
	class SemanticBoundaryList {
	private:

		std::pmr::vector<SemanticBoundary> Entries; // 境界（所有する記録のメモリーから確保し，持たなければ空）

	public:

		// 意味境界の参照と編集
		std::span<const SemanticBoundary> GetView() const; // 境界の並びの取得関数
		std::span<const SemanticBoundary>::iterator begin() const; // 境界の並びの先頭の取得関数
		std::span<const SemanticBoundary>::iterator end() const; // 境界の並びの終端の取得関数
		std::pmr::vector<SemanticBoundary> &Edit(); // 変更する境界の並びの取得関数

		SemanticBoundaryList &operator=(const SemanticBoundaryList &Other) = default; // 代入先のメモリーへ意味境界と間隙を複写する演算子
		SemanticBoundaryList &operator=(SemanticBoundaryList &&Other) = default;

		// 意味境界の所有権の生成
		explicit SemanticBoundaryList(std::vector<SemanticBoundary> &&Boundaries); // コンストラクター（空の並びは領域を確保しない）
		explicit SemanticBoundaryList(std::pmr::memory_resource *const Memory); // 指定メモリーの空の並びの生成関数

		// 意味境界のコピー・ムーブと既定生成
		SemanticBoundaryList(const SemanticBoundaryList &Other) = default; // 意味境界と間隙を独立して所有する生成関数
		SemanticBoundaryList(SemanticBoundaryList &&Other) = default;
		SemanticBoundaryList() = default; // コンストラクター（空）
	};

	// 所有領域（整形仕様 5.6，親の中核へ渡す子のコードだけで，コメントは別の所有経路）
	struct OwnedRegion {
		std::shared_ptr<const LaidOutCode> Code; // 子が確定した断片・アンカー・配置枠・終端契約（最終テキストを持たない）
	};

	// 名前のテキストを初回だけ走査した事実
	struct NameSpelling {
		bool HasNonAscii = false; // 非 ASCII のバイトを含むか
		bool HasEscape = false; // エスケープの開始記号を含むか
	};

	// 投影で確定した参照先の事実
	struct ReferenceFacts {
		std::string Name; // 確認した供給元の名前
		WordSet Meanings{}; // 解決後の標準対象の役割
		bool IsUnknown = false; // 束縛を確認出来ないか
		WordSet UnboundMeanings{}; // 入力側が確認した未束縛時の役割
		NodeId BindingHead = NoNode; // 解決に使った先頭の名前
		NodeId BindingDecl = NoNode; // 投影時の供給元の宣言
		std::string BindingMember{}; // 入力側が分解したメンバーの修飾
		bool IsGlobal = false; // 大域の束縛を使う名前か
	};

	// 該当するノードだけが所有する構文事実
	struct RareSyntaxFacts {
		static constexpr int8_t AtomPrec = 18; // 演算子を持たない式の優先順位（後置より強い）
		SemanticBoundaryList Boundaries; // 子の番号順に並ぶ意味を持つ境界
		CanonicalFormList Forms{}; // 文法の変更不能な定義を共有する生成形式
		std::shared_ptr<const ReferenceFacts> Reference{}; // 解決済の参照先（入力側だけが作る）
		WordSet ResultMeanings{}; // 供給元を確認した戻値型の候補
		AccessMeaning Access{}; // 確定した可視性の指定（未確定の指定はフラグに保持）
		const KindDef *DelimiterDef = nullptr; // 綴りが文法のトークンと異なる区切（補間の可変長の区切と，字を選べるリテラルの区切）に対応する固定トークンの意味
		NodeId BranchRoot = NoNode; // 連続する条件付前処理の最外の枝
		NodeId ImportScope = NoNode; // 関数インポートと宣言が属する名前空間の領域（分離を要しない文法では無）
		uint32_t RegionIdx = 0; // 所有領域とする埋込の整形結果の番号（構文モデルの領域の表の位置に１を足した値で，無ければ０）
		uint32_t EmbedIdx = 0; // 埋込内容を所有する要素のドキュメント順の番号（１を足した値で，所有要素でなければ０）
		uint32_t TrailBlankKey = 0; // 末尾の宣言の構造種別が先頭と異なる保護本文の，末尾の宣言の空行比較の値（同じなら０）
		int8_t ExposedPrec = AtomPrec; // 式の括弧の中で，他の括弧の外にマクロの展開が現す演算子の，最も弱い優先順位（現さなければ後置より強い原子の値，結合が定まらなければ負の値）
		bool DoesEndInLiteral = false; // 閉じないリテラルの内容で終わり，同じ行の後に置いた字を内容に取り込むエラー領域か
		bool DoesStartWithHeaderEnd = false; // 見出を終える語・区切で始まり，前の見出の後に同じ物を要しないエラー領域か
		bool DoesStartWithCodeCloser = false; // コードの終了タグで始まるエラー領域か
		bool HasSplitBlank = false; // 前の境界の空行の要否が前後のマクロの読みで分かれ，原文に空行が在るか
		bool IsUnterminated = false; // 次の文との間に，本文の外の文の区切を持たない保護本文又は値の無い返戻か，コメントの中の改行だけが次の文と分けるエラーを含む文か
		bool HasSettledEnd = false; // 使用位置で確定した置換列が終端で終わる，未展開のマクロの項目か
		bool NeedsPrevEnd = false; // 文の始まりと確定しない記号・語で始まり，原文の区切で前の文と分れる文か
		bool IsHeaderPart = false; // 種別を失った，後の本体の見出の部品か
		bool HasSettledMeaning = false; // 入力の束縛から，値又はテンプレートでない型と確定した名前か
		bool HasDetachedElse = false; // 前処理の条件のブロックを挟んでパーサーが繋げなかった `else` の所属する分岐か
		bool IsDetachedBody = false; // 構成に依って後の文が本体の外に出る，波括弧を足せない本体か
		bool HasInterpolatedOperand = false; // 補間を被演算子に持つ演算か，左の端に其れを持つ中置式か
		bool IsLineTailBoundary = false; // 前のコードと同じ行に続くコメントから始まり，前のトークンとの間に改行を置かない境界か
		bool IsSilentBoundary = false; // 出力の文を持たず，前後の埋込コードのタグを区切るだけの境界か
		bool HasBrokenCode = false; // 開くタグの中の改行を保ち，後と次の境界の前を必須改行とする境界か

		explicit RareSyntaxFacts(std::pmr::memory_resource *const Memory); // 境界の並びを指定メモリーから確保する生成関数

		RareSyntaxFacts() = default; // 既定のメモリーを使う生成関数
	};

	// ノードの構文事実（整形仕様 4.2，文境界・必須の空白・改行の禁止・トークンの密着を表し，原文の位置を持たない）
	struct SyntaxFacts {
		NodeRecord<RareSyntaxFacts> Extra{}; // 稀な構文事実の側表の記録（無ければ全て既定値）
		WordSet Meanings{}; // 投影又は生成で確定した語の意味
		const KindDef *TokenDef = nullptr; // 投影又は生成形式で確定したトークンの役割
		uint32_t BlankKey = 0; // 宣言・ディレクティブ全体の構造種別の同異だけを表す空行比較の値
		uint32_t NameIdx = 0; // 投影時に確定した識別子の比較用の名前の番号（構文モデルの名前の表の位置に１を足した値で，無ければ０）
		uint16_t Constraints = 0; // ノードの意味上の制約の集合（制約の種類毎のビットマスク）
		bool IsCompleteErrorUnit: 1; // 保護領域が断片でなく，境界を確定した構文単位の全体であるか
		bool DoesDiscardBinding: 1; // 名前の位置に在っても束縛を導入しない識別子
		bool CanReassignExistingBinding: 1; // 既存の束縛への代入を含み得る宣言
		bool NeedsAngleParens: 1; // 型引数の境界と演算子の読みを区別する括弧か
		bool IsAngleAmbiguous: 1; // 比較の並びとも読める型引数の並びか
		bool HasFalseName: 1; // 使用位置の偽の名前が組込の定数と同じ値を表すか
		bool HasTrueName: 1; // 使用位置の真の名前が組込の定数と同じ値を表すか
		bool IsKeywordName: 1; // 文脈から演算子でなく識別子と確定した語
		bool DoesObserveText: 1; // 式のテキスト自体が実行時に表示される領域か
		bool DoesObserveValTokens: 1; // 値のトークンの綴り自体が実行時に観測される宣言か
		bool DoesRequireInlineCode: 1; // 囲むリテラルの記法がコード内の改行も許さない補間か
		bool DoesPreserveQuoteForm: 1; // 引用の変更で文法又はエンコーディング宣言の読みを変え得るトークンか
		bool IsErrorBoundaryToken: 1; // 断片のエラー領域に接するか，古典スクリプトとモジュールで読みの分かれる範囲を表し，原文の境界を保つ構文又はトークンか
		bool IsInErrorZone: 1; // エラー又は読めなかったディレクティブの行の残りに在り，子の間の原文の間隙を保つ保護領域の構文か
		bool IsRegisteredMacro: 1; // 標準マクロへ解決したか
		bool CannotResolveTerminalMember: 1; // 終端先の候補から除いたメンバーか
		bool HasBuiltinCastType: 1; // 変換先が組込型だけで構成されるか（静的解析だけが読む）
		bool IsAccessUnknown: 1; // 入力の可視性の指定が未確定か
		bool HasUnitIntVal: 1; // 値を０又は１と確定した整数のリテラルか（基数・桁区切に依らない）
		bool IsInSpacedInfixScope: 1; // 中置の字の規則が及ぶ位置か（呼出毎に投影時に１度求め，親から継承済）
		bool DoesEndWithLineComment: 1; // 行コメントで終わり，後のトークンとの間に改行を要する逐語の葉か，古典スクリプトとモジュールの一方の読みだけで後の改行が文を終える語か
		bool HasUnreadNames: 1; // 構文を確定出来ずテキストの儘保ち，中の名前の宣言・参照・書込を読めず，影響する名前も限れない領域か
		bool DoesStartDirectiveLine: 1; // 読めなかったディレクティブの行で始まり，前のトークンとの間に改行を要する葉か
		bool DoesEndDirectiveLine: 1; // 読めなかったディレクティブの行で終わり，後のトークンとの間に改行を要する葉か
		uint8_t CallEffects = 0; // 束縛と再代入を確認した呼出効果
		TokenSpacingMode TokenSpacing = TokenSpacingMode::None; // 保護するトークン列の空白の意味（親から継承済）
		NumericLiteralKind NumericLiteral = NumericLiteralKind::Other; // 入力で確定した数値の分類（静的解析の有無に依らず記録する）
		ConstantTruth Truth = ConstantTruth::Unknown; // 入力で確定したリテラルの真偽（値を保つ書換で共有）
		std::optional<NameSpelling> Spelling{}; // 葉の名前の投影済のテキストの事実（未確定又は変更後は無）
		std::optional<bool> HasCodeNewline; // コメントを除いた逐語コードに改行を含むか（未確定又は変更後は無）
		std::optional<bool> HasMultilineCode; // コメントを除いた逐語コードが２行以上に亘るか（未確定又は変更後は無）
		bool Has(const ConstraintKind Kind) const; // 制約の有無の判定関数
		const SemanticBoundary *GetBoundaryBefore(const uint32_t Idx) const; // 子の前の意味を持つ境界の取得関数
		const AccessMeaning &GetAccess() const; // 入力で確定した可視性の指定の取得関数
		const RareSyntaxFacts &GetExtra() const; // 稀な事実の取得関数（未所有なら変更不能な既定値）
		void Add(const ConstraintKind Kind); // 制約の追加関数
		RareSyntaxFacts &EditExtra(); // 稀な事実の編集関数（初回だけ記録を確保する）
		void SetAccess(const AccessMeaning &Meaning); // 未確定な可視性だけでは側表を確保しない設定関数
		void SetForms(const CanonicalFormList &Forms); // 空の生成形式だけでは側表を確保しない設定関数

		SyntaxFacts &operator=(const SyntaxFacts &Other) = default; // 事実を独立して所有するコピー代入演算子
		SyntaxFacts &operator=(SyntaxFacts &&Other) = default; // 事実の所有権を移す代入演算子（別のメモリーの稀な事実は代入先のメモリーへ移す）
		SyntaxFacts(const SyntaxFacts &Other) = default; // 事実を独立して所有するコピー生成関数
		SyntaxFacts(SyntaxFacts &&Other) noexcept = default; // 事実の所有権を移す生成関数

		SyntaxFacts() noexcept; // コンストラクター（構文のフラグを既定値にする）
	};

	// ノードの種別（同じ構文上の性質を持つノードで定義を共有する）
	struct SyntaxKind {
		const KindDef *Def = nullptr; // 共通のノード種別
		bool IsNamed() const; // 名前付のノードかの判定関数
	};

	// 現在の親子関係から継承する束縛の所属
	struct BindingLocation {
		NodeId Scope = NoNode; // 最内の有効範囲（無は未取得）
		NodeId Owner = NoNode; // 最外の関数又は独立した項目
		NodeId Module = NoNode; // 関数の探索を区切る最内のモジュール
		NodeId Frame = NoNode; // 自身又は祖先の最内の関数又はモジュール（無は根迄無い）
		NodeId FrameChild = NoNode; // 其の関数又はモジュールの直下で自身を含む子（自身が其れなら無）
	};

	// 独自のノード表の要素（整形仕様 4.2，トークンの葉と逐語領域だけがテキストを持つ）
	struct SyntaxNode {
		mutable uint64_t OrderFirst = 0; // 前順の番号（零は未採番）
		mutable uint64_t OrderLast = 0; // 後順の番号（部分木の区間の終端）
		NodeId Parent = NoNode; // 親（根は無）
		uint32_t Idx = 0; // 親の子の並びの中の位置
		SyntaxKind Kind; // ノードの種別
		NodeText Lexeme; // トークンの葉・逐語領域のデコード済のテキスト（其の他のノードは空）
		SyntaxFacts Facts;
		NodeBuffer<NodeId> Children; // 子の並び（格納先のモデルがメモリーを所有する）
		uint64_t Fields = 0; // 親の中の子の役割の集合（隠れた規則の内外の役割を併せ持つ）

		SyntaxNode(NodeStorage *const Storage, SyntaxNode &&Node); // 子列を指定メモリーへ移す生成関数
		SyntaxNode(NodeStorage *const Storage, const SyntaxNode &Node); // 指定メモリーへ独立した範囲をコピーする生成関数
		explicit SyntaxNode(NodeStorage *const Storage); // 共有メモリーを使う空のノードの生成関数

		SyntaxNode() = default; // 独立した一時ノードの生成関数
	};

	// 部分木の端に在るトークンの葉と其の端の字
	struct LexicalEdge {
		NodeId Leaf = NoNode; // 端のトークンの葉
		unsigned char Char = '\0'; // 葉の端の字
	};

	// アンカーの行先（移る先のノードと，其のノードの前後の何方のアンカーに為るか）
	struct AnchorTarget {
		NodeId Node = NoNode; // 移る先のノード
		bool IsAfter = false; // 移る先のノードの後のアンカーに為るか
		bool IsEmptyBody = false; // 空に畳む本体の中へ移すコメントか
		bool IsAfterOpening = false; // 除く開括弧の後から移すコメントか
		NodeId Head = NoNode; // 移る先のノードで終わる宣言子の最初の部品（宣言子が移る先のノードだけで表せない時だけ持つ）
		NodeId Enclosed = NoNode; // 除く閉括弧の前から移すコメントが後に続いた，括弧の中身
	};

	// アンカーの移譲（整形仕様 4.2，消える又は移るノードの先行・末尾・内部のアンカーの行先）
	struct AnchorTransfer {
		NodeId From = NoNode; // 消える又は移るノード
		AnchorTarget Leading; // 先行のアンカーの行先
		AnchorTarget Trailing; // 末尾のアンカーの行先
		AnchorTarget Inner; // 内部のアンカーの行先
		std::optional<AnchorTarget> InlineTrailing{}; // 文中のコメントの末尾のアンカーの行先（無ければ他の種別と同じ）
		std::optional<AnchorTarget> InlineLeading{}; // 文中のコメントの先行のアンカーの行先（無ければ他の種別と同じ）
	};

	enum class AnchorSide : uint8_t {Before, After, Inside}; // アンカーに対する記録の置方（移譲の行先の選択に使い，コメントの配置に対応する） // アンカーの前 // アンカーの後 // アンカーの内部
	enum class TokenReset : uint8_t {Preserve, AllInsideAnchor}; // アンカーとの間のトークンの数の置換 // 保つ // アンカーの中の全てのトークンの後

	// 合成したアンカーの移譲の行先（整形仕様 8.2，移譲の連鎖を正規化の中で合成し，コメント側は１度だけ引く）
	struct AnchorMove {
		NodeId Node = NoNode; // 最終のアンカー（行先を持たない置方は無）
		AnchorSide Side = AnchorSide::Before; // 最終の置方
		bool IsEmptyBody = false; // 空に畳む本体の中へ移したか
		bool IsAfterOpening = false; // 除いた開括弧の後から移したか
		NodeId Head = NoNode; // 最終のアンカーで終わる宣言子の最初の部品（宣言子がアンカーだけで表せない時だけ持つ）
		TokenReset Reset = TokenReset::Preserve; // アンカーとの間のトークンの数の置換
		NodeId Enclosed = NoNode; // 除いた閉括弧の前から移した時の，括弧の中身の最終のノード
	};

	// ノードの統合・除去・分割の記録（整形仕様 4.2）
	struct RewriteTrace {
		std::vector<AnchorTransfer> Transfers; // アンカーの移譲の並び（適用順，合成前）
		std::unordered_map<uint64_t, AnchorMove> Moves; // 元のアンカー・置方・文中かの組毎の合成した行先
		static uint64_t GetMoveKey(const NodeId Anchor, const AnchorSide Side, const bool IsInline); // 合成した行先のキーの取得関数
		void Compose(); // 移譲の連鎖の合成関数
	};

	enum class RewriteKind : uint8_t {
		Insert, // 生成するノードの追加
		Move, // 識別子とアンカーを保ったノードの移動
		RebuildChildren, // 子列の一括組立
		Remove, // ノードの除去
		RemoveSiblings, // 同じ親の複数の子の一括除去
		Reshape, // 識別子を保った種別・子・テキストの組直
		Retarget, // ノードを除かないアンカーの移譲
		SetLexeme, // トークンのテキストの置換
		Unwrap, // ラッパーの単一の中身を親へ移す除去
		Wrap // 対象の位置・フィールドへラッパーを加える操作
	}; // 書換の操作の種類

	struct GeneratedNode;

	// 生成するノードの子の並び（子の確保・コピー・破棄を１つの翻訳単位だけで実体化し，再帰する型の展開を翻訳単位毎に変えない）
	class GeneratedChildren {
	private:

		std::vector<GeneratedNode> Items; // 組み立てる順の子

	public:

		// 子の参照
		const GeneratedNode *begin() const; // 先頭の子の取得関数
		const GeneratedNode *end() const; // 末尾の子の後の取得関数
		size_t GetSize() const; // 子の数の取得関数
		bool IsEmpty() const; // 子を持たないかの判定関数
		GeneratedNode *begin(); // 変更する先頭の子の取得関数
		GeneratedNode *end(); // 変更する末尾の子の後の取得関数
		// 子の編集
		GeneratedNode &Add(const GeneratedNode &Child); // 子のコピーの追加関数
		GeneratedNode &Add(GeneratedNode &&Child); // 子の追加関数
		void Insert(const size_t Idx, GeneratedNode &&Child); // 子の挿入関数
		void Insert(const size_t Idx, GeneratedChildren &&Children); // 子の並びの挿入関数
		void Reserve(const size_t Count); // 子の領域の確保関数
		// 子の参照と代入
		const GeneratedNode &operator[](const size_t Idx) const; // 子の取得演算子
		GeneratedNode &operator[](const size_t Idx); // 変更する子の取得演算子
		GeneratedChildren &operator=(const GeneratedChildren &Other); // コピー代入演算子
		GeneratedChildren &operator=(GeneratedChildren &&Other) noexcept; // ムーブ代入演算子

		// 子の並びの生成と破棄
		GeneratedChildren(const std::initializer_list<GeneratedNode> Children); // コンストラクター（組み立てる順の子のコピー）
		GeneratedChildren(const GeneratedChildren &Other); // コピーコンストラクター
		GeneratedChildren(GeneratedChildren &&Other) noexcept; // ムーブコンストラクター
		GeneratedChildren(); // コンストラクター（空）
		~GeneratedChildren(); // デストラクター
	};

	// 規則から生成するノード（既存のノードを移す位置は其の識別子を持つ）
	struct GeneratedNode {
		std::string Kind{}; // 名前の無いトークンの種別を引くテキスト（`Lexeme` を省く場合は生成トークンのテキストにも使う）
		bool IsNamed = false; // 名前付のノードか
		GeneratedChildren Children{}; // 組み立てる順の子
		uint64_t Fields = 0; // 親の中の子の役割の集合（`SyntaxModel::GetFieldBit` のビットマスク）
		NodeId Existing = NoNode; // 此の位置へ移す既存のノード（生成するノードは無）
		std::string Lexeme{}; // 子を持たないトークンのテキスト（空ならコピー元のテキスト，生成するトークンの `Kind` の順に従い，何れも無い組直は元のテキストを保つ）
		FormPart Def{}; // 生成形式が与える種別と構文事実（種別無なら名前の無いトークンのテキストで引く）
		SyntaxFacts Facts{}; // 生成後に必要な構文事実（コピーは元の事実を保持する）
		NodeId Src = NoNode; // コピー又は雛形の元のノード（葉のテキスト・事実の継承・子の境界の組直に使う）
	};

	// 兄弟の一括除去・フィールドの変更・境界の移動を持つ操作だけの記録
	struct RewriteExtra {
		std::vector<AnchorTransfer> RemovedSiblings{}; // 同じ親から纏めて除くノードと各アンカーの行先 (`RemoveSiblings`)
		std::optional<uint64_t> DstFields = std::nullopt; // 移す先でのフィールド（`Move`, 無指定なら元のフィールドを保持）
		std::optional<SemanticBoundary> RecordedBoundary = std::nullopt; // 元の子の前から移す境界（間隙のテキストと由来を含む）
	};

	// 書換の１操作
	struct RewriteStep {
		RewriteKind Kind = RewriteKind::SetLexeme; // 操作の種類
		NodeId Target = NoNode; // 対象のノード（`Insert` は加える先の親）
		std::string Text{}; // 置換後のテキスト (`SetLexeme`)
		AnchorTransfer Transfer{}; // 除くノードのアンカーの行先（`Remove`, `Wrap` は包むノードを `From` に置くと外のアンカーを括弧の前後へ移す）
		NodeRecord<RewriteExtra> Extra{}; // 操作が必要とする稀な記録の側表
		uint32_t Idx = 0; // 加える又は移す先の子の位置 (`Insert` / `Move`)
		BoundaryKind Boundary = BoundaryKind::Glued; // 加える又は移すノードの前の境界（`Insert` / `Move`, 隣接を記録した親だけ）
		NodeRecord<GeneratedNode> Inserted{}; // 加えるノード (`Insert` / `Wrap` / `Reshape`)
		NodeId Dst = NoNode; // 移す先の親 (`Move`)
		const GeneratedNode &GetInserted() const; // 生成する部分木の取得関数
		const RewriteExtra &GetExtra() const; // 稀な操作の記録の取得関数
		GeneratedNode &EditInserted(); // 生成する部分木の編集関数
		RewriteExtra &EditExtra(); // 稀な操作の記録の編集関数
	};

	// 利用集合を必要としない名前の導入の事実
	struct BindingIntroduction {
		bool IsDecl = false; // 名前の導入か
		bool IsUncertain = false; // 導入又は可視性を確定出来ないか
		BindingNamespace Namespace = BindingNamespace::Val; // 導入の名前空間
	};

	// 現在の構造で解決した名前の束縛（導入名のノードを同一性とし，捕捉も同じノードを参照する）
	struct BindingFact {
		NodeId Decl = NoNode; // 導入名（暗黙の導入は所有ノード，未解決なら無）
		NodeId Scope = NoNode; // 導入する有効範囲
		bool IsDecl = false; // 名前の導入か
		bool IsWrite = false; // 初期化でない再代入か
		bool IsCapture = false; // 関数の範囲を越える利用か
		bool IsUncertain = false; // 動的な探索・暗黙の仮引数・未確定の受手等に依存するか
		BindingNamespace Namespace = BindingNamespace::Val; // 解決した名前空間（型の導入を値の参照へ混ぜない）
		std::shared_ptr<const CallableIndex> Sources{}; // 呼出の供給元を指す間の所有
		const CallableIntroduction *Source = nullptr; // 現在の呼出の供給元
		bool HasCustomDefinition = false; // 独自定義が標準の契約を隠すか
		bool IsDeclaredConstant = false; // 導入した宣言に定数指定が在るか
		bool HasMemberChanges = false; // 先頭名のメンバーへの明示的な変更を含むか
	};

	// 先頭名と修飾から求めた供給元（値で返戻し，書換後にも参照を残さない）
	struct BindingSourceName {
		BindingFact Fact; // 先頭名の束縛と修飾した呼出の供給元
		std::string Name; // 供給元の完全名と修飾（独自定義に隠された名前又はインポートを供給元としない名前は空）
	};

	// 現在の導入位置が供給する値（値で返戻し，可変の親子構造を保存しない）
	struct BindingValSrc {
		NodeId Val = NoNode; // 宣言子の初期値（無い場合又は仮引数なら無）
		bool IsParam = false; // 呼出又は例外捕捉から値を受け取る仮引数か
		bool IsNonconstant = false; // 供給の規則だけで参照が非定数と確定するか（初期値の評価とは別）
	};

	// 書換の計画（整形仕様 4.2，構文正規化が作り `SyntaxModel::Apply` が適用する）
	struct RewritePlan {
		std::vector<RewriteStep> Steps; // 操作の並び（適用順）
		uint64_t MinOutputSize = 0; // コピーを含む計画の出力の大きさの下限（上限を超える値は上限の直後に揃える）
	};

	// カンマで並べる宣言の並び（宣言子，又は Go の名前・初期化子）
	struct DeclList {
		NodeId Host = NoNode; // 要素を並べるノード
		std::vector<std::vector<NodeId>> Items{}; // 要素毎の子の並び（Swift の宣言子は名前の型式・型のアノテーション・`=`・初期化子）
		ChildRole SeparatorField = ChildRole::None; // 並びの生成形式が定める区切のフィールド
		size_t LastPiece = std::numeric_limits<size_t>::max(); // 所属する最後の部品の位置（空なら無）
	};

	// カンマで並べる宣言の子（宣言と並びのノードの子を原文順に辿った物，要素の間の `,` を除く）
	struct DeclPiece {
		NodeId Node = NoNode; // 子
		int32_t List = -1; // 属する並びの番号（宣言子で共有する子は -1）
		uint32_t Item = 0; // 並びの中の要素の番号
	};

	// 宣言の共有指定の構造の比較値
	struct DeclShape {
		const KindDef *Kind = nullptr; // 固定の種別
		std::string_view Lexeme{}; // 既存のテキストへの参照
		WordSet Meanings{}; // 宣言の共有指定が持つ語の意味
		uint32_t Children = 0; // 前行順の構造を区切る子数
		uint64_t Fields = 0; // 親の中のフィールド

		/**
		 * 共有指定の一致判定関数
		 * 整数とポインターの項を先に比べ，語の意味の集合とテキストは其れ等が一致した時だけ比べる
		 * 語の意味の数 W とテキスト長 L に対し O(W + L)
		 * @param Other 比較する共有指定
		 * @return 全ての項が一致すれば `true`
		 */
		bool operator==(const DeclShape &Other) const {
			// 整数の項・語の意味・テキストの順の一致の返戻
			return Kind == Other.Kind && Children == Other.Children && Fields == Other.Fields && Meanings == Other.Meanings &&
			Lexeme == Other.Lexeme;
		}
	};

	// カンマで並べる宣言の部品（整形仕様 6.7，宣言子毎に型・初期化子を持つ宣言は宣言子の並び，Go は名前の並びと初期化子の並びを持つ）
	struct CommaDecl {
		NodeId Node = NoNode; // 宣言
		std::vector<DeclShape> Key{}; // 共有する宣言指定の構造の比較値
		std::vector<DeclList> Lists{}; // 宣言子又は名前の並びと，初期化子の並び（原文順）
		std::vector<DeclPiece> Pieces{}; // 宣言の子（原文順）
	};

	class SourceProjector;
	// 制御の流れの照会先の前方宣言
	class ControlFlow;

	// コメントの有無に依らない定義のドキュメント化の構文事実
	struct DocumentationFact {
		NodeId Anchor = NoNode; // 定義又は先行する属性・ラッパーのアンカー
		bool IsDocumentable = false; // 定義の直前へドキュメントを置けるか
	};

	// ノード番号で直接引く記録の表（記録の位置を保ち，失効した枠を同じ表の中で再使用する，整形仕様 10.2）
	template<class T> class NodeTable {
	private:

		// 記録の数を観測する検査の口
		friend struct SyntaxNormalizerAccess;

		// 記録と其の位置の表
		std::deque<T> Records{}; // 位置を保つ記録（失効した枠は空の記録へ戻す）
		std::vector<uint32_t> Positions{}; // ノード番号から記録の位置と１の和への対応（０は記録無）
		std::vector<uint32_t> Vacant{}; // 再使用を待つ記録の位置
		size_t Count = 0; // 有効な記録の数

	public:

		/**
		 * 読取専用の記録の取得関数
		 * O(1)
		 * @param Node 記録の所有ノード
		 * @return 記録（無ければ `nullptr`）
		 */
		const T *Find(const NodeId Node) const noexcept {
			// 記録の無いノードの返戻
			if(Node >= Positions.size() || !Positions[Node]) return nullptr;
			// 所有ノードの記録の返戻
			return &Records[Positions[Node] - 1];
		}

		/**
		 * 記録の有無の判定関数
		 * O(1)
		 * @param Node 記録の所有ノード
		 * @return 記録が在れば `true`
		 */
		bool Contains(const NodeId Node) const noexcept {
			return Node < Positions.size() && Positions[Node];
		} // 記録の有無の返戻

		/**
		 * 記録の無い表かの判定関数
		 * O(1)
		 * @return 記録が無ければ `true`
		 */
		bool IsEmpty() const noexcept {
			return !Count;
		} // 記録の無い事の返戻

		/**
		 * 記録の取得関数
		 * O(1)
		 * @param Node 記録の所有ノード
		 * @return 記録（無ければ `nullptr`）
		 */
		T *Find(const NodeId Node) noexcept {
			// 記録の無いノードの返戻
			if(Node >= Positions.size() || !Positions[Node]) return nullptr;
			// 所有ノードの記録の返戻
			return &Records[Positions[Node] - 1];
		}

		/**
		 * 記録の追加関数
		 * 失効した枠が在れば其の位置へ置き，無ければ末尾へ置く
		 * ノード番号の範囲の伸長量 N に対し償却 O(1 + N)
		 * @param Node 記録の無い所有ノード
		 * @param Value 追加する記録
		 * @return 追加した記録
		 * @throws std::bad_alloc 記録又は位置の表のメモリーを確保出来ない場合
		 * @throws std::length_error 記録又は位置の表の要素数上限を超える場合
		 * @throws std::out_of_range 所有ノードが不在の番兵の場合
		 */
		T &Emplace(const NodeId Node, T &&Value) {
			// ノードの不在をキーにしない
			if(Node == NoNode) throw std::out_of_range("a node table key is absent");
			// 位置の表の伸長
			if(Positions.size() <= Node) Positions.resize(static_cast<size_t>(Node) + 1);
			size_t Pos = Records.size();
			if(Vacant.empty()) Records.push_back(std::move(Value));
			else {
				Pos = Vacant.back();
				Records[Pos] = std::move(Value);
				Vacant.pop_back();
			}
			Positions[Node] = static_cast<uint32_t>(Pos + 1);
			++Count;
			// 追加した記録の返戻
			return Records[Pos];
		}

		/**
		 * 記録の解放関数
		 * 記録の内容を解放し，枠を再使用の列へ戻す
		 * 記録の内容の解放量 R に対し O(1 + R)
		 * @param Node 記録の所有ノード（記録が無ければ何もしない）
		 * @throws std::bad_alloc 再使用の列のメモリーを確保出来ない場合
		 * @throws std::length_error 再使用の列の要素数上限を超える場合
		 */
		void Erase(const NodeId Node) {
			// 記録の無いノードの終了
			if(!Contains(Node)) return;
			const uint32_t Pos = Positions[Node] - 1;
			// 再使用の列へ先に積み，確保の失敗では表を変えない
			Vacant.push_back(Pos);
			Records[Pos] = T();
			Positions[Node] = 0;
			--Count;
			// 終了
			return;
		}

		/**
		 * 全ての記録と作業領域の解放関数
		 * 記録の総量 R に対し O(R)
		 */
		void Clear() noexcept {
			// 記録・位置・再使用の列の解放
			std::deque<T>().swap(Records);
			std::vector<uint32_t>().swap(Positions);
			std::vector<uint32_t>().swap(Vacant);
			Count = 0;
			// 終了
			return;
		}
	};

	// 書換と共に失効する構文正規化の事実
	struct NormalizationFacts {
	private:

		// 正規化事実へのアクセスと共有型
		friend class SyntaxModel;
		friend class SyntaxNormalizer;
		friend struct SyntaxNormalizerAccess;

		// 括弧と宣言の保護状態
		std::unordered_map<NodeId, bool> ReturnAttributeProtection; // 返戻の補完の規則内で共有する属性の保護
		std::shared_ptr<ControlFlow> FlowFacts{}; // 所有者と正規化工程だけが更新する制御の流れ

	public:

		using RefFact = std::shared_ptr<const void>; // 基準側の照会結果の所有型

		enum class ParenFactKind : uint8_t {
			Angles, // 型引数と演算子の山括弧の読分
			BlockLead, // 本体に見える式の先頭
			BlockTop, // 本体に見える式を包むノード
			BraceHeaders, // 波括弧の頭部
			ConditionalReceivers, // 短絡の受手
			ConstructionCalls, // 構築の受手に続く呼出
			DeclArgs, // 宣言子にも読める実引数
			DeclCalls, // 宣言にも読める呼出の祖先
			FirstLeaf, // 先頭のトークン
			LastLeaf, // 末尾のトークン
			LeadingAwait, // 先頭の待機式
			LeftConstraint, // 左側との結合の制約
			OperatorTokens, // 名前の無い子の演算子
			OperatorTop, // 演算子を共有する最上位の式
			PostfixAtoms, // 後置の原子式
			PostfixLead, // 後置の式の先頭
			Prec, // 演算子の優先順位
			RightJump, // 右側との結合を隔てるノード
			TypeEdges, // 右端の型
			UnnamedAncestors // 名前の無い祖先
		}; // 独立して失効する括弧の事実の種類

		// 型引数の読分に関わる部分木のトークン
		struct AngleFact {
			bool HasConflict = false; // 型引数の開始と紛れるか
			bool HasClose = false; // 無名の閉じの山括弧候補を含むか
			uint32_t LastCloseChild = 0; // 候補を含む最後の子の位置（`HasClose` が真の時だけ使う）
		};

		// 型の括弧の除去では変わらない右端の要約
		struct TypeEdgeFact {
			NodeId Edge = NoNode; // 括弧を透過した型の右端
			bool HasCallable = false; // 右端への経路に関数型が在るか
		};

		// 括弧の判定で再利用するトークンの端と接続
		struct ParenScanMemo {
			std::unordered_map<NodeId, NodeId> BlockLead{}; // 本体に見える式の先頭
			std::unordered_map<NodeId, NodeId> BlockTop{}; // 本体に見える式を包む最上位のノード
			std::unordered_map<NodeId, NodeId> FirstLeaf{}; // 部分木の先頭のトークン
			std::unordered_map<NodeId, int> OperatorTokens{}; // 名前の無い子の演算子の優先順位（演算子が無ければ０）
			std::unordered_map<NodeId, NodeId> OperatorTop{}; // 演算子を共有する最上位のノード
			std::unordered_map<NodeId, NodeId> LastLeaf{}; // 部分木の末尾のトークン
			std::unordered_map<NodeId, bool> ConditionalReceivers{}; // 後置連鎖に取り込めない短絡の受手
			std::unordered_map<NodeId, bool> ConstructionCalls{}; // 構築の受手へ取り込めない呼出・短絡
			std::unordered_map<NodeId, bool> LeadingAwait{}; // 後置連鎖の先頭の待機演算
			std::unordered_map<NodeId, bool> PostfixAtoms{}; // 後置連鎖の原子式の判定
			std::unordered_map<NodeId, NodeId> PostfixLead{}; // 括弧を透過した後置連鎖の先頭
			std::unordered_map<NodeId, bool> DeclArgs{}; // 宣言子・仮引数にも読める実引数の構造か
			std::unordered_map<NodeId, bool> DeclCalls{}; // 単一実引数の呼出の祖先が式の文へ続くか
			std::unordered_map<NodeId, bool> LeftConstraint{}; // 左側の文脈が括弧を必要とするか
			std::unordered_map<NodeId, bool> TypeArgItems{}; // 括弧の開きは型引数の並びの要素と読まれ得る位置か，カンマは其の後で並びが閉じるか，根は文を集め終えたか，文は型の修飾とも読む語の呼出と比較の影響を受けるか
			std::unordered_map<NodeId, TypeEdgeFact> TypeEdges{}; // 型の右端と関数型の経路
			std::unordered_map<NodeId, bool> RightJump{}; // 右側に結付を変える脱出式が在るか
		};

		// 値の利用の事実
		struct ValFact {
			bool IsUsed = false; // 値が結果として使われるか
		};

		// 対象自身を含むエラーと保護の障壁
		struct NormalizationBarrier {
			bool HasError = false; // 此のノードを含むエラー障壁
			bool HasTextBarrier = false; // マクロ又は観測されるテキストの障壁
			bool DoesRequireInlineCode = false; // 補間の文区切を改行へ置き換えれない範囲
			bool IsQuoted = false; // 此のノードを含む引用本文の保持範囲
			bool IsProtected = false; // 此のノードを含む保護障壁
		};

		// 括弧の判定で再利用する構造の文脈
		struct ParenCtx {
			// 読んだ入力から其れに依存する事実への逆引の辺
			struct ReaderEdge {
				uint64_t Fact = 0; // 入力を読んだ事実
				uint32_t Next = 0; // 同じ入力の次の辺の番号（０は終端，其の他は１始まり）
			};

			static constexpr size_t InputKinds = 3 + static_cast<size_t>(ParenFactKind::UnnamedAncestors) + 1; // 生の入力３種類と事実の種類の数
			std::array<std::vector<uint32_t>, InputKinds> ReaderHeads{}; // 入力の種類毎にノード番号で引く逆引の先頭の辺の番号（０は無）
			std::vector<ReaderEdge> ReaderEdges{}; // 逆引の辺（失効した事実への辺は解放せず，失効の時に１度だけ辿る）
			std::vector<uint64_t> InvalidationWork{}; // 失効の伝播で再使用する作業列
			bool IsTracking = false; // 読んだ入力を登録するか（透過する括弧以外の書換の後だけ登録し，其の前は固定の範囲を失効する）
			std::unordered_map<NodeId, int> Prec{}; // ノード毎の演算子の優先順位
			std::unordered_map<NodeId, AngleFact> Angles{}; // 部分木の山括弧と最後の閉じの位置
			std::unordered_map<NodeId, bool> BraceHeaders{}; // 波括弧の本体を持つ見出か
			std::unordered_map<NodeId, bool> UnnamedAncestors{}; // 名前の無い祖先に包まれて居るか
			ParenScanMemo Scan{}; // トークンの端と接続の共有控
		};

		// 障壁の経路と照会済の状態
		std::vector<NodeId> BarrierPath{}; // 障壁の未取得の祖先を辿る再使用の作業列
		std::vector<RefFact> RefFacts{}; // 基準側の参照の保持
		NodeTable<ValFact> ValFacts{}; // 値の利用位置
		std::vector<bool> ValReads{}; // 値の利用位置の照会が読んだノード（書換の失効は読んだノードから下だけを辿る）
		NodeTable<NormalizationBarrier> NormalizationBarriers{}; // エラー・保護障壁
		std::optional<ParenCtx> Parens{}; // 括弧の共有判定
	};

	enum class WalkStep : uint8_t {Descend, Skip, Stop}; // 前行順の走査の各ノードでの次の動作 // 子へ降りる // 子へ降りない // 走査を止める

	// 独自のノード表と構文事実を持つ構文モデル（整形仕様 4.2，tree-sitter の木の別名ではない）
	class SyntaxModel {
	private:

		// 観測と構文モデルの関係及び共有型
		friend class CoreObservation;
		friend class SourceProjector;
		friend class ReferenceProjection;
		friend class ControlFlow;
		friend class SignatureExtractor;
		friend class SyntaxNormalizer;
		friend struct SyntaxNormalizerAccess;

		struct BindingDecl; // 宣言列の要素の型（定義は名前の導入の型と共に置く）

		// 仮引数の可視範囲のインデックス型と，基準側の照会結果・宣言列の型
		using ParamScopeIdx = std::unordered_multimap<NodeId, NodeId>; // 暗黙仮引数の供給元の型毎の其れを読む有効範囲
		using RefFact = std::shared_ptr<const void>; // 基準側の照会結果の所有型
		using BindingDecls = std::pmr::vector<BindingDecl>; // 同じ綴りの宣言列（束縛の事実のメモリーから確保する）
		using BindingNames = std::pmr::unordered_map<uint32_t, BindingDecls>; // 導入名毎の宣言列

		enum class BindingVisibility : uint8_t {Lexical, ConstructorMember, Init, Receiver}; // 現在の構造から判定する名前の可視範囲と探索段階 // ローカル探索で解決する名前 // コンストラクター頭部では仮引数，本体では暗黙の受手のメンバー // 非メンバーのコンストラクター仮引数（初期化中だけローカル名） // 暗黙の受手のメンバー（ローカル探索後に解決）

		// 呼出先の構造を子から共有する要約
		struct CalleeSummary {
			NodeId Head = NoNode; // 名前付の先頭の葉
			size_t TextSize = 0; // 子のトークンを連結した長さ
			bool HasCall = false; // 呼出の結果を含むか
			bool HasMacroBinding = false; // 呼出先の構造に未展開のマクロ置換を含むか
		};

		// １つの範囲が導入する名前（宣言の順序と開始位置を現在の構造から読む）
		struct BindingDecl {
			NodeId Name = NoNode; // 導入名
			NodeId Site = NoNode; // 宣言又は仮引数
			bool IsOrdered = false; // 宣言の後から見えるか
			bool IsFunctionScoped = false; // 関数の範囲で再宣言が同じ束縛を共有するか
			NodeId VisibleWithin = NoNode; // 本体だけへ導入する反復名の可視範囲
			BindingVisibility Visibility = BindingVisibility::Lexical; // 名前の可視範囲と探索段階
			bool IsConstant = false; // 宣言の定数指定
		};

		// 同じ宣言列から解決した可視性（宣言表の寿命内だけで参照する）
		struct BindingSelection {
			const BindingDecl *Visible = nullptr; // 可視のローカル宣言
			const BindingDecl *Member = nullptr; // 可視の受手のメンバー
			bool IsShared = true; // ローカル宣言を共有出来るか
			bool IsSharedMember = true; // 受手のメンバーを共有出来るか
			bool IsDecl = false; // 照会した名前自身の導入か
		};

		// 同じ綴りの宣言列の順序と自己導入，範囲全体で有効な宣言のインデックス
		struct VisibleDecls {
			std::pmr::vector<size_t> Lexical; // ローカル探索で見える宣言の位置
			std::pmr::vector<size_t> Members; // 受手のメンバーの宣言の位置
			std::pmr::vector<size_t> NonFunctionScoped; // 関数の範囲で共有しない宣言の位置
			std::pmr::vector<size_t> NonShadowItems; // 関数宣言以外の位置

			explicit VisibleDecls(std::pmr::memory_resource *const Memory); // 束縛の事実のメモリーから確保する生成関数
		};

		// 名前の導入と参照のインデックス
		struct DeclIdx {
			std::pmr::unordered_map<NodeId, size_t> Introductions; // 自己導入のノードから宣言列の位置への対応
			std::pmr::vector<size_t> Ordered; // 順序付の宣言の位置
			std::pmr::vector<size_t> SiteFirst; // 同じ宣言に属する先頭の位置
			std::pmr::vector<BindingSyntax> Sites; // 宣言元の構文分類
			std::array<size_t, 8> Contexts{}; // ３つの真偽毎の可視宣言の位置（０は未照会，１は最初の区分，２以降は共有表の位置と２の和）
			std::optional<VisibleDecls> FirstContext; // 最初の区分は個別に確保せず保持する
			NodeId LoopBody = NoNode; // 反復の本体
			bool HasLoop = false; // 反復名を含むか
			bool HasInit = false; // 初期化中だけ見える名前を含むか
			bool HasConstructor = false; // コンストラクターの頭部と本体で所属が変わる名前を含むか

			explicit DeclIdx(std::pmr::memory_resource *const Memory); // 束縛の事実のメモリーから確保する生成関数
		};

		// 名前の導入の無い範囲を飛ばした後の名前の探索の起点と，飛ばした範囲の作用
		struct BindingSearchStart {
			NodeId Scope = NoNode; // 探索を始める範囲
			NodeId UnknownReceiver = NoNode; // 飛ばした範囲で最も内側の型に依存する受手を持つ範囲
			bool IsUncertain = false; // 飛ばした範囲が名前の解決を未確定にするか
		};

		// 関数領域から最上位の照会へ共有する利用集合
		struct BindingUses {
			std::pmr::unordered_set<NodeId> Writes; // 捕捉先への再代入
			std::pmr::unordered_set<NodeId> Refs; // 捕捉先の利用
			bool IsUncertain = false; // 未確定な作用を含むか

			explicit BindingUses(std::pmr::memory_resource *const Memory); // 束縛の事実のメモリーから確保する生成関数
		};

		// 有効範囲の名前のインデックス（名前の導入と可視性の変更迄保持する）
		struct BindingScope {
			mutable std::pmr::unordered_map<uint64_t, DeclIdx> DeclIndexes{}; // 名前空間と登録名毎の順序と有限な可視区分（宣言列と共に失効）
			mutable std::pmr::vector<VisibleDecls> VisibleContexts{}; // ２区分目以降の可視宣言だけを宣言列と共に保持する表
			mutable NodeId SourceScope = NoNode; // 自身が呼出の供給元を持たない時の，供給元を持つ最内の外側の範囲（無は根迄無い）
			mutable uint64_t SourceSerial = 0; // 飛び先を記録した時の範囲の連鎖の番号
			mutable std::optional<std::unordered_set<std::string>> WildcardSources{}; // 範囲全体の名前を取り込むインポートの供給元の名前（必要時に１度収集）
			BindingNames Names{}; // 値の導入名毎の宣言
			BindingNames TypeNames{}; // 型・モジュールの導入名毎の宣言
			std::shared_ptr<const CallableIndex> Sources{}; // 同じ宣言収集で確定する呼出の供給元
			NodeId SourceOwner = NoNode; // 別名の解決を共有する束縛の領域
			NodeId ParamOwner = NoNode; // 暗黙仮引数の供給元の型（現在の構造から取得）
			bool HasImplicitParam = false; // 暗黙の仮引数を確定出来ないか
			bool HasUnknownReceiver = false; // 型に依存する受手が名前を供給し得るか
			bool HasSeparateParams = false; // 仮引数の既定値と本体の `var` が異なる環境か
			bool HasUncertainNames = false; // 導入名のパターンを完全には解決出来ないか

			explicit BindingScope(std::pmr::memory_resource *const Memory); // 束縛の事実のメモリーから確保する生成関数

			BindingScope() = default; // 解放した枠へ戻す空の記録の生成関数
		};

		// 最外の関数と，其の外側の範囲毎の参照・捕捉・書込の事実
		struct BindingRegion {
			mutable std::optional<BindingUses> Captures{}; // 此の領域を捕捉する全関数の作用（必要時に１度収集）
			std::pmr::vector<NodeId> FactNames{}; // 解決した名前（解決結果と同じ位置）
			std::pmr::vector<BindingFact> Facts{}; // 名前毎の解決結果
			std::pmr::unordered_set<NodeId> Writes{}; // 再代入される導入名
			std::pmr::unordered_set<NodeId> Refs{}; // 導入名を除いて利用される束縛
			std::pmr::vector<NodeId> Dependencies{}; // 名前の探索が辿る外側の範囲の連鎖と所有者（変更範囲から逆引する）
			std::pmr::vector<NodeId> Functions{}; // 根から辿った最外の関数（根だけが持つ）
			bool IsUncertain = false; // 解決出来ない書込先を含むか

			explicit BindingRegion(std::pmr::memory_resource *const Memory); // 束縛の事実のメモリーから確保する生成関数

			BindingRegion() = default; // 解放した枠へ戻す空の記録の生成関数
		};

		// 構文モデルが呼出毎に纏めて確保し，纏めて解放するプール（子列と束縛の事実が同じチャンクの規則を共有する）
		struct ModelPool : std::pmr::unsynchronized_pool_resource {
			ModelPool(); // システムのメモリーを上流にするプールの生成関数
		};

		// 束縛の事実のコンテナーを呼出毎に纏めて確保し，纏めて解放するメモリー（整形仕様 10.2，コンテナーが指すリソースの位置をモデルの移動で変えない）
		struct FactArena {
		private:

			mutable std::unique_ptr<ModelPool> Resource; // 最初の確保で作るプール（解放した領域を同じ呼出の中で再使用する）

		public:

			std::pmr::memory_resource *Get() const; // 束縛の事実のコンテナーが確保するリソースの取得関数
			void Release() noexcept; // 全ての領域の一括解放関数（此のリソースを使うコンテナーを全て破棄した後に呼ぶ）
			FactArena &operator=(const FactArena &Other) noexcept; // 自身のリソースを保つコピー代入演算子
			FactArena &operator=(FactArena &&Other) noexcept; // 代入先の旧いコンテナーの解放先を移動元へ渡す交換の代入演算子

			FactArena(const FactArena &Other) noexcept; // 別のリソースを持つコピー生成関数

			FactArena(FactArena &&Other) noexcept = default; // リソースの所有を移す生成関数
			FactArena() = default; // リソースを未作成の生成関数
		};

		// 構造を変えない１回の収集だけが所有する独立した束縛の読取（基準側だけが使い，同じ実行ファイルの製品側と配置を揃える為に宣言は共通）
		struct BindingRead {
			const SyntaxModel &Syntax; // 収集中に移動・編集しない構文
			BindingRead *Previous; // ネストした収集の外側の読取
			std::unordered_map<NodeId, BindingScope> Scopes{}; // 此の収集で直接求めた宣言と供給元
			std::unordered_map<NodeId, BindingRegion> Regions{}; // 此の収集で直接求めた参照と書込

			BindingRead &operator=(const BindingRead &) = delete; // 所有する読取の代入の禁止

			BindingRead(const SyntaxModel &Syntax); // 編集を跨がない読取の開始関数

			BindingRead(const BindingRead &) = delete; // 所有する読取の複製の禁止

			~BindingRead(); // 外側の読取へ戻し，収集した事実を破棄する関数
		};

		// 書換の失効の走査のマーカー
		struct InvalidationMark {
			uint32_t Serial = 0; // マーカーを付けた呼出の番号
			uint8_t Inputs = 0; // 失効済の読取の入力と祖先・呼出先の訪問（切離の束縛の変更の記録では部分木の訪問）
			bool IsFlowInvalidated = false; // 部分木で制御の流れの失効を済ませたか
			bool HasWalkedAncestors = false; // 此の呼出で関数境界迄の祖先の代入名を収集済か
		};

		// ノード表と共に生存する子列のプールの所有者（移動元が再使用されても確保を同期する）
		struct NodeMemory {
			// 子列の個別解放を所有者の一括解放へ纏めるリソース
			struct ChildMemory : std::pmr::memory_resource {
				NodeMemory &Owner; // ノード表と共に生存する所有者
				bool do_is_equal(const std::pmr::memory_resource &Other) const noexcept override; // リソースの同一性の判定関数
				void *do_allocate(const size_t Bytes, const size_t Alignment) override; // 同期した共有メモリーからの確保関数
				void do_deallocate(void *const Pointer, const size_t Bytes, const size_t Alignment) override; // 個別解放を遅延する関数

				explicit ChildMemory(NodeMemory &Owner); // 所有者を保持する生成関数
			};

			// 子列の共有メモリー
			std::mutex Mutex; // 同じ所有者を持つアロケーターの確保の同期
			ModelPool Resource; // 子列の同じ大きさの領域を共有するメモリー
			ChildMemory Children; // 子列の確保と解放を共有メモリーへ接続するリソース
			NodeStorage Ranges{&Children, 0}; // 空の共有範囲が参照するリソース
			void *Allocate(const size_t Count, const size_t Alignment); // 同期した共有ブロックの取得関数

			NodeMemory(); // システムのメモリーを上流にする子列のプールの生成関数
		};

		// `deque` の再束縛・コピー・移動でも共有メモリーの寿命を保つアロケーター
		template<class T> struct NodeAllocator {
			using value_type = T; // 標準のアロケーターが要求する要素型
			using propagate_on_container_move_assignment = std::true_type; // ムーブ代入ではメモリーの所有者も移す
			using propagate_on_container_swap = std::true_type; // 交換ではメモリーの所有者も交換する

			std::shared_ptr<NodeMemory> Storage; // 子列のプールを最後のアロケーター迄保つ所有者

			/**
			 * 独立したコピーのメモリーの生成関数
			 * O(1)
			 * @return 別のノード表のメモリーを所有するアロケーター
			 * @throws std::bad_alloc 所有者のメモリーを確保出来ない場合
			 */
			NodeAllocator select_on_container_copy_construction() const {
				return NodeAllocator();
			} // 別の世代の生成関数

			/**
			 * 要求量だけの要素列の確保関数
			 * ノード表は追加したブロックを破棄迄保つ為，子列のプールを使わず，小さな所有領域毎の最初のチャンクの余りを保持しない
			 * 確保する要素数 N に対し O(N)
			 * @param Count 要素数
			 * @return 要素数に合った整列済の領域
			 * @throws std::bad_alloc メモリーを確保出来ない場合
			 * @throws std::bad_array_new_length 要素数とサイズの積が上限を超える場合
			 */
			T *allocate(const size_t Count) {
				if(Count > std::numeric_limits<size_t>::max() / sizeof(T)) throw std::bad_array_new_length();
				return static_cast<T *>(std::pmr::new_delete_resource()->allocate(sizeof(T) * Count, alignof(T))); // 要素列の返戻
			}

			/**
			 * 所有する子列のリソースを使うノードの生成関数
			 * @param Target 確保済のノードの格納先
			 * @param Node 移動するノード
			 * @throws std::bad_alloc 子列のメモリーを確保出来ない場合
			 * @throws std::system_error 子列の確保の同期に失敗した場合
			 */
			void construct(SyntaxNode *const Target, SyntaxNode &&Node) {
				// 子列用のメモリーでのノード生成
				::new (static_cast<void *>(Target)) SyntaxNode(&Storage->Ranges, std::move(Node));
				// 終了
				return;
			}

			/**
			 * 所有するメモリーへノードをコピーする関数
			 * @param Target 確保済のノードの格納先
			 * @param Node コピーするノード
			 */
			void construct(SyntaxNode *const Target, const SyntaxNode &Node) {
				::new (static_cast<void *>(Target)) SyntaxNode(&Storage->Ranges, Node);
				return;
			}

			/**
			 * ノードのコピーと再束縛した要素の生成関数
			 * 対象のコンストラクターが送出する例外は其の儘呼出元へ伝える
			 * @param Target 確保済の要素の格納先
			 * @param Values コンストラクターの実引数
			 */
			template<class U, class ...Args> void construct(U *const Target, Args &&...Values) {
				// 転送した引数に依る要素の生成
				::new (static_cast<void *>(Target)) U(std::forward<Args>(Values)...);
				// 終了
				return;
			}

			/**
			 * ノード表の領域をシステムへ返す関数
			 * O(1)
			 * @param Pointer 此の所有者が確保した領域
			 * @param Count 確保時の要素数
			 */
			void deallocate(T *const Pointer, const size_t Count) noexcept {
				std::pmr::new_delete_resource()->deallocate(Pointer, sizeof(T) * Count, alignof(T));
				// 終了
				return;
			}

			/**
			 * アロケーターの同一性の判定関数
			 * O(1)
			 * @param Other 比較する別の要素型も含むアロケーター
			 * @return 同じ共有メモリーを使えば `true`
			 */
			template<class U> bool operator==(const NodeAllocator<U> &Other) const noexcept {
				return Storage == Other.Storage;
			} // 同一性の返戻

			NodeAllocator &operator=(const NodeAllocator &Other) noexcept = default; // 元の所有者も保つコピー代入演算子

			/**
			 * 別の要素型への再束縛の生成関数
			 * O(1)
			 * @param Other 同じノード表を持つアロケーター
			 */
			template<class U> NodeAllocator(const NodeAllocator<U> &Other) noexcept : Storage(Other.Storage) {} // 所有者を共有する生成関数

			// 元の所有者も保つコピー生成関数（ムーブ元のノード表を再使用出来る様に，右辺値からも所有者をコピーする）
			NodeAllocator(const NodeAllocator &Other) noexcept = default;
			/**
			 * ノード表の共有メモリーの生成関数
			 * O(1)
			 * @throws std::bad_alloc 所有者のメモリーを確保出来ない場合
			 */
			NodeAllocator() : Storage(std::make_shared<NodeMemory>()) {} // 共有メモリーの生成関数
		};

		// 比較用の名前の基数木の節（辺の字は其の節を作った名前の綴りの区間で，根は番号０）
		struct CmpNameNode {
			uint32_t Name = 0; // 辺の字を綴りに持つ名前番号
			uint32_t Start = 0; // 辺の字の名前の中の開始
			uint32_t End = 0; // 辺の字の名前の中の終了（根からの綴りの長さ）
			uint32_t First = 0; // 最初の子の節（０は無）
			uint32_t Next = 0; // 次の兄弟の節（０は無）
			uint32_t Terminal = 0; // 根からの綴りと等しい名前番号（０は無）
		};

		// 比較用の名前の基数木を辿った停止位置
		struct CmpNameStop {
			uint32_t Parent = 0; // 綴りを最後迄一致させた節
			uint32_t Prev = 0; // 一致の途中で止まった子の前の兄弟（０は先頭）
			uint32_t Child = 0; // 辺の途中で止まった子（０は無）
			uint32_t Pos = 0; // 親の節迄に一致させた綴りの長さ
			uint32_t Matched = 0; // 止まった子の辺で一致させた字数
		};

		// 括弧の事実の照会の中の読取だけを登録し，照会の外ではモデルの読取へ委ねる読取口
		class ParenView {
		private:

			const SyntaxModel &Model; // 読み取るモデル

			/**
			 * 読んだノードの入力の種類の登録関数
			 * 括弧の事実の照会の外では登録しない
			 * 償却 O(1)
			 * @param Id 読んだノード
			 * @param Input 入力の種類（０は種別・テキスト，１は親，２は子の並び）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline void Record(const NodeId Id, const uint64_t Input) const {
				// 照会の外の読取は登録しない（呼出側へ展開する判定を小さく保ち，其の他の判定は登録の関数で行う）
				if(Model.CurrentParenFact) Model.RecordParenRead(Input << 32 | Id);
				// 終了
				return;
			}

		public:

			/**
			 * 部分木の前行順の走査関数
			 * 子を辿るノードの子の並びを登録し，`Visit` の送出を其の儘伝播する
			 * 部分木のノード数 N と動作の総評価費用 Q に対し O(N + Q)
			 * @param Syntax 括弧の照会の読取口
			 * @param Root 走査する部分木の根
			 * @param Visit ノード毎の動作を返す関数
			 * @return 走査を止めたなら `true`
			 * @throws std::bad_alloc 照会・生成・依存の登録で用いるメモリーを確保出来ない場合
			 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
			 */
			template<class Function> static bool HasStoppedTraversal(const ParenView &Syntax, const NodeId Root, Function &&Visit) {
				// 部分木の前行順の走査
				// 作業列は構文モデルが持つ物を再使用し，ネストした走査は其の時の末尾より後だけを使う
				std::vector<NodeId> &Stack = Syntax.Model.TraversalWork;
				const size_t Base = Stack.size();
				Stack.push_back(Root);
				try {
					while(Stack.size() > Base) {
						const NodeId Id = Stack.back();
						Stack.pop_back();
						// ノードの検査
						const WalkStep Step = Visit(Id);
						if(Step == WalkStep::Stop) {
							Stack.resize(Base);
							// 走査を止めた事の返戻
							return true;
						}
						if(Step == WalkStep::Skip) continue;
						const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
						Stack.insert(Stack.end(), Children.rbegin(), Children.rend());
					}
				} catch(...) {
					// 送出時も外側の走査の作業列を元の長さへ戻す
					Stack.resize(Base);
					throw;
				}
				// 最後迄辿った事の返戻
				return false;
			}

			/**
			 * 述語を満たす子の有無の判定関数
			 * 子の並びを登録し，`Predicate` の送出を其の儘伝播する
			 * 子の数 C と述語の総評価費用 Q に対し O(C + Q)
			 * @param Syntax 括弧の照会の読取口
			 * @param Id 親
			 * @param Predicate 子を受け取る述語
			 * @return 述語を満たす子が有れば `true`
			 * @throws std::bad_alloc 依存の登録のメモリーを確保出来ない場合
			 */
			template<class Function> static bool HasChildMatching(const ParenView &Syntax, const NodeId Id, Function &&Predicate) {
				// 述語を満たす子の発見の返戻
				for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Predicate(Child)) return true;
				// 述語を満たす子の無い事の返戻
				return false;
			}

			/**
			 * 述語を満たすノードの部分木の中の有無の判定関数（根を含む）
			 * `Predicate` の送出を其の儘伝播する
			 * 部分木のノード数 N と述語の総評価費用 Q に対し O(N + Q)
			 * @param Syntax 括弧の照会の読取口
			 * @param Id 部分木の根
			 * @param Predicate ノードを受け取る述語
			 * @return 述語を満たすノードが有れば `true`
			 * @throws std::bad_alloc 照会・生成・依存の登録で用いるメモリーを確保出来ない場合
			 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
			 */
			template<class Function> static bool HasNodeMatching(const ParenView &Syntax, const NodeId Id, Function &&Predicate) {
				// 述語を満たすノードで止めた走査の結果の返戻
				return Id != NoNode && HasStoppedTraversal(
					Syntax,
					Id,
					[&Predicate](const NodeId Node) -> WalkStep {
						// 述語を満たせば止める事の返戻
						return Predicate(Node) ? WalkStep::Stop : WalkStep::Descend;
					}
				);
			}

			/**
			 * 親の中の子の役割の判定関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @param Role 子の役割
			 * @return ノードが親の中で其のフィールドを持てば `true`
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool HasField(const NodeId Id, const ChildRole Role) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.HasField(Id, Role);
			}

			/**
			 * 役割を持つノードかの判定関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @param Wanted 役割
			 * @return ノードの種別が其の役割を持てば `true`
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool Is(const NodeId Id, const Role Wanted) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.Is(Id, Wanted);
			}

			/**
			 * 名前付のノードかの判定関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 名前付のノードなら `true`
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool IsNamed(const NodeId Id) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.IsNamed(Id);
			}

			/**
			 * 除いたノードかの判定関数
			 * モデルの読取と同じ計算量
			 * @param Id ノード
			 * @return 書換で除いたノードなら `true`
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool IsRemovedNode(const NodeId Id) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.IsRemovedNode(Id);
			}

			/**
			 * 実際の綴りのトークンの役割の判定関数
			 * トークンかを子の有無で決める為，子の並びも登録する
			 * モデルの読取と同じ計算量
			 * @param Id トークンのノード
			 * @param Wanted 役割
			 * @return 入力又は生成形式で確認した役割を持てば `true`
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool IsTokenRole(const NodeId Id, const Role Wanted) const {
				Record(Id, 0);
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.IsTokenRole(Id, Wanted);
			}

			/**
			 * 投影又は生成で確定した語の意味の判定関数
			 * モデルの読取と同じ計算量
			 * @param Id 対象のノード
			 * @param Meaning 確認する意味
			 * @return 対象が意味を持つ場合は真
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline bool IsWord(const NodeId Id, const Word Meaning) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.IsWord(Id, Meaning);
			}

			/**
			 * ノードの生成形式の取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @param Operation 共通操作
			 * @return ノードの種別が其の操作に使える生成形式（無ければ無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline const CanonicalForm *GetFormOf(const NodeId Id, const FormOperation Operation) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.GetFormOf(Id, Operation);
			}

			/**
			 * 固定の種別の取得関数
			 * モデルの読取と同じ計算量
			 * @param Id 読んだノード
			 * @return 固定の定義（ノードが無ければ無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline const KindDef *GetDefOf(const NodeId Id) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.GetDefOf(Id);
			}

			/**
			 * 登録をしない読取の為のモデルの取得関数
			 * O(1)
			 * @return 読み取るモデル
			 */
			inline const SyntaxModel &GetModel() const {
				// モデルの返戻
				return Model;
			}

			/**
			 * 文法の構文・意味の固定の定義の取得関数
			 * O(1)
			 * @return 文法の定義
			 */
			inline const SyntaxRules &GetRules() const {
				// モデルの読取の返戻
				return Model.GetRules();
			}

			/**
			 * 子の取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @param Idx 子の位置
			 * @return 子（無ければ無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline NodeId GetChild(const NodeId Id, const uint32_t Idx) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetChild(Id, Idx);
			}

			/**
			 * 最後の名前付の子の取得関数
			 * 子の名前付の区分の変化は親の子の並びの変更として失効する
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 最後の名前付の子（無ければ無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline NodeId GetLastNamedChild(const NodeId Id) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetLastNamedChild(Id);
			}

			/**
			 * 名前付の子の取得関数
			 * 子の名前付の区分の変化は親の子の並びの変更として失効する
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @param Idx 名前付の子の位置
			 * @return 名前付の子（無ければ無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline NodeId GetNamedChild(const NodeId Id, const uint32_t Idx) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetNamedChild(Id, Idx);
			}

			/**
			 * 親の取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 親（根と無いノードは無）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline NodeId GetParentOf(const NodeId Id) const {
				Record(Id, 1);
				// モデルの読取の返戻
				return Model.GetParentOf(Id);
			}

			/**
			 * 根の取得関数
			 * O(1)
			 * @return 根の識別子
			 */
			inline NodeId GetRoot() const {
				// モデルの読取の返戻
				return Model.GetRoot();
			}

			/**
			 * 正規化工程だけの共有事実の更新口
			 * O(1)
			 * @return 共有事実
			 */
			inline NormalizationFacts &EditNormalizationFacts() const {
				// モデルの読取の返戻
				return Model.EditNormalizationFacts();
			}

			/**
			 * ノード表の大きさの取得関数
			 * O(1)
			 * @return ノード数（除いたノードを含む）
			 */
			inline size_t GetNodeCount() const {
				// モデルの読取の返戻
				return Model.GetNodeCount();
			}

			/**
			 * 子の並びの取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 子の並び（ノードが無ければ空）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline std::span<const NodeId> GetChildrenOf(const NodeId Id) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetChildrenOf(Id);
			}

			/**
			 * トークンのテキストの取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 出力するトークンのテキスト（ノードが無ければ空）
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline std::string_view GetLexemeOf(const NodeId Id) const {
				Record(Id, 0);
				// モデルの読取の返戻
				return Model.GetLexemeOf(Id);
			}

			/**
			 * 子の数の取得関数
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 子の数
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline uint32_t GetChildCount(const NodeId Id) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetChildCount(Id);
			}

			/**
			 * 名前付の子の数の取得関数
			 * 子の名前付の区分の変化は親の子の並びの変更として失効する
			 * モデルの読取と同じ計算量
			 * @param Id ノードの識別子
			 * @return 名前付の子の数
			 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
			 */
			inline uint32_t GetNamedChildCount(const NodeId Id) const {
				Record(Id, 2);
				// モデルの読取の返戻
				return Model.GetNamedChildCount(Id);
			}

			/**
			 * 子の役割のビットの取得関数
			 * O(1)
			 * @param Role 子の役割
			 * @return 文法での役割のビット
			 */
			inline uint64_t GetFieldBit(const ChildRole Role) const {
				// モデルの読取の返戻
				return Model.GetFieldBit(Role);
			}

			bool HasLastTokenRole(const NodeId Id, const Role Wanted) const; // 部分木の最後のトークンの役割の判定関数
			bool IsEdgeCharRole(const LexicalEdge &Edge, const Role Wanted) const; // 部分木の端の文字の接続の役割の判定関数
			bool IsEdgeRole(const LexicalEdge &Edge, const Role Wanted) const; // 部分木の端のトークンの役割の判定関数
			const FormPart &GetDefFor(const GeneratedNode &Generated) const; // 生成するノードの種別と構文事実の定義の取得関数
			const SyntaxNode &GetNode(const NodeId Id) const; // ノードの取得関数
			LexicalEdge GetFirstEdge(const NodeId Id) const; // 部分木の最初のトークンと字の取得関数
			LexicalEdge GetLastEdge(const NodeId Id) const; // 部分木の最後のトークンと字の取得関数
			NodeId GetFieldChild(const NodeId Id, const ChildRole Role) const; // 役割を持つ子の取得関数
			NodeId GetFirstNamedChildWithRole(const NodeId Id, const Role Desired) const; // 役割を持つ最初の名前付の子の取得関数
			NodeId GetNextSibling(const NodeId Id) const; // 後の兄弟の取得関数
			NodeId GetPrevSibling(const NodeId Id) const; // 前の兄弟の取得関数
			std::span<const NodeId> GetNodesWith(const Role Wanted) const; // 役割を持つノードの候補の取得関数
			std::string GetText(const NodeId Id) const; // 部分木のテキストの取得関数
			unsigned char GetFirstChar(const NodeId Id) const; // 部分木の最初の字の取得関数
			unsigned char GetLastChar(const NodeId Id) const; // 部分木の最後の字の取得関数
			void RemapGeneratedBoundaries(GeneratedNode &Generated) const; // 残る子の隣接に従う境界の組直関数

			/**
			 * 括弧の照会の読取口の生成関数
			 * O(1)
			 * @param Model 読み取るモデル
			 */
			inline ParenView(const SyntaxModel &Model) : Model(Model) {} // 照会の外の読取口からも暗黙に作る生成関数
		};

		// 括弧の事実が読むノードと別の事実を登録する照会範囲
		class ParenRead {
		private:

			const uint64_t Previous; // ネストした外側の照会
			const uint64_t Key; // 此の照会の事実
			const SyntaxModel &Syntax; // 照会するモデル

		public:

			static void Note(const ParenView &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind); // 共有済の事実を読んだ外側の照会への依存の登録関数
			void DependOn(const NodeId Node) const; // 同じ種類の別の事実への依存の登録関数

			ParenRead &operator=(const ParenRead &) = delete; // 読取の代入の禁止

			ParenRead(const ParenView &Syntax, const NodeId Node, const NormalizationFacts::ParenFactKind Kind); // 読取の入力の記録の開始関数

			ParenRead(const ParenRead &) = delete; // 読取の複製の禁止

			~ParenRead(); // 外側の読取への復帰関数
		};

		// 構文・照会の共有状態
		mutable FactArena FactMemory; // 束縛の事実のコンテナーのメモリー（其れを使う表より先に宣言し，表の破棄の後に破棄する）
		mutable uint64_t CurrentParenFact = 0; // 入力を記録する括弧の事実（０は照会外）
		mutable uint64_t LastParenInput = 0; // 現在の括弧の事実が直前に登録した入力（連続する同じ読取の登録を省く）
		mutable size_t LiveCallees = 0; // 現在の構造を要約する生きた呼出先の数
		mutable std::deque<std::optional<CalleeSummary>> Callees{}; // 呼出元と範囲の間で共有するノード番号の要約
		mutable std::shared_ptr<const ControlFlow> BindingFlow{}; // 束縛の収集と照会が共有する，控えを持たない補助の照会（別の構文へコピー又は移動した後は作り直す）
		mutable std::vector<BindingLocation> BindingPlaces{}; // 束縛の所属を読む時だけ確保するノード番号の表
		mutable bool HasBindingVarBlocks = false; // 所属を求めたノードに `var` を導入するブロックが在ったか（書換の失効範囲の探索で祖先を確かめるか）
		mutable std::vector<NodeId> BindingPlaceWork{}; // 所属の未取得の祖先を積む再使用の作業列（ネストした照会は其の時の末尾より後だけを使う）
		mutable uint64_t BindingChainSerial = 1; // 範囲の記録の解放と所属の失効毎に進める番号（範囲の供給元の飛び先の有効性）
		mutable uint64_t BindingSourceStartSerial = 0; // 名前毎の飛び先を記録した時の範囲の連鎖の番号
		mutable std::unordered_map<uint64_t, NodeId> BindingSourceStarts{}; // 深い連鎖で呼出の先頭名と範囲の組毎に共有する，其の名前を供給元に持つ最初の範囲
		mutable std::vector<std::pair<NodeId, bool>> BindingSourceWork{}; // 呼出の先頭名を供給しない範囲と，其れが供給元を持つかを積む再使用の作業列（ネストした照会は其の時の末尾より後だけを使う）
		mutable BindingRead *CurrentBindingRead = nullptr; // 基準側の編集を跨がない収集の間だけ有効な独立の読取（製品側は常に空）
		mutable NodeTable<BindingScope> BindingScopes{}; // 有効範囲毎の名前
		mutable std::vector<bool> IsBindingScopeHolder{}; // 収集済の範囲を部分木に持ち得るノードの表（子が持てば親も持つ過大な近似，書換の失効の走査が持たない部分木を辿らない）
		mutable bool HasBindingScopeHolders = false; // 範囲を持ち得るノードの表を作成済か（作成前の収集は作成時に全ての範囲から引く）
		mutable std::vector<NodeId> TreeRoots{}; // 親子構造の根（未接続の部分木も別の根を持つ）
		mutable std::optional<std::unordered_set<NodeId>> RewriteSourceOwners{}; // １つの書換計画で既に供給値を解除した領域
		mutable std::unordered_map<NodeId, std::unordered_set<NodeId>> SourceReaders{}; // 外側の範囲から其の供給値を読む別名の範囲への逆引
		mutable ParamScopeIdx ParamScopes{}; // 暗黙仮引数の供給元の型毎の其れを読む有効範囲
		mutable NodeTable<BindingRegion> BindingRegions{}; // 関数毎の利用集合
		mutable std::vector<NodeId> TraversalWork{}; // 部分木の前行順の走査が再使用する作業列（ネストした走査は其の時の末尾より後だけを使う）
		mutable std::vector<NodeId> EdgeWork{}; // 部分木の端のトークンの探索が再使用する作業列
		mutable std::vector<NodeId> BindingScopeFunctions{}; // 範囲のノード番号から捕捉を判定する構文上の所属関数への表（利用集合の収集が開始位置の祖先と走査で記録する）
		mutable std::vector<InvalidationMark> InvalidationMarks{}; // 書換の失効の走査がノード番号毎に付けるマーカー（呼出の番号が一致する物だけが有効）
		mutable std::vector<uint32_t> BindingFactPositions{}; // 名前のノード番号から其の所有者の利用集合の解決結果の位置への表（照会時に名前の一致を確かめる）
		mutable std::map<NodeId, uint32_t> OrderChanges{}; // ノード番号順に整列する親毎の子列の変更開始位置
		mutable std::vector<uint64_t *> OrderEvents{}; // 順序の修復で再使用する前順・後順の番号の書込先
		mutable bool IsOrderWorkReleased = false; // 中間表現の構築を終え，順序の修復の作業列を手放したか
		mutable std::vector<uint32_t> NamedChildCounts{}; // 必要時に求めた名前付の直接子の数（最大値は未照会）
		mutable NodeId OrderRoot = NoNode; // 順序を採番した根
		mutable std::unordered_map<NodeId, std::unordered_set<NodeId>> BindingReaders{}; // 外側の範囲毎の其れを読む領域
		mutable std::unordered_map<NodeId, std::unordered_map<NodeId, DocumentationFact>> Documentation; // 親の構造を依存範囲とする定義毎の共有判定
		mutable NormalizationFacts Normalization{}; // 現在の構造の共有事実
		mutable std::vector<RefFact> RefFacts{}; // 基準側の利用集合の参照の保持
		std::deque<SyntaxNode, NodeAllocator<SyntaxNode>> Nodes; // 識別子で引くノード表（除いたノードも識別子を再利用しない為に残し，追加で既存のノードを動かさない）
		std::vector<std::string> CmpNames{}; // ノードが番号で引く識別子の比較用の名前
		std::unordered_map<NodeId, CallableNames> ProjectedImports{}; // 入力で確定したインポートの導入
		uint32_t ImplicitFunctionNameIdx = 0; // 投影時に共有した暗黙の関数内導入名
		uint32_t CopiedBytes = 0; // 書換がコピーしたトークンの長さの和
		std::unordered_set<uint32_t> UnreadNames{}; // 読みの分かれる範囲が宣言・参照・書込をし得る名前の番号
		std::vector<CmpNameNode> CmpNameTree{}; // 同じ綴りへ同じ名前番号を供給する基数木（最初の名前の登録時に根を作る）
		std::vector<std::shared_ptr<const OwnedRegion>> Regions{}; // ノードが番号で引く所有領域（別に所有する出力を共有し，親のトークンにしない）
		std::vector<std::shared_ptr<const SyntaxModel>> RegionSyntaxes{}; // 所有領域と同じ番号で引く子の正規化後の構文（コードと別の所有経路で，親の静的解析と観測だけが読む）
		std::vector<bool> InsertedNodes; // 原文のノードを含まない生成部分木（初めて生成する時だけ作り，コメントの後続の境界から除く）
		std::vector<NodeId> KeptAfter; // 除いたノード毎の，除いた時に後に残って居た最初のノードの番号（残るノードは 0）
		std::vector<std::vector<NodeId>> RoleNodes{}; // 役割毎のノードのインデックス（正規化の間だけ役割の数の要素を持ち，構文の値を小さく保つ）
		std::vector<size_t> IndexedPositions{}; // 全ノードの交換除去の位置を並べた共有の列
		std::vector<std::pair<size_t, size_t>> IndexedPositionRanges{}; // ノード毎の位置列の先頭と容量
		std::vector<size_t> PositionBuffer{}; // 種別の変更で旧位置列を読み終える迄の作業領域
		RoleSet IndexedRoles{}; // 此の正規化で照会する役割
		std::unordered_map<const KindDef *, std::vector<Role>> IndexedRoleLists{}; // 種別毎に１度選んだ照会対象の役割列
		std::vector<const KindDef *> IndexedKinds{}; // ノード毎にインデックスへ登録済の役割を持つ共通の種別（登録が無ければ無）
		bool HasRoleIdx = false; // 投影後の役割インデックスを構築したか
		NodeId ProjectedNodeCount = 0; // 投影したノードの数（番号は原文の前順で，正規化で加えるノードの番号は其の後に続く）
		std::vector<NodeId> Following{}; // 構文の順でノード毎の後に続く物（要素の区切を飛ばす，正規化の後に１度だけ作る）
		std::unordered_set<NodeId> LastTouched{}; // 最後の計画が変更したノードと其の親
		std::vector<uint32_t> DetachPositions{}; // 切離で再使用する親の旧位置から新位置への対応
		std::vector<NodeId> RewriteReused{}; // 書換で再使用する切離対象の列
		std::vector<const GeneratedNode *> RewritePending{}; // 書換で再使用する生成部分木の展開列
		std::vector<AnchorTransfer> RewriteRemovedRoots{}; // 書換で再使用する除去部分木のアンカーの列
		std::vector<std::pair<NodeId, NodeId>> LastContentWatch{}; // 書換の前の文の並びと其の最後の内容子（値の利用位置の失効を末尾が変わった並びに限る）
		uint32_t InvalidationSerial = 0; // 書換の失効の走査の呼出の番号
		NodeId Root = NoNode;
		uint64_t ChildRoleMask = 0; // 文法が投影する子の役割
		const SyntaxRules *Def = nullptr; // 文法の構文・意味の固定の定義
		static bool IsBindingFunction(const BindingSyntax Shape); // 捕捉の境界を導入する分類かの判定関数
		static bool IsBindingScope(const BindingSyntax Shape); // 名前の有効範囲を導入する分類かの判定関数
		const KindDef *GetDefOf(const NodeId Id) const; // 子・トークン・意味制約から独立した固定の種別の取得関数
		InvalidationMark &GetInvalidationMark(const NodeId Node) const; // 現在の失効の走査のノードのマーカーの取得関数
		bool IsBindingFunction(const NodeId Node) const; // 捕捉の境界を導入するノードかの判定関数
		bool HasValBindingConstructor(const NodeId Node) const; // 固定契約と現在の本体から値のコンストラクターの導入を判定する関数
		bool IsBindingScope(const NodeId Node) const; // 名前の有効範囲を導入するノードかの判定関数
		bool IsOuterBindingHead(const NodeId Function, const NodeId Node) const; // メンバー名を関数の外側で評価する位置かの判定関数
		bool IsBindingDeclarationPart(const NodeId Node, const BindingSyntax Shape) const; // 宣言から名前を導入する直接の子の共通判定関数

		void CollectBindingNames(
			const NodeId Pattern,
			std::vector<NodeId> &Names,
			std::vector<NodeId> &Pending,
			bool *const IsUncertain
		) const; // 再使用する作業列へパターンの導入・代入名を収集する関数

		NodeId GetOuterBindingScope(const NodeId Parent, const NodeId Child) const; // 導入前に外側で評価する直接の子の有効範囲の取得関数
		BindingNamespace GetBindingNamespace(const NodeId Name) const; // 現在の導入位置が使う名前空間の取得関数
		NodeId GetBindingParams(const NodeId Scope, NodeId &Owner) const; // 直接又は所有する型から仮引数を取得する関数
		const BindingLocation &GetBindingLocation(const NodeId Node) const; // 親から共有する束縛の所属の取得関数
		NodeId GetBindingScope(const NodeId Node) const; // 名前を探し始める範囲の取得関数
		NodeId GetTreeRoot(const NodeId Node) const; // 現在の親子構造の根の共有取得関数
		bool HasMutableBindingBorrow(const NodeId Pattern) const; // 照合の対象を可変借用するパターンかの判定関数
		NodeId GetBindingRegionOwner(const NodeId Node) const; // 最外の関数又は根の取得関数
		void InvalidateBindingSources(const NodeId Scope) const; // 同じ供給元と其れを読む別名の保持の終了関数
		void EraseBindingScope(const NodeId Scope) const; // 宣言と供給元の範囲を依存の逆引と共に解放する関数
		const CallableImports &GetBindingSourcePositions(const CallableIndex &Index, const uint32_t NameIdx) const; // 同じ供給元の可視位置の共有取得関数

		const CallableIntroduction *FindBindingSource(
			const CallableIndex &Index,
			const NodeId Scope,
			const NodeId Head,
			const uint32_t NameIdx,
			const std::string &Member,
			bool &HasCustomDefinition
		) const; // 同じ束縛の供給元とメンバー変更の可視位置の取得関数

		BindingScope BuildBindingScope(const NodeId Scope) const; // 現在の構造から名前を収集する関数
		const BindingScope &GetBindingScopeFacts(const NodeId Scope) const; // 現在の範囲の名前と供給元の共有取得関数
		const ControlFlow &GetBindingFlow() const; // 束縛の収集と照会が共有する補助の照会の取得関数
		NodeId GetBindingWriteTarget(const NodeId Node, const BindingSyntax Shape) const; // 束縛又は基底の可変性を必要とする対象の取得関数

		void CollectBindingWriteNames(
			const NodeId Target,
			std::vector<NodeId> &Names,
			std::vector<NodeId> &Pending,
			std::unordered_map<NodeId, bool> &Collected,
			bool &IsUncertain
		) const; // 再使用する作業列へ基底の変更を含む書込名を収集する関数

		std::pair<bool, bool> GetBindingInitUse(const NodeId Scope, const NodeId Name, const bool ShouldIncludeBody) const; // 初期化時の可視性

		BindingSelection SelectBindingDecl(
			const BindingScope &Defs,
			const NodeId Scope,
			const NodeId Name,
			const BindingDecls &Decls,
			const uint32_t NameIdx,
			const BindingNamespace Namespace
		) const; // 共有する宣言列から可視宣言と自己導入を解決する関数

		NodeId GetOuterDeclarationScope(const NodeId Scope) const; // 宣言探索の外側の有効範囲の取得関数
		bool IsBindingReceiverUse(const NodeId Name) const; // 自身の受手のメンバーとして型の本体だけで探す名前かの判定関数

		BindingFact ResolveBindingName(
			const NodeId Name,
			const BindingSearchStart &Start,
			std::unordered_map<NodeId, BindingScope> *const Scopes,
			std::unordered_set<NodeId> *const UncertainInitializers,
			bool &IsHead
		) const; // 利用集合を作らず宣言の同一性と可視性を解決する関数

		BindingRegion BuildBindingRegion(const NodeId Owner) const; // 現在の構造から参照と書込を解決する関数
		const BindingRegion &GetBindingRegion(const NodeId Owner) const; // 方針に従う利用集合の取得関数
		std::pair<NodeId, const BindingRegion *> GetBindingRegionForName(const NodeId Name) const; // 名前を解決する所有者と領域の取得関数
		const BindingFact *FindBindingFact(const BindingRegion &Region, const NodeId Name) const; // 利用集合の名前の解決結果の取得関数
		NodeId GetBindingSourceScope(const NodeId Scope, const uint32_t NameIdx) const; // 呼出の先頭名を供給元に持つ最内の範囲の取得関数

		const BindingUses &GetBindingCaptures(
			const BindingRegion &Region,
			const NodeId KnownOwner,
			const BindingRegion &KnownRegion
		) const; // 最上位の利用判定が共有する捕捉集合の取得関数

		bool IsCalleeErasureSuccessful(const NodeId Node) const; // 生きた呼出先の要約の解除関数
		bool HasBindingUse(const NodeId Name, const bool IsWrite) const; // 同じ領域を再取得せず作用を判定する関数
		std::string NormalizeIdentifierNfkc(const std::string_view Name) const; // 識別子の NFKC 比較名の生成関数
		CmpNameStop LocateCmpName(const std::string_view Name) const; // 比較用の名前の基数木の探索関数
		uint32_t FindCmpName(const std::string_view Name) const; // 登録済の比較用の名前番号の取得関数
		NameSpelling ReadNameSpelling(const std::string_view Spelling) const; // 名前のテキストの初回走査関数
		NormalizationFacts &EditNormalizationFacts() const; // 正規化工程だけの共有事実の更新口
		void AddParenEdge(const uint64_t Input, const uint64_t Fact) const; // 括弧の事実が読んだ入力の逆引の辺の追加関数
		void RecordParenInput(const uint64_t Input) const; // 現在の括弧の事実が読んだ入力の登録関数
		void RecordParenRead(const uint64_t Read) const; // 括弧の照会の中で読んだノードの入力の登録関数
		void InvalidateCallees(const NodeId Node) const; // 変更したノードから祖先の呼出先の要約の解除関数
		bool IsOrderNumberingSuccessful(const NodeId Id) const; // 保持した区間内で部分木を採番する関数
		bool IsOrderRepairSuccessful(const NodeId Id, const uint32_t FirstChild) const; // 既存の子の区間を保ち，移動・挿入した部分だけを採番する関数
		void EnsureOrder() const; // 変更された部分木の順序だけを読取前に更新する関数
		void PrepareBindingScopeHolders() const; // 収集済の範囲を持ち得る部分木の表の初回作成関数
		void MarkBindingScopeHolder(const NodeId Node) const; // 収集済の範囲を部分木に持ち得るノードと其の祖先の記録関数
		void InheritBindingScopeHolder(const NodeId Node) const; // 接続したノードが範囲を持ち得る事の祖先への記録関数
		const std::vector<Role> &IndexedRolesOf(const KindDef &Kind); // 種別毎の照会対象の役割列の取得関数
		void MarkOrderChange(NodeId Id, uint32_t FirstChild); // 子列が変わる部分木の順序の失効関数
		void UpdateNamedChildCount(const NodeId Parent, const bool HadNamedChild, const bool HasNamedChild); // 既知の名前付の子数だけを接続又は種別変更に合わせて更新する関数
		void Touch(const NodeId Id); // 書換が変更したノードの記録関数
		void IdxRoles(const NodeId Id); // ノードの現在の役割のインデックスへの登録関数
		void InvalidateBindingLocation(const NodeId Node); // 移動・分類変更が影響する部分木の所属の失効関数
		void EraseBindingRegion(const NodeId Owner); // 依存の逆引と共に利用集合を解放する関数
		void MarkBindingChange(const NodeId Node, const bool ShouldShareWalk = false); // 書換の前後で影響する範囲の記録関数
		void Detach(const NodeId Id); // 親の子の並びからの切離関数
		NodeId AddNode(SyntaxNode &&Node); // ノードの追加関数
		void DetachBatch(const std::vector<NodeId> &Moved); // 同じ親の既存ノードの一括切離関数

		NodeId AddGenerated(
			const GeneratedNode &Generated,
			const NodeId Parent,
			const uint32_t Idx,
			const bool ShouldMarkBinding = true
		); // 規則から生成するノードの部分木の追加関数

		uint32_t InternCmpName(std::string Name, const bool IsIdentifier); // 比較用の名前番号の共有関数

		void Attach(
			const NodeId Id,
			const NodeId Parent,
			const uint32_t Idx,
			const BoundaryKind Boundary,
			const std::optional<SemanticBoundary> &RecordedBoundary
		); // 親の子の並びへの接続関数

		void ReshapeNode(const RewriteStep &Step, const bool HasDetachedChildren, RewriteTrace &Trace); // 識別子を保ったノードの組直関数
		void UnwrapNode(const NodeId Id, RewriteTrace &Trace, const bool ShouldMarkBinding = true); // ラッパーの除去関数
		void InvalidateParenInput(const NodeId Node, const uint8_t Changes, const bool IsTransparent); // 変更したノードを読んだ括弧の事実だけを失効する関数
		void InvalidateFacts(const RewritePlan &Plan); // 書換が変える事実の失効関数
		void StartInvalidation(); // 失効の走査の呼出の番号の更新関数
		void EraseBarriers(const NodeId Root); // 祖先が変わる部分木の障壁の解放関数
		void EraseValReaders(const NodeId Root); // 読んだノードが変わる値の利用位置の解放関数
		void InvalidateLastContent(); // 書換で最後の内容子が変わった並びの値の利用位置の解放関数
		void TransferInnerAnchors(const AnchorTransfer &Transfer, RewriteTrace &Trace); // 除くノードの内部のアンカーの移譲関数

		void ApplyStep(
			const RewriteStep &Step,
			const bool HasDetachedChildren,
			RewriteTrace &Trace,
			std::vector<AnchorTransfer> &RemovedRoots
		); // 書換の１操作の適用関数

	public:

		std::optional<bool> HasPrivateTopBindings; // 入力で確定した，最上位の束縛を他のスクリプトと共有しないか（モジュール又は CommonJS の入力，未確定なら構文から求める）

		/**
		 * 部分木の前行順の走査関数
		 * `Visit` の送出を其の儘伝播する
		 * 部分木のノード数 N と動作の総評価費用 Q に対し O(N + Q)
		 * @param Syntax 構文モデル
		 * @param Root 走査する部分木の根
		 * @param Visit ノード毎の動作を返す関数
		 * @return 走査を止めたなら `true`
		 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
		 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
		 */
		template<class Function> static bool HasStoppedTraversal(const SyntaxModel &Syntax, const NodeId Root, Function &&Visit) {
			// 部分木の前行順の走査
			// 作業列は構文モデルが持つ物を再使用し，ネストした走査は其の時の末尾より後だけを使う
			std::vector<NodeId> &Stack = Syntax.TraversalWork;
			const size_t Base = Stack.size();
			Stack.push_back(Root);
			try {
				while(Stack.size() > Base) {
					const NodeId Id = Stack.back();
					Stack.pop_back();
					// ノードの検査
					const WalkStep Step = Visit(Id);
					if(Step == WalkStep::Stop) {
						Stack.resize(Base);
						// 走査を止めた事の返戻
						return true;
					}
					if(Step == WalkStep::Skip) continue;
					const std::span<const NodeId> Children = Syntax.GetChildrenOf(Id);
					Stack.insert(Stack.end(), Children.rbegin(), Children.rend());
				}
			} catch(...) {
				// 送出時も外側の走査の作業列を元の長さへ戻す
				Stack.resize(Base);
				throw;
			}
			// 最後迄辿った事の返戻
			return false;
		}

		/**
		 * 子の走査関数
		 * `Visit` の送出を其の儘伝播する
		 * 子の数 C と動作の総評価費用 Q に対し O(C + Q)
		 * @param Syntax 構文モデル
		 * @param Id 親
		 * @param Visit 子毎の関数（真偽を返す物は偽で走査を止める）
		 */
		template<class Function> static void ForEachChildOf(const SyntaxModel &Syntax, const NodeId Id, Function &&Visit) {
			// 子の走査
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				// 子の検査
				if constexpr(!std::is_same_v<std::invoke_result_t<Function, NodeId>, bool>) Visit(Child);
				else if(!Visit(Child)) break;
			}
			// 終了
			return;
		}

		/**
		 * 名前付の子の走査関数
		 * `Visit` の送出を其の儘伝播する
		 * 子の数 C と動作の総評価費用 Q に対し O(C + Q)
		 * @param Syntax 構文モデル
		 * @param Id 親
		 * @param Visit 名前付の子毎の関数（真偽を返す物は偽で走査を止める）
		 */
		template<class Function> static void ForEachNamedChildOf(const SyntaxModel &Syntax, const NodeId Id, Function &&Visit) {
			// 名前付の子の走査
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(!Syntax.IsNamed(Child)) continue;
				if constexpr(!std::is_same_v<std::invoke_result_t<Function, NodeId>, bool>) Visit(Child);
				else if(!Visit(Child)) break;
			}
			// 終了
			return;
		}

		/**
		 * 文の並びに属する文の走査関数
		 * `Visit` の送出を其の儘伝播する
		 * 名前付の子の内，開始行から後送された本文は独立した文として数えない
		 * 子の数 C と動作の総評価費用 Q に対し O(C + Q)
		 * @param Syntax 構文モデル
		 * @param Id 文を並べるノード
		 * @param Visit 文毎の関数（真偽を返す物は偽で走査を止める）
		 */
		template<class Function> static void ForEachStmtOf(const SyntaxModel &Syntax, const NodeId Id, Function &&Visit) {
			// 文の並びに属する文の走査
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) {
				if(!Syntax.IsNamed(Child) && !Syntax.Is(Child, Role::EmptyStmt) || Syntax.Is(Child, Role::DeferredLiteralBody)) continue;
				if constexpr(!std::is_same_v<std::invoke_result_t<Function, NodeId>, bool>) Visit(Child);
				else if(!Visit(Child)) break;
			}
			// 終了
			return;
		}

		/**
		 * 述語を満たす子の有無の判定関数
		 * `Predicate` の送出を其の儘伝播する
		 * 子の数 C と述語の総評価費用 Q に対し O(C + Q)
		 * @param Syntax 構文モデル
		 * @param Id 親
		 * @param Predicate 子を受け取る述語
		 * @return 述語を満たす子が有れば `true`
		 */
		template<class Function> static bool HasChildMatching(const SyntaxModel &Syntax, const NodeId Id, Function &&Predicate) {
			// 述語を満たす子の有無の判定
			// 述語を満たす子の発見の返戻
			for(const NodeId Child : Syntax.GetChildrenOf(Id)) if(Predicate(Child)) return true;
			// 述語を満たす子の無い事の返戻
			return false;
		}

		/**
		 * 述語を満たすノードの部分木の中の有無の判定関数（根を含む）
		 * `Predicate` の送出を其の儘伝播する
		 * 部分木のノード数 N と述語の総評価費用 Q に対し O(N + Q)
		 * @param Syntax 構文モデル
		 * @param Id 部分木の根
		 * @param Predicate ノードを受け取る述語
		 * @return 述語を満たすノードが有れば `true`
		 * @throws std::bad_alloc 照会・生成又は書換で用いるメモリーを確保出来ない場合
		 * @throws std::length_error テキスト又はメモリーの要素数上限を超える場合
		 */
		template<class Function> static bool HasNodeMatching(const SyntaxModel &Syntax, const NodeId Id, Function &&Predicate) {
			// 述語を満たすノードで止めた走査の結果の返戻
			return Id != NoNode && Core::SyntaxModel::HasStoppedTraversal(
				Syntax,
				Id,
				[&Predicate](const NodeId Node) -> WalkStep {
					// 述語を満たせば止める事の返戻
					return Predicate(Node) ? WalkStep::Stop : WalkStep::Descend;
				}
			);
		}

		/**
		 * 型の名前・リテラルとも読まれ得る葉かの判定関数
		 * 規則の表の役割の数 R に対し O(R)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Leaf トークン
		 * @return 型の名前・リテラルとも読まれ得るなら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static bool IsTypeArgName(const View &Syntax, const NodeId Leaf) {
			const std::vector<Role> &LeafRoles = Syntax.GetRules().TypeArgLeafRoles;
			// 語と同じ綴りの名前は，名前の無い葉を子に持つ
			const NodeId Name = Syntax.IsNamed(Leaf) ? Leaf : Syntax.GetParentOf(Leaf);
			// 文法の型の葉の役割との照合結果の返戻
			return LeafRoles.empty() && Syntax.IsNamed(Leaf) || std::ranges::any_of(
				LeafRoles,
				[&Syntax, Name](const Role Wanted) -> bool {
					// 型と読まれ得る葉かの返戻
					return Syntax.Is(Name, Wanted);
				}
			);
		}

		/**
		 * 比較の `<` と `>` の間に在っても型引数の並びと読まれ得るトークンかの判定関数
		 * 文法の表が認める名前・リテラルは型とも読み，呼出・添字の括弧と，型に現れない演算子・語は読まない
		 * 固定の文法の部品又は規則の表に対し O(1)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Leaf トークン
		 * @return 型引数の並びと読まれ得るなら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static bool IsTypeArgPart(const View &Syntax, const NodeId Leaf) {
			const NodeId Parent = Syntax.GetParentOf(Leaf);
			// 型に現れない，名前で表す中置の演算の部品の返戻
			if(Syntax.Is(Parent, Role::NamedInfixCall)) return false;
			// 型と読まれ得る名前・リテラルと基本型の語の返戻
			if(Syntax.Is(Parent, Role::PrimitiveType) || IsTypeArgName(Syntax, Leaf)) return true;
			// 呼出と添字の実引数を囲む括弧の返戻
			if(Syntax.IsTokenRole(Leaf, Role::OpeningBracketLead) && Syntax.Is(Parent, Role::ValArgs)) return false;
			const std::unordered_set<std::string_view> &Parts = Syntax.GetRules().TypeArgPartTokens;
			// 呼出の実引数を囲まない括弧の返戻
			if(Syntax.IsTokenRole(Leaf, Role::OpeningParenToken) && !Syntax.Is(Parent, Role::TypeArgLookalikeSlot)) return !Parts.empty();
			// 型に現れない記号と語の返戻
			if(!Parts.contains(Syntax.GetLexemeOf(Leaf))) return false;
			const NodeId Prev = Syntax.GetPrevSibling(Leaf);
			if(Syntax.IsTokenRole(Leaf, Role::FatArrowToken)) {
				const NodeId Param = Syntax.GetNamedChildCount(Prev) == 1 ? Syntax.GetNamedChild(Prev, 0) : NoNode;
				// 括弧で始まり，名前１つの省略形へ換えない仮引数の並びの後の矢印（関数の型とも読む）かの返戻
				return Syntax.IsTokenRole(Syntax.GetChild(Prev, 0), Role::OpeningParenToken) &&
				(Param == NoNode || Syntax.GetFirstEdge(Param).Leaf != Syntax.GetLastEdge(Param).Leaf);
			}
			// 前に被演算子を持つ符号・乗算の記号と，三項の記号・実引数のラベルのコロンを除いた結果の返戻
			return !(
				Prev != NoNode && (Syntax.IsTokenRole(Leaf, Role::AsteriskToken) || Syntax.IsTokenRole(Leaf, Role::NumericSignToken)) ||
				Syntax.Is(Parent, Role::TernaryExpr) || Syntax.IsTokenRole(Leaf, Role::ColonToken) && Syntax.Is(Parent, Role::ValArg)
			);
		}

		/**
		 * 型の修飾とも読む語の呼出の接尾辞かの判定関数
		 * 処理系は，型の並びの中の此の呼出の実引数をエラー回復で読み，後の比較の `>` 迄を型引数の並びと読み得る
		 * 呼出の対象の深さ D に対し期待値 O(D)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Node 調べるノード
		 * @return 中身だけで型引数と読む文法の，型の修飾とも読む語１つを型引数を付けずに呼び出す接尾辞なら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static bool IsTypeModifierCall(const View &Syntax, const NodeId Node) {
			// 呼出でないノードと，中身だけで型引数と読まない文法の返戻
			if(!Syntax.GetRules().HasContentOnlyTypeArgs || !Syntax.Is(Node, Role::CallSuffix)) return false;
			const NodeId Callee = Syntax.GetPrevSibling(Node);
			// 名前１つを，実引数の並びだけで呼び出すかの返戻
			return Syntax.Is(Callee, Role::IdentifierLeafLike) && Syntax.Is(Syntax.GetChild(Node, 0), Role::ValArgs) &&
			Syntax.GetRules().TypeArgPartTokens.contains(Syntax.GetLexemeOf(Syntax.GetFirstEdge(Callee).Leaf));
		}

		/**
		 * 処理系が，関数の型の仮引数の並びとして，エラー回復で読み終える式の括弧かの判定関数
		 * 中身だけで型引数と読む文法の処理系は，仮引数の先頭に在る型でないトークン１つを読み飛ばし，型の直後の名前と `in` を次の仮引数の始まりと読む
		 * 仮引数１つの括弧は型の括弧と読む為に含めない
		 * 括弧の中のトークンの数 N に対し O(N)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Group 調べるノード
		 * @return ２つ以上の仮引数と読み終えるなら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static bool IsRecoveredParamGroup(const View &Syntax, const NodeId Group) {
			// 中身だけで型引数と読まない文法と，式の括弧でないノードの返戻
			if(!Syntax.GetRules().HasContentOnlyTypeArgs || !Syntax.Is(Group, Role::GroupingParen)) return false;
			const NodeId Close = Syntax.GetChild(Group, Syntax.GetChildCount(Group) - 1);
			NodeId Token = Syntax.GetChild(Group, 0);
			uint32_t ParamCount = 0;
			// 仮引数の先頭か，修飾名の点の後か，名前の直後か
			bool IsLead = true, IsJoined = false, IsAfterName = false;
			while(true) {
				// 次のトークンへの移動（アノテーションとリテラルは１つのトークンとして読む）
				while(Syntax.GetNextSibling(Token) == NoNode) Token = Syntax.GetParentOf(Token);
				Token = Syntax.GetNextSibling(Token);
				while(!Syntax.Is(Token, Role::Annotation) && !Syntax.Is(Token, Role::SrcLeaf) && Syntax.GetChildCount(Token)) {
					Token = Syntax.GetChild(Token, 0);
				}
				// 閉じに達した事の返戻
				if(Token == Close) return ParamCount > 1;
				if(IsLead && Syntax.Is(Token, Role::Annotation)) continue;
				if(IsTypeArgName(Syntax, Token)) {
					ParamCount += !IsJoined;
					IsLead = IsJoined = false;
					IsAfterName = true;
					continue;
				}
				if(!IsJoined && Syntax.IsWord(Token, Word::In)) IsLead = true;
				else if(IsAfterName && Syntax.IsTokenRole(Token, Role::DotToken)) IsJoined = true;
				else if(IsLead && !Syntax.IsTokenRole(Token, Role::OpeningBracketLead) && !Syntax.Is(Token, Role::StrLikeAll)) {
					++ParamCount;
					IsLead = false;
				// 仮引数の並びとして読み進めれないトークンの返戻
				} else if(!IsAfterName || !Syntax.IsTokenRole(Token, Role::OptionalAccessToken)) return false;
				IsAfterName = false;
			}
		}

		/**
		 * 端のトークンの属する囲みが，中身に依らず型引数の要素と読まれるかの判定関数
		 * 関数の型の仮引数の並び，入れ子の型引数の並び，処理系がエラー回復で読み終える括弧と，型引数に式を取る文法の波括弧を囲みとする
		 * 回復で読む括弧の中のトークンの数 N に対し O(N)，其の他は固定の文法の部品に対し O(1)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Leaf 囲みの最初又は最後のトークン
		 * @return 中身を飛ばして読めるなら `true`
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static bool IsTypeArgGroup(const View &Syntax, const NodeId Leaf) {
			const NodeId Parent = Syntax.GetParentOf(Leaf);
			// 中身に依らず要素と読む囲みかの返戻
			return Syntax.Is(Parent, Role::ParamContainer) || Syntax.Is(Parent, Role::AngleBracketList) ||
			IsRecoveredParamGroup(Syntax, Parent) || !Syntax.GetRules().TypeArgOperatorTokens.empty() &&
			(Syntax.IsTokenRole(Leaf, Role::OpeningBraceToken) || Syntax.IsTokenRole(Leaf, Role::ClosingBraceToken));
		}

		/**
		 * トークンの前の，型引数の並びの開きと読まれ得る比較の `<` の取得関数（整形仕様 6.4.1，行分割仕様 1.3）
		 * 型引数の並びと読まれ得るトークンだけを遡り，閉じた括弧の中の `<` は開きと読まない
		 * 遡るトークンの数 N と祖先深度 H に対し O(N + H)
		 * @param Syntax 構文モデル又は括弧の照会の読取口
		 * @param Leaf トークン
		 * @param CanLeaveOpen 閉じの無い括弧も型引数の並びと読まれ得るか（TypeScript の処理系は，閉じの欠けた型の後の `>` 迄を型引数と読む）
		 * @param Passed 遡った括弧の外のトークンを後ろから順に加える列（無ければ加えない）
		 * @return 開きと読まれ得る `<`（無ければ `NoNode`）
		 * @throws std::bad_alloc 括弧の照会の依存のメモリーを確保出来ない場合
		 */
		template<class View> static NodeId GetTypeArgOpen(
			const View &Syntax,
			const NodeId Leaf,
			const bool CanLeaveOpen,
			std::vector<NodeId> *const Passed = nullptr
		) {
			const std::unordered_set<std::string_view> &Operators = Syntax.GetRules().TypeArgOperatorTokens;
			// 処理系がエラー回復で読み終える括弧の後で，欠けた矢印と型の代わりに読み飛ばすトークンかの判定
			const auto IsSkipped = [&Syntax](NodeId Node) -> bool {
				for(uint8_t Step = 0; Syntax.GetRules().HasContentOnlyTypeArgs && Step < 2; ++Step) { // 矢印と型の２つ
					while(Node != NoNode && Syntax.GetPrevSibling(Node) == NoNode) Node = Syntax.GetParentOf(Node);
					// 前のトークンの無い事の返戻
					if(Node == NoNode) return false;
					Node = Syntax.GetLastEdge(Syntax.GetPrevSibling(Node)).Leaf;
					// 回復で読み終える括弧の閉じに達した事の返戻
					if(Syntax.IsTokenRole(Node, Role::ClosingParenToken) && IsRecoveredParamGroup(Syntax, Syntax.GetParentOf(Node))) return true;
				}
				// 読み飛ばさない事の返戻
				return false;
			};
			uint32_t Depth = 0;
			NodeId Token = Leaf;
			while(true) {
				// 前のトークンへの移動
				while(Token != NoNode && Syntax.GetPrevSibling(Token) == NoNode) Token = Syntax.GetParentOf(Token);
				// 前のトークンの無い場合の返戻
				if(Token == NoNode) return NoNode;
				Token = Syntax.GetPrevSibling(Token);
				// アノテーションは中身に依らず型の前にも置ける為，１つのトークンとして読み飛ばす
				while(!Syntax.Is(Token, Role::Annotation) && Syntax.GetChildCount(Token)) {
					Token = Syntax.GetChild(Token, Syntax.GetChildCount(Token) - 1);
				}
				if(Syntax.Is(Token, Role::Annotation)) continue;
				const NodeId Parent = Syntax.GetParentOf(Token);
				if(
					Syntax.IsTokenRole(Token, Role::LessThanToken) && Syntax.Is(Parent, Role::BinaryExpr) &&
					!(Depth && IsTypeArgPart(Syntax, Token))
				// 括弧で隠れず，値と確定した名前の後でもない `<` の返戻
				) return Depth || Syntax.GetNode(Parent).Facts.Has(ConstraintKind::ValueSequence) ? NoNode : Token;
				if(Syntax.GetNextSibling(Token) == NoNode && IsTypeArgGroup(Syntax, Token)) {
					Token = Syntax.GetChild(Parent, 0);
					if(Passed && !Depth) Passed->push_back(Token);
					continue;
				}
				const bool IsOpening = Syntax.IsTokenRole(Token, Role::OpeningBracketLead);
				// 並びの外側の括弧の開きに達した事と，型引数の並びと読まれないトークンの返戻（閉じの欠けた型は，中の呼出の括弧も読み飛ばされ，代入の式は，括弧で囲まない限り型引数に為らない）
				if(
					!CanLeaveOpen && IsOpening && !Depth || !IsTypeArgPart(Syntax, Token) && !(CanLeaveOpen && IsOpening && Depth) &&
					(!Operators.contains(Syntax.GetLexemeOf(Token)) || !Depth && Syntax.IsTokenRole(Token, Role::AssignmentToken)) &&
					!IsSkipped(Token)
				) return NoNode;
				if(IsOpening && Depth) --Depth;
				else if(Syntax.IsTokenRole(Token, Role::ClosingBracketLead)) ++Depth;
				if(Passed && !Depth) Passed->push_back(Token);
			}
		}

		// 構文事実の照会
		size_t GetNodeCount() const; // ノード表の大きさの取得関数（除いたノードを含む）
		std::span<const NodeId> GetChildrenOf(const NodeId Id) const; // 子の並びの取得関数
		bool IsNamed(const NodeId Id) const; // 名前付のノードかの判定関数
		bool Is(const NodeId Id, const Role Wanted) const; // 役割を持つノードかの判定関数
		bool IsAny(const NodeId Id, const std::initializer_list<Role> Wanted) const; // 何れかの役割を持つノードかの判定関数
		bool IsErrorFragment(const NodeId Id) const; // 境界を確定出来ないエラー領域の断片かの判定関数
		bool HasOpenStart(const NodeId Id) const; // 前の兄弟と結び付き得る為に，始まりを確定出来ない文・宣言かの判定関数
		uint64_t GetFieldBit(const ChildRole Role) const; // 子の役割のビットの取得関数
		const SyntaxNode &GetNode(const NodeId Id) const; // ノードの取得関数
		/**
		 * ========== ノード・トークン・構文事実の取得 ==========
		 */
		std::string_view GetLexemeOf(const NodeId Id) const; // トークンのテキストの取得関数（ノードが無ければ空）
		NodeId GetParentOf(const NodeId Id) const; // 親の取得関数
		NodeId GetChild(const NodeId Id, const uint32_t Idx) const; // 子の取得関数
		NodeId GetFieldChild(const NodeId Id, const ChildRole Role) const; // 役割を持つ子の取得関数
		bool IsWord(const NodeId Id, const Word Meaning) const; // 投影又は生成で確定した語の意味の判定関数
		bool HasWordChild(const NodeId Id, const Word Meaning) const; // 語の意味の綴りの無名の子を持つかの判定関数
		// 正規化の規則・制御の流れ・シグネチャ・コメント
		NodeId GetFirstNamedChildWithRole(const NodeId Id, const Role Desired) const; // 役割を持つ最初の名前付の子の取得関数
		std::pair<uint64_t, uint64_t> GetOrderRange(const NodeId Node) const; // 現在の構文順の共有区間の取得関数
		bool HasNodeWithin(const NodeId Ancestor, const NodeId Node) const; // ノードが部分木に含まれるかの判定関数
		uint32_t GetContentChildCount(const NodeId Id) const; // 無名の空文も含む内容子数の取得関数
		NodeId GetFirstContentChild(const NodeId Id) const; // 無名の空文も含む最初の内容子の取得関数
		NodeId GetLastContentChild(const NodeId Id) const; // 無名の空文も含む最後の内容子の取得関数
		uint32_t GetNamedChildCount(const NodeId Id) const; // 名前付の子の数の取得関数
		NodeId GetNamedChild(const NodeId Id, const uint32_t Idx) const; // 名前付の子の取得関数
		bool HasField(const NodeId Id, const ChildRole Role) const; // 親の中の子の役割の判定関数
		const SyntaxRules &GetRules() const; // 文法の構文・意味の固定の定義の取得関数
		bool IsSelectorFormula(const NodeId Id) const; // セレクターの実引数の `An+B` かの判定関数

		/**
		 * 二項の構文と其の祖先がセレクターの実引数の `An+B` を成すかの判定関数（トークン間空白仕様 3.3）
		 * 解析した木と構文モデルの両方が，同じ定義を読む
		 * O(1)
		 * @tparam Tree 役割を照会出来る木の型
		 * @tparam Node 木のノードの型
		 * @param Src 照会する木
		 * @param Formula 判定するノード
		 * @param Args 其の親
		 * @param Host 親の親
		 * @return セレクターの実引数の直下の二項の構文なら `true`
		 */
		template<typename Tree, typename Node> static bool IsSelectorFormula(
			const Tree &Src,
			const Node Formula,
			const Node Args,
			const Node Host
		) {
			// 二項の構文が，セレクターを持つ構文の実引数の直下に在るかの返戻
			return Src.Is(Formula, Role::BinaryOperation) && Src.Is(Args, Role::CallArgs) && Src.Is(Host, Role::SelectorHost);
		}

		bool IsInSpacedInfixScope(const NodeId Id) const; // 中置の字の規則が及ぶ位置かの判定関数
		bool IsSpacedInfixSeparator(const NodeId Parent, const uint32_t Idx) const; // 演算子に接するコメントを其の位置に保つ境界かの判定関数
		NodeId GetPrevSibling(const NodeId Id) const; // 前の兄弟の取得関数
		NodeId GetNextSibling(const NodeId Id) const; // 後の兄弟の取得関数
		bool IsTokenRole(const NodeId Id, const Role Wanted) const; // 実際の綴りのトークンの役割の判定関数
		const CanonicalForm *GetFormOf(const NodeId Id, const FormOperation Operation) const; // ノードの生成形式の取得関数
		FormPart GetGenerationPartOf(const NodeId Id) const; // 現存ノードの種別と空行比較を保持する生成部品の取得関数
		std::string GetText(const NodeId Id) const; // 部分木のトークンのテキストを区切無で繋いだテキストの取得関数
		NodeId GetLastNamedChild(const NodeId Id) const; // 最後の名前付の子の取得関数
		BindingSyntax GetBindingSyntax(const NodeId Node) const; // 固定の構造と現在の名前のフィールドから束縛の役割を取得する関数
		bool IsComparisonName(const NodeId Id) const; // 比較名を記録・照会する名前の役割又は宣言の直接の名前かの判定関数
		uint32_t GetCmpNameIdx(const NodeId Id) const; // 比較用の名前番号の取得関数
		std::string_view GetCmpNameView(const NodeId Id) const; // 比較用の名前の所有テキスト参照の取得関数
		LexicalEdge GetFirstEdge(const NodeId Id) const; // 部分木の最初のトークンと字の取得関数
		LexicalEdge GetLastEdge(const NodeId Id) const; // 部分木の最後のトークンと字の取得関数
		bool IsEdgeCharRole(const LexicalEdge &Edge, const Role Wanted) const; // 部分木の端の文字の文字の接続の役割の判定関数
		bool IsEdgeRole(const LexicalEdge &Edge, const Role Wanted) const; // 部分木の端のトークンの役割の判定関数
		NodeId GetRoot() const; // 根の取得関数
		const FormPart &GetDefFor(const GeneratedNode &Generated) const; // 生成するノードの種別と構文事実の定義の取得関数
		BindingValSrc GetBindingValSrc(const BindingFact &Binding) const; // 現在の束縛の値の供給と非定数性の取得関数
		BindingFact GetBindingFact(const NodeId Name) const; // 現在の構造の束縛の取得関数（値で返戻し，書換後にも参照を残さない）
		BindingFact GetBindingFact(const NodeId Name, const std::string_view Member, const bool IsGlobal = false) const; // 束縛と修飾した呼出の供給元の取得関数

		BindingSourceName GetBindingSourceName(
			const NodeId Head,
			const std::string_view Member,
			const bool IsGlobal,
			const std::optional<Word> Meaning
		) const; // 先頭名と修飾から供給元の完全名を求める取得関数

		BindingIntroduction GetBindingIntroduction(const NodeId Name) const; // 名前の導入・名前空間・未確定性だけの取得関数
		bool HasBindingWrite(const NodeId Name) const; // 束縛への再代入又は未確定な作用の有無の判定関数
		bool HasBindingRef(const NodeId Name) const; // 導入以外の束縛の利用又は未確定な作用の有無の判定関数
		std::vector<NodeId> GetBindingNames(const NodeId Pattern, bool *const IsUncertain = nullptr) const; // パターンの導入・代入名だけの取得関数
		bool IsInsertedNode(const NodeId Id) const; // 原文のノードを含まない生成部分木かの判定関数
		bool IsRemovedNode(const NodeId Id) const; // 除いたノードかの判定関数
		void ReleaseOrderWork() const; // 中間表現の構築を終えた後の順序の修復の作業列の解放関数
		std::span<const NodeId> GetNodesWith(const Role Wanted) const; // 役割を持つノードの候補の取得関数
		const OwnedRegion *GetRegionOf(const NodeId Id) const; // 所有領域の取得関数
		const SyntaxModel *GetRegionSyntaxOf(const NodeId Id) const; // 所有領域の子の構文の取得関数
		std::vector<NodeId> GetEmbedOwners(const size_t Count) const; // 埋込内容を所有する要素のドキュメント順の表の取得関数
		bool IsBuiltinArithmeticType(const NodeId Id) const; // 予約語から組込の算術型を確認する判定関数
		bool IsLeadingErrorFragment(const NodeId Id) const; // 後続の宣言の前置の語だけを保護した断片かの判定関数
		uint32_t GetChildCount(const NodeId Id) const; // 子の数の取得関数
		NodeId GetLastStmt(const NodeId Id) const; // 文の並びの最後の文の取得関数
		NodeId GetPrevNamedSibling(const NodeId Id) const; // 前の名前付の兄弟の取得関数
		NodeId GetNextNamedSibling(const NodeId Id) const; // 後の名前付の兄弟の取得関数
		NodeId GetFollowingOf(const NodeId Id) const; // 構文の順でノードの後に続く物（要素の区切を飛ばす）の取得関数
		NodeId GetKeptFrom(NodeId Id) const; // 原文の順で番号の位置から後に残る最初のノードの番号の取得関数
		AnchorTarget GetBoundaryAfter(const NodeId Token, const AnchorTarget Default) const; // 除くトークンの前の独立コメントの行先の取得関数
		bool HasTokenChild(const NodeId Id, const std::string_view Token) const; // 指定のテキストの無名の子を持つかの判定関数
		bool HasTokenRoleChild(const NodeId Id, const Role Wanted) const; // 指定の役割の無名の子を持つかの判定関数
		bool IsBracedBody(const NodeId Node) const; // 波括弧で包んだ文のブロックかの判定関数
		bool IsEnumDeclsLeadToken(const NodeId Id) const; // 列挙子の並びを終えるトークンかの判定関数
		bool ShouldSeparateBeforeClose(const NodeId Id) const; // 空の本体を閉じの語と同じ行へ畳むと構文エラーに為るかの判定関数
		bool IsBranchValUsed(const NodeId Node) const; // １対象の値の利用位置の判定関数
		bool IsValUnusedCtx(const NodeId Node, const NodeId Parent) const; // 値を使わない文又は反復の更新フィールドかの判定関数
		bool HasAwaitLead(NodeId Id) const; // 先頭の語を待機の演算子とも読める後置の式かの判定関数
		std::optional<CommaDecl> GetCommaDeclOf(const NodeId Node, const bool NeedsKey = true) const; // カンマで並べる宣言の部品の取得関数
		bool HasUncertainDeclarator(const CommaDecl &Decl) const; // 最初の宣言子の名前を，未展開のマクロと区別出来ない宣言かの判定関数
		bool HasInseparableDeclarator(const CommaDecl &Decl) const; // 別の宣言へ分けると宣言と読めない宣言子を持つかの判定関数（整形仕様 6.7）
		std::vector<NodeId> GetInheritedTypesOf(const DeclList &List) const; // 宣言子毎の後続から借りる型注釈の取得関数（整形仕様 6.7）
		GeneratedNode CopyOf(const NodeId Target) const; // 部分木のコピーの生成ノードの取得関数
		void RemapGeneratedBoundaries(GeneratedNode &Generated) const; // 残る子の隣接に従う境界の組直関数
		bool IsBefore(const NodeId Lhs, const NodeId Rhs) const; // 構文の順で前に在るかの判定関数
		NodeId GetIfConsequence(const NodeId Id) const; // 分岐の真枝の取得関数
		bool IsIfConsequence(const NodeId Id) const; // 親の中の真枝かの判定関数
		std::vector<NodeId> GetBranchedConsequences(const NodeId Id, std::vector<NodeId> *const Hosts = nullptr) const; // 条件付前処理の枝の中の真枝の取得関数
		NodeId GetConstructOf(NodeId Id) const; // 条件付前処理の枝を囲む構文の取得関数
		NameSpelling GetNameSpellingOf(const NodeId Id) const; // 名前のテキストの事実の取得関数
		std::string GetCmpName(const NodeId Id) const; // 投影済の識別子の比較用の名前の取得関数
		unsigned char GetFirstChar(const NodeId Id) const; // 部分木の最初の字の取得関数
		unsigned char GetLastChar(const NodeId Id) const; // 部分木の最後の字の取得関数
		bool DoesEndWithLineComment(const NodeId Id) const; // 後のトークンとの間に行の終わりを要する構文かの判定関数
		bool HasLastTokenRole(const NodeId Id, const Role Wanted) const; // 部分木の最後のトークンの役割の判定関数
		int GetBracketLeadDelta(const NodeId Id) const; // 括弧を開閉するトークンの深さの変化の取得関数
		void BuildRoleIdx(const RoleSet &WantedRoles); // 必要な役割だけの正規化のインデックスの構築関数
		void BuildRoleIdx(); // 全役割のインデックスの構築関数
		void ReleaseRoleIdx(); // 正規化の役割インデックスの解放関数
		void BuildFollowingIdx(); // 構文の順でノード毎の後に続く物のインデックスの構築関数
		void ReleaseFacts(); // 正規化後の共有事実の解放関数
		RewriteTrace Apply(const RewritePlan &Plan); // 書換の計画の適用関数

		SyntaxModel(const SyntaxRules &Def, const uint64_t Mask); // 規則と子の役割を保持する構文モデルの生成関数
	};

	// 初期値の並びの評価順に関わる事実（呼出・受信・二項論理演算の順だけが定まり，其れ等と他の値の読取の順は定まらない）
	struct EvaluationOrderUse {
		bool HasEvent = false; // 呼出又は受信を含むか
		bool HasRead = false; // 呼出又は受信に依って変わり得る値を読むか

		/**
		 * １つの並びへ纏めても評価順が変わらないかの判定関数
		 * @param Other 他方の初期値の事実
		 * @return 一方の呼出・受信と他方の変わり得る値の読取が並ばなければ `true`
		 */
		constexpr bool CanShareList(const EvaluationOrderUse &Other) const {
			// 順の定まらない組が無い事の返戻
			return !(HasEvent && Other.HasRead || HasRead && Other.HasEvent);
		}
	};

	// 部分木が比較名の識別子を含むかの照会（大きな部分木だけを前順の位置の表で引き，構文を変えない間だけ共有する）
	class NameReferenceIndex {
	private:

		std::vector<uint32_t> SubtreeBegins{}; // ノード毎の前順の区間の始まり
		std::vector<uint32_t> SubtreeEnds{}; // ノード毎の前順の区間の終わり
		std::vector<std::pair<uint32_t, uint32_t>> IdentifierPositions{}; // 比較名毎の識別子の前順の位置（比較名・位置の昇順）
		std::unordered_map<NodeId, std::unordered_set<NodeId>> ExposedDecls{}; // 最外の関数毎の，束縛への代入以外で値が変わり得る宣言
		std::unordered_map<NodeId, NodeId> UnderlyingTypes{}; // 型の宣言毎の，要素・フィールドを書いた型の構文（確定出来なければ `NoNode`）
		std::optional<std::unordered_map<uint32_t, NodeId>> SoleDecls{}; // 比較名毎の，ファイルの中で唯一の導入名（最初の照会迄は無く，複数の導入が在る名前は番兵）
		NodeId GetSoleDecl(const SyntaxModel &Syntax, const NodeId Name); // 型の名前が指す最上位の宣言の取得関数
		NodeId GetUnderlyingType(const SyntaxModel &Syntax, NodeId Type); // 入力の型の宣言を辿った型の構文の取得関数
		bool IsStructLiteral(const SyntaxModel &Syntax, const NodeId Literal); // 複合値の並びが構造体の値かの判定関数
		bool IsFixedDuringCall(const SyntaxModel &Syntax, const NodeId Name, const NodeId Function); // 名前の値が式の中の呼出で変わらないかの判定関数

	public:

		bool HasReference(const SyntaxModel &Syntax, const NodeId Host, const std::unordered_set<uint32_t> &Names); // 部分木が名前の識別子を含むかの判定関数
		EvaluationOrderUse GetOrderUse(const SyntaxModel &Syntax, const NodeId Host); // 初期値の評価順に関わる事実の取得関数
	};
} // namespace Core
