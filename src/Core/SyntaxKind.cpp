#include "SyntaxRole.hpp"
#include <cstddef>

// 種別の固定の役割の共有処理
namespace Core {
	/**
	 * 固定定義の役割列の構築関数
	 * 定義する役割の総数 R に対し O(R)
	 * @throws std::bad_alloc 役割列を確保出来ない場合
	 * @throws std::length_error 役割列の上限を超える場合
	 */
	void KindDef::InitRoleList() {
		// 固定定義の役割の収集
		RoleList.clear();
		for(size_t Idx = 0; Idx < Roles.size(); ++Idx) if(Roles.test(Idx)) RoleList.push_back(static_cast<Role>(Idx));
		// 終了
		return;
	}
} // namespace Core
