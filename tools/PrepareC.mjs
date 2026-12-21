import {
	ExtendAtomicTypeSpecifier,
	ExtendCastOperands,
	ExtendControlLabels,
	ExtendDirectiveStringArguments,
	ExtendDirectiveTails,
	ExtendPreprocFunctionBodies,
	ExtendThreadLocalSpecifier,
	ExtendUnnamedBitfields
} from "./CFamilyGrammar.mjs";

import { AssertGrammarShape } from "./GrammarShape.mjs";
import * as FileSystem from "node:fs";
import Path from "node:path";

// 文法の入力・出力のパスと，フィールド宣言の元の構造
const [Src, Output] = process.argv.slice(2);
const Grammar = JSON.parse(FileSystem.readFileSync(Src, "utf8"));

AssertGrammarShape(
	Grammar,
	{
		name: "c",
		rules: {
			field_declaration: {
				type: "SEQ",
				members: [
					{ type: "SYMBOL", name: "_declaration_specifiers" },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "_field_declaration_declarator" }, { type: "BLANK" }] },
					{ type: "CHOICE", members: [{ type: "SYMBOL", name: "attribute_specifier" }, { type: "BLANK" }] },
					{ type: "STRING", value: ";" }
				]
			}
		}
	},
	"grammar"
);

ExtendUnnamedBitfields(Grammar, Grammar.rules._field_declaration_declarator, false);
ExtendAtomicTypeSpecifier(Grammar);
ExtendCastOperands(Grammar);
ExtendControlLabels(Grammar);
ExtendDirectiveStringArguments(Grammar);
ExtendDirectiveTails(Grammar);

ExtendPreprocFunctionBodies(
	Grammar,
	["_old_style_function_definition", "function_definition"],
	{ function_definition: "declaration" }
);

ExtendThreadLocalSpecifier(Grammar);

// 名前の無い列挙型にも名前付と同じ基底の型の指定を許し，本体を必須にする
const Enumeration = Grammar.rules.enum_specifier;

AssertGrammarShape(
	Enumeration,
	{
		type: "SEQ",
		members: [
			{ type: "STRING", value: "enum" },
			{
				type: "CHOICE",
				members: [
					{
						type: "SEQ",
						members: [
							{ type: "FIELD", name: "name" },
							{
								type: "CHOICE",
								members: [
									{
										type: "SEQ",
										members: [
											{ type: "STRING", value: ":" },
											{ type: "FIELD", name: "underlying_type", content: { type: "SYMBOL", name: "primitive_type" } }
										]
									},
									{ type: "BLANK" }
								]
							},
							{ type: "FIELD", name: "body" }
						]
					},
					{ type: "FIELD", name: "body", content: { type: "SYMBOL", name: "enumerator_list" } }
				]
			},
			{ type: "CHOICE", members: [{ type: "SYMBOL", name: "attribute_specifier" }, { type: "BLANK" }] }
		]
	},
	"grammar.rules.enum_specifier"
);

const Heads = Enumeration.members[1].members;

Heads.push({ type: "SEQ", members: [Heads[0].members[1].members[0], Heads[1]] });

// 型名の最上位の関数の宣言子（関数型への型変換・`sizeof` 等の制約違反の形，C11 6.5.3.4，6.5.4）は，同じトークン列の式等の他の読みより劣後させる
AssertGrammarShape(
	Grammar.rules.type_descriptor,
	{
		type: "SEQ",
		members: [
			{ type: "REPEAT" },
			{ type: "FIELD", name: "type" },
			{ type: "REPEAT" },
			{
				type: "FIELD",
				name: "declarator",
				content: { type: "CHOICE", members: [{ type: "SYMBOL", name: "_abstract_declarator" }, { type: "BLANK" }] }
			}
		]
	},
	"grammar.rules.type_descriptor"
);

AssertGrammarShape(
	Grammar.rules._abstract_declarator,
	{
		type: "CHOICE",
		members: [
			{ type: "SYMBOL", name: "abstract_pointer_declarator" },
			{ type: "SYMBOL", name: "abstract_function_declarator" },
			{ type: "SYMBOL", name: "abstract_array_declarator" },
			{ type: "SYMBOL", name: "abstract_parenthesized_declarator" }
		]
	},
	"grammar.rules._abstract_declarator"
);

Grammar.rules.type_descriptor.members[3].content.members.splice(
	0,
	1,
	...Grammar.rules._abstract_declarator.members.map(
		Declarator =>
		Declarator.name === "abstract_function_declarator" ? { type: "PREC_DYNAMIC", value: -1, content: Declarator } : Declarator
	)
);

// 浮動小数点の基本型の綴りを別のトークンへ分け，基本型を読む全ての位置で同じ `primitive_type` として読む
const Primitive = Grammar.rules.primitive_type;

AssertGrammarShape(Primitive, { type: "TOKEN", content: { type: "CHOICE" } }, "grammar.rules.primitive_type");

const FloatingNames = ["double", "float"];
const OtherPrimitives = Primitive.content.members.filter(Member => !FloatingNames.includes(Member.value));

if(OtherPrimitives.length + FloatingNames.length != Primitive.content.members.length) {
	throw new Error("Grammar shape mismatch at primitive_type: no double or float");
}

Primitive.content.members = OtherPrimitives;

const [DoubleType, FloatType] = FloatingNames.map(
	Value => ({ type: "ALIAS", named: true, value: "primitive_type", content: { type: "STRING", value: Value } })
);

const PrimitiveUses = [];
const PendingRules = [Grammar.rules];

while(PendingRules.length) {
	const Node = PendingRules.pop();
	if(Node === null || typeof Node !== "object") continue;
	if(Node.type === "SYMBOL" && Node.name === "primitive_type") PrimitiveUses.push(Node);
	else PendingRules.push(...Object.values(Node));
}

for(const Use of PrimitiveUses) {
	delete Use.name;
	Object.assign(Use, { type: "CHOICE", members: [{ type: "SYMBOL", name: "primitive_type" }, DoubleType, FloatType] });
}

// C99 の複素数・虚数の型指定（`float`・`double`・`long double` と `_Complex`・`_Imaginary` の任意の順の組）だけを，基本型を伴う `sized_type_specifier` として読む
const ImaginaryWord =
{ type: "CHOICE", members: [{ type: "STRING", value: "_Complex" }, { type: "STRING", value: "_Imaginary" }] };

const LongWord = { type: "STRING", value: "long" };
const FloatingField = { type: "FIELD", name: "type", content: { type: "CHOICE", members: [DoubleType, FloatType] } };
const DoubleField = { type: "FIELD", name: "type", content: DoubleType };

AssertGrammarShape(
	Grammar.rules.sized_type_specifier,
	{ type: "CHOICE", members: [{ type: "SEQ" }, { type: "SEQ" }] },
	"sized_type_specifier"
);

Grammar.rules.sized_type_specifier.members.push(
	...[
		[ImaginaryWord, FloatingField],
		[FloatingField, ImaginaryWord],
		[LongWord, DoubleField, ImaginaryWord],
		[LongWord, ImaginaryWord, DoubleField],
		[DoubleField, LongWord, ImaginaryWord],
		[DoubleField, ImaginaryWord, LongWord],
		[ImaginaryWord, LongWord, DoubleField],
		[ImaginaryWord, DoubleField, LongWord]
	].map(Members => ({ type: "SEQ", members: Members }))
);

// 拡張した文法の出力
FileSystem.mkdirSync(Output, { recursive: true });
FileSystem.writeFileSync(Path.join(Output, "grammar.json"), JSON.stringify(Grammar, null, 2) + "\n");
