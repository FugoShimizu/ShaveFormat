#include "GrammarRoleData.hpp"
#include "GrammarRoleData.inc"
#include <tree_sitter/api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

/**
 * 生成済の表の言語・方言の番号の取得関数
 * O(1)
 * @param Language 対象言語と方言
 * @return 導出が読む方言と，使用する文法の組の番号
 * @throws std::out_of_range 言語が生成した表の範囲外の場合
 */
static size_t GetVariantSlot(const Lang Language) {
	// 導出が読む方言と，使用する文法の組を直接引く
	const size_t Slot = static_cast<size_t>(Language.Id) * GrammarRoleVariantCount + Language.IsJsx + (Language.IsScss << 1);
	if(Slot >= GrammarRoles.size()) throw std::out_of_range("language exceeds the generated role table");
	// 組の番号の返戻
	return Slot;
}

/**
 * 生成済の記号の役割の初期化関数
 * パーサーと同じ構築で得た記号表を使い，起動時にはノード名の条件を評価し直さない
 * 対象の記号の役割数 R に対し O(R)
 * @param Language 対象言語と方言
 * @param Symbol 文法の記号（記号数と同じ番号はエラー領域）
 * @param Kind 役割・役割列・子のフィールドの有無の格納先
 * @throws std::bad_alloc 役割列のメモリーを確保出来ない場合
 * @throws std::length_error 役割列の要素数が上限を超える場合
 * @throws std::out_of_range 言語又は記号が生成した表の範囲外の場合
 */
void InitGrammarRoles(const Lang Language, const TSSymbol Symbol, Core::KindDef &Kind) {
	const std::span<const uint32_t> Symbols = GrammarRoles[GetVariantSlot(Language)];
	if(Symbol >= Symbols.size()) throw std::out_of_range("symbol exceeds the generated role table");
	const std::span<const uint32_t> Range = RoleRanges[Symbols[Symbol] & ~GrammarFieldParentBit];
	Kind.CanHoldFields = static_cast<bool>(Symbols[Symbol] & GrammarFieldParentBit);
	// 昇順の役割列も生成済の値から復元し，全役割のビットを走査し直さない
	Kind.RoleList.assign(RoleBits.begin() + Range[0], RoleBits.begin() + Range[1]);
	Kind.Roles.reset();
	for(const Core::Role Role : Kind.RoleList) Kind.Roles.set(static_cast<size_t>(Role));
	// 終了
	return;
}

/**
 * 生成済の，記号の生成規則が割り当て得るフィールドの取得関数
 * 子のフィールドの照会は親の生成規則のフィールドの割当に無いフィールドを常に空で返す為，親の記号のフィールドだけを照会すれば結果は変わらない
 * O(1)
 * @param Language 対象言語と方言
 * @param Symbol 別名・公開記号へ対応付ける前の文法の記号（記号数と同じ番号はエラー領域）
 * @return 昇順のフィールドの番号（エラー領域は全てのフィールド）
 * @throws std::out_of_range 言語又は記号が生成した表の範囲外の場合
 */
std::span<const TSFieldId> GetGrammarFieldsOf(const Lang Language, const TSSymbol Symbol) {
	const std::span<const uint32_t> Symbols = GrammarFields[GetVariantSlot(Language)];
	if(Symbol >= Symbols.size()) throw std::out_of_range("symbol exceeds the generated field table");
	const std::array<uint32_t, 2> &Range = FieldRanges[Symbols[Symbol]];
	// 記号のフィールドの列の返戻
	return std::span<const TSFieldId>(FieldIds).subspan(Range[0], Range[1] - Range[0]);
}
