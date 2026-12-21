#include "SyntaxModel.hpp"
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <utility>

// 生成するノードの子の並びの所有（再帰する型の並びの実体を此の翻訳単位だけに置く）
namespace Core {
	/**
	 * 先頭の子の取得関数
	 * O(1)
	 * @return 先頭の子（空なら末尾の後と等しい）
	 */
	const GeneratedNode *GeneratedChildren::begin() const {
		// 先頭の子の返戻
		return Items.data();
	}

	/**
	 * 末尾の子の後の取得関数
	 * O(1)
	 * @return 末尾の子の後
	 */
	const GeneratedNode *GeneratedChildren::end() const {
		// 末尾の子の後の返戻
		return Items.data() + Items.size();
	}

	/**
	 * 子の数の取得関数
	 * O(1)
	 * @return 子の数
	 */
	size_t GeneratedChildren::GetSize() const {
		// 子の数の返戻
		return Items.size();
	}

	/**
	 * 子を持たないかの判定関数
	 * O(1)
	 * @return 子を持たないか
	 */
	bool GeneratedChildren::IsEmpty() const {
		// 子の有無の返戻
		return Items.empty();
	}

	/**
	 * 変更する先頭の子の取得関数
	 * O(1)
	 * @return 先頭の子（空なら末尾の後と等しい）
	 */
	GeneratedNode *GeneratedChildren::begin() {
		// 先頭の子の返戻
		return Items.data();
	}

	/**
	 * 変更する末尾の子の後の取得関数
	 * O(1)
	 * @return 末尾の子の後
	 */
	GeneratedNode *GeneratedChildren::end() {
		// 末尾の子の後の返戻
		return Items.data() + Items.size();
	}

	/**
	 * 子のコピーの追加関数
	 * 償却 O(1) と子の部分木の大きさ S に対し O(S)
	 * @param Child 末尾へ加える子
	 * @return 加えた子
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	GeneratedNode &GeneratedChildren::Add(const GeneratedNode &Child) {
		// 末尾へ加えたコピーの返戻
		return Items.emplace_back(Child);
	}

	/**
	 * 子の追加関数
	 * 償却 O(1)
	 * @param Child 末尾へ移す子
	 * @return 加えた子
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	GeneratedNode &GeneratedChildren::Add(GeneratedNode &&Child) {
		// 末尾へ移した子の返戻
		return Items.emplace_back(std::move(Child));
	}

	/**
	 * 子の挿入関数
	 * 子の数 N に対し O(N)
	 * @param Idx 挿入する位置（子の数以下）
	 * @param Child 挿入する子
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	void GeneratedChildren::Insert(const size_t Idx, GeneratedNode &&Child) {
		// 指定の位置への移動
		Items.insert(Items.begin() + static_cast<std::ptrdiff_t>(Idx), std::move(Child));
		// 終了
		return;
	}

	/**
	 * 子の並びの挿入関数
	 * 子の数 N と挿入する子の数 M に対し O(N + M)
	 * @param Idx 挿入する位置（子の数以下）
	 * @param Children 組み立てる順に挿入する子
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	void GeneratedChildren::Insert(const size_t Idx, GeneratedChildren &&Children) {
		// 指定の位置への全ての子の移動
		Items.insert(
			Items.begin() + static_cast<std::ptrdiff_t>(Idx),
			std::make_move_iterator(Children.Items.begin()),
			std::make_move_iterator(Children.Items.end())
		);
		// 終了
		return;
	}

	/**
	 * 子の領域の確保関数
	 * 子の数 N と確保する数 C に対し O(N + C)
	 * @param Count 確保する子の数
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 確保する数が上限を超える場合
	 */
	void GeneratedChildren::Reserve(const size_t Count) {
		// 領域の確保
		Items.reserve(Count);
		// 終了
		return;
	}

	/**
	 * 子の取得演算子
	 * O(1)
	 * @param Idx 子の位置（子の数未満）
	 * @return 子
	 */
	const GeneratedNode &GeneratedChildren::operator[](const size_t Idx) const {
		// 子の返戻
		return Items[Idx];
	}

	/**
	 * 変更する子の取得演算子
	 * O(1)
	 * @param Idx 子の位置（子の数未満）
	 * @return 子
	 */
	GeneratedNode &GeneratedChildren::operator[](const size_t Idx) {
		// 子の返戻
		return Items[Idx];
	}

	/**
	 * コピー代入演算子
	 * コピーする部分木と破棄する部分木の大きさの和 S に対し O(S)
	 * @param Other コピーする子の並び
	 * @return 自身
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	GeneratedChildren &GeneratedChildren::operator=(const GeneratedChildren &Other) {
		// 子のコピー
		Items = Other.Items;
		// 自身の返戻
		return *this;
	}

	/**
	 * ムーブ代入演算子
	 * 破棄する部分木の大きさ S に対し O(S)
	 * @param Other 移す子の並び
	 * @return 自身
	 */
	GeneratedChildren &GeneratedChildren::operator=(GeneratedChildren &&Other) noexcept {
		// 子の移動
		Items = std::move(Other.Items);
		// 自身の返戻
		return *this;
	}

	/**
	 * コンストラクター（組み立てる順の子のコピー）
	 * コピーする部分木の大きさの和 S に対し O(S)
	 * @param Children 組み立てる順の子
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	GeneratedChildren::GeneratedChildren(const std::initializer_list<GeneratedNode> Children) : Items(Children) {}
	/**
	 * コピーコンストラクター
	 * コピーする部分木の大きさの和 S に対し O(S)
	 * @param Other コピーする子の並び
	 * @throws std::bad_alloc 子の領域を確保出来ない場合
	 * @throws std::length_error 子の数が上限を超える場合
	 */
	GeneratedChildren::GeneratedChildren(const GeneratedChildren &Other) : Items(Other.Items) {}
	/**
	 * ムーブコンストラクター
	 * O(1)
	 * @param Other 移す子の並び
	 */
	GeneratedChildren::GeneratedChildren(GeneratedChildren &&Other) noexcept : Items(std::move(Other.Items)) {}
	// コンストラクター（空）
	GeneratedChildren::GeneratedChildren() = default;
	// デストラクター
	GeneratedChildren::~GeneratedChildren() = default;
} // namespace Core
