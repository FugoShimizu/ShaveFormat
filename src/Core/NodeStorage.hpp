#pragma once

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace Core {
	// 共有メモリー内の範囲の管理情報（空の範囲は所有者毎に共有する）
	struct alignas(std::max_align_t) NodeStorage {
		std::pmr::memory_resource *Memory; // 範囲を保持するリソース
		size_t Capacity; // 管理情報の直後に確保した要素数
	};

	/**
	 * システムのメモリーを使う空の共有記録の取得関数
	 * 所有者の無い一時の範囲・記録が確保先として共有する
	 * @return システムのメモリーを使う共有記録
	 */
	inline NodeStorage *GetSystemStorage() {
		static NodeStorage Empty{std::pmr::new_delete_resource(), 0};
		// 結果の返戻
		return &Empty;
	}

	// 値を持つノードだけが所有し，コピーで独立する側表の記録（格納先のモデルのメモリーから確保し，モデルと共に纏めて解放する）
	template<class T> class NodeRecord {
	private:

		NodeStorage *Storage; // 記録の管理情報（`Capacity` は０なら確保先だけを示す共有記録，１なら値を持つ領域，２なら値を破棄した領域）

		/**
		 * 管理情報の直後の値の取得関数
		 * @return 値の格納先
		 */
		T *GetValue() const noexcept {
			return std::launder(reinterpret_cast<T *>(Storage + 1));
		} // 値の格納先の返戻

		/**
		 * 領域を其の儘引き継げるかの判定関数
		 * 同じメモリーの領域と，個別に解放するシステムのメモリーの領域は，別の所有者の破棄に依らず生存する
		 * @param Memory 引き継ぐ先のメモリー
		 * @return 領域を奪って良ければ true
		 */
		bool CanAdopt(const std::pmr::memory_resource *const Memory) const noexcept {
			return Storage->Memory == Memory || Storage->Memory == GetSystemStorage()->Memory;
		} // 判定の返戻

		/**
		 * 値の生成関数
		 * 値を破棄した領域が在れば其処へ，無ければ確保先から新しい領域を確保して生成してから旧い領域と入れ替える
		 * `T` の生成が送出する例外は其の儘呼出元へ伝え，記録は変えない
		 * @param Values `T` のコンストラクターの実引数
		 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		template<class ...Args> void Emplace(Args &&...Values) {
			static_assert(alignof(T) <= alignof(NodeStorage));
			// 値を破棄した領域の再使用
			if(Storage->Capacity == 2) {
				::new (static_cast<void *>(Storage + 1)) T(std::forward<Args>(Values)...);
				Storage->Capacity = 1;
				// 終了
				return;
			}
			std::pmr::memory_resource *const Memory = Storage->Memory;
			void *const Block = Memory->allocate(sizeof(NodeStorage) + sizeof(T), alignof(NodeStorage));
			try {
				::new (static_cast<NodeStorage *>(Block) + 1) T(std::forward<Args>(Values)...);
			} catch(...) {
				Memory->deallocate(Block, sizeof(NodeStorage) + sizeof(T), alignof(NodeStorage));
				throw;
			}
			Release();
			Storage = ::new (Block) NodeStorage{Memory, 1};
			// 終了
			return;
		}

		/**
		 * 値の破棄関数
		 * 領域は確保先と共に保ち，次の生成で再使用する
		 */
		void Reset() noexcept {
			if(Storage->Capacity == 1) {
				GetValue()->~T();
				Storage->Capacity = 2;
			}
			// 終了
			return;
		}

		/**
		 * 所有する領域の解放関数
		 */
		void Release() noexcept {
			Reset();
			if(Storage->Capacity) Storage->Memory->deallocate(Storage, sizeof(NodeStorage) + sizeof(T), alignof(NodeStorage));
			// 終了
			return;
		}

	public:

		/**
		 * 記録の取得関数
		 * `T` の既定生成が送出する例外は其の儘呼出元へ伝える
		 * @return 所有する記録又は変更不能な既定値
		 */
		const T &Get() const {
			static const T Empty;
			// 結果の返戻
			return Storage->Capacity == 1 ? *GetValue() : Empty;
		}

		/**
		 * 編集する記録の取得関数
		 * `T` の既定生成が送出する例外は其の儘呼出元へ伝える
		 * @return 独立して所有する記録
		 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		T &Edit() {
			if(Storage->Capacity != 1) {
				// 確保先のメモリーを受ける値は，其の内部の確保も同じメモリーから行う
				if constexpr(std::is_constructible_v<T, std::pmr::memory_resource *>) Emplace(Storage->Memory);
				else Emplace();
			}
			// 結果の返戻
			return *GetValue();
		}

		/**
		 * 記録の確保先の設定関数
		 * 以後の確保を格納先のメモリーから行い，別の所有者のメモリーの領域に在る値は格納先のメモリーで作った値へ移動代入する（値の中のコンテナーも格納先のメモリーへ移る）
		 * `T` の移動が送出する例外は其の儘呼出元へ伝え，記録は変えない
		 * @param Empty 格納先の空の共有記録
		 * @throws std::bad_alloc 記録のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		void UseStorage(NodeStorage *const Empty) {
			if(Storage->Capacity == 1 && !CanAdopt(Empty->Memory)) {
				// 値を格納先のメモリーの新しい領域へ移し，旧い領域を返す
				NodeRecord Moved(Empty); // 格納先のメモリーへ移した値
				Moved.Edit() = std::move(*GetValue());
				Release();
				Storage = std::exchange(Moved.Storage, Empty);
			} else if(Storage->Capacity != 1 && (Storage->Memory != Empty->Memory || !Storage->Capacity)) {
				Release();
				Storage = Empty;
			}
			// 終了
			return;
		}

		/**
		 * 記録の有無の判定関数
		 * @return 記録を所有すれば true
		 */
		explicit operator bool() const noexcept {
			return Storage->Capacity == 1;
		}

		/**
		 * コピー代入演算子
		 * 新しい値を作ってから旧い値と入れ替え，`T` のコピーが送出する例外では代入先を変えない
		 * 値を持つ代入先は，例外を送出しない移動代入が出来れば其の領域へ移し，出来なければ代入先の確保先の新しい領域へ作る
		 * @param Other コピー元
		 * @return 代入先
		 * @throws std::bad_alloc 記録のコピー先を確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeRecord &operator=(const NodeRecord &Other) {
			if(this != &Other) {
				if(!Other) Reset();
				else if(Storage->Capacity == 1 && std::is_nothrow_move_assignable_v<T>) {
					T Copy(*Other.GetValue()); // 代入先を変える前に作るコピー
					*GetValue() = std::move(Copy);
				} else Emplace(*Other.GetValue());
			}
			// 結果の返戻
			return *this;
		}

		/**
		 * ムーブ代入演算子
		 * 同じメモリーとシステムのメモリーの領域だけを奪い，別の所有者のメモリーの値は代入先の確保先で作った値へ移動代入する（値の中のコンテナーも代入先のメモリーへ移る）
		 * @param Other 移動元
		 * @return 代入先
		 * @throws std::bad_alloc 記録の移動先を確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeRecord &operator=(NodeRecord &&Other) {
			if(this != &Other) {
				if(!Other) Reset();
				else if(Other.CanAdopt(Storage->Memory)) {
					Release();
					Storage = std::exchange(Other.Storage, GetSystemStorage());
				} else Edit() = std::move(*Other.GetValue());
			}
			// 結果の返戻
			return *this;
		}

		/**
		 * 指定メモリーの空の記録の生成関数
		 * @param Empty 確保先の空の共有記録
		 */
		explicit NodeRecord(NodeStorage *const Empty) noexcept : Storage(Empty) {} // 確保先の設定

		/**
		 * コピー生成関数
		 * `T` のコピーが送出する例外は其の儘呼出元へ伝える
		 * @param Other コピー元
		 * @throws std::bad_alloc 記録のコピー先を確保出来ない場合
		 */
		NodeRecord(const NodeRecord &Other) : Storage(GetSystemStorage()) {
			if(Other) Emplace(*Other.GetValue());
			// 終了
			return;
		}

		/**
		 * 記録の所有権を移す生成関数
		 * @param Other 移動元
		 */
		NodeRecord(NodeRecord &&Other) noexcept : Storage(std::exchange(Other.Storage, GetSystemStorage())) {} // 移動元を空の記録にする
		/**
		 * 一時の値の空の記録の生成関数
		 */
		NodeRecord() noexcept : Storage(GetSystemStorage()) {} // システムのメモリーを確保先にする

		/**
		 * 記録の破棄関数
		 */
		~NodeRecord() {
			Release();
			// 終了
			return;
		}
	};

	// 共有メモリーの連続した範囲（コピーは独立した範囲を所有する）
	template<class T> class NodeBuffer {
	private:

		NodeStorage *Storage; // 範囲の管理情報（空なら所有者の共有記録）
		size_t Length = 0; // 使用して居る要素数

		/**
		 * 所有する範囲の解放関数
		 */
		void Release() noexcept {
			if(Storage->Capacity) {
				Storage->Memory->deallocate(Storage, sizeof(NodeStorage) + Storage->Capacity * sizeof(T), alignof(NodeStorage));
			}
			// 終了
			return;
		}

	public:

		using const_reverse_iterator = std::reverse_iterator<const T *>; // 読取専用の逆順のイテレーター

		/**
		 * 範囲の要素数の取得関数
		 * @return 使用中の要素数
		 */
		size_t size() const {
			return Length;
		}

		/**
		 * 空の範囲の判定関数
		 * @return 要素が無ければ true
		 */
		bool empty() const {
			return !Length;
		}

		/**
		 * 範囲の先頭の取得関数
		 * @return 要素列の先頭
		 */
		const T *data() const {
			return reinterpret_cast<const T *>(Storage + 1);
		}

		/**
		 * 範囲の先頭の取得関数
		 * @return 読取専用の先頭
		 */
		const T *begin() const {
			return data();
		}

		/**
		 * 範囲の終端の取得関数
		 * @return 読取専用の終端
		 */
		const T *end() const {
			return data() + Length;
		}

		/**
		 * 逆順の範囲の先頭の取得関数
		 * @return 読取専用の先頭
		 */
		const_reverse_iterator crbegin() const {
			return const_reverse_iterator(end());
		}

		/**
		 * 逆順の範囲の終端の取得関数
		 * @return 読取専用の終端
		 */
		const_reverse_iterator crend() const {
			return const_reverse_iterator(begin());
		}

		/**
		 * 先頭の要素の取得関数
		 * @return 読取専用の先頭要素
		 */
		const T &front() const {
			return data()[0];
		}

		/**
		 * 末尾の要素の取得関数
		 * @return 読取専用の末尾要素
		 */
		const T &back() const {
			return data()[Length - 1];
		}

		/**
		 * 逆順の範囲の先頭の取得関数
		 * @return 読取専用の先頭
		 */
		const_reverse_iterator rbegin() const {
			return crbegin();
		}

		/**
		 * 逆順の範囲の終端の取得関数
		 * @return 読取専用の終端
		 */
		const_reverse_iterator rend() const {
			return crend();
		}

		/**
		 * 所有者のアロケーターの取得関数
		 * @return 同じ共有メモリーを使うアロケーター
		 */
		std::pmr::polymorphic_allocator<T> get_allocator() const {
			return {Storage->Memory};
		}

		/**
		 * 編集する範囲の先頭の取得関数
		 * @return 要素列の先頭
		 */
		T *data() {
			return reinterpret_cast<T *>(Storage + 1);
		}

		/**
		 * 編集する範囲の先頭の取得関数
		 * @return 先頭のイテレーター
		 */
		T *begin() {
			return data();
		}

		/**
		 * 編集する範囲の終端の取得関数
		 * @return 終端のイテレーター
		 */
		T *end() {
			return data() + Length;
		}

		/**
		 * 編集する先頭の要素の取得関数
		 * @return 先頭の要素
		 */
		T &front() {
			return data()[0];
		}

		/**
		 * 範囲の予約関数
		 * @param Count 必要な要素数
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		void reserve(const size_t Count) {
			static_assert(std::is_trivially_copyable_v<T> && alignof(T) <= alignof(NodeStorage));
			// 確保済の範囲を保つ
			if(Count <= Storage->Capacity) return;
			const size_t Limit = (std::numeric_limits<size_t>::max() - sizeof(NodeStorage)) / sizeof(T);
			if(Count > Limit) throw std::length_error("node range exceeds address space");
			const size_t Capacity = Storage->Capacity < Limit / 2 ? std::max(Count, Storage->Capacity * 2) : Count;
			NodeStorage *const Next =
			static_cast<NodeStorage *>(Storage->Memory->allocate(sizeof(NodeStorage) + Capacity * sizeof(T), alignof(NodeStorage)));
			::new (static_cast<void *>(Next)) NodeStorage{Storage->Memory, Capacity};
			std::uninitialized_default_construct_n(reinterpret_cast<T *>(Next + 1), Capacity);
			if(Length) std::memcpy(Next + 1, data(), Length * sizeof(T));
			Release();
			Storage = Next;
			// 終了
			return;
		}

		/**
		 * 要素数の設定関数
		 * @param Count 設定する要素数
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		void resize(const size_t Count) {
			reserve(Count);
			if(Count > Length) std::fill(data() + Length, data() + Count, T());
			Length = Count;
			// 終了
			return;
		}

		/**
		 * 範囲を空にする関数
		 */
		void clear() {
			Length = 0;
			// 終了
			return;
		}

		/**
		 * 末尾の要素の除去関数
		 */
		void pop_back() {
			--Length;
			// 終了
			return;
		}

		/**
		 * 末尾への追加関数
		 * @param Value 加える値
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		void push_back(const T Value) {
			if(Length == std::numeric_limits<size_t>::max()) throw std::length_error("node range exceeds address space");
			reserve(Length + 1);
			data()[Length++] = Value;
			// 終了
			return;
		}

		/**
		 * 指定範囲への置換関数
		 * イテレーターの操作が送出する例外は其の儘呼出元へ伝える
		 * @param First コピー元の先頭
		 * @param Last コピー元の終端
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		template<class Iterator> void assign(Iterator First, Iterator Last) {
			const size_t Count = static_cast<size_t>(std::distance(First, Last));
			reserve(Count);
			std::copy(First, Last, data());
			Length = Count;
			// 終了
			return;
		}

		/**
		 * 要素の範囲の挿入関数
		 * イテレーターの操作が送出する例外は其の儘呼出元へ伝える
		 * @param Where 挿入位置
		 * @param First コピー元の先頭
		 * @param Last コピー元の終端
		 * @return 挿入した範囲の先頭
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		template<class Iterator> T *insert(const T *const Where, Iterator First, Iterator Last) {
			const size_t Idx = static_cast<size_t>(Where - data()), Count = static_cast<size_t>(std::distance(First, Last));
			if(Count > std::numeric_limits<size_t>::max() - Length) throw std::length_error("node range exceeds address space");
			reserve(Length + Count);
			std::move_backward(data() + Idx, data() + Length, data() + Length + Count);
			std::copy(First, Last, data() + Idx);
			Length += Count;
			// 結果の返戻
			return data() + Idx;
		}

		/**
		 * 要素の挿入関数
		 * @param Where 挿入位置
		 * @param Value 挿入する値
		 * @return 挿入した位置
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		T *insert(const T *const Where, const T Value) {
			return insert(Where, &Value, &Value + 1);
		}

		/**
		 * 要素の範囲の除去関数
		 * @param First 除く範囲の先頭
		 * @param Last 除く範囲の終端
		 * @return 除いた範囲に続く位置
		 */
		T *erase(const T *const First, const T *const Last) {
			const size_t Idx = static_cast<size_t>(First - data()), Count = static_cast<size_t>(Last - First);
			std::move(data() + Idx + Count, data() + Length, data() + Idx);
			Length -= Count;
			// 結果の返戻
			return data() + Idx;
		}

		/**
		 * 要素の除去関数
		 * @param Where 除く位置
		 * @return 除いた要素に続く位置
		 */
		T *erase(const T *const Where) {
			return erase(Where, Where + 1);
		}

		/**
		 * 要素の取得関数
		 * @param Idx 要素の位置
		 * @return 読取専用の要素
		 */
		const T &operator[](const size_t Idx) const {
			return data()[Idx];
		}

		/**
		 * 読取専用の範囲への変換関数
		 * @return 要素の範囲
		 */
		operator std::span<const T>() const {
			return {data(), Length};
		}

		/**
		 * 編集する要素の取得関数
		 * @param Idx 要素の位置
		 * @return 編集する要素
		 */
		T &operator[](const size_t Idx) {
			return data()[Idx];
		}

		/**
		 * コピー代入演算子
		 * @param Other コピー元
		 * @return 代入先
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeBuffer &operator=(const NodeBuffer &Other) {
			if(this != &Other) assign(Other.begin(), Other.end());
			// 結果の返戻
			return *this;
		}

		/**
		 * ムーブ代入演算子
		 * @param Other 移動元
		 * @return 代入先
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeBuffer &operator=(NodeBuffer &&Other) {
			if(this != &Other) {
				if(Storage->Memory == Other.Storage->Memory) {
					Release();
					Storage = std::exchange(Other.Storage, GetSystemStorage());
					Length = std::exchange(Other.Length, 0);
				} else assign(Other.begin(), Other.end());
			}
			// 結果の返戻
			return *this;
		}

		/**
		 * 指定メモリーへの移動生成関数
		 * @param Storage 空の共有範囲
		 * @param Other 移動元
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeBuffer(NodeStorage *const Storage, NodeBuffer &&Other) : Storage(Storage) {
			*this = std::move(Other);
			// 終了
			return;
		}

		/**
		 * 指定メモリーの空の範囲の生成関数
		 * @param Storage 所有者の空の共有範囲
		 */
		explicit NodeBuffer(NodeStorage *const Storage) : Storage(Storage) {}

		/**
		 * 指定メモリーへのコピー生成関数
		 * @param Storage 空の共有範囲
		 * @param Other コピー元
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		NodeBuffer(NodeStorage *const Storage, const NodeBuffer &Other) : Storage(Storage) {
			assign(Other.begin(), Other.end());
			// 終了
			return;
		}

		/**
		 * 独立した範囲のコピー生成関数
		 * @param Other コピー元
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 */
		NodeBuffer(const NodeBuffer &Other) : NodeBuffer(GetSystemStorage(), Other) {}

		/**
		 * 範囲の所有権の移動生成関数
		 * @param Other 移動元
		 */
		NodeBuffer(NodeBuffer &&Other) noexcept : Storage(std::exchange(Other.Storage, GetSystemStorage())),
		Length(std::exchange(Other.Length, 0)) {}

		/**
		 * 一時ノードの空の範囲の生成関数
		 */
		NodeBuffer() : Storage(GetSystemStorage()) {}

		/**
		 * 範囲の破棄関数
		 */
		~NodeBuffer() {
			Release();
			// 終了
			return;
		}
	};

	// 共有メモリーの範囲で保持するトークンのテキスト
	class NodeText : public NodeBuffer<char> {
	public:

		using NodeBuffer<char>::assign; // イテレーターの範囲の設定関数
		using NodeBuffer<char>::NodeBuffer; // 共有メモリーを指定する生成関数
		using NodeBuffer<char>::operator=; // 範囲の代入演算子

		/**
		 * 部分テキストの取得関数
		 * @param Start 開始位置
		 * @param Count 文字数
		 * @return 読取専用の部分テキスト
		 * @throws std::out_of_range 指定位置がテキストの範囲外の場合
		 */
		inline std::string_view substr(const size_t Start, const size_t Count = std::string_view::npos) const {
			return std::string_view(*this).substr(Start, Count);
		}

		/**
		 * 字の検索関数
		 * @param Char 探す字
		 * @param Start 開始位置
		 * @return 最初に見付かった位置
		 */
		inline size_t find(const char Char, const size_t Start = 0) const {
			return std::string_view(*this).find(Char, Start);
		}

		/**
		 * 指定した字以外の検索関数
		 * @param Chars 除く字の並び
		 * @param Start 開始位置
		 * @return 最初に見付かった位置
		 */
		inline size_t find_first_not_of(const std::string_view Chars, const size_t Start = 0) const {
			return std::string_view(*this).find_first_not_of(Chars, Start);
		}

		/**
		 * 接頭辞の判定関数
		 * @param Text 比較する接頭辞
		 * @return 接頭辞が一致すれば true
		 */
		inline bool starts_with(const std::string_view Text) const {
			return std::string_view(*this).starts_with(Text);
		}

		/**
		 * 接尾辞の判定関数
		 * @param Text 比較する接尾辞
		 * @return 接尾辞が一致すれば true
		 */
		inline bool ends_with(const std::string_view Text) const {
			return std::string_view(*this).ends_with(Text);
		}

		/**
		 * テキストの挿入関数
		 * @param Where 挿入位置
		 * @param Text 挿入するテキスト
		 * @throws std::bad_alloc テキスト又は範囲のメモリーを確保出来ない場合
		 * @throws std::length_error テキスト又は範囲が保持出来る長さを超える場合
		 * @throws std::out_of_range 指定位置がテキストの範囲外の場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		inline void insert(const size_t Where, const std::string_view Text) {
			*this = std::string(*this).insert(Where, Text);
			// 終了
			return;
		}

		/**
		 * テキストの除去関数
		 * @param Where 開始位置
		 * @param Count 除く文字数
		 * @throws std::bad_alloc テキストのコピー先を確保出来ない場合
		 * @throws std::length_error テキストが文字列の上限を超える場合
		 * @throws std::out_of_range 指定位置がテキストの範囲外の場合
		 */
		inline void erase(const size_t Where, const size_t Count) {
			*this = std::string(*this).erase(Where, Count);
			// 終了
			return;
		}

		/**
		 * テキストの末尾への追加関数
		 * @param Text 加えるテキスト
		 * @param Start テキストの開始位置
		 * @throws std::bad_alloc テキスト又は範囲のメモリーを確保出来ない場合
		 * @throws std::length_error テキスト又は範囲が保持出来る長さを超える場合
		 * @throws std::out_of_range 指定位置がテキストの範囲外の場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		inline void append(const std::string_view Text, const size_t Start) {
			*this = std::string(*this).append(Text.substr(Start));
			// 終了
			return;
		}

		/**
		 * 部分テキストの設定関数
		 * @param Text コピーするテキスト
		 * @param Start 開始位置
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::out_of_range 指定位置がテキストの範囲外の場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		inline void assign(const std::string_view Text, const size_t Start) {
			*this = Text.substr(Start);
			// 終了
			return;
		}

		/**
		 * テキストの読取専用の参照への変換関数
		 * @return トークンのテキスト
		 */
		inline operator std::string_view() const {
			return {data(), size()};
		}

		/**
		 * 独立したテキストへの変換関数
		 * @return 所有する文字列
		 * @throws std::bad_alloc テキストのコピー先を確保出来ない場合
		 * @throws std::length_error テキストが文字列の上限を超える場合
		 */
		explicit inline operator std::string() const {
			return {data(), size()};
		}

		/**
		 * テキストの設定関数
		 * @param Text コピーするテキスト
		 * @return 設定先
		 * @throws std::bad_alloc 範囲のメモリーを確保出来ない場合
		 * @throws std::length_error 要素数がアドレス空間の上限を超える場合
		 * @throws std::system_error 共有メモリーの確保の同期に失敗した場合
		 */
		inline NodeText &operator=(const std::string_view Text) {
			assign(Text.begin(), Text.end());
			// 結果の返戻
			return *this;
		}
	};

	/**
	 * テキストの比較関数
	 * @param Left 比較元
	 * @param Right 比較先
	 * @return テキストが一致すれば true
	 */
	inline bool operator==(const NodeText &Left, const std::string_view Right) {
		return std::string_view(Left) == Right;
	}

	/**
	 * テキスト同士の比較関数
	 * @param Left 比較元
	 * @param Right 比較先
	 * @return テキストが一致すれば true
	 */
	inline bool operator==(const NodeText &Left, const NodeText &Right) {
		return std::string_view(Left) == std::string_view(Right);
	}

	/**
	 * テキストの連結関数
	 * @param Left 先頭のテキスト
	 * @param Right 末尾のテキスト
	 * @return 連結した文字列
	 * @throws std::bad_alloc テキストのメモリーを確保出来ない場合
	 * @throws std::length_error 連結したテキストが文字列の上限を超える場合
	 */
	inline std::string operator+(const NodeText &Left, const std::string_view Right) {
		return std::string(Left).append(Right);
	}
} // namespace Core
