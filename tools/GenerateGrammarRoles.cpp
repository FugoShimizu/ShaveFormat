#include "Profile/GrammarProfile.hpp"
#include "Profile/GrammarRoleData.hpp"
#include "Util/Lang.hpp"
#include <tree_sitter/api.h>
#include <tree_sitter/parser.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// 文法の役割の生成クラス（規則の定義を其の儘評価し，実行時の記号表を構築する）
class GrammarRoleGenerator {
public:

	// 還元の動作（還元する状態，生成規則，子の数，還元する記号）
	struct ReduceAction {
		uint32_t State;
		uint16_t Production;
		uint8_t ChildCount;
		TSSymbol Symbol;
	};

	// 記号毎の構文表の事実
	struct SymbolFacts {
		std::vector<bool> HasFields; // 生成規則が場（継承を含む）を持つか
		std::vector<bool> IsExtra; // 非終端の extras か（extras の終わりの状態で還元される）
		std::vector<ReduceAction> Reduces; // 全ての還元の動作
		std::vector<std::vector<TSSymbol>> Entries; // 状態毎に，其の状態へ移る非終端の記号（還元する生成規則の最後の子の候補）
	};

	static SymbolFacts ReadSymbolFacts(const TSLanguage *const Grammar); // 記号毎の構文表の事実の収集関数
	static bool HasDetachedFields(const TSLanguage *const Grammar, const SymbolFacts &Facts); // 親の継承の項を経ずに子へ場を返し得る記号の場の有無の判定関数
	static std::vector<bool> FindFieldParents(const TSLanguage *const Grammar); // 子が文法の場を持ち得る親の記号の収集関数
	static std::vector<std::vector<TSFieldId>> FindSymbolFields(const TSLanguage *const Grammar); // 生成規則が割り当て得る場の記号毎の収集関数
	static void Write(std::ostream &Output); // 全言語・方言の記号毎の役割表の生成関数
};

/**
 * 記号毎の構文表の事実の収集関数
 * 全ての状態のトークンの先読みの動作から還元の記号と生成規則を読み，生成規則の場の割当の有無と，非終端の extras の終わりの状態（トークンの状態が -1）での還元かを記号毎に記録する
 * 非終端の値からは，状態毎に其の状態へ移る記号を記録する
 * 状態数 S，記号数 N と還元の動作の数 A に対し O(SN + A)
 * @param Grammar 対象の文法
 * @return 記号毎の事実
 * @throws std::bad_alloc 結果の列を確保出来ない場合
 */
GrammarRoleGenerator::SymbolFacts GrammarRoleGenerator::ReadSymbolFacts(const TSLanguage *const Grammar) {
	SymbolFacts Facts {
		std::vector<bool>(Grammar->symbol_count),
		std::vector<bool>(Grammar->symbol_count),
		{},
		std::vector<std::vector<TSSymbol>>(Grammar->state_count)
	};
	// トークンの状態の表は ABI 15 で要素の形が広がった
	const bool HasLexerModes = ts_language_abi_version(Grammar) > 14;
	// 動作の組の還元を記録する関数
	const auto ReadActions = [Grammar, HasLexerModes, &Facts](const uint32_t State, const uint32_t Index) -> void {
		const uint16_t LexState =
		HasLexerModes ? Grammar->lex_modes[State].lex_state : reinterpret_cast<const TSLexMode *>(Grammar->lex_modes)[State].lex_state;
		const uint32_t Size = Grammar->parse_actions[Index].entry.count;
		for(uint32_t Idx = Index + 1; Idx < Index + 1 + Size; ++Idx) {
			const TSParseAction &Action = Grammar->parse_actions[Idx].action;
			if(Action.type != TSParseActionTypeReduce) continue;
			if(Grammar->field_count && Grammar->field_map_slices[Action.reduce.production_id].length) {
				Facts.HasFields[Action.reduce.symbol] = true;
			}
			if(LexState == std::numeric_limits<uint16_t>::max()) Facts.IsExtra[Action.reduce.symbol] = true;
			Facts.Reduces.push_back({ State, Action.reduce.production_id, Action.reduce.child_count, Action.reduce.symbol });
		}
		// 終了
		return;
	};
	for(uint32_t State = 0; State < Grammar->large_state_count; ++State) {
		for(uint32_t Symbol = 0; Symbol < Grammar->symbol_count; ++Symbol) {
			const uint16_t Value = Grammar->parse_table[State * Grammar->symbol_count + Symbol];
			if(Symbol < Grammar->token_count) ReadActions(State, Value);
			else if(Value) Facts.Entries[Value].push_back(static_cast<TSSymbol>(Symbol));
		}
	}
	// 小さな状態は同じ値を持つ記号のグループ毎に並ぶ
	for(uint32_t State = Grammar->large_state_count; State < Grammar->state_count; ++State) {
		const uint16_t *Data = Grammar->small_parse_table + Grammar->small_parse_table_map[State - Grammar->large_state_count];
		const uint16_t Groups = *Data++;
		for(uint16_t Group = 0; Group < Groups; ++Group) {
			const uint16_t Value = *Data++, Size = *Data++;
			bool HasToken = false;
			for(uint16_t Idx = 0; Idx < Size; ++Idx) {
				if(Data[Idx] < Grammar->token_count) HasToken = true;
				else Facts.Entries[Value].push_back(Data[Idx]);
			}
			Data += Size;
			// トークンの先読みの値は動作の組，非終端の値は移る状態を指す
			if(HasToken) ReadActions(State, Value);
		}
	}
	// 記号毎の事実の返戻
	return Facts;
}

/**
 * 親の継承の項を経ずに子へ場を返し得る記号の場の有無の判定関数
 * 照会は子から見える親迄の隠れた祖先の各段で親の生成規則の場を照らし，ジェネレーターは隠れた子の場を親の生成規則へ継承の項として載せる
 * 上位型の場は親の変数の場へ継承されず，非終端の extras は生成規則の段に無い為に何の生成規則にも継承されない
 * 其等の記号（隠れた上位型と隠れた非終端の extras）の生成規則の項の内，継承でない項と，見える記号を経ずに場が届き得る子の継承の項を探す
 * 継承の項の子が別名で見える物か，還元する状態へ移る記号が全て見える物（名前を替えた変数を含む）か上位型なら，照会は其の子で止まるか其の上位型の判定に委ねる
 * 最後の子でない位置の継承の項と，還元する状態へ移る非終端の記号を読めない場合は，子を区別出来ない為に届き得るとする
 * 還元の動作の数 A，場の割当の項の数 F と状態毎に移る記号の数 E に対し O(AFE)
 * @param Grammar 対象の文法
 * @param Facts 記号毎の構文表の事実
 * @return 継承を経ずに場が子へ届き得れば真
 */
bool GrammarRoleGenerator::HasDetachedFields(const TSLanguage *const Grammar, const SymbolFacts &Facts) {
	for(const ReduceAction &Reduce : Facts.Reduces) {
		const TSSymbolMetadata &Metadata = Grammar->symbol_metadata[Reduce.Symbol];
		if(Metadata.visible || !Metadata.supertype && !Facts.IsExtra[Reduce.Symbol] || !Grammar->field_count) continue;
		const TSMapSlice Slice = Grammar->field_map_slices[Reduce.Production];
		for(uint16_t Entry = Slice.index; Entry < Slice.index + Slice.length; ++Entry) {
			const TSFieldMapEntry &Field = Grammar->field_map_entries[Entry];
			if(
				Field.inherited && Grammar->max_alias_sequence_length &&
				Grammar->alias_sequences[Reduce.Production * Grammar->max_alias_sequence_length + Field.child_index]
			) continue;
			const std::vector<TSSymbol> &Children = Facts.Entries[Reduce.State];
			// 継承を経ずに場が届き得る事の返戻
			if(
				!Field.inherited || Field.child_index + 1 != Reduce.ChildCount || Children.empty() || std::ranges::any_of(
					Children,
					[Grammar](const TSSymbol Child) -> bool {
						// 上位型でない隠れた記号（場を継承の項で渡す子）かの返戻
						return !Grammar->symbol_metadata[Child].visible && !Grammar->symbol_metadata[Child].supertype;
					}
				)
			) return true;
		}
	}
	// 継承を経ない場が無い事の返戻
	return false;
}

/**
 * 子が文法の場を持ち得る親の記号の収集関数
 * 生成規則が場（隠れた子から継承した場を含む）を持つ記号を真にし，別名・公開記号へ移す
 * 親の継承の項を経ずに子へ場が届き得る文法では，其の場が届く親を構文表から絞れない為に全ての親を真にする
 * 状態数 S，記号数 N，還元の動作の数 A と別名の数 L に対し O(SN + A + L)
 * @param Grammar 対象の文法
 * @return 公開記号毎の，子が場を持ち得るか（記号数と同じ番号はエラー領域で常に真）
 * @throws std::bad_alloc 結果の列を確保出来ない場合
 */
std::vector<bool> GrammarRoleGenerator::FindFieldParents(const TSLanguage *const Grammar) {
	const uint32_t Count = ts_language_symbol_count(Grammar);
	std::vector<bool> Result(Count + 1);
	// エラー領域は任意の部分木を子に持つ為，常に照会する
	Result[Count] = true;
	// 場の無い文法の返戻
	if(!Grammar->field_count) return Result;
	const SymbolFacts Facts = ReadSymbolFacts(Grammar);
	if(HasDetachedFields(Grammar, Facts)) {
		std::fill(Result.begin(), Result.end(), true);
		// 全ての親で照会する事の返戻
		return Result;
	}
	for(uint32_t Symbol = 0; Symbol < Grammar->symbol_count; ++Symbol) Result[Symbol] = Facts.HasFields[Symbol];
	// 別名で現れる節は元の記号の生成規則の子を持つ（別名の表は元の記号・別名の数・別名の並びの繰返しで，記号０で終わる）
	for(size_t Idx = 0; Grammar->alias_map && Grammar->alias_map[Idx]; Idx += 2 + Grammar->alias_map[Idx + 1]) {
		const uint16_t Symbol = Grammar->alias_map[Idx], Size = Grammar->alias_map[Idx + 1];
		for(uint16_t Alias = 0; Alias < Size; ++Alias) if(Result[Symbol]) Result[Grammar->alias_map[Idx + 2 + Alias]] = true;
	}
	// 木が返す公開記号への集約
	for(uint32_t Symbol = 0; Symbol < Count; ++Symbol) if(Result[Symbol]) Result[Grammar->public_symbol_map[Symbol]] = true;
	// 場を持ち得る親の記号の返戻
	return Result;
}

/**
 * 生成規則が割り当て得る場の記号毎の収集関数
 * 子の場の照会は親の生成規則の場の割当（隠れた子から継承した項を含む）に無い場を常に空で返す為，還元の動作の生成規則の場を還元する記号（別名・公開記号へ対応付ける前の記号）へ集める
 * 状態数 S，記号数 N，還元の動作の数 A，場の割当の項の数 F と場の数 K に対し O(SN + AF + NK log K)
 * @param Grammar 対象の文法
 * @return 記号毎の昇順の場の番号（記号数と同じ番号はエラー領域で全ての場）
 * @throws std::bad_alloc 結果の列を確保出来ない場合
 */
std::vector<std::vector<TSFieldId>> GrammarRoleGenerator::FindSymbolFields(const TSLanguage *const Grammar) {
	const uint32_t Count = ts_language_symbol_count(Grammar);
	std::vector<std::vector<TSFieldId>> Result(Count + 1);
	// エラー領域は任意の部分木を子に持つ為，全ての場を照会する
	for(uint32_t Field = 1; Field <= Grammar->field_count; ++Field) Result[Count].push_back(static_cast<TSFieldId>(Field));
	// 場の無い文法の返戻
	if(!Grammar->field_count) return Result;
	// 還元の動作の生成規則の場の還元する記号への集約
	for(const ReduceAction &Reduce : ReadSymbolFacts(Grammar).Reduces) {
		const TSMapSlice Slice = Grammar->field_map_slices[Reduce.Production];
		std::vector<TSFieldId> &Fields = Result[Reduce.Symbol];
		for(uint32_t Entry = Slice.index; Entry < Slice.index + Slice.length; ++Entry) {
			Fields.push_back(Grammar->field_map_entries[Entry].field_id);
		}
	}
	// 照会の順（場の番号の昇順）に並べ，重複を除く
	for(std::vector<TSFieldId> &Fields : Result) {
		std::ranges::sort(Fields);
		Fields.erase(std::ranges::unique(Fields).begin(), Fields.end());
	}
	// 記号毎の場の返戻
	return Result;
}

/**
 * 全言語・方言の記号毎の役割表の生成関数
 * 同じ役割集合と記号列は共有し，出力順は言語・方言・文法の記号の順とする
 * 記号数 N，役割数 R と導出費用 D に対し O(N(D + R))
 * @param Output 生成する C++ の出力先
 * @throws std::bad_alloc 生成用のデータのメモリーを確保出来ない場合
 * @throws std::length_error 生成用の列がコンテナーの上限を超える場合
 * @throws std::ios_base::failure 出力に失敗した場合
 */
void GrammarRoleGenerator::Write(std::ostream &Output) {
	// 役割の番号は同じ構築の列挙から得て，固定の数値の定義を重複させない
	static_assert(static_cast<size_t>(Core::Role::Count) < 0X10000);
	Output <<
	"#include \"Core/SyntaxRole.hpp\"\n#include <array>\n#include <cstdint>\n#include <span>\n\n// 文法の記号毎に生成した固定の役割表\nnamespace {\n";
	std::map<std::string, uint32_t> RoleIds;
	std::vector<uint16_t> Bits;
	std::vector<std::array<uint32_t, 2>> Ranges;
	std::map<std::vector<uint32_t>, size_t> SymbolIds;
	std::vector<size_t> Tables;
	// 記号毎の場の列の共有と，言語・方言毎の記号の場の表
	std::map<std::vector<TSFieldId>, uint32_t> FieldSetIds;
	std::vector<TSFieldId> FieldIds;
	std::vector<std::array<uint32_t, 2>> FieldRanges;
	std::map<std::vector<uint32_t>, size_t> FieldSymbolIds;
	std::vector<size_t> FieldTables;
	// 言語・方言の番号は実行時の直接参照と同じ順序で並べる
	for(size_t LanguageId = 0; LanguageId < static_cast<size_t>(Lang::Unknown); ++LanguageId) {
		for(unsigned int Flags = 0; Flags < GrammarRoleVariantCount; ++Flags) {
			Lang Language = Lang::Get(static_cast<Lang::ID>(LanguageId));
			Language.IsJsx = Flags & 1;
			Language.IsScss = Flags & 2;
			const TSLanguage *const Grammar = Language.GetTreeSitterLang();
			const uint32_t Count = ts_language_symbol_count(Grammar);
			if(Count > std::numeric_limits<TSSymbol>::max()) throw std::length_error("grammar has too many symbols");
			std::vector<uint32_t> Symbols, FieldSymbols;
			const std::vector<bool> FieldParents = FindFieldParents(Grammar);
			const std::vector<std::vector<TSFieldId>> SymbolFields = FindSymbolFields(Grammar);
			#if defined(SHAVEFMT_VERIFY_GENERATED_ROLES)
			// 場の継承を断つ上位型を記号の性質から読む前提を，上位型の一覧（ABI 15 以降の文法だけが持つ）と照合する
			uint32_t SupertypeCount = 0;
			const TSSymbol *const Supertypes = ts_language_supertypes(Grammar, &SupertypeCount);
			size_t FlaggedCount = 0;
			for(uint32_t Symbol = 0; Symbol < Grammar->symbol_count; ++Symbol) {
				const TSSymbolMetadata &Metadata = Grammar->symbol_metadata[Symbol];
				if(Metadata.supertype && Metadata.visible) throw std::runtime_error("a supertype symbol is visible");
				FlaggedCount += Metadata.supertype;
			}
			if(
				ts_language_abi_version(Grammar) > 14 && (
					FlaggedCount != SupertypeCount || !std::all_of(
						Supertypes,
						Supertypes + SupertypeCount,
						[Grammar](const TSSymbol Supertype) -> bool {
							// 一覧の記号が上位型の性質を持つかの返戻
							return Supertype < Grammar->symbol_count && Grammar->symbol_metadata[Supertype].supertype;
						}
					)
				)
			) throw std::runtime_error("supertype flags differ from the supertype list");
			// 非終端の extras のマーカー（extras の終わりの状態での還元）が非終端の記号だけに付く事を確かめ，継承を経ない場を持つ文法では実行時の表の全ての親が真である事を下で照合する
			const SymbolFacts Facts = ReadSymbolFacts(Grammar);
			for(uint32_t Symbol = 0; Symbol < Grammar->token_count; ++Symbol) {
				if(Facts.IsExtra[Symbol]) throw std::runtime_error("an extras mark is on a token");
			}
			const bool HasDetached = HasDetachedFields(Grammar, Facts);
			#endif
			for(uint32_t Symbol = 0; Symbol < Count + 1; ++Symbol) {
				// 記号数と同じ番号には，木の外の ERROR の役割を置く
				const bool IsError = Symbol == Count;
				const std::string_view Name = IsError ? "ERROR" : ts_language_symbol_name(Grammar, static_cast<TSSymbol>(Symbol));
				const bool IsNamed = IsError || ts_language_symbol_type(Grammar, static_cast<TSSymbol>(Symbol)) == TSSymbolTypeRegular;
				const Core::RoleSet Roles = GrammarProfile::DeriveRoles(Language, Name, IsNamed);
				#if defined(SHAVEFMT_VERIFY_GENERATED_ROLES)
				Core::KindDef Derived;
				Derived.Roles = Roles;
				Derived.InitRoleList();
				// 表のキーへ含めないソースの目標が，文法と役割を変えない事も確かめる
				for(unsigned int Goal = 0; Goal < static_cast<unsigned int>(Lang::SrcGoal::Script) + 1; ++Goal) {
					Lang Variant = Language;
					Variant.Goal = static_cast<Lang::SrcGoal>(Goal);
					if(Variant.GetTreeSitterLang() != Grammar || GrammarProfile::DeriveRoles(Variant, Name, IsNamed) != Roles) {
						throw std::runtime_error("a profile option is missing from the generated role table key");
					}
				}
				// 生成時の規則から求め直し，方言の選択・記号番号・役割の復元を独立に照合する
				Core::KindDef Actual;
				InitGrammarRoles(Language, static_cast<TSSymbol>(Symbol), Actual);
				if(Roles != Actual.Roles || Derived.RoleList != Actual.RoleList) {
					throw std::runtime_error("generated roles differ from grammar rules");
				}
				// 子の場の照会を省く記号も，構文表から求め直して照合する
				if(Actual.CanHoldFields != FieldParents[Symbol]) throw std::runtime_error("generated field parents differ from parse tables");
				if(HasDetached && !Actual.CanHoldFields) {
					throw std::runtime_error("a field parent is false although a detached symbol holds fields");
				}
				// 照会する場の表も，構文表から求め直して照合する
				if(!std::ranges::equal(GetGrammarFieldsOf(Language, static_cast<TSSymbol>(Symbol)), SymbolFields[Symbol])) {
					throw std::runtime_error("generated symbol fields differ from parse tables");
				}
				#endif
				if(Ranges.size() > GrammarFieldParentBit - 1) throw std::length_error("too many role sets");
				const auto [Found, IsAdded] = RoleIds.try_emplace(Roles.to_string(), static_cast<uint32_t>(Ranges.size()));
				if(IsAdded) {
					if(Roles.count() > std::numeric_limits<uint32_t>::max() - Bits.size()) throw std::length_error("too many role entries");
					const uint32_t Begin = static_cast<uint32_t>(Bits.size());
					for(size_t Idx = 0; Idx < Roles.size(); ++Idx) if(Roles.test(Idx)) Bits.push_back(static_cast<uint16_t>(Idx));
					Ranges.push_back({ Begin, static_cast<uint32_t>(Bits.size()) });
				}
				Symbols.push_back(Found->second | (FieldParents[Symbol] ? GrammarFieldParentBit : 0));
				// 同じ場の列を共有する記号の場の表への追加
				const std::vector<TSFieldId> &Fields = SymbolFields[Symbol];
				const auto [FieldSet, IsNewSet] = FieldSetIds.try_emplace(Fields, static_cast<uint32_t>(FieldRanges.size()));
				if(IsNewSet) {
					if(Fields.size() > std::numeric_limits<uint32_t>::max() - FieldIds.size()) throw std::length_error("too many field entries");
					const uint32_t Begin = static_cast<uint32_t>(FieldIds.size());
					FieldIds.insert(FieldIds.end(), Fields.begin(), Fields.end());
					FieldRanges.push_back({ Begin, static_cast<uint32_t>(FieldIds.size()) });
				}
				FieldSymbols.push_back(FieldSet->second);
			}
			const auto [Found, IsAdded] = SymbolIds.try_emplace(Symbols, SymbolIds.size());
			if(IsAdded) {
				Output << "constexpr std::array<uint32_t, " << Symbols.size() << "> Symbols" << Found->second << " {";
				for(size_t Idx = 0; Idx < Symbols.size(); ++Idx) {
					if(Idx) Output << ", ";
					Output << Symbols[Idx];
				}
				Output << "};\n";
			}
			Tables.push_back(Found->second);
			// 同じ記号の場の表を共有する言語・方言の表の出力
			const auto [FieldTable, IsNewTable] = FieldSymbolIds.try_emplace(FieldSymbols, FieldSymbolIds.size());
			if(IsNewTable) {
				Output << "constexpr std::array<uint32_t, " << FieldSymbols.size() << "> SymbolFields" << FieldTable->second << " {";
				for(size_t Idx = 0; Idx < FieldSymbols.size(); ++Idx) {
					if(Idx) Output << ", ";
					Output << FieldSymbols[Idx];
				}
				Output << "};\n";
			}
			FieldTables.push_back(FieldTable->second);
		}
	}
	// 生成済の整数列はパーサーと同じ構築物にだけ結び付ける
	Output << "constexpr std::array<Core::Role, " << Bits.size() << "> RoleBits {";
	for(size_t Idx = 0; Idx < Bits.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << "static_cast<Core::Role>(" << Bits[Idx] << ")";
	}
	Output << "};\nconstexpr std::array<std::array<uint32_t, 2>, " << Ranges.size() << "> RoleRanges {{";
	for(size_t Idx = 0; Idx < Ranges.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << '{' << Ranges[Idx][0] << ", " << Ranges[Idx][1] << '}';
	}
	Output << "}};\nconstexpr std::array<std::span<const uint32_t>, " << Tables.size() << "> GrammarRoles {";
	for(size_t Idx = 0; Idx < Tables.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << "Symbols" << Tables[Idx];
	}
	// 場の列と其の範囲，言語・方言毎の記号の場の表の出力
	Output << "};\nconstexpr std::array<uint16_t, " << FieldIds.size() << "> FieldIds {";
	for(size_t Idx = 0; Idx < FieldIds.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << FieldIds[Idx];
	}
	Output << "};\nconstexpr std::array<std::array<uint32_t, 2>, " << FieldRanges.size() << "> FieldRanges {{";
	for(size_t Idx = 0; Idx < FieldRanges.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << '{' << FieldRanges[Idx][0] << ", " << FieldRanges[Idx][1] << '}';
	}
	Output << "}};\nconstexpr std::array<std::span<const uint32_t>, " << FieldTables.size() << "> GrammarFields {";
	for(size_t Idx = 0; Idx < FieldTables.size(); ++Idx) {
		if(Idx) Output << ", ";
		Output << "SymbolFields" << FieldTables[Idx];
	}
	Output << "};\n}\n";
	// 終了
	return;
}

/**
 * 文法の役割の生成の入口
 * @return 出力に成功すれば０，出力の失敗なら１
 */
int main() {
	// 出力パスの文字コードは CMake に任せ，生成用の実行ファイルはデータだけを返す
	std::ostringstream Output;
	GrammarRoleGenerator::Write(Output);
	#if !defined(SHAVEFMT_VERIFY_GENERATED_ROLES)
	std::cout << Output.str();
	#endif
	// 出力結果の返戻
	return std::cout ? 0 : 1;
}
