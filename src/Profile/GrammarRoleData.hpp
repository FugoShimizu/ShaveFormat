#pragma once

#include "../Core/SyntaxRole.hpp"
#include "../Util/Lang.hpp"
#include <tree_sitter/api.h>
#include <cstddef>
#include <cstdint>
#include <span>

constexpr size_t GrammarRoleVariantCount = 4; // 文法又は役割の導出に関わる２フラグの組合せ数
constexpr uint32_t GrammarFieldParentBit = 0X80000000; // 記号毎の表で，子が文法のフィールドを持ち得る記号を示すビット（下位は役割集合の番号）
void InitGrammarRoles(const Lang Language, const TSSymbol Symbol, Core::KindDef &Kind); // 生成済の役割・役割列の初期化関数（記号数と同じ番号はエラー領域）
std::span<const TSFieldId> GetGrammarFieldsOf(const Lang Language, const TSSymbol Symbol); // 生成済の，記号の生成規則が割り当て得るフィールドの取得関数（記号数と同じ番号はエラー領域）
