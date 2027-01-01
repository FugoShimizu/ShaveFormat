#include "GrammarProfile.hpp"
#include "GrammarNames.hpp"
#include "GrammarRoleData.hpp"
#include "LintRules.hpp"
#include "../Core/CommentFormat.hpp"
#include "../Core/CommentRepository.hpp"
#include "../Core/SyntaxModel.hpp"
#include "../Util/CharClass.hpp"
#include "../Util/FormatLimitExceeded.hpp"
#include "../Util/MarkupReferences.hpp"
#include <tree_sitter/api.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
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

extern "C" const char *tree_sitter_swift_declaration_word(size_t Idx); // Swift のスキャナーが宣言へ続ける語の取得関数

namespace {
	// ドキュメントの語彙の共通型
	using Core::DocAttributeCommand;
	using Core::DocDescription;
	using Core::DocItemForm;
	using Core::DocItemOrderEntry;
	using Core::DocStylePolicy;
	using Core::DocVocabularyEntry;

	// ドキュメント形式毎のタグと語彙
	constexpr std::string_view JsDescriptionTag = "@description"; // JSDoc の説明
	constexpr std::string_view JsSummaryTag = "@summary"; // JSDoc の短い概要
	constexpr std::string_view JsTemplateTag = "@template"; // JSDoc の型の仮引数
	constexpr std::string_view DoxygenTypeParamTag = "@tparam"; // Doxygen の型の仮引数
	constexpr std::string_view KDocPropertyTag = "@property"; // KDoc のプロパティー

	// CommonMark の `\` でエスケープする字（ASCII の記号の全て）
	constexpr std::string_view MarkdownEscapes[] = {
		"!",
		"\"",
		"#",
		"$",
		"%",
		"&",
		"'",
		"(",
		")",
		"*",
		"+",
		",",
		"-",
		".",
		"/",
		":",
		";",
		"<",
		"=",
		">",
		"?",
		"@",
		"[",
		"\\",
		"]",
		"^",
		"_",
		"`",
		"{",
		"|",
		"}",
		"~"
	};

	constexpr std::string_view DoxygenEscapes[] = {"\"", "#", "$", "%", "&", ".", "<", "=", ">", "@", "\\", "|"}; // Doxygen の２字の記号のコマンドの `\` の後の字

	// Doxygen が行頭でもタグと読まないコマンド（説明の本文を示す `details` と，Doxygen 1.18.0 が行頭に置いた正しい使方で前後の本文を同じ段落に残すインラインのコマンド・条件の区間のコマンド，対のコマンドの名前は対のコマンドの表から読む，整形仕様 8.4.4）
	constexpr std::string_view DoxygenInlineCommands[] = {
		"a",
		"addindex",
		"anchor",
		"arg",
		"b",
		"c",
		"cite",
		"cond",
		"details",
		"diafile",
		"docbookinclude",
		"dontinclude",
		"dotfile",
		"doxyconfig",
		"e",
		"else",
		"elseif",
		"em",
		"emoji",
		"endcond",
		"endicode",
		"endif",
		"endiliteral",
		"endiverbatim",
		"endmermaid",
		"endsecreflist",
		"fileinfo",
		"htmlinclude",
		"ianchor",
		"icode",
		"if",
		"ifile",
		"ifnot",
		"iline",
		"iliteral",
		"image",
		"include",
		"includelineno",
		"inheritdoc",
		"iprefix",
		"iraise",
		"iskip",
		"iverbatim",
		"javalink",
		"javalinkplain",
		"latexinclude",
		"li",
		"line",
		"lineinfo",
		"maninclude",
		"mermaid",
		"mermaidfile",
		"mscfile",
		"n",
		"overload",
		"p",
		"plantumlfile",
		"ref",
		"refitem",
		"rtfinclude",
		"secreflist",
		"showdate",
		"skip",
		"skipline",
		"snippet",
		"snippetlineno",
		"subpage",
		"until",
		"verbinclude",
		"vhdlflow",
		"xmlinclude"
	}; // 文字コード順

	// Doxygen の公式の文書 Special Commands（`https://www.doxygen.nl/manual/commands.html`, Doxygen 1.19.0 のバージョン）の一覧が定める英字で始まるコマンドの名前（一覧に無い名前は Doxygen が知らないコマンドとして本文に残す，整形仕様 8.4.4，8.4.6）
	constexpr std::string_view DoxygenCommands[] = {
		"a",
		"addindex",
		"addtogroup",
		"anchor",
		"arg",
		"attention",
		"author",
		"authors",
		"b",
		"brief",
		"bug",
		"c",
		"callergraph",
		"callgraph",
		"category",
		"cite",
		"class",
		"code",
		"collaborationgraph",
		"concept",
		"cond",
		"copybrief",
		"copydetails",
		"copydoc",
		"copyright",
		"date",
		"def",
		"defgroup",
		"deprecated",
		"details",
		"diafile",
		"dir",
		"directorygraph",
		"docbookinclude",
		"docbookonly",
		"dontinclude",
		"dot",
		"dotfile",
		"doxyconfig",
		"e",
		"else",
		"elseif",
		"em",
		"emoji",
		"endcode",
		"endcond",
		"enddocbookonly",
		"enddot",
		"endhtmlonly",
		"endif",
		"endinternal",
		"endlatexonly",
		"endlink",
		"endmanonly",
		"endmermaid",
		"endmsc",
		"endparblock",
		"endrtfonly",
		"endsecreflist",
		"enduml",
		"endverbatim",
		"endxmlonly",
		"enum",
		"example",
		"exception",
		"extends",
		"field",
		"file",
		"fileinfo",
		"fn",
		"groupgraph",
		"headerfile",
		"hidecallergraph",
		"hidecallgraph",
		"hidecollaborationgraph",
		"hidedirectorygraph",
		"hideenumvalues",
		"hidegroupgraph",
		"hideincludedbygraph",
		"hideincludegraph",
		"hideinheritancegraph",
		"hideinitializer",
		"hideinlinesource",
		"hiderefby",
		"hiderefs",
		"htmlinclude",
		"htmlonly",
		"idlexcept",
		"if",
		"ifnot",
		"image",
		"implements",
		"important",
		"include",
		"includedbygraph",
		"includedoc",
		"includegraph",
		"includelineno",
		"ingroup",
		"inheritancegraph",
		"interface",
		"internal",
		"invariant",
		"latexinclude",
		"latexonly",
		"li",
		"line",
		"lineinfo",
		"link",
		"mainpage",
		"maninclude",
		"manonly",
		"memberof",
		"mermaid",
		"mermaidfile",
		"module",
		"msc",
		"mscfile",
		"n",
		"name",
		"namespace",
		"noop",
		"nosubgrouping",
		"note",
		"overload",
		"p",
		"package",
		"page",
		"par",
		"paragraph",
		"param",
		"parblock",
		"plantumlfile",
		"post",
		"pre",
		"private",
		"privatesection",
		"property",
		"protected",
		"protectedsection",
		"protocol",
		"public",
		"publicsection",
		"pure",
		"qualifier",
		"raisewarning",
		"record",
		"ref",
		"refitem",
		"related",
		"relatedalso",
		"relates",
		"relatesalso",
		"remark",
		"remarks",
		"requirement",
		"result",
		"return",
		"returns",
		"retval",
		"rtfinclude",
		"rtfonly",
		"sa",
		"satisfies",
		"secreflist",
		"section",
		"see",
		"short",
		"showdate",
		"showenumvalues",
		"showinitializer",
		"showinlinesource",
		"showrefby",
		"showrefs",
		"since",
		"skip",
		"skipline",
		"snippet",
		"snippetdoc",
		"snippetlineno",
		"startuml",
		"static",
		"struct",
		"subpage",
		"subparagraph",
		"subsection",
		"subsubparagraph",
		"subsubsection",
		"tableofcontents",
		"test",
		"throw",
		"throws",
		"todo",
		"tparam",
		"typedef",
		"union",
		"until",
		"var",
		"verbatim",
		"verbinclude",
		"verifies",
		"version",
		"vhdlflow",
		"warning",
		"weakgroup",
		"xmlinclude",
		"xmlonly",
		"xrefitem"
	}; // 文字コード順

	// Doxygen がドキュメントの対象と其の属性・区間だけを示すコマンド（Doxygen 1.18.0 が節も説明項目も作らず，前後の本文を同じ説明に残す物とし，引数の範囲は公式の文書 Special Commands，グループの開閉は同じく Grouping の Member Groups に従う，整形仕様 8.4.4，8.4.6）
	constexpr DocAttributeCommand DoxygenAttributeCommands[] = {
		{"addtogroup", std::string_view::npos},
		{"callergraph"},
		{"callgraph"},
		{"category", 3},
		{"class", 3},
		{"collaborationgraph"},
		{"concept", 1},
		{"def", 1},
		{"defgroup", std::string_view::npos},
		{"dir", 1},
		{"directorygraph"},
		{"enum", 1},
		{"example", 1},
		{"extends", 1},
		{"file", 1},
		{"fn", std::string_view::npos},
		{"groupgraph"},
		{"headerfile", 2},
		{"hidecallergraph"},
		{"hidecallgraph"},
		{"hidecollaborationgraph"},
		{"hidedirectorygraph"},
		{"hideenumvalues"},
		{"hidegroupgraph"},
		{"hideincludedbygraph"},
		{"hideincludegraph"},
		{"hideinheritancegraph"},
		{"hideinitializer"},
		{"hideinlinesource"},
		{"hiderefby"},
		{"hiderefs"},
		{"idlexcept", 1},
		{"implements", 1},
		{"includedbygraph"},
		{"includegraph"},
		{"ingroup", std::string_view::npos},
		{"inheritancegraph"},
		{"interface", 3},
		{"mainpage", std::string_view::npos},
		{"memberof", 1},
		{"module", 1},
		{"name", std::string_view::npos},
		{"namespace", 1},
		{"noop", std::string_view::npos},
		{"nosubgrouping"},
		{"package", 1},
		{"page", std::string_view::npos},
		{"private"},
		{"privatesection"},
		{"property", std::string_view::npos},
		{"protected"},
		{"protectedsection"},
		{"protocol", 3},
		{"public"},
		{"publicsection"},
		{"pure"},
		{"qualifier", 1},
		{"raisewarning", std::string_view::npos},
		{"related", 1},
		{"relatedalso", 1},
		{"relates", 1},
		{"relatesalso", 1},
		{"showenumvalues"},
		{"showinitializer"},
		{"showinlinesource"},
		{"showrefby"},
		{"showrefs"},
		{"static"},
		{"struct", 3},
		{"tableofcontents"},
		{"typedef", std::string_view::npos},
		{"union", 3},
		{"var", std::string_view::npos},
		{"weakgroup", std::string_view::npos},
		{"{"},
		{"}"}
	}; // 名前の文字コード順

	constexpr DocVocabularyEntry AtTagVocabulary[] = {
		{
			DocDescription::Failure,
			DocItemForm::Tag,
			"@throws",
			"",
			"",
			{"@exception", "@raise", "@throw", "@throws", "\\exception", "\\throw", "\\throws"}
		},
		{DocDescription::NestedSig, DocItemForm::Tag, "@overload", "", "", {"@overload"}},
		{DocDescription::Other, DocItemForm::Tag, "", "", "", {}},
		{
			DocDescription::Param,
			DocItemForm::Tag,
			"@param",
			"@param ",
			"",
			{"@arg", "@argument", "@param", "\\param"},
			{},
			{"in", "in,out", "inout", "out", "out,in"}
		},
		{DocDescription::ParamList, DocItemForm::Tag, "", "", "", {}},
		{
			DocDescription::Return,
			DocItemForm::Tag,
			"@return",
			"@return",
			"",
			{"@result", "@return", "@returns", "\\result", "\\return", "\\returns"},
			"@return"
		},
		{
			DocDescription::Summary,
			DocItemForm::Tag,
			"@brief",
			"",
			"",
			{"@brief", "@desc", JsDescriptionTag, "@short", JsSummaryTag, "\\brief", "\\short"}
		},
		{DocDescription::TypeParam, DocItemForm::Tag, "", "", "", {JsTemplateTag, DoxygenTypeParamTag, "\\tparam"}}
	}; // `AtTag` の説明項目・読取語・生成記法

	using AtTagDefs = decltype(std::to_array(AtTagVocabulary)); // `AtTag` と同じ説明項目を持つ語彙

	/**
	 * 別のシグネチャの説明を始めるタグだけを形式毎の物に替えた `AtTag` の語彙の取得関数（整形仕様 8.4.7）
	 * 語彙の項目の数 V に対し O(V)
	 * @param Tags 形式の公式の文書が，後続の項目を別のシグネチャの説明と定めるタグ
	 * @return 他の説明項目を `AtTag` と共有する語彙
	 */
	constexpr AtTagDefs GetNestedSigVocabulary(const decltype(DocVocabularyEntry::Aliases) &Tags) {
		// 別のシグネチャの説明を始めるタグの置換
		AtTagDefs Vocabulary = std::to_array(AtTagVocabulary);
		std::ranges::find(Vocabulary, DocDescription::NestedSig, &DocVocabularyEntry::Item)->Aliases = Tags;
		// 形式毎の語彙の返戻
		return Vocabulary;
	}

	constexpr AtTagDefs JsDocVocabulary = GetNestedSigVocabulary({"@callback", "@overload"}); // JSDoc の語彙（`@callback` は JSDoc の公式の文書 `https://jsdoc.app/tags-callback`，`@overload` は TypeScript の定義に依る）
	constexpr AtTagDefs YardVocabulary = GetNestedSigVocabulary({"@!method", "@overload"}); // YARD の語彙（公式の文書 Tags Overview の定義に依る）

	constexpr DocVocabularyEntry CalloutVocabulary[] = {
		{DocDescription::Failure, DocItemForm::List, "Throws", "- Throws:", "", {"throws"}},
		{
			DocDescription::Other,
			DocItemForm::List,
			"",
			"",
			"",
			{
				"attention",
				"author",
				"authors",
				"bug",
				"complexity",
				"copyright",
				"date",
				"experiment",
				"important",
				"invariant",
				"keyword",
				"localizationkey",
				"mutatingvariant",
				"nonmutatingvariant",
				"note",
				"postcondition",
				"precondition",
				"recommended",
				"recommendedover",
				"remark",
				"remarks",
				"requires",
				"seealso",
				"since",
				"tag",
				"todo",
				"version",
				"warning"
			}
		},
		{DocDescription::Param, DocItemForm::List, "Parameter", "- Parameter ", ":", {"parameter"}},
		{DocDescription::ParamList, DocItemForm::List, "Parameters", "- Parameters:", "", {"parameters"}},
		{DocDescription::Return, DocItemForm::List, "Returns", "- Returns:", "", {"returns"}, "- Returns:"},
		{DocDescription::Summary, DocItemForm::Prose, "", "", "", {}}
	}; // `Callout` の説明項目・読取語・生成記法

	constexpr DocVocabularyEntry DocstringVocabulary[] = {
		{DocDescription::Failure, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Other, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Param, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::ParamList, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Return, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Summary, DocItemForm::Prose, "", "", "", {}, {}, {}, {}, DocStylePolicy::SrcOwned}
	}; // `Docstring` の説明項目・読取語・生成記法

	constexpr DocVocabularyEntry MarkdownHeadingVocabulary[] = {
		{DocDescription::Failure, DocItemForm::Heading, "Errors", "# Errors", "", {"Errors", "Panics"}},
		{DocDescription::Other, DocItemForm::Heading, "", "", "", {}},
		{DocDescription::Param, DocItemForm::HeadingList, "", "* `", "`", {}},
		{DocDescription::ParamList, DocItemForm::Heading, "Arguments", "# Arguments", "", {"Arguments"}, "# Arguments"},
		{DocDescription::Return, DocItemForm::Heading, "Returns", "# Returns", "", {"Returns"}, "# Returns"},
		{DocDescription::Summary, DocItemForm::Prose, "", "", "", {}}
	}; // `MarkdownHeading` の説明項目・読取語・生成記法

	constexpr DocVocabularyEntry ProseVocabulary[] = {
		{DocDescription::Failure, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Other, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Param, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::ParamList, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Return, DocItemForm::Prose, "", "", "", {}},
		{DocDescription::Summary, DocItemForm::Prose, "", "", "", {}, {}, {}, {}, DocStylePolicy::NameSummary}
	}; // `Prose` の説明項目・読取語・生成記法

	constexpr DocVocabularyEntry XmlTagVocabulary[] = {
		{DocDescription::Failure, DocItemForm::XmlElement, "exception", "<exception", "", {"exception"}},
		{
			DocDescription::Other,
			DocItemForm::XmlElement,
			"",
			"",
			"",
			{"example", "include", "inheritdoc", "permission", "remarks", "seealso", "value"}
		},
		{DocDescription::Param, DocItemForm::XmlElement, "param", "<param name=\"", "\"></param>", {"param"}, {}, {}, "name"},
		{DocDescription::ParamList, DocItemForm::XmlElement, "", "", "", {}},
		{DocDescription::Return, DocItemForm::XmlElement, "returns", "<returns>", "</returns>", {"returns"}, "<returns></returns>"},
		{DocDescription::Summary, DocItemForm::XmlElement, "summary", "<summary>", "</summary>", {"summary"}, "<summary></summary>"},
		{
			DocDescription::TypeParam,
			DocItemForm::XmlElement,
			"typeparam",
			"<typeparam name=\"",
			"\"></typeparam>",
			{"typeparam"},
			{},
			{},
			"name"
		}
	}; // `XmlTag` の説明項目・読取語・生成記法

	// 整形仕様 8.4.9 の表が形式毎に挙げる説明項目の種類（表の順で寄せる為に順を保つ，其の表に無い形式は規約の表の種類）
	constexpr DocItemOrderEntry DoxygenItemOrder[] = {
		{DocDescription::Other, "@attention"},
		{DocDescription::TypeParam, DoxygenTypeParamTag},
		{DocDescription::Param, "@param"},
		{DocDescription::Return, "@return"},
		{DocDescription::Other, "@retval", false, true},
		{DocDescription::Failure, "@throws"},
		{DocDescription::Other, "@deprecated"},
		{DocDescription::Other, "@warning"},
		{DocDescription::Other, "@note"}
	}; // Doxygen の説明項目の順

	constexpr DocItemOrderEntry XmlItemOrder[] = {
		{DocDescription::Summary, "summary"},
		{DocDescription::Other, "remarks"},
		{DocDescription::TypeParam, "typeparam"},
		{DocDescription::Param, "param"},
		{DocDescription::Return, "returns"},
		{DocDescription::Other, "value"},
		{DocDescription::Failure, "exception"}
	}; // C# の XML の説明項目の順

	constexpr DocItemOrderEntry JavadocItemOrder[] = {
		{DocDescription::Other, "@deprecated"},
		{DocDescription::TypeParam},
		{DocDescription::Param, "@param"},
		{DocDescription::Return, "@return"},
		{DocDescription::Failure, "@throws"},
		{DocDescription::Other, "@since"},
		{DocDescription::Other, "@version"},
		{DocDescription::Other, "@author"},
		{DocDescription::Other, "@see"},
		{DocDescription::Other, "@apiNote"},
		{DocDescription::Other, "@implSpec"},
		{DocDescription::Other, "@implNote"}
	}; // Javadoc の説明項目の順（型仮引数は名前を山括弧で囲む `@param` の項目）

	constexpr DocItemOrderEntry KDocItemOrder[] = {
		{DocDescription::Param, "@param", true},
		{DocDescription::Return, "@return", true},
		{DocDescription::Failure, "@throws", true},
		{DocDescription::Other, KDocPropertyTag, true, true}
	}; // KDoc の説明項目の順

	constexpr DocItemOrderEntry PhpDocItemOrder[] = {
		{DocDescription::Other, "@deprecated"},
		{DocDescription::Param, "@param", true},
		{DocDescription::Return, "@return", true},
		{DocDescription::Failure, "@throws", true},
		{DocDescription::Other, "@see", false, true},
		{DocDescription::Other, "@link", false, true},
		{DocDescription::Other, "@since"},
		{DocDescription::Other, "@version"},
		{DocDescription::Other, "@author"},
		{DocDescription::Other, "@copyright"},
		{DocDescription::Other, "@uses", false, true},
		{DocDescription::Other, "@used-by", false, true},
		{DocDescription::Other, JsTemplateTag, false, true}
	}; // PHPDoc の説明項目の順

	constexpr DocItemOrderEntry JsDocItemOrder[] = {
		{DocDescription::Other, "@deprecated"},
		{DocDescription::TypeParam, JsTemplateTag, true},
		{DocDescription::Param, "@param", true},
		{DocDescription::Return, "@return", true},
		{DocDescription::Failure, "@throws", true},
		{DocDescription::Other, "@since"},
		{DocDescription::Other, "@version"},
		{DocDescription::Other, "@author"},
		{DocDescription::Other, "@see"}
	}; // JSDoc の説明項目の順

	constexpr DocItemOrderEntry YardItemOrder[] =
	{{DocDescription::Param, "@param", true}, {DocDescription::Return, "@return", true}, {DocDescription::Failure, "@raise", true}}; // YARD の説明項目の順

	constexpr DocItemOrderEntry StructuredItemOrder[] =
	{{DocDescription::Param}, {DocDescription::Return}, {DocDescription::Failure}}; // タグを持たない形式の説明項目の順（引数・戻値・失敗条件）

	/**
	 * Profile が採用するドキュメント語彙の取得関数
	 * @param Style 項目の記法
	 * @param Lang 対象言語
	 * @return 静的な定義だけを参照する変更不能な語彙
	 */
	std::span<const DocVocabularyEntry> GetDocVocabulary(const Core::DocStyle Style, const ::Lang Lang) {
		// ドキュメント形式に対応する語彙の選択
		switch(Style) {
		case Core::DocStyle::AtTag:
			// JSDoc の語彙の返戻
			if(Lang.IsJsTs()) return JsDocVocabulary;
			// YARD の語彙の返戻
			if(Lang == Lang::Ruby) return YardVocabulary;
			// 対応する語彙の返戻
			return AtTagVocabulary;
		case Core::DocStyle::Callout:
			// 対応する語彙の返戻
			return CalloutVocabulary;
		case Core::DocStyle::Docstring:
			// 対応する語彙の返戻
			return DocstringVocabulary;
		case Core::DocStyle::MarkdownHeading:
			// 対応する語彙の返戻
			return MarkdownHeadingVocabulary;
		case Core::DocStyle::Prose:
			// 対応する語彙の返戻
			return ProseVocabulary;
		case Core::DocStyle::XmlTag:
			// 対応する語彙の返戻
			return XmlTagVocabulary;
		}
		// 対応する記法が無い事の返戻
		return {};
	}
} // namespace

/**
 * アクセス修飾の意味と長さの読取関数
 * @param Text 空白で区切ったアクセス修飾
 * @return 語の順に依らない意味と長さ（未知の語は未登録の集合）
 * @throws std::bad_alloc 可視性のトークン列を確保出来ない場合
 * @throws std::length_error トークン列の長さが上限を超える場合
 */
Core::AccessMeaning GrammarProfile::ReadAccessMeaning(const std::string_view Text) const {
	// 登録より長い本文の未確定な意味の返戻
	if(Text.size() > AccessLimit) return Core::AccessMeaning::Unknown;
	Core::AccessMeaning Result;
	std::string Canonical;
	for(size_t Start = 0; Start < Text.size();) {
		while(Start < Text.size() && std::isspace(static_cast<unsigned char>(Text[Start]))) ++Start;
		if(Start == Text.size()) break;
		size_t End = Start;
		while(End < Text.size() && !std::isspace(static_cast<unsigned char>(Text[End]))) ++End;
		const std::string_view Token = Text.substr(Start, End - Start);
		const std::unordered_map<std::string_view, uint64_t>::const_iterator Found = AccessSymbols.find(Token);
		// 登録されて居ない語の集合の返戻
		if(Found == AccessSymbols.end()) return Core::AccessMeaning::Unknown;
		Result.Mask |= Found->second;
		if(!Canonical.empty()) Canonical += ' ';
		Canonical += Token;
		Start = End;
	}
	Result.Length = Canonical.size();
	if(
		const std::vector<std::string_view>::const_iterator Exact = std::ranges::find(Rules.AccessOrder, Canonical);
		Exact != Rules.AccessOrder.end()
	) Result.ExactRank = static_cast<int>(Exact - Rules.AccessOrder.begin());
	// 入力側で確定したアクセス修飾の意味の返戻
	return Result;
}

/**
 * 明示キャストの組込型の読取関数
 * @param Type 入力側が確定した変換先の型のテキスト
 * @return 修飾と参照・間接参照を除き組込型だけから成れば `true`
 */
bool GrammarProfile::IsBuiltinCastType(std::string_view Type) {
	// 型名・配列・関数等を含めない，変換先の組込型のトークンの走査
	bool HasBuiltin = false;
	while(!Type.empty()) {
		Type.remove_prefix(std::min(Type.find_first_not_of(" \t\r\n*&"), Type.size()));
		if(Type.empty()) break;
		if(Type.starts_with("/*")) {
			const size_t End = Type.find("*/", 2);
			// 閉じて居ないコメントを持つ型の対象外の返戻
			if(End == std::string_view::npos) return false;
			Type.remove_prefix(End + 2);
			continue;
		}
		if(Type.starts_with("//")) {
			Type.remove_prefix(std::min(Type.find('\n'), Type.size()));
			continue;
		}
		const size_t End = std::min(Type.find_first_of(" \t\r\n*&/"), Type.size());
		// 型のトークンに使わない記号の対象外の返戻
		if(!End) return false;
		const std::string_view Token = Type.substr(0, End);
		Type.remove_prefix(End);
		if(Token == LintRules::ConstQualifier || Token == LintRules::VolatileQualifier) continue;
		// 組込型以外のトークンを持つ変換先の対象外の返戻
		if(std::ranges::find(LintRules::CastBuiltinWords, Token) == std::end(LintRules::CastBuiltinWords)) return false;
		HasBuiltin = true;
	}
	// 組込型のトークンだけで構成する型かの返戻
	return HasBuiltin;
}

/**
 * 数値リテラルの分類関数
 * 整数部・小数部・指数の後に残る接尾辞を文法の固定登録で照合し，虚数の係数を整数又は実数へ読み替えない
 * テキストの長さ L と登録した接尾辞の総長 S に対し O(L + S)
 * @param Text リテラルの文字列
 * @return 整数・浮動小数又は其の他の分類
 */
Core::NumericLiteralKind GrammarProfile::ReadNumericLiteral(const std::string_view Text) const {
	// 数値リテラルの基数と開始位置の取得
	using Core::NumericLiteralKind;
	const NumericHead Head = ReadNumericHead(Text);
	const size_t Tail = ReadNumericTail(Text, Head);
	const bool IsFloating = Tail > Head.End;
	const std::string_view Suffix = Text.substr(Tail);
	const bool HasImaginarySuffix =
	Suffix.size() == 1 && Rules.ImaginaryLiteralSuffixes.find(Suffix.front()) != std::string_view::npos;
	// 虚数の型と係数の記法を分けた分類の返戻
	if(HasImaginarySuffix) return IsFloating ? NumericLiteralKind::ImaginaryFloatingPoint : NumericLiteralKind::ImaginaryInteger;
	const bool HasTypeSuffix = std::ranges::find(Rules.NumericTypeSuffixes, Suffix) != Rules.NumericTypeSuffixes.end();
	const bool IsFloatType = std::ranges::find(LintRules::FloatTypeSuffixes, Suffix) != std::end(LintRules::FloatTypeSuffixes);
	const bool HasFloatType = Head.Base == 10 && HasTypeSuffix && IsFloatType;
	const bool HasIntegerSuffix = std::ranges::find(Rules.IntegerLiteralSuffixes, Suffix) != Rules.IntegerLiteralSuffixes.end();
	// 型接尾辞を持つ実数又は小数部・指数を持つ実数の分類の返戻
	if(
		const bool HasFloatSuffix = Suffix.size() == 1 && Rules.FloatingLiteralSuffixes.find(Suffix.front()) != std::string_view::npos;
		IsFloating || HasFloatType || HasFloatSuffix && !HasIntegerSuffix
	) {
		// 登録した型接尾辞を持つ浮動小数の返戻
		if(Suffix.empty() || HasFloatType || HasFloatSuffix) return NumericLiteralKind::FloatingPoint;
		// 実数の型接尾辞でない値の返戻
		return NumericLiteralKind::Other;
	}
	const bool IsInteger =
	Head.End > ReadNumericPrefix(Text, false).End && (Suffix.empty() || HasTypeSuffix && !IsFloatType || HasIntegerSuffix);
	// 整数の全桁と登録した型接尾辞を持つ分類の返戻
	if(IsInteger) return NumericLiteralKind::Integer;
	// 未登録の接尾辞又は整数の桁を持たない値の返戻
	return NumericLiteralKind::Other;
}

/**
 * 入力リテラルの値を対象言語の真偽へ変換する関数
 * 型やエスケープの値を確定出来ない綴りは未確定とする
 * リテラル長 L と固定の型接尾辞の総長 S に対し O(L + S)
 * @param Text 解析用マーカーを除いたリテラル
 * @param Roles 入力ノードの構文の役割
 * @return 確定した真偽と数値の区分，又は未確定
 */
Core::ConstantTruth GrammarProfile::GetLiteralTruth(const std::string_view Text, const Core::RoleSet &Roles) const {
	// 定数の真偽判定に用いる型
	using Core::ConstantTruth;
	const bool IsNumericLanguage =
	Lang == Lang::C || Lang == Lang::Cpp || Lang == Lang::PHP || Lang.IsJsTs() || Lang == Lang::Ruby || Lang == Lang::Python;
	// リテラルを数値・文字列から真偽へ変換しない言語の返戻
	if(!IsNumericLanguage || Text.empty()) return ConstantTruth::Unknown;
	if(Roles.test(static_cast<size_t>(Core::Role::NumLiteral))) {
		// Ruby の数値は０を含めて真である事の返戻
		if(Lang == Lang::Ruby) return ConstantTruth::NumericTrue;
		const size_t Sign = Text.front() == '+' || Text.front() == '-' ? 1 : 0;
		const std::string_view Number = Text.substr(Sign);
		const NumericHead Prefix = ReadNumericPrefix(Number, Lang == Lang::C || Lang == Lang::Cpp || Lang == Lang::PHP);
		bool HasDigit = false, HasValue = false, HasPoint = false;
		size_t FractionPlaces = 0, FirstValuePlace = 0, Pos = Prefix.End;
		for(; Pos < Number.size(); ++Pos) {
			const unsigned char Char = Number[Pos];
			if(Char == Rules.DigitSeparator) continue;
			if(Char == '.' && !HasPoint && (Prefix.Base == 10 || Prefix.Base == 16)) {
				HasPoint = true;
				continue;
			}
			const unsigned char Lower = static_cast<unsigned char>(Char | 0X20);
			const unsigned Digit = Char >= '0' && Char <= '9' ?
			static_cast<unsigned>(Char - '0') :
			Lower >= 'a' && Lower <= 'f' ? static_cast<unsigned>(Lower + 10 - 'a') : Prefix.Base;
			if(Digit >= Prefix.Base) break;
			HasDigit = true;
			if(HasPoint) ++FractionPlaces;
			if(Digit && !HasValue) FirstValuePlace = FractionPlaces;
			HasValue = HasValue || static_cast<bool>(Digit);
		}
		// 桁の無いトークンの返戻
		if(!HasDigit) return ConstantTruth::Unknown;
		int Exponent = 0;
		const bool HasExponent = Pos < Number.size() &&
		(Prefix.Base == 16 ? Number[Pos] == 'p' || Number[Pos] == 'P' : Number[Pos] == 'e' || Number[Pos] == 'E');
		if(HasExponent) {
			++Pos;
			if(Pos < Number.size() && Number[Pos] == '+') ++Pos;
			const std::from_chars_result Read = std::from_chars(Number.data() + Pos, Number.data() + Number.size(), Exponent);
			// 指数を確定出来ない場合の返戻
			if(Read.ec != std::errc()) return ConstantTruth::Unknown;
			Pos = static_cast<size_t>(Read.ptr - Number.data());
		}
		const std::string_view Suffix = Number.substr(Pos);
		const bool IsFloatSuffix = Suffix.size() == 1 && Rules.FloatingLiteralSuffixes.find(Suffix.front()) != std::string_view::npos;
		bool IsKnownSuffix = Suffix.empty() || IsFloatSuffix ||
		Suffix.size() == 1 && Rules.ImaginaryLiteralSuffixes.find(Suffix.front()) != std::string_view::npos;
		if(!IsKnownSuffix) for(const std::string_view Known : Rules.IntegerLiteralSuffixes) if(Suffix == Known) {
			IsKnownSuffix = true;
			break;
		}
		// 利用者定義の型への変換等を持ち得る接尾辞の返戻
		if(!IsKnownSuffix) return ConstantTruth::Unknown;
		// `BigInt` の真偽は確定出来るが，単項の加算が数値型と同じ契約でない事の返戻
		if(Lang.IsJsTs() && Suffix == "n") return HasValue ? ConstantTruth::True : ConstantTruth::False;
		// 非零の浮動小数が０へ丸められ得る範囲は，対象の表現を証明せず真にしない
		if(HasValue && (HasPoint || HasExponent || IsFloatSuffix)) {
			constexpr int Minimum = std::numeric_limits<float>::min_exponent10;
			// １６進の小数・指数は２進の丸めの事実が必要である事の返戻
			if(
				Prefix.Base != 10 || FirstValuePlace > static_cast<size_t>(-Minimum) || Exponent < Minimum + static_cast<int>(FirstValuePlace)
			) return ConstantTruth::Unknown;
		}
		// ０か非零かから確定した数値の真偽の返戻
		return HasValue ? ConstantTruth::NumericTrue : ConstantTruth::NumericFalse;
	}
	// 通常の引用文字列以外は補間・専用のデコードを此処で仮定しない事の返戻
	if(!Roles.test(static_cast<size_t>(Core::Role::StrLikeAll)) || Text.size() < 2) return ConstantTruth::Unknown;
	// Ruby の文字列は空でも真である事の返戻
	if(Lang == Lang::Ruby) return ConstantTruth::True;
	const char Quote = Text.front();
	// 接頭辞・接尾辞又は専用の区切を持つ文字列の返戻
	if(Quote != '"' && Quote != '\'' || Text.back() != Quote) return ConstantTruth::Unknown;
	const std::string_view Body = Text.substr(1, Text.size() - 2);
	// エスケープ・複数の引用の連結の値を確定しない事の返戻
	for(const char Char : Body) if(Char == '\\' || Char == Quote) return ConstantTruth::Unknown;
	// C / C++ の通常の文字列は，空でも非零のアドレスへ変換する事の返戻
	if((Lang == Lang::C || Lang == Lang::Cpp) && Quote == '"') return ConstantTruth::True;
	// PHP は空文字列と１文字の０だけを偽に変換する事の返戻
	if(Lang == Lang::PHP) return Body.empty() || Body == "0" ? ConstantTruth::False : ConstantTruth::True;
	// C の文字定数の値が必要である場合の返戻
	if(Lang == Lang::C || Lang == Lang::Cpp) {
		// 単一の字の値を確定出来ない場合の返戻
		if(Body.size() != 1) return ConstantTruth::Unknown;
		// 入力に在る字の値から確定した数値の真偽の返戻
		return Body.front() ? ConstantTruth::NumericTrue : ConstantTruth::NumericFalse;
	}
	// 其の他の通常の文字列の空否からの返戻
	return Body.empty() ? ConstantTruth::False : ConstantTruth::True;
}

/**
 * 値を０又は１と確定した整数のリテラルの値の読取関数
 * 基数・桁区切・先行する０・登録した型接尾辞に依らず，整数の分類と真偽を確定した数値の整数部の桁から値を読む
 * リテラル長 L と固定の型接尾辞の総長 S に対し O(L + S)
 * @param Text 数値のリテラル（符号を含まない）
 * @return 値が１なら `true`，０なら `false`，其の他の値・整数でないテキスト又は真偽を確定出来ない数値なら無
 */
std::optional<bool> GrammarProfile::ReadUnitInt(const std::string_view Text) const {
	Core::RoleSet Roles;
	Roles.set(static_cast<size_t>(Core::Role::NumLiteral));
	// 整数の分類と真偽を確定出来ない数値の返戻
	if(
		ReadNumericLiteral(Text) != Core::NumericLiteralKind::Integer || GetLiteralTruth(Text, Roles) == Core::ConstantTruth::Unknown
	) return std::nullopt;
	// ０と１は基数に依らず同じ桁で綴る為，先行する０と桁区切を除いた整数部で判定する
	const size_t First = ReadNumericPrefix(Text, false).End, Last = ReadNumericHead(Text).End;
	size_t Ones = 0;
	// 符号を含む数値のテキストの返戻
	if(Last == First) return std::nullopt;
	for(size_t Pos = First; Pos < Last; ++Pos) {
		// 先行する０と，整数部の読取が飛ばした桁区切の読飛し
		if(Text[Pos] == '0' && !Ones || !std::isalnum(static_cast<unsigned char>(Text[Pos]))) continue;
		// ０又は１でない値の返戻
		if(Text[Pos] != '1' || Ones++) return std::nullopt;
	}
	// 読んだ値の返戻
	return static_cast<bool>(Ones);
}

/**
 * 文法のフィールドに対応する子の役割の取得関数
 * O(1)
 * @param Field 文法のフィールドの識別子
 * @return 共通の子の役割（未使用のフィールドは無い）
 */
Core::ChildRole GrammarProfile::GetChildRoleOf(const TSFieldId Field) const {
	return Field < FieldRoles.size() ? FieldRoles[Field] : Core::ChildRole::None;
}

/**
 * 文法のフィールドの名前に対応する子の役割の取得関数
 * フィールドの名前の長さ L と文法のフィールドの数 F に対し O(L F)
 * @param Name パーサーから読んだフィールドの名前
 * @return 登録済の子の役割，フィールドが無ければ無
 */
Core::ChildRole GrammarProfile::GetChildRoleOf(const std::string_view Name) const {
	// 文法毎に登録したフィールドの役割の返戻
	return GetChildRoleOf(ts_language_field_id_for_name(Lang.GetTreeSitterLang(), Name.data(), static_cast<uint32_t>(Name.size())));
}

/**
 * 入力側だけが区別するフィールドの役割の中核の子の役割への対応関数
 * 同じ中核の役割へ写るフィールドの名前（`function` と `method` 等）を入力側の照合では区別し，中核へは共通の役割だけを渡す
 * O(1)
 * @param Role フィールドの役割
 * @return 中核の子の役割
 */
Core::ChildRole GrammarProfile::CommonChildRole(const Core::ChildRole Role) {
	// 対象の種類に従う処理の選択
	switch(Role) {
	case Core::ChildRole::ArgField:
	case Core::ChildRole::BlockField:
	case Core::ChildRole::DirectiveField:
	case Core::ChildRole::ScopeField:
		// 共通の役割を持たないフィールドの返戻
		return Core::ChildRole::Other;
	case Core::ChildRole::SizeField:
		// 配列の寸法のフィールドの返戻
		return Core::ChildRole::Length;
	case Core::ChildRole::FunctionField:
	case Core::ChildRole::MethodField:
		// 呼ぶ関数のフィールドの返戻
		return Core::ChildRole::Function;
	case Core::ChildRole::ObjectField:
	case Core::ChildRole::ReceiverField:
		// 受手のフィールドの返戻
		return Core::ChildRole::Object;
	case Core::ChildRole::OperatorField:
		// 演算子のフィールドの返戻
		return Core::ChildRole::Operator;
	case Core::ChildRole::ParamsField:
		// 仮引数のフィールドの返戻
		return Core::ChildRole::Params;
	default:
		// 其の儘中核の役割であるフィールドの返戻
		return Role;
	}
}

/**
 * ノード名の種別の検索関数
 * ノード名長 L と候補数 K に対し O(K L)
 * @param Name 文法のノード名
 * @param IsNamed 構文のノードか（偽はトークン）
 * @return 種別（文法に無ければ無い）
 */
const Core::KindDef *GrammarProfile::Find(const std::string_view Name, const bool IsNamed) const {
	// ノード名に対応する文法記号の検索
	const TSSymbol Symbol =
	ts_language_symbol_for_name(Lang.GetTreeSitterLang(), Name.data(), static_cast<uint32_t>(Name.size()), IsNamed);
	// 種別の返戻
	return !Symbol ? nullptr : KindsBySymbol.empty() ? &Kinds[Symbol] : KindsBySymbol[Symbol];
}

/**
 * 子の役割に対応する文法のフィールドの取得関数
 * O(1)
 * @param Role 子の役割
 * @return 其の役割へ写る文法のフィールドの識別子（無ければ空）
 */
std::span<const TSFieldId> GrammarProfile::GetFieldsOf(const Core::ChildRole Role) const {
	// 子の役割の表の添字の取得
	const size_t RoleIdx = static_cast<size_t>(Role);
	// 役割へ写るフィールドの返戻
	return RoleIdx < FieldsByRole.size() ? std::span<const TSFieldId>(FieldsByRole[RoleIdx]) : std::span<const TSFieldId>();
}

/**
 * 記号の生成規則が割り当て得る文法のフィールドの取得関数
 * O(1)
 * @param Symbol 別名・公開記号へ対応付ける前の文法の記号（記号表の外はパーサーのエラー領域）
 * @return 昇順のフィールドの識別子（エラー領域は全てのフィールド）
 * @throws std::out_of_range 言語が生成した表の範囲外の場合
 */
std::span<const TSFieldId> GrammarProfile::GetFieldsOfSymbol(const TSSymbol Symbol) const {
	// 記号表の外の記号をエラー領域の番号へ寄せた，生成済のフィールドの列の返戻
	return GetGrammarFieldsOf(Lang, Symbol < SymbolNames.size() ? Symbol : static_cast<TSSymbol>(SymbolNames.size()));
}

/**
 * 文法のフィールドに対応する中核の子の役割のマーカーの取得関数
 * O(1)
 * @param Field フィールドの識別子
 * @return 中核の子の役割のマーカー（フィールドでなければ０）
 */
uint64_t GrammarProfile::GetFieldBits(const TSFieldId Field) const {
	// 文法のフィールドに対応する子の役割の取得
	const Core::ChildRole Role = GetChildRoleOf(Field);
	// フィールドでない子と，中核の子の役割のマーカーの返戻
	return Role == Core::ChildRole::None ? 0 : uint64_t{1} << static_cast<uint8_t>(CommonChildRole(Role));
}

/**
 * 文法に在るフィールドの役割の中核のマーカーの取得関数
 * O(1)
 * @param Role 入力側で区別するフィールドの役割
 * @return 文法にフィールドが在れば中核の子の役割のビット，無ければ０
 */
uint64_t GrammarProfile::GetFieldBits(const Core::ChildRole Role) const {
	const std::span<const TSFieldId> Fields = GetFieldsOf(Role);
	// 文法に在るフィールドだけの中核のマーカーの返戻
	return Fields.empty() ? 0 : GetFieldBits(Fields.front());
}

/**
 * 子の評価時機の固定契約の取得関数
 * 式・宣言・制御構文の入口と作成時の評価位置を同じ契約へ投影する
 * 固定の文法定義の数 K に対し O(K)（記号表の構築時だけ）
 * @param Lang 対象言語
 * @param Name 文法のノード名
 * @param Roles 投影済の構文の役割
 * @return 名前付の子の評価時機と，既定と異なる位置
 * @throws std::bad_alloc 固定の位置の列を確保出来ない場合
 * @throws std::length_error 固定の位置の列が要素数上限を超える場合
 */
Core::EvaluationDef GrammarProfile::GetEvaluationDef(
	const ::Lang Lang,
	const std::string_view Name,
	const Core::RoleSet &Roles
) {
	// 評価順序の定義に用いる型
	using Class = Core::EvaluationClass;
	using Field = Core::ChildRole;
	// 名前を持つ全ての文法で評価が同じ名前は名前だけで登録し，文法に依って評価が異なる物は言語毎に登録する
	struct NamedEntry {
		std::string_view Name;
		Class Children; // 各子を評価する時機
	};
	struct Entry {
		::Lang::ID Lang;
		std::string_view Name;
		Class Children; // 各子を評価する時機
	};
	static constexpr NamedEntry NamedEntries[]{
		{"abstract_class_declaration", Class::Required},
		{"alignof_expression", Class::Unevaluated},
		{"annotation_argument_list", Class::Unevaluated},
		{"anonymous_object_creation_expression", Class::Required},
		{"array_access", Class::Required},
		{"array_creation_expression", Class::Required},
		{"array_element_initializer", Class::Required},
		{"array_expression", Class::Required},
		{"array_initializer", Class::Required},
		{"array_literal", Class::Required},
		{"array_rank_specifier", Class::Required},
		{"as_expression", Class::Required},
		{"assignment_statement", Class::Required},
		{"attribute_argument", Class::Unevaluated},
		{"attribute_argument_list", Class::Unevaluated},
		{"attribute_declaration", Class::Unevaluated},
		{"attribute_group", Class::Unevaluated},
		{"attribute_item", Class::Unevaluated},
		{"attribute_specifier", Class::Unevaluated},
		{"await_expression", Class::Required},
		{"bare_string", Class::Required},
		{"bare_symbol", Class::Required},
		{"base_field_initializer", Class::Required},
		{"block_argument", Class::Required},
		{"chained_string", Class::Required},
		{"check_expression", Class::Required},
		{"checked_expression", Class::Required},
		{"class_definition", Class::Required},
		{"class_heritage", Class::Required},
		{"class_literal", Class::Unevaluated},
		{"class_static_block", Class::Required},
		{"clone_expression", Class::Required},
		{"collection_element", Class::Required},
		{"collection_expression", Class::Required},
		{"collection_literal", Class::Required},
		{"communication_case", Class::Conditional},
		{"composite_literal", Class::Required},
		{"compound_literal_expression", Class::Required},
		{"computed_property_name", Class::Required},
		{"const_block", Class::Unevaluated},
		{"const_item", Class::Unevaluated},
		{"const_parameter", Class::Unevaluated},
		{"constructor_delegation_call", Class::Required},
		{"constructor_expression", Class::Required},
		{"constructor_invocation", Class::Required},
		{"constructor_suffix", Class::Required},
		{"consume_expression", Class::Required},
		{"decltype", Class::Unevaluated},
		{"default_expression", Class::Unevaluated},
		{"delegation_specifier", Class::Required},
		{"delete_expression", Class::Required},
		{"delete_statement", Class::Required},
		{"dictionary_literal", Class::Required},
		{"dictionary_splat", Class::Required},
		{"dimensions_expr", Class::Required},
		{"do_block", Class::Deferred},
		{"dynamic_variable_name", Class::Required},
		{"echo_statement", Class::Required},
		{"element_access_expression", Class::Required},
		{"element_binding_expression", Class::Required},
		{"encapsed_string", Class::Required},
		{"enum_assignment", Class::Required},
		{"error_suppression_expression", Class::Required},
		{"explicit_delegation", Class::Required},
		{"expression_element", Class::Required},
		{"expression_list", Class::Required},
		{"expression_reference_pattern", Class::Required},
		{"extends_clause", Class::Required},
		{"extension_expression", Class::Required},
		{"field_definition", Class::Deferred},
		{"for_clause", Class::Conditional},
		{"format_expression", Class::Required},
		{"format_specifier", Class::Required},
		{"from_clause", Class::Required},
		{"function_static_declaration", Class::Conditional},
		{"hash", Class::Required},
		{"hash_splat_argument", Class::Required},
		{"implements_clause", Class::Unevaluated},
		{"implicit_array_creation_expression", Class::Required},
		{"implicit_object_creation_expression", Class::Required},
		{"implicit_stackalloc_expression", Class::Required},
		{"include_expression", Class::Required},
		{"include_once_expression", Class::Required},
		{"indexing_expression", Class::Required},
		{"initializer_pair", Class::Required},
		{"inner_attribute_item", Class::Unevaluated},
		{"instantiation_expression", Class::Required},
		{"interpolated_expression", Class::Required},
		{"interpolated_string_expression", Class::Required},
		{"interpolation_alignment_clause", Class::Required},
		{"is_expression", Class::Required},
		{"is_pattern_expression", Class::Required},
		{"join_clause", Class::Deferred},
		{"key_path_string_expression", Class::Unevaluated},
		{"keyed_element", Class::Required},
		{"keyword_argument", Class::Required},
		{"let_condition", Class::Required},
		{"lexical_declaration", Class::Required},
		{"line_string_literal", Class::Required},
		{"list_splat", Class::Required},
		{"literal_element", Class::Required},
		{"literal_value", Class::Required},
		{"local_declaration_statement", Class::Required},
		{"makeref_expression", Class::Required},
		{"marker_annotation", Class::Unevaluated},
		{"match_pattern", Class::Conditional},
		{"method_definition", Class::Deferred},
		{"multi_line_string_literal", Class::Required},
		{"named_expression", Class::Required},
		{"navigation_expression", Class::Required},
		{"navigation_suffix", Class::Required},
		{"new_declarator", Class::Required},
		{"new_expression", Class::Required},
		{"noexcept", Class::Unevaluated},
		{"non_null_expression", Class::Required},
		{"object_creation_expression", Class::Required},
		{"object_literal", Class::Required},
		{"object_pattern", Class::Required},
		{"offsetof_expression", Class::Unevaluated},
		{"open_end_range_expression", Class::Required},
		{"open_start_range_expression", Class::Required},
		{"pair_pattern", Class::Required},
		{"parameter_pack_expansion", Class::Required},
		{"parenthesized_list_splat", Class::Required},
		{"pointer_expression", Class::Required},
		{"postfix_expression", Class::Required},
		{"postfix_unary_expression", Class::Required},
		{"prefix_expression", Class::Required},
		{"prefix_unary_expression", Class::Required},
		{"print_intrinsic", Class::Required},
		{"property_delegate", Class::Required},
		{"public_field_definition", Class::Deferred},
		{"range_clause", Class::Required},
		{"receive_statement", Class::Conditional},
		{"ref_expression", Class::Required},
		{"reference_assignment_expression", Class::Required},
		{"reference_expression", Class::Required},
		{"require_expression", Class::Required},
		{"require_once_expression", Class::Required},
		{"requires_clause", Class::Unevaluated},
		{"requires_expression", Class::Unevaluated},
		{"resource", Class::Required},
		{"resource_specification", Class::Required},
		{"right_assignment_list", Class::Required},
		{"satisfies_expression", Class::Required},
		{"scoped_property_access_expression", Class::Required},
		{"select_statement", Class::Required},
		{"send_statement", Class::Required},
		{"sequence_expression", Class::Required},
		{"shell_command_expression", Class::Required},
		{"short_var_declaration", Class::Required},
		{"singleton_class", Class::Required},
		{"sizeof_expression", Class::Unevaluated},
		{"slice", Class::Required},
		{"slice_expression", Class::Required},
		{"splat_argument", Class::Required},
		{"spread_element", Class::Required},
		{"spread_expression", Class::Required},
		{"stackalloc_expression", Class::Required},
		{"static_assert_declaration", Class::Unevaluated},
		{"static_variable_declaration", Class::Conditional},
		{"string_array", Class::Required},
		{"struct_expression", Class::Required},
		{"subshell", Class::Required},
		{"symbol_array", Class::Required},
		{"template_argument_list", Class::Unevaluated},
		{"template_string", Class::Required},
		{"template_substitution", Class::Required},
		{"test_pattern", Class::Conditional},
		{"tuple_expression", Class::Required},
		{"type_alias_statement", Class::Unevaluated},
		{"type_annotation", Class::Unevaluated},
		{"type_assertion", Class::Required},
		{"type_assertion_expression", Class::Required},
		{"type_conversion_expression", Class::Required},
		{"type_projection", Class::Unevaluated},
		{"type_query", Class::Unevaluated},
		{"typeof_expression", Class::Unevaluated},
		{"unary_op_expression", Class::Required},
		{"unsafe_expression", Class::Required},
		{"unset_statement", Class::Required},
		{"update_expression", Class::Required},
		{"value_argument", Class::Required},
		{"value_pack_expansion", Class::Conditional},
		{"value_parameter_pack", Class::Required},
		{"var_declaration", Class::Required},
		{"var_spec", Class::Required},
		{"var_spec_list", Class::Required},
		{"variadic_argument", Class::Required},
		{"variadic_unpacking", Class::Required},
		{"when_subject", Class::Required},
		{"with_clause", Class::Conditional},
		{"with_expression", Class::Required},
		{"with_item", Class::Required}
	};
	static constexpr Entry Entries[]{
		{::Lang::C, "abstract_array_declarator", Class::Conditional},
		{::Lang::C, "array_declarator", Class::Conditional},
		{::Lang::C, "attribute", Class::Unevaluated},
		{::Lang::C, "generic_expression", Class::Conditional},
		{::Lang::C, "initializer_list", Class::Required},
		{::Lang::C, "type_descriptor", Class::Conditional},
		{::Lang::Cpp, "attribute", Class::Unevaluated},
		{::Lang::Cpp, "field_initializer", Class::Required},
		{::Lang::Cpp, "field_initializer_list", Class::Required},
		{::Lang::Cpp, "type_descriptor", Class::Unevaluated},
		{::Lang::CSharp, "argument", Class::Required},
		{::Lang::CSharp, "array_type", Class::Required},
		{::Lang::CSharp, "attribute", Class::Unevaluated},
		{::Lang::CSharp, "interpolation", Class::Required},
		{::Lang::CSharp, "variable_declaration", Class::Required},
		{::Lang::Java, "annotation", Class::Unevaluated},
		{::Lang::Java, "assert_statement", Class::Conditional},
		{::Lang::Java, "class_body", Class::Required},
		{::Lang::Java, "field_declaration", Class::Required},
		{::Lang::Java, "unary_expression", Class::Required},
		{::Lang::Go, "selector_expression", Class::Required},
		{::Lang::Go, "type_arguments", Class::Unevaluated},
		{::Lang::Rust, "attribute", Class::Unevaluated},
		{::Lang::Rust, "field_initializer", Class::Required},
		{::Lang::Rust, "field_initializer_list", Class::Required},
		{::Lang::Rust, "macro_invocation", Class::Unknown},
		{::Lang::Rust, "range_expression", Class::Required},
		{::Lang::Rust, "type_arguments", Class::Unevaluated},
		{::Lang::Kotlin, "annotation", Class::Unevaluated},
		{::Lang::Kotlin, "class_body", Class::Required},
		{::Lang::Kotlin, "property_declaration", Class::Required},
		{::Lang::Kotlin, "range_expression", Class::Required},
		{::Lang::Kotlin, "string_literal", Class::Required},
		{::Lang::Kotlin, "type_arguments", Class::Unevaluated},
		{::Lang::Kotlin, "type_constraints", Class::Unevaluated},
		{::Lang::Swift, "attribute", Class::Unknown},
		{::Lang::Swift, "defer_statement", Class::Deferred},
		{::Lang::Swift, "directly_assignable_expression", Class::Required},
		{::Lang::Swift, "range_expression", Class::Required},
		{::Lang::Swift, "raw_string_literal", Class::Required},
		{::Lang::Swift, "selector_expression", Class::Unevaluated},
		{::Lang::Swift, "type_arguments", Class::Unevaluated},
		{::Lang::PHP, "argument", Class::Required},
		{::Lang::PHP, "attribute", Class::Unevaluated},
		{::Lang::PHP, "attribute_list", Class::Unevaluated},
		{::Lang::PHP, "cast_expression", Class::Required},
		{::Lang::PHP, "pair", Class::Required},
		{::Lang::JavaScript, "array_pattern", Class::Required},
		{::Lang::JavaScript, "class", Class::Required},
		{::Lang::JavaScript, "class_body", Class::Required},
		{::Lang::JavaScript, "class_declaration", Class::Required},
		{::Lang::JavaScript, "decorator", Class::Conditional},
		{::Lang::JavaScript, "object", Class::Required},
		{::Lang::JavaScript, "pair", Class::Required},
		{::Lang::TypeScript, "array_pattern", Class::Required},
		{::Lang::TypeScript, "class", Class::Required},
		{::Lang::TypeScript, "class_body", Class::Required},
		{::Lang::TypeScript, "class_declaration", Class::Required},
		{::Lang::TypeScript, "decorator", Class::Conditional},
		{::Lang::TypeScript, "enum_body", Class::Required},
		{::Lang::TypeScript, "enum_declaration", Class::Required},
		{::Lang::TypeScript, "object", Class::Required},
		{::Lang::TypeScript, "pair", Class::Required},
		{::Lang::TypeScript, "type_arguments", Class::Unevaluated},
		{::Lang::Ruby, "class", Class::Required},
		{::Lang::Ruby, "interpolation", Class::Required},
		{::Lang::Ruby, "module", Class::Required},
		{::Lang::Ruby, "pair", Class::Required},
		{::Lang::Ruby, "range", Class::Required},
		{::Lang::Ruby, "string", Class::Required},
		{::Lang::Ruby, "superclass", Class::Required},
		{::Lang::Python, "as_pattern", Class::Required},
		{::Lang::Python, "assert_statement", Class::Conditional},
		{::Lang::Python, "await", Class::Required},
		{::Lang::Python, "concatenated_string", Class::Required},
		{::Lang::Python, "interpolation", Class::Required},
		{::Lang::Python, "string", Class::Required},
		{::Lang::Python, "type", Class::Conditional},
		{::Lang::Python, "type_parameter", Class::Unevaluated}
	};
	Core::EvaluationDef Result;
	const auto Has = [&Roles](const Core::Role Role) -> bool {
		// 固定の役割の有無の返戻
		return Roles.test(static_cast<size_t>(Role));
	};
	using Core::Role;
	Result.Children = Class::Conditional;
	if(
		Has(Role::ArrayLiteral) || Has(Role::AssignmentExpr) || Has(Role::AssignmentOperation) || Has(Role::BinaryExpr) ||
		Has(Role::CallNode) || Has(Role::CastExpr) || Has(Role::CommaExpr) || Has(Role::ConditionalAccessExpr) ||
		Has(Role::EagerEvaluation) || Has(Role::FieldExpr) || Has(Role::InitDeclarator) || Has(Role::InitializerExpr) ||
		Has(Role::MemberExpr) || Has(Role::Subscript) || Has(Role::SubscriptExprNode) || Has(Role::TypedDecl) ||
		Has(Role::UnaryOperation) || Has(Role::VarDeclaratorItem)
	) Result.Children = Class::Required;
	Result.IsContainer =
	Has(Role::ArgSeq) || Has(Role::CallArgs) || Has(Role::CallSuffix) || Has(Role::CondInitializer) || Has(Role::CondParenWrap) ||
	Has(Role::CreationInputs) || Has(Role::CreationVal) || Has(Role::GroupingParen) || Has(Role::ValArgs);
	if(Result.IsContainer) Result.Children = Class::Required;
	if(Has(Role::FlowBoundary) || Has(Role::LambdaLiteral) || Has(Role::InvocationBody)) Result.Children = Class::Deferred;
	if(Has(Role::ValCategoryType)) Result.Children = Class::Unevaluated;
	for(const NamedEntry &Item : NamedEntries) if(Name == Item.Name) {
		Result.Children = Item.Children;
		break;
	}
	for(const Entry &Item : Entries) if(Lang == Item.Lang && Name == Item.Name) {
		Result.Children = Item.Children;
		break;
	}
	if(!Lang.IsCFamily() && Name == "argument_list" || Name == "arguments" || Name == "value_arguments") {
		Result.Children = Class::Required;
	}
	// 型と実行式を並べるラッパーでは型の側へ降りない
	if(Result.Children == Class::Required) {
		Result.Inputs = {{Field::Type, 0, Class::Unevaluated}, {Field::ReturnType, 0, Class::Unevaluated}};
	}
	if(Lang == ::Lang::TypeScript && Name == "as_expression" || Name == "satisfies_expression") {
		Result.Children = Class::Unevaluated;
		Result.Inputs = {{Field::None, 0, Class::Required}};
	}
	if(Name == "type_assertion") {
		Result.Children = Class::Required;
		Result.Inputs = {{Field::None, 0, Class::Unevaluated}};
	}
	if(Name == "query_expression") {
		Result.Children = Class::Deferred;
		Result.Inputs = {{Field::None, 0, Class::Required}, {Field::None, 0, Class::Required, Field::None, Role::EvaluationEntry}};
	}
	if(Name == "let_declaration") {
		Result.Children = Class::Required;
		Result.Inputs =
		{{Field::Alternative, 0, Class::Conditional}, {Field::Pattern, 0, Class::Unevaluated}, {Field::Type, 0, Class::Unevaluated}};
	}
	// 初期値だけを宣言時に評価し，計算プロパティーと監視の本体は含めない
	if(Lang == ::Lang::Swift && Name == "property_declaration") Result.Inputs = {{Field::Val, 0, Class::Required}};
	// `assert` の有効性，ジェネリック選択の枝，デコレーターと型注釈の評価の時期が到達可能性を変えるのは，内側に終端が在る場合だけ
	if(
		Name == "assert_statement" || Lang == ::Lang::C && Name == "generic_expression" || Lang.IsJsTs() && Name == "decorator" ||
		Lang == ::Lang::Python && Name == "type"
	) Result.MaySkipInputs = true;
	if(Name == "comparison_operator") {
		Result.Children = Class::Conditional;
		Result.Inputs = {{Field::None, 0, Class::Required}, {Field::None, 1, Class::Required}};
	}
	// 内包表記とジェネレーターで入口に必須なのは，最初の反復対象だけ
	if(
		Name == "dictionary_comprehension" || Name == "generator_expression" || Name == "list_comprehension" ||
		Name == "set_comprehension"
	) {
		Result.Children = Name == "generator_expression" ? Class::Deferred : Class::Conditional;
		Result.Inputs = {{Field::None, 1, Class::Required}};
	}
	if(Name == "for_in_clause") {
		Result.Children = Class::Conditional;
		Result.Inputs = {{Field::Right, 0, Class::Required}};
	}
	if(Name == "array_expression") Result.Inputs.push_back({Field::Length, 0, Class::Unevaluated});
	// 送出しない確保関数は実引数の評価の前に空を返し得る為，標準の確保関数に定まる組込型の生成だけで評価が確定する
	if(Lang == ::Lang::Cpp && Name == "new_expression") {
		Result.Inputs.push_back({Field::Args, 0, Class::Unknown, Field::Placement});
		Result.Inputs.push_back(
			{Field::Args, 0, Class::Required, Field::None, std::nullopt, {}, {}, std::nullopt, Role::PrimitiveType}
		);
		Result.Inputs.push_back({Field::Args, 0, Class::Unknown});
	}
	// 配列型の次元だけは，構築時に大きさを評価する
	if(Lang == ::Lang::CSharp && Name == "array_creation_expression") Result.Inputs.clear();
	// 分解代入の既定値は欠けた値だけに適用する
	if(Name == "assignment_pattern" || Name == "object_assignment_pattern") Result.Children = Class::Conditional;
	if(
		Lang.IsJsTs() && Name == "switch_statement" || Lang == ::Lang::CSharp && Name == "switch_statement" ||
		Name == "expression_switch_statement" || Lang == ::Lang::Rust && Name == "match_expression" ||
		Lang == ::Lang::Ruby && Name == "case" || Name == "case_match"
	) Result.ConditionField = Field::Val;
	if(Lang == ::Lang::Swift && Name == "switch_statement" || Name == "match_statement") {
		Result.ConditionField = Field::EvaluationSubject;
	}
	if(Lang == ::Lang::CSharp && Name == "switch_expression" || Lang == ::Lang::Kotlin && Name == "while_statement") {
		Result.ConditionIndex = 0;
	}
	Result.IsOrdered = !Lang.IsCFamily() || Lang == ::Lang::Cpp && Name == "new_expression";
	if(Lang == ::Lang::Cpp && Name == "new_expression" || Lang == ::Lang::Java && Name == "object_creation_expression") {
		Result.ThrowBeforeField = Field::Args;
	}
	// 作成時の初期値は本体と分離し，呼出時の仮引数を此処へ含めない
	if(Has(Role::FlowBoundary) && Result.Children == Class::Deferred) {
		Result.Inputs.push_back({Field::None, 0, Class::Required, Field::None, Role::CreationInputs});
	}
	if(Has(Role::CreationInputs)) {
		Result.Children = Class::Deferred;
		Result.Inputs = {{Field::None, 0, Class::Required, Field::None, Role::CreationVal}};
	}
	if(Has(Role::CreationVal)) {
		Result.Children = Class::Unevaluated;
		Result.Inputs = {{Has(Role::CaptureInitializer) ? Field::Right : Field::Val, 0, Class::Required}};
	}
	if(Has(Role::CallNode)) Result.Inputs.push_back({Field::Body, 0, Class::Deferred});
	// 制御構文は入口だけが必須で，枝・反復・捕捉の本体は条件付である
	const bool IsKeywordBranch =
	Lang == ::Lang::Ruby && Name == "if" || Name == "elsif" || Name == "if_modifier" || Name == "unless" ||
	Name == "unless_modifier";
	if(Has(Role::If) || Has(Role::ArmSwitch) || IsKeywordBranch) {
		Result.HasEntry = true;
		Result.Children = Class::Conditional;
		Result.Inputs = {{Field::Initializer, 0, Class::Required}, {Result.ConditionField, 0, Class::Required}};
		if(Result.ConditionIndex) Result.Inputs.push_back({Field::None, *Result.ConditionIndex, Class::Required});
		Result.Inputs.push_back({Field::None, 0, Class::Required, Field::None, Role::EvaluationCondition});
	}
	if(Has(Role::Loop)) {
		Result.HasEntry = true;
		Result.Children = Class::Required;
		Result.Inputs = {
			{Field::Alternative, 0, Class::Conditional},
			{Field::Body, 0, Class::Conditional},
			{Field::Increment, 0, Class::Conditional},
			{Field::Update, 0, Class::Conditional}
		};
		if(Has(Role::PostCondLoop)) Result.Inputs.push_back({Result.ConditionField, 0, Class::Conditional});
		else if(Has(Role::PostfixLoop)) {
			Result.Inputs.push_back(
				{Result.ConditionField, 0, Class::Conditional, Field::None, std::nullopt, {}, {}, std::nullopt, Role::ExplicitKeywordBody}
			);
		}
	}
	if(Has(Role::SingleBodyStmt)) {
		Result.HasEntry = true;
		Result.Children = Class::Required;
		Result.Inputs = {{Field::Body, 0, Class::Conditional}};
	}
	if(Has(Role::CatchClause)) Result.Inputs.push_back({Field::Val, 0, Class::Required}); // 捕捉条件の値は型の照合前に評価し，静的な型・束縛と本体を含めない
	Result.IsOrdered = Result.IsOrdered || Has(Role::CommaExpr) || Has(Role::CondInitializer) || Has(Role::CondParenWrap) ||
	Has(Role::EagerEvaluation) || Has(Role::CreationInputs) && !Has(Role::CaptureList);
	if(Lang == ::Lang::C && (Name == "array_declarator" || Name == "abstract_array_declarator")) {
		Result.Inputs = {{Field::Length, 0, Class::Unknown, Field::None, std::nullopt, {}, {}, Role::NumLiteral}};
	}
	// 型に含まれる可変長の次元だけは，非評価を確定出来ない
	if(Lang == ::Lang::C && Name == "sizeof_expression") Result.Inputs = {{Field::Type, 0, Class::Conditional}};
	// 仮想の基底の初期化は，最も派生したクラスの構築でだけ評価する
	if(Name == "parameter_pack_expansion" || Lang == ::Lang::Cpp && Name == "field_initializer_list") Result.MaySkipInputs = true;
	if(Lang == ::Lang::Cpp && Name == "call_expression") {
		Result.UnevaluatedHead = "noexcept";
		Result.UnknownHead = "typeid";
	}
	// 型の有無に依らず `in` の直後が結合対象である
	if(Name == "join_clause") Result.Inputs = {{Field::None, 0, Class::Required, Field::None, std::nullopt, {}, "in"}};
	if(Name == "select_statement") Result.Inputs = {{Field::None, 0, Class::Required, Field::None, Role::CommunicationCase}};
	if(Name == "communication_case") Result.Inputs = {{Field::Communication, 0, Class::Required}};
	if(Name == "type_switch_statement") Result.Inputs.push_back({Field::Alias, 0, Class::Required});
	if(Name == "receive_statement" || Name == "range_clause") {
		Result.Children = Class::Conditional;
		Result.Inputs = {{Field::Right, 0, Class::Required}};
	}
	if(Name == "for_clause") Result.Inputs = {{Field::Initializer, 0, Class::Required}, {Field::Cond, 0, Class::Required}};
	if(Name == "field_definition" || Name == "public_field_definition") {
		Result.Inputs = {{Field::Name, 0, Class::Required}, {Field::Val, 0, Class::Required, Field::None, std::nullopt, "static"}};
	}
	if(Name == "method_definition") Result.Inputs = {{Field::Name, 0, Class::Required}};
	if(Lang == ::Lang::Ruby && Name == "match_pattern" || Name == "test_pattern") {
		Result.Inputs = {{Field::Val, 0, Class::Required}, {Field::None, 0, Class::Required, Field::None, Role::EvaluationEntry}};
	}
	if(Name == "with_clause") Result.Inputs = {{Field::None, 0, Class::Required}};
	if(Lang == ::Lang::Python && Name == "as_pattern") Result.Inputs = {{Field::Alias, 0, Class::Unevaluated}};
	if(Lang == ::Lang::Swift && Has(Role::CallNode)) Result.HasDeferredArguments = true;
	if(Lang == ::Lang::Python && Has(Role::CreationInputs)) {
		Result.Inputs.insert(Result.Inputs.begin(), {Field::None, 0, Class::Unknown, Field::None, Role::AnnotatedParam});
	}
	if(Name == "typed_default_parameter") Result.Inputs.push_back({Field::Type, 0, Class::Unknown});
	if(
		Lang == ::Lang::Kotlin && (Name == "call_suffix" || Name == "value_argument") || Name == "annotated_lambda" ||
		Lang == ::Lang::Swift && (Name == "call_suffix" || Name == "value_argument")
	) Result.Inputs.push_back({Field::None, 0, Class::Invocation, Field::None, Role::LambdaLiteral});
	if(Lang == ::Lang::Ruby && Has(Role::CallNode)) {
		Result.Inputs.insert(Result.Inputs.begin(), {Field::None, 0, Class::Invocation, Field::None, Role::InvocationBody});
	}
	if(Lang == ::Lang::Python && Name == "function_definition") Result.Inputs.push_back({Field::ReturnType, 0, Class::Unknown});
	if(Has(Role::AssignmentExpr) || Has(Role::AssignmentOperation)) Result.ConditionalOperators = {"&&=", "?\?=", "||="};
	if(Has(Role::BinaryExpr)) {
		Result.ConditionalOperators = {"&&", "?:", "??", "and", "or", "||"};
		// 演算子のフィールドが無くても，短絡の構文と確定する物だけを指定する
		if(
			Name == "conjunction_expression" || Name == "disjunction_expression" || Name == "elvis_expression" ||
			Name == "nil_coalescing_expression"
		) Result.ConditionalOperators.insert(Result.ConditionalOperators.begin(), "");
	}
	if(Name == "defer_statement" || Name == "go_statement") {
		Result.Children = Class::Required;
		Result.DoesEvaluateChildInputs = true;
		Result.IsContainer = true;
	}
	if(Name == "rescue_modifier") Result.CatchInput = Field::Alternative;
	if(Lang == ::Lang::Cpp && Name == "field_initializer_list" || Lang == ::Lang::Swift && Name == "modifiers") {
		Result.Invocation = Class::Required;
	}
	if(Name == "object_declaration") Result.Children = Class::Deferred;
	if(Lang == ::Lang::Python && Name == "assignment") Result.FirstInput = Field::Right;
	Result.IsRequiredFirst = Lang == ::Lang::Python && Has(Role::CreationInputs);
	if(Has(Role::TryStmt) || Has(Role::CatchableBody)) {
		Result.Children = Class::Conditional;
		Result.Inputs = {
			{Field::None, 0, Class::Required, Field::None, Role::ResourceList},
			{Field::None, 0, Class::Required, Field::None, Role::EvaluationEntry}
		};
	}
	// 本体の文と救済・最終節が同じ並びに在る構文は，文だけを捕捉前の評価へ渡す
	if(Has(Role::ImplicitResultBody) || Has(Role::CatchableBody) && Has(Role::ExplicitKeywordBody)) {
		Result.Children = Class::Required;
		Result.Inputs = {
			{Field::None, 0, Class::Conditional, Field::None, Role::Else},
			{Field::None, 0, Class::Conditional, Field::None, Role::ExceptionSection},
			{Field::None, 0, Class::Conditional, Field::None, Role::FinalSection}
		};
	}
	if(Name == "do_while_statement") {
		Result.ConditionIndex = 1;
		Result.Inputs.push_back({Field::None, 1, Class::Conditional});
	}
	if(Has(Role::ConditionalExpr) && !Has(Role::If)) {
		Result.HasEntry = true;
		Result.ConditionIndex = Has(Role::ConditionalTailOnly) ? 1 : 0;
		Result.Children = Class::Conditional;
		Result.Inputs = {{Field::None, *Result.ConditionIndex, Class::Required}};
	}
	// 制御演算の優先順は，例外処理と独立した本体を一般の式より先に選ぶ
	using Rule = Core::EvaluationRule;
	Result.Rule = Result.IsContainer ? Rule::Container : Rule::Eager;
	if(Result.CatchInput != Field::None) Result.Rule = Rule::Try;
	else if(Has(Role::ExprStmt)) Result.Rule = Rule::Expr;
	else if(Has(Role::ReturnOrThrow) || Has(Role::GotoStmt)) Result.Rule = Rule::Transfer;
	else if(Has(Role::LabeledStmt)) Result.Rule = Rule::Labeled;
	else if(Has(Role::KeywordJump)) Result.Rule = Rule::KeywordJump;
	else if(Has(Role::TryStmt) || Has(Role::CatchableBody)) Result.Rule = Rule::Try;
	else if(Has(Role::Loop)) Result.Rule = Rule::Loop;
	else if(
		Has(Role::ExplicitKeywordBody) || Has(Role::StmtFlowContainer) || Has(Role::StmtSeq) || Has(Role::RequiredStmtSeq) ||
		Has(Role::FinalSection) || Has(Role::KeywordSection) && Has(Role::Else)
	) Result.Rule = Rule::Stmts;
	else if(Has(Role::SingleBodyStmt)) Result.Rule = Rule::SingleBody;
	else if(Has(Role::PreprocBranch)) Result.Rule = Rule::Preproc;
	else if(Has(Role::If) || IsKeywordBranch) Result.Rule = Rule::Branch;
	else if(Has(Role::ArmSwitch)) Result.Rule = Rule::Switch;
	else if(Has(Role::ConditionalExpr)) Result.Rule = Rule::Choice;
	// 記号毎に共有する評価契約の返戻
	return Result;
}

/**
 * 束縛の共通構造の固定定義の取得関数
 * 固定の対応数 K とノード名の長さ L に対し O(KL)
 * @param Lang 入力の言語
 * @param Name 文法のノード名
 * @param Roles 同じ種別に投影した構文の役割
 * @return 共通の導入・利用・範囲の構造（対象外の言語は無い）
 */
Core::BindingSyntax GrammarProfile::GetBindingSyntax(
	const ::Lang Lang,
	const std::string_view Name,
	const Core::RoleSet &Roles
) {
	// 束縛の共通構造の固定定義の取得
	using Shape = Core::BindingSyntax;
	// 型の仮引数は値の仮引数や型の参照と区別し，名前の並び自体は新しい範囲を作らない
	// 型の仮引数の構造の返戻
	if(Lang != Lang::Cpp && Roles.test(static_cast<size_t>(Core::Role::TemplateTypeParam))) return Shape::TypeParam;
	// 型仮引数の並び自体は新しい有効範囲を作らない事の返戻
	if(Roles.test(static_cast<size_t>(Core::Role::GenericParams))) return Shape::None;
	// 共通の構造だけでは表せない文法の導入形（名前を持つ全ての文法で同じ構造の物は名前だけで登録する）
	struct NamedBinding {
		std::string_view Name;
		Shape Binding; // 名前を導入する束縛の構造
	};
	struct LocalBinding {
		::Lang::ID Language;
		std::string_view Name;
		Shape Binding; // 名前を導入する束縛の構造
	};
	static constexpr NamedBinding NamedLocal[]{
		{"as_pattern_target", Shape::Pattern},
		{"default_parameter", Shape::Param},
		{"dictionary_splat_pattern", Shape::RestPattern},
		{"function_static_declaration", Shape::Decl},
		{"lambda_function_type", Shape::Params},
		{"lambda_function_type_parameters", Shape::Params},
		{"lambda_parameter", Shape::Param},
		{"list_splat_pattern", Shape::RestPattern},
		{"pattern_list", Shape::Pattern},
		{"simple_parameter", Shape::Param},
		{"typealias_declaration", Shape::ClassDecl},
		{"typed_default_parameter", Shape::Param},
		{"typed_parameter", Shape::Param},
		{"variable_name", Shape::Name}
	};
	static constexpr LocalBinding Local[]{
		{Lang::Go, "assignment_statement", Shape::Write},
		{Lang::Go, "communication_case", Shape::Block},
		{Lang::Go, "const_spec", Shape::Decl},
		{Lang::Go, "dec_statement", Shape::Update},
		{Lang::Go, "default_case", Shape::Block},
		{Lang::Go, "expression_case", Shape::Block},
		{Lang::Go, "expression_list", Shape::Pattern},
		{Lang::Go, "expression_switch_statement", Shape::Block},
		{Lang::Go, "identifier", Shape::Name},
		{Lang::Go, "inc_statement", Shape::Update},
		{Lang::Go, "package_identifier", Shape::None},
		{Lang::Go, "parameter_declaration", Shape::Pattern},
		{Lang::Go, "parameter_list", Shape::Params},
		{Lang::Go, "selector_expression", Shape::NamedMember},
		{Lang::Go, "type_case", Shape::Block},
		{Lang::Go, "type_switch_statement", Shape::Block},
		{Lang::Go, "variadic_parameter_declaration", Shape::Pattern},
		{Lang::Swift, "simple_identifier", Shape::Name},
		{Lang::PHP, "formal_parameters", Shape::Params},
		{Lang::PHP, "variadic_parameter", Shape::Param},
		{Lang::Ruby, "alias", Shape::Declarator},
		{Lang::Python, "assignment", Shape::Declarator},
		{Lang::Python, "attribute", Shape::NamedMember},
		{Lang::Python, "identifier", Shape::Name},
		{Lang::Python, "lambda_parameters", Shape::Params},
		{Lang::Python, "list_pattern", Shape::Pattern},
		{Lang::Python, "parameters", Shape::Params},
		{Lang::Python, "subscript", Shape::Member},
		{Lang::Python, "tuple_pattern", Shape::Pattern}
	};
	// 名前だけで登録された導入形の返戻
	for(const NamedBinding &Def : NamedLocal) if(Name == Def.Name) return Def.Binding;
	// 言語毎に登録された導入形の返戻
	for(const LocalBinding &Def : Local) if(Lang == Def.Language && Name == Def.Name) return Def.Binding;
	// 既存の構文分類から，同じ種類の導入・利用・範囲を共通構造へ登録する
	if(!Lang.IsJsTs() && Lang != Lang::Kotlin && Lang != Lang::Java && Lang != Lang::Rust) {
		const auto Has = [&](const Core::Role Role) -> bool {
			// 投影済の役割の有無の返戻
			return Roles.test(static_cast<size_t>(Role));
		};
		// インポートは周囲へ名前を導入し，型のメンバーの順位に依る独立した範囲を作らない
		if(Has(Core::Role::ImportedPathBinding) || Has(Core::Role::ImportedMemberBinding) || Has(Core::Role::ImportedModuleBinding)) {
			// 周囲の名前収集へ供給元を渡す分類の返戻
			return Shape::Ignore;
		}
		// 名前・関数・仮引数の役割を，其れ等にも付く一般の宣言・本体の役割より先に採る
		static constexpr std::pair<Core::Role, Shape> Common[]{
			{Core::Role::IdentifierLeafLike, Shape::Name},
			{Core::Role::FieldName, Shape::Name},
			{Core::Role::NamespaceName, Shape::Name},
			{Core::Role::LambdaExpr, Shape::Closure},
			{Core::Role::LambdaLiteral, Shape::Closure},
			{Core::Role::FunctionScope, Shape::Function},
			{Core::Role::NamespaceDef, Shape::ModuleDecl},
			{Core::Role::MemberOwner, Shape::ClassDecl},
			{Core::Role::ComprehensionScope, Shape::Closure},
			{Core::Role::ParamContainer, Shape::Params},
			{Core::Role::ParamContainerLike, Shape::Params},
			{Core::Role::Param, Shape::Param},
			{Core::Role::ParamDecl, Shape::Param},
			{Core::Role::VariadicParamDecl, Shape::Param},
			{Core::Role::FieldExpr, Shape::NamedMember},
			{Core::Role::TypeNameNode, Shape::TypeName},
			{Core::Role::TypeAnnotation, Shape::Ignore},
			{Core::Role::TypeArgList, Shape::Ignore},
			{Core::Role::TypeParamList, Shape::Ignore},
			{Core::Role::DeclInitDeclarator, Shape::Declarator},
			{Core::Role::CaptureInitializer, Shape::Declarator},
			{Core::Role::ShortVarDecl, Shape::Declarator},
			{Core::Role::AssignmentOperation, Shape::Write},
			{Core::Role::ForRangeLoop, Shape::Loop},
			{Core::Role::DeclWithType, Shape::Decl},
			{Core::Role::VarDeclStmt, Shape::Decl},
			{Core::Role::StructuredBindingDeclarator, Shape::Pattern},
			{Core::Role::Pattern, Shape::Pattern},
			{Core::Role::DeclaratorWrapper, Shape::NamePattern},
			{Core::Role::ParenthesizedDeclarator, Shape::NamePattern},
			{Core::Role::ArrayDeclarator, Shape::NamePattern},
			{Core::Role::MemberOrderBody, Shape::ClassBody}
		};
		for(const std::pair<Core::Role, Shape> &Def : Common) if(Has(Def.first)) {
			// 既存の構文分類に対応する束縛の役割の返戻
			return Def.second == Shape::Function && Has(Core::Role::NamedFunctionDef) ? Shape::FunctionDecl : Def.second;
		}
		// 関数全体のローカル名は制御本体の中へ隔離しない
		// 新しい有効範囲を作らない構造の返戻
		if(Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::Python) return Shape::None;
		// 反復の頭部と本体の共有の有効範囲の返戻
		if(Has(Core::Role::Loop)) return Shape::Loop;
		// 非宣言の本体と条件部の有効範囲の返戻
		if(Has(Core::Role::CompoundBody) || Has(Core::Role::ScopeBody) || Has(Core::Role::Conditional) || Has(Core::Role::SwitchStmt)) {
			// 本体と条件部が作る有効範囲の返戻
			return Shape::Block;
		}
		// 名前の作用を持たない構造の返戻
		return Shape::None;
	}
	if(
		static constexpr std::pair<std::string_view, Shape> Java[]{
			{"identifier", Shape::Name},
			{"method_declaration", Shape::MemberFunction},
			{"constructor_declaration", Shape::MemberFunction},
			{"compact_constructor_declaration", Shape::MemberFunction},
			{"lambda_expression", Shape::Closure},
			{"class_declaration", Shape::ClassDecl},
			{"interface_declaration", Shape::ClassDecl},
			{"enum_declaration", Shape::ClassDecl},
			{"record_declaration", Shape::ClassDecl},
			{"class_body", Shape::ClassBody},
			{"interface_body", Shape::ClassBody},
			{"enum_body", Shape::ClassBody},
			{"block", Shape::Block},
			{"constructor_body", Shape::Block},
			{"formal_parameters", Shape::Params},
			{"inferred_parameters", Shape::Params},
			{"formal_parameter", Shape::Param},
			{"spread_parameter", Shape::Param},
			{"catch_formal_parameter", Shape::Param},
			{"local_variable_declaration", Shape::Decl},
			{"field_declaration", Shape::Decl},
			{"variable_declarator", Shape::Declarator},
			{"catch_clause", Shape::Catch},
			{"for_statement", Shape::Loop},
			{"enhanced_for_statement", Shape::Loop},
			{"assignment_expression", Shape::Write},
			{"update_expression", Shape::Update},
			{"field_access", Shape::NamedMember},
			{"array_access", Shape::Member},
			{"method_invocation", Shape::NamedMember},
			{"method_reference", Shape::NamedMember},
			{"parenthesized_expression", Shape::RestPattern},
			{"type_identifier", Shape::Ignore},
			{"scoped_type_identifier", Shape::Ignore},
			{"generic_type", Shape::Ignore},
			{"array_type", Shape::Ignore},
			{"type_parameters", Shape::Ignore},
			{"type_arguments", Shape::Ignore},
			{"modifiers", Shape::Ignore},
			{"underscore_pattern", Shape::Ignore},
			{"import_declaration", Shape::Ignore},
			{"package_declaration", Shape::Ignore},
			{"annotation", Shape::Ignore},
			{"marker_annotation", Shape::Ignore}
		}, Rust[]{
			{"identifier", Shape::Name},
			{"field_identifier", Shape::Name},
			{"shorthand_field_identifier", Shape::Name},
			{"self", Shape::Name},
			{"function_item", Shape::FunctionDecl},
			{"struct_item", Shape::ClassDecl},
			{"union_item", Shape::ClassDecl},
			{"enum_item", Shape::ClassDecl},
			{"mod_item", Shape::ModuleDecl},
			{"field_declaration", Shape::MemberPart},
			{"block", Shape::Block},
			{"parameters", Shape::Params},
			{"closure_parameters", Shape::Params},
			{"parameter", Shape::Param},
			{"self_parameter", Shape::Param},
			{"closure_expression", Shape::Closure},
			{"let_declaration", Shape::Declarator},
			{"tuple_pattern", Shape::Pattern},
			{"slice_pattern", Shape::Pattern},
			{"tuple_struct_pattern", Shape::Pattern},
			{"struct_pattern", Shape::Pattern},
			{"captured_pattern", Shape::Pattern},
			{"field_pattern", Shape::NamePattern},
			{"reference_pattern", Shape::Pattern},
			{"ref_pattern", Shape::RestPattern},
			{"mut_pattern", Shape::Pattern},
			{"remaining_field_pattern", Shape::Ignore},
			{"for_expression", Shape::Loop},
			{"match_arm", Shape::Catch},
			{"match_pattern", Shape::RestPattern},
			{"or_pattern", Shape::Pattern},
			{"assignment_expression", Shape::Write},
			{"compound_assignment_expr", Shape::Write},
			{"field_expression", Shape::NamedMember},
			{"index_expression", Shape::Member},
			{"parenthesized_expression", Shape::RestPattern},
			{"reference_expression", Shape::Pattern},
			{"type_identifier", Shape::TypeName},
			{"scoped_type_identifier", Shape::Ignore},
			{"generic_type", Shape::Ignore},
			{"reference_type", Shape::Ignore},
			{"array_type", Shape::Ignore},
			{"primitive_type", Shape::Ignore},
			{"type_parameters", Shape::Ignore},
			{"type_arguments", Shape::Ignore},
			{"mutable_specifier", Shape::Ignore},
			{"lifetime", Shape::Ignore},
			{"attribute_item", Shape::Ignore},
			{"inner_attribute_item", Shape::Ignore},
			{"macro_invocation", Shape::Ignore},
			{"macro_definition", Shape::Ignore},
			{"token_tree", Shape::Ignore},
			{"use_declaration", Shape::Ignore},
			{"scoped_identifier", Shape::Ignore},
			{"_", Shape::Ignore}
		};
		Lang == Lang::Java || Lang == Lang::Rust
	) {
		const std::span<const std::pair<std::string_view, Shape>> Defs = Lang == Lang::Java ?
		std::span<const std::pair<std::string_view, Shape>>(Java) :
		std::span<const std::pair<std::string_view, Shape>>(Rust);
		// 固定の導入・利用の構造が一致した場合の返戻
		for(const std::pair<std::string_view, Shape> &Def : Defs) if(Name == Def.first) return Def.second;
		// 束縛を導入しない普通の構造の返戻
		return Shape::None;
	}
	static constexpr std::pair<std::string_view, Shape> Common[]{
		{"identifier", Shape::Name},
		{"simple_identifier", Shape::Name},
		{"function_declaration", Shape::FunctionDecl},
		{"anonymous_function", Shape::Function},
		{"class_declaration", Shape::ClassDecl},
		{"class_body", Shape::ClassBody},
		{"parameter", Shape::Param},
		{"type_annotation", Shape::Ignore},
		{"type_identifier", Shape::TypeName},
		{"type_parameters", Shape::Ignore},
		{"type_arguments", Shape::Ignore},
		{"function_type", Shape::Ignore}
	};
	// 共通の束縛構造が一致した場合の返戻
	for(const std::pair<std::string_view, Shape> &Def : Common) if(Name == Def.first) return Def.second;
	static constexpr std::pair<std::string_view, Shape> Lexical[]{
		{"statement_block", Shape::Block},
		{"switch_body", Shape::Block},
		{"class_static_block", Shape::VarBlock},
		{"arrow_function", Shape::Closure},
		{"function_expression", Shape::NamedExpr},
		{"generator_function", Shape::NamedExpr},
		{"generator_function_declaration", Shape::FunctionDecl},
		{"method_definition", Shape::MemberFunction},
		{"class", Shape::ClassExpr},
		{"abstract_class_declaration", Shape::ClassDecl},
		{"enum_declaration", Shape::ClassDecl},
		{"internal_module", Shape::ClassDecl},
		{"formal_parameters", Shape::Params},
		{"required_parameter", Shape::Param},
		{"optional_parameter", Shape::Param},
		{"lexical_declaration", Shape::Decl},
		{"variable_declaration", Shape::Decl},
		{"variable_declarator", Shape::Declarator},
		{"array_pattern", Shape::Pattern},
		{"object_pattern", Shape::Pattern},
		{"pair_pattern", Shape::PairPattern},
		{"assignment_pattern", Shape::DefaultPattern},
		{"object_assignment_pattern", Shape::DefaultPattern},
		{"rest_pattern", Shape::RestPattern},
		{"shorthand_property_identifier_pattern", Shape::Name},
		{"shorthand_property_identifier", Shape::Name},
		{"catch_clause", Shape::Catch},
		{"for_statement", Shape::Loop},
		{"for_in_statement", Shape::Loop},
		{"assignment_expression", Shape::Write},
		{"augmented_assignment_expression", Shape::Write},
		{"update_expression", Shape::Update},
		{"member_expression", Shape::Member},
		{"subscript_expression", Shape::Member},
		{"parenthesized_expression", Shape::RestPattern},
		{"import_statement", Shape::Import},
		{"import_clause", Shape::Pattern},
		{"named_imports", Shape::Pattern},
		{"namespace_import", Shape::RestPattern},
		{"import_specifier", Shape::ImportSpecifier},
		{"predefined_type", Shape::Ignore},
		{"with_statement", Shape::DynamicScope}
	};
	static constexpr std::pair<std::string_view, Shape> Ordered[]{
		{"statements", Shape::Block},
		{"function_body", Shape::Block},
		{"control_structure_body", Shape::Block},
		{"lambda_literal", Shape::Closure},
		{"function_value_parameters", Shape::Params},
		{"lambda_parameters", Shape::Params},
		{"property_declaration", Shape::Decl},
		{"primary_constructor", Shape::Params},
		{"class_parameter", Shape::ConstructorParam},
		{"anonymous_initializer", Shape::Initializer},
		{"property_delegate", Shape::Initializer},
		{"delegation_specifier", Shape::Initializer},
		{"secondary_constructor", Shape::Function},
		{"getter", Shape::Function},
		{"setter", Shape::Function},
		{"parameter_with_optional_type", Shape::Param},
		{"enum_class_body", Shape::ClassBody},
		{"destructuring_declaration", Shape::Decl},
		{"variable_declaration", Shape::NamePattern},
		{"multi_variable_declaration", Shape::Pattern},
		{"catch_block", Shape::Catch},
		{"for_statement", Shape::Loop},
		{"assignment", Shape::Write},
		{"prefix_expression", Shape::Update},
		{"postfix_expression", Shape::Update},
		{"directly_assignable_expression", Shape::RestPattern},
		{"parenthesized_expression", Shape::RestPattern},
		{"navigation_expression", Shape::Member},
		{"indexing_expression", Shape::Member},
		{"navigation_suffix", Shape::MemberPart},
		{"interpolated_identifier", Shape::Name},
		{"object_literal", Shape::ClassExpr},
		{"object_declaration", Shape::ClassDecl},
		{"user_type", Shape::Ignore},
		{"nullable_type", Shape::Ignore},
		{"not_nullable_type", Shape::Ignore},
		{"receiver_type", Shape::Ignore},
		{"type_constraints", Shape::Ignore},
		{"parenthesized_type", Shape::Ignore}
	};
	const std::span<const std::pair<std::string_view, Shape>> Defs = Lang.IsJsTs() ?
	std::span<const std::pair<std::string_view, Shape>>(Lexical) :
	std::span<const std::pair<std::string_view, Shape>>(Ordered);
	// 対象言語の束縛構造が一致した場合の返戻
	for(const std::pair<std::string_view, Shape> &Def : Defs) if(Name == Def.first) return Def.second;
	// 束縛を導入しない普通の構造の返戻
	return Shape::None;
}

/**
 * 投影で共有する名前の導入・利用の固定契約の取得関数
 * 固定の比較数 K とノード名の長さ L に対し O(KL)
 * @param Lang 入力の言語
 * @param Name 文法のノード名
 * @return 名前空間・暗黙仮引数・パターン頭部・コンストラクターと定数参照の固定契約
 */
Core::BindingDef GrammarProfile::GetBindingDef(const ::Lang Lang, const std::string_view Name) {
	// 束縛の導入と参照の定義の構築準備
	Core::BindingDef Def;
	if(Lang == Lang::Ruby && Name == "alias") Def.ValueInput = Core::ChildRole::Alias;
	if(Name == "compact_constructor_declaration") Def.Params = Core::BindingParamSrc::EnclosingType;
	if(Name == "struct_item" || Name == "union_item" || Name == "enum_item" || Name == "mod_item") {
		Def.Namespace = Core::BindingNamespace::Type;
		Def.IsStaticItem = true;
	}
	if(Name == "function_item") Def.IsStaticItem = true;
	if(Name == "struct_item") Def.Constructor = Core::BindingConstructorForm::Nominal;
	else if(Name == "ordered_field_declaration_list") Def.Constructor = Core::BindingConstructorForm::PositionalFields;
	if(Name == "tuple_struct_pattern") Def.PatternRef = Core::ChildRole::Type;
	switch(Lang.Id) {
	case Lang::Java:
		if(
			Name == "class_declaration" || Name == "interface_declaration" || Name == "enum_declaration" || Name == "record_declaration" ||
			Name == "type_parameter"
		) Def.Namespace = Core::BindingNamespace::Type;
		if(Name == "field_declaration") Def.ShouldRequireImmutableConstantSrc = true;
		break;
	case Lang::PHP:
		if(Name == "function_definition") Def.IsStaticItem = true;
		break;
	case Lang::Rust:
		if(Name == "use_declaration") Def.IsStaticItem = true;
		if(Name == "type_parameter") Def.Namespace = Core::BindingNamespace::Type;
		break;
	}
	// 投影先へ渡す変更不能な契約の返戻
	return Def;
}

/**
 * 言語毎に受理するドキュメント記法と本文形式の取得関数
 * 登録する記法数 F に対し O(F)
 * @param Lang 対象言語
 * @return 優先順を保ったドキュメント記法と本文形式（ドキュメント記法が無ければ空）
 * @throws std::bad_alloc ドキュメント記法の表の領域を確保出来ない場合
 */
GrammarProfile::DocumentForms GrammarProfile::GetDocFormsOf(const ::Lang Lang) {
	// 言語毎に受理するドキュメント記法と本文形式の取得
	using Form = Core::DocumentFormId;
	// 行内のタグを読まない保持範囲の種類
	constexpr uint8_t LiteralTag = static_cast<uint8_t>(Core::CodeRangeKind::LiteralTag);
	constexpr uint8_t MarkdownCode = static_cast<uint8_t>(Core::CodeRangeKind::MarkdownCode);
	// 囲みのコード例は，本文を Markdown で読む形式と，Doxygen・JSDoc・YARD が読む（整形仕様 8.3.2，C# の XML・従来の Javadoc・godoc は読まない）
	// 処理系が囲みの継続行の頭の `*` を行毎に除く読み（C# の XML と rustdoc は既定の，全ての継続行に在る時だけの読み）
	using Core::HeadingIndent;
	using Core::LineMark::Frame;
	using Core::LineMark::Run;
	using Core::LineMark::Single;
	switch(Lang.Id) {
	case Lang::C:
	case Lang::Cpp:
		return {
			{CommentNotation::TripleSlashLine, Form::Doxygen, false, 0, Frame, true, DoxygenEscapes, HeadingIndent::Row},
			{CommentNotation::SlashBangLine, Form::Doxygen, false, 0, Frame, true, DoxygenEscapes, HeadingIndent::Row},
			{CommentNotation::DoubleStarBlock, Form::Doxygen, false, 0, Run, true, DoxygenEscapes, HeadingIndent::Row},
			{CommentNotation::StarBangBlock, Form::Doxygen, false, 0, Run, true, DoxygenEscapes, HeadingIndent::Row}
		};
	case Lang::CSharp:
		return {{CommentNotation::TripleSlashLine, Form::XmlDoc}, {CommentNotation::DoubleStarBlock, Form::XmlDoc}};
	case Lang::Java:
		// 行内のタグは `{@code}`，`{@literal}` の中で読まず，Markdown 形式はコードスパンと囲みのコード例の中でも読まない（Javadoc の仕様の Inline Tags と Markdown の節）
		return {
			{
				CommentNotation::TripleSlashLine,
				Form::JavadocMarkdown,
				false,
				LiteralTag | MarkdownCode,
				Frame,
				true,
				MarkdownEscapes,
				HeadingIndent::Shared
			},
			{CommentNotation::DoubleStarBlock, Form::Javadoc, false, LiteralTag, Run}
		};
	case Lang::Go:
		return {
			{CommentNotation::SlashLine, Form::Godoc},
			{CommentNotation::Block, Form::Godoc},
			{CommentNotation::DoubleStarBlock, Form::Godoc}
		};
	case Lang::Rust:
		return {
			{CommentNotation::TripleSlashLine, Form::Rustdoc, false, 0, Frame, true, MarkdownEscapes, HeadingIndent::Shared},
			{CommentNotation::SlashBangLine, Form::Rustdoc, true, 0, Frame, true, MarkdownEscapes, HeadingIndent::Shared},
			{CommentNotation::DoubleStarBlock, Form::Rustdoc, false, 0, Frame, true, MarkdownEscapes, HeadingIndent::Shared},
			{CommentNotation::StarBangBlock, Form::Rustdoc, true, 0, Frame, true, MarkdownEscapes, HeadingIndent::Shared}
		};
	case Lang::Kotlin:
		return {{CommentNotation::DoubleStarBlock, Form::KDoc, false, 0, Run, true, MarkdownEscapes, HeadingIndent::Mark}};
	case Lang::Swift:
		return {
			{CommentNotation::TripleSlashLine, Form::SwiftMarkup, false, 0, Frame, true, MarkdownEscapes, HeadingIndent::First},
			{CommentNotation::DoubleStarBlock, Form::SwiftMarkup, false, 0, Single, true, MarkdownEscapes, HeadingIndent::First}
		};
	case Lang::PHP:
		return {{CommentNotation::DoubleStarBlock, Form::PHPDoc, false, 0, Single, true, MarkdownEscapes, HeadingIndent::Mark}};
	case Lang::JavaScript:
	case Lang::TypeScript:
		return {{CommentNotation::DoubleStarBlock, Form::JSDoc, false, 0, Single, true}};
	case Lang::Ruby:
		return {{CommentNotation::HashLine, Form::Yard, false, 0, Frame, true}};
	default:
		return {};
	}
}

/**
 * 生成形式の付与関数（整形仕様 4.2，6.5）
 * 固定トークン・返戻・無条件反復の共通形式と，単一文の本体を包むブロック等のノード毎の形式を定める
 * 文法の記号数 N，記号名の長さの和 L，生成形式の登録・部品の語彙検索の費用 Q に対し O(N + L + Q)
 * @throws FormatLimitExceeded 文法が形式の部品の種別を持たない場合（文法の定義の不具合）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
void GrammarProfile::AttachForms() {
	// 共通の固定トークンの生成形式
	Core::CanonicalForm Lexemes;
	Lexemes.Operation = Core::FormOperation::GeneratedLexemes;
	Lexemes.Parts = {
		{Core::FormPartRole::BlockOpen, nullptr, "{"},
		{Core::FormPartRole::Separator, nullptr, ","},
		{Core::FormPartRole::Terminator, nullptr, ";"},
		{Core::FormPartRole::ValDelimiter, nullptr, ":"},
		{Core::FormPartRole::BlockClose, nullptr, "}"},
		{Core::FormPartRole::CallOpen, nullptr, "("},
		{Core::FormPartRole::CallClose, nullptr, ")"}
	};
	Rules.GeneratedForms.push_back(std::move(Lexemes));
	// 名前の並び全体が名前のフィールドを持つ定数仕様の区切
	Core::CanonicalForm ConstantNames{
		Core::FormOperation::GeneratedLexemes,
		{{Core::FormPartRole::Separator, Find(",", false), ",", Core::FormPartRole::Result, Core::ChildRole::Name}}
	};
	ConstantNames.ApplicableRoles.set(static_cast<size_t>(Core::Role::ConstantSpec));
	for(size_t Symbol = 0; Symbol < Kinds.size(); ++Symbol) {
		if(Kinds[Symbol].Roles.test(static_cast<size_t>(Core::Role::ConstantSpec))) FormDefs[Symbol].push_back(ConstantNames);
	}
	// 返戻と反復の形式に使うノード種別の取得
	const Core::KindDef *const ReturnStmtDef = Find("return_statement", true), *const WhileStmtDef = Find("while_statement", true);
	const Core::KindDef *const ReturnDef = [&] -> const Core::KindDef * {
		// 返戻の式・文の種別の選択（各文法は何れか１つだけを持つ）
		for(const std::string_view Name : {"jump_expression", "control_transfer_statement", "return_expression"}) {
			// 文法が持つ返戻の式の種別の返戻
			if(const Core::KindDef *const Def = Find(Name, true)) return Def;
		}
		// 返戻の文の種別の返戻
		return ReturnStmtDef;
	}();
	const std::vector<std::string_view> &ReturnWords = Rules.Words[static_cast<size_t>(Core::Word::Return)];
	// 引数を持たない返戻の形式
	if(ReturnDef && !ReturnWords.empty()) {
		Core::CanonicalForm Return;
		Return.Operation = Core::FormOperation::ArglessReturn;
		const bool HasWrapper = Lang == Lang::Rust && Rules.ExprStmtDef.Def != nullptr;
		Return.Parts.push_back(
			{
				Core::FormPartRole::Result,
				HasWrapper ? Rules.ExprStmtDef.Def : ReturnDef,
				{},
				Core::FormPartRole::Result,
				Core::ChildRole::None,
				true
			}
		);
		if(HasWrapper) {
			Return.Parts.push_back({Core::FormPartRole::Args, ReturnDef, {}, Core::FormPartRole::Result, Core::ChildRole::None, true});
		}
		Return.Parts.push_back(
			{Core::FormPartRole::Keyword, nullptr, ReturnWords.front(), HasWrapper ? Core::FormPartRole::Args : Core::FormPartRole::Result}
		);
		if(HasWrapper || Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::PHP) {
			Return.Parts.push_back({Core::FormPartRole::Terminator, nullptr, ";"});
		}
		Rules.GeneratedForms.push_back(std::move(Return));
	}
	// 零値を返す形式
	if(ReturnStmtDef && !ReturnWords.empty()) {
		Core::CanonicalForm Return;
		Return.Operation = Core::FormOperation::ReturnWithZero;
		Return.Parts = {
			{Core::FormPartRole::Result, ReturnStmtDef, {}, Core::FormPartRole::Result, Core::ChildRole::None, true},
			{Core::FormPartRole::Keyword, nullptr, ReturnWords.front()},
			{Core::FormPartRole::IntVal, Find("number_literal", true), "0", Core::FormPartRole::Result, Core::ChildRole::None, true},
			{Core::FormPartRole::Terminator, nullptr, ";"}
		};
		Rules.GeneratedForms.push_back(std::move(Return));
	}
	// 無条件反復の形式
	if(WhileStmtDef && !Rules.Words[static_cast<size_t>(Core::Word::While)].empty()) {
		Core::CanonicalForm Loop;
		Loop.Operation = Core::FormOperation::UnconditionalLoop;
		Loop.Parts.push_back({Core::FormPartRole::Result, WhileStmtDef, {}, Core::FormPartRole::Result, Core::ChildRole::None, true});
		Loop.Parts.push_back({Core::FormPartRole::Keyword, nullptr, Rules.Words[static_cast<size_t>(Core::Word::While)].front()});
		if(Lang == Lang::CSharp) {
			Loop.Parts.push_back({Core::FormPartRole::Open, nullptr, "("});
			Loop.Parts.push_back(
				{Core::FormPartRole::Cond, Find("boolean_literal", true), {}, Core::FormPartRole::Result, Core::ChildRole::Cond, true}
			);
			Loop.Parts.push_back(
				{Core::FormPartRole::TrueVal, nullptr, Rules.Words[static_cast<size_t>(Core::Word::True)].front(), Core::FormPartRole::Cond}
			);
			Loop.Parts.push_back({Core::FormPartRole::Close, nullptr, ")"});
		} else {
			const Core::KindDef *const Clause = Find("condition_clause", true);
			const Core::KindDef *const Cond = Clause ? Clause : Find("parenthesized_expression", true);
			Loop.Parts.push_back({Core::FormPartRole::Cond, Cond, {}, Core::FormPartRole::Result, Core::ChildRole::Cond, true});
			Loop.Parts.push_back({Core::FormPartRole::Open, nullptr, "(", Core::FormPartRole::Cond});
			Loop.Parts.push_back(
				{
					Core::FormPartRole::TrueVal,
					Rules.TrueDef.Def,
					Rules.Words[static_cast<size_t>(Core::Word::True)].front(),
					Core::FormPartRole::Cond,
					Lang == Lang::Cpp ? Core::ChildRole::Val : Core::ChildRole::None,
					true
				}
			);
			Loop.Parts.push_back(
				{
					Core::FormPartRole::IntVal,
					Find("number_literal", true),
					"1",
					Core::FormPartRole::Cond,
					Lang == Lang::Cpp ? Core::ChildRole::Val : Core::ChildRole::None,
					true
				}
			);
			Loop.Parts.push_back({Core::FormPartRole::Close, nullptr, ")", Core::FormPartRole::Cond});
		}
		Loop.Parts.push_back({Core::FormPartRole::Body, nullptr, {}, Core::FormPartRole::Result, Core::ChildRole::Body});
		Rules.GeneratedForms.push_back(std::move(Loop));
	}
	using Core::Role;
	// 後置条件と末尾返戻の形式
	switch(Lang.Id) {
	case Lang::Ruby:
		{
			for(const std::string_view Name : {"if", "unless", "until", "while"}) {
				Core::CanonicalForm Modifier;
				Modifier.Operation = Core::FormOperation::PostfixCond;
				Modifier.Parts = {{Core::FormPartRole::Result, Find(std::string(Name) + "_modifier", true)}};
				for(TSSymbol Symbol = 0; Symbol < Kinds.size(); ++Symbol) if(SymbolNames[Symbol] == Name && Kinds[Symbol].IsNamed) {
					FormDefs[Symbol].push_back(Modifier);
				}
			}
			Core::CanonicalForm ReturnForm;
			ReturnForm.Operation = Core::FormOperation::ExplicitTailReturn;
			ReturnForm.Parts = {
				{Core::FormPartRole::Result, Find("return", true)},
				{Core::FormPartRole::Keyword, Find("return", false), "return"},
				{Core::FormPartRole::Args, Find("argument_list", true)},
				{Core::FormPartRole::Open, Find("(", false), "("},
				{Core::FormPartRole::Close, Find(")", false), ")"}
			};
			for(TSSymbol Symbol = 0; Symbol < Kinds.size(); ++Symbol) {
				if(Kinds[Symbol].Roles.test(static_cast<size_t>(Role::TailValFunction))) FormDefs[Symbol].push_back(ReturnForm);
			}
		}
		break;
	// 同じ合併型の二項連鎖（合併型では先頭の区切記号だけを持つ形が右項と同値だが，交差型では `& (string & {})` の様に同値でない形が在る）
	case Lang::TypeScript:
		if(const Core::KindDef *const Result = Find("union_type", true)) {
			Core::CanonicalForm Association{
				Core::FormOperation::LeftAssociateBinary,
				{
					{Core::FormPartRole::Result, Result},
					{Core::FormPartRole::Left, nullptr},
					{Core::FormPartRole::Separator, Find("|", false), "|"},
					{Core::FormPartRole::Right, nullptr}
				}
			};
			Association.Cond = Core::FormCond::BinaryChainWithOptionalLeft;
			Association.ApplicableRoles.set(static_cast<size_t>(Role::TypeCombination));
			FormDefs[static_cast<size_t>(Result - Kinds.data())].push_back(std::move(Association));
		}
		break;
	// 空のアノテーション引数を省く形式
	case Lang::Java:
		{
			const Core::KindDef *const Annotation = Find("annotation", true), *const Marker = Find("marker_annotation", true);
			if(!Annotation || !Marker) {
				throw FormatLimitExceeded("the grammar has no kind for a marker annotation", FailureReason::FormatterDefect);
			}
			Core::CanonicalForm MarkerForm{Core::FormOperation::OmitEmptyArgs, {{Core::FormPartRole::Result, Marker}}};
			MarkerForm.ApplicableRoles.set(static_cast<size_t>(Role::AnnotationParts));
			MarkerForm.Cond = Core::FormCond::EmptyArgs;
			FormDefs[static_cast<TSSymbol>(Annotation - Kinds.data())].push_back(std::move(MarkerForm));
		}
		break;
	// 末尾カンマの形式
	case Lang::Go:
		{
			Core::CanonicalForm CommaForm{
				Core::FormOperation::TrailingComma,
				{{Core::FormPartRole::LastElement, nullptr}, {Core::FormPartRole::Close, nullptr}},
				","
			};
			CommaForm.ApplicableRoles.set(static_cast<size_t>(Role::TrailingCommaHost));
			CommaForm.Cond = Core::FormCond::BrokenListWithLastElement;
			CommaForm.ClosingLexemes = ")]}";
			for(size_t Symbol = 0; Symbol < Kinds.size(); ++Symbol) {
				if(Kinds[Symbol].Roles.test(static_cast<size_t>(Role::TrailingCommaHost))) FormDefs[Symbol].push_back(CommaForm);
			}
		}
		break;
	}
	// ラッパーを外した要素列の生成先（単独の値，代入対象，式の中の値）
	Core::CanonicalForm Sequence{
		Core::FormOperation::UnwrapSeq,
		{
			{Core::FormPartRole::Result, Find("tuple_expression", true)},
			{Core::FormPartRole::Target, Find("pattern_list", true)},
			{Core::FormPartRole::Val, Find("expression_list", true)}
		}
	};
	Sequence.ApplicableRoles.set(static_cast<size_t>(Role::TupleVal));
	Sequence.ApplicableRoles.set(static_cast<size_t>(Role::TuplePattern));
	if(const Core::KindDef *const Src = Find("tuple", true)) FormDefs[static_cast<size_t>(Src - Kinds.data())].push_back(Sequence);
	// 他の文法にも在る名前のパターンの生成先
	if(const Core::KindDef *const Src = Lang == Lang::Python ? Find("tuple_pattern", true) : nullptr) {
		FormDefs[static_cast<size_t>(Src - Kinds.data())].push_back(Sequence);
	}
	// 継続式を包む形式
	for(size_t Symbol = 0; Symbol < Kinds.size(); ++Symbol) {
		const Core::KindDef &Kind = Kinds[Symbol];
		const std::string_view RawName = SymbolNames[Symbol];
		if(
			!Kind.Roles.test(static_cast<size_t>(Role::ContinuationExpr)) && RawName != "tuple" &&
			(Lang != Lang::Python || RawName != "tuple_pattern")
		) continue;
		const std::string_view Name = RawName == "expression_list" || RawName == "tuple" || RawName == "tuple_expression" ?
		"tuple" :
		RawName == "case_pattern" || RawName == "pattern_list" || RawName == "tuple_pattern" ?
		"tuple_pattern" :
		"parenthesized_expression";
		Core::CanonicalForm Form{Core::FormOperation::Continuation, {{Core::FormPartRole::Result, Find(Name, true)}}};
		Form.ApplicableRoles.set(static_cast<size_t>(Role::ContinuationExpr));
		if(Kind.Roles.test(static_cast<size_t>(Role::TypeSyntax))) {
			Form.Parts.push_back({Core::FormPartRole::Body, Find("subscript", true)});
		}
		FormDefs[Symbol].push_back(std::move(Form));
	}
	// 本体を包むブロックと其の中の文の並びのノード名
	const auto [BlockName, SeqName] = [&] -> std::pair<std::string_view, std::string_view> {
		// 文法が持つ本体の内，文の並びを持たない本体の返戻（各文法は本体の名前を何れか１つだけ持つ）
		for(const std::string_view Name : {"compound_statement", "statement_block"}) if(Find(Name, true)) return {Name, ""};
		// 文の並びを包む本体の返戻
		if(Find("control_structure_body", true)) return {"control_structure_body", "statements"};
		// 他の文法にも在る名前の本体の返戻
		if(Lang == Lang::CSharp || Lang == Lang::Java) return {"block", ""};
		// 波括弧を省略出来ない文法の返戻
		return {};
	}();
	// 波括弧を省略出来ない文法の終了
	if(BlockName.empty()) return;
	Rules.HasOptionalControlBraces = true;
	Rules.ShouldBraceLabeledBody = Lang == Lang::CSharp;
	Core::CanonicalForm Form{
		Core::FormOperation::BraceBody,
		{
			{Core::FormPartRole::Block, Find(BlockName, true)},
			{Core::FormPartRole::Open, Find("{", false), "{"},
			{Core::FormPartRole::Body, nullptr},
			{Core::FormPartRole::Close, Find("}", false), "}"}
		}
	};
	if(!SeqName.empty()) Form.Parts.push_back({Core::FormPartRole::Stmts, Find(SeqName, true)});
	for(const Role OwnerRole : {Role::BodyOwner, Role::ElseClause, Role::If, Role::ValBranching}) {
		Form.ApplicableRoles.set(static_cast<size_t>(OwnerRole));
	}
	for(const Core::FormPart &Part : Form.Parts) if(Part.Role != Core::FormPartRole::Body && !Part.Def) {
		throw FormatLimitExceeded("the grammar has no kind for a brace body", FailureReason::FormatterDefect);
	}
	for(size_t Symbol = 0; Symbol < Kinds.size(); ++Symbol) {
		if(const Core::KindDef &Kind = Kinds[Symbol]; (Kind.Roles & Form.ApplicableRoles).any()) FormDefs[Symbol].push_back(Form);
	}
	// 終了
	return;
}

/**
 * CSS の空白の前後の除去関数
 * テキスト長 L に対し O(L)
 * @param Text 読み取るテキスト
 * @return 前後の CSS の空白を除いたテキスト
 */
std::string_view GrammarProfile::TrimCss(std::string_view Text) {
	// CSS の空白の字
	constexpr std::string_view Spaces = " 	\n\r\f";
	Text.remove_prefix(std::min(Text.find_first_not_of(Spaces), Text.size()));
	Text.remove_suffix(Text.size() - std::min(Text.find_last_not_of(Spaces) + 1, Text.size()));
	// 前後の空白を除いたテキストの返戻
	return Text;
}

/**
 * CSS の空白の指定の値が空白又は改行を保持するかの判定関数
 * 空白分割した語の数 N，本文の長さ L に対し O(N + L)
 * @param Property 小文字へ揃えた宣言の名前
 * @param Val 小文字へ揃えた宣言の値
 * @return 保持する値又は未確定の値なら `true`
 */
bool GrammarProfile::ShouldPreserveCssWhitespace(const std::string_view Property, const std::string_view Val) {
	// 空白の畳方だけを指定する宣言の返戻
	if(Property == "white-space-collapse") return Val != "collapse" && Val != "discard";
	// 単独で保持を表す値の返戻
	if(Val == "pre" || Val == "pre-wrap" || Val == "pre-line") return true;
	bool ShouldKeep = false;
	// 一括指定の語毎の判定
	for(size_t Start = 0; Start != std::string_view::npos;) {
		const size_t End = std::min(Val.find_first_of(" 	\n\r\f", Start), Val.size());
		if(
			const std::string_view Token = Val.substr(Start, End - Start);
			Token == "preserve" || Token == "preserve-breaks" || Token == "preserve-spaces" || Token == "break-spaces"
		) ShouldKeep = true;
		// 未知の語（確定出来ない値）の返戻
		else if(
			Token != "normal" && Token != "nowrap" && Token != "wrap" && Token != "collapse" && Token != "discard" && Token != "auto" &&
			Token != "balance" && Token != "stable" && Token != "pretty" && Token != "suppress" && Token != "discard-before" &&
			Token != "discard-after" && Token != "discard-inner"
		) return true;
		Start = Val.find_first_not_of(" 	\n\r\f", End);
	}
	// 保持を表す語の有無の返戻
	return ShouldKeep;
}

/**
 * トークンの間の行内空白の判定関数
 * O(1)
 * @param Point コードポイント
 * @return 文法が空白として読めば `true`
 */
bool ReadingRules::IsSpace(const char32_t Point) const {
	// 全ての文法が空白と読む ASCII の字の返戻
	if(Point == ' ' || Point == '	') return true;
	// 垂直タブ・改ページを空白と読むかの返戻
	if(Point == '\v' || Point == '\f') return !ShouldRejectControlSpaces;
	// 改行と読まない単独の CR を空白と読むかの返戻
	if(Point == '\r') return !ShouldReadLoneCrAsNewline;
	// BOM を空白と読むかの返戻
	if(Point == 0XFEFF) return CanReadByteOrderMarkAsSpace;
	// Zs の字を空白と読むかの返戻
	return CanReadUnicodeSpaces && IsUnicodeSpace(Point);
}

/**
 * 属性値の ASCII 文字参照のデコード関数
 * 値の長さ L に対し O(L)
 * @param Val 属性のテキスト
 * @return デコードした値（未知又は ASCII でない参照が在れば空）
 * @throws std::bad_alloc デコードした属性値の領域を確保出来ない場合
 */
std::optional<std::string> GrammarProfile::DecodeMarkupAttribute(const std::string_view Val) {
	// 文字参照のデコードテキストの構築準備
	std::string Decoded;
	for(size_t Idx = 0; Idx < Val.size(); ++Idx) {
		if(Val[Idx] != '&') {
			Decoded += Val[Idx];
			continue;
		}
		size_t Cursor = Idx + 1;
		// 未対応の名前付参照を含む値の返戻
		if(Cursor == Val.size()) return std::nullopt;
		if(Val[Cursor] != '#') {
			static constexpr std::pair<std::string_view, unsigned char> Names[]{
				{"NewLine;", '\n'},
				{"Tab;", '	'},
				{"amp;", '&'},
				{"apos;", '\''},
				{"colon;", ':'},
				{"gt;", '>'},
				{"lt;", '<'},
				{"quot;", '"'},
				{"semi;", ';'},
				{"sol;", '/'}
			};
			bool HasRef = false;
			for(const std::pair<std::string_view, unsigned char> &Name : Names) if(Val.substr(Cursor).starts_with(Name.first)) {
				Decoded += Name.second;
				Idx = Cursor + Name.first.size() - 1;
				HasRef = true;
				break;
			}
			// 識別不能な参照の返戻
			if(!HasRef) return std::nullopt;
			continue;
		}
		++Cursor;
		const bool IsHex = Cursor < Val.size() && (Val[Cursor] == 'x' || Val[Cursor] == 'X');
		if(IsHex) ++Cursor;
		const size_t Digits = Cursor;
		char32_t Point = 0;
		for(; Cursor < Val.size(); ++Cursor) {
			const unsigned char Char = Val[Cursor];
			const uint32_t Digit = Char >= '0' && Char <= '9' ?
			Char - '0' :
			IsHex && Char >= 'a' && Char <= 'f' ? Char + 10 - 'a' : IsHex && Char >= 'A' && Char <= 'F' ? Char + 10 - 'A' : 16;
			if(Digit > (IsHex ? 15U : 9U)) break;
			Point = Point * (IsHex ? 16U : 10U) + Digit;
			// ASCII でない参照を含む値の返戻
			if(Point > 0X7F) return std::nullopt;
		}
		// 数字を持たない参照と NUL を含む値の返戻
		if(Cursor == Digits || !Point) return std::nullopt;
		Decoded += static_cast<char>(Point);
		if(Cursor < Val.size() && Val[Cursor] == ';') ++Cursor;
		Idx = Cursor - 1;
	}
	// デコードした属性値の返戻
	return Decoded;
}

/**
 * 記号のノード名の取得関数
 * O(1)
 * @param Symbol 文法の記号
 * @return ノード名（記号表の外なら空）
 */
std::string_view GrammarProfile::GetSymbolName(const TSSymbol Symbol) const {
	// 記号表の内側の名前の返戻
	return Symbol < SymbolNames.size() ? SymbolNames[Symbol] : std::string_view();
}

/**
 * 入力のテキストから語の意味を確定する関数
 * テキスト長 L に対し期待値 O(L)
 * @param Text 入力又は生成形式の固定テキスト
 * @return 文法の定義で確認出来る語の意味
 * @throws std::bad_alloc 大小を揃えるテキストを確保出来ない場合
 */
Core::WordSet GrammarProfile::ReadWordMeanings(const std::string_view Text) const {
	// 語の意味の格納先の準備
	Core::WordSet Result;
	// 最長の定義を超える入力の未確認の意味の返戻
	if(Text.size() > WordTextLimit) return Result;
	if(
		const std::unordered_map<std::string_view, Core::WordSet>::const_iterator Found = WordMeanings.find(Text);
		Found != WordMeanings.end()
	) Result = Found->second;
	if(!FoldedWordMeanings.empty()) {
		std::string Folded(Text);
		for(char &Char : Folded) Char = static_cast<char>(std::tolower(static_cast<unsigned char>(Char)));
		if(
			const std::unordered_map<std::string, Core::WordSet>::const_iterator Found = FoldedWordMeanings.find(Folded);
			Found != FoldedWordMeanings.end()
		) Result |= Found->second;
	}
	// 入力定義から確定した意味の返戻
	return Result;
}

/**
 * 入力の語の意味の判定関数
 * @param Text 入力の名前又はトークン
 * @param Meaning 確認する語の意味
 * @return 文法で定める語なら真
 * @throws std::bad_alloc 呼出先又は作業データのメモリーを確保出来ない場合
 */
bool GrammarProfile::IsSpelling(const std::string_view Text, const Core::Word Meaning) const {
	return ReadWordMeanings(Text).test(static_cast<size_t>(Meaning));
}

/**
 * 役割を持つパーサーの記号の検索関数
 * 文法の記号数 N に対し O(N)
 * @param Wanted 探す役割
 * @return 最初に対応した記号（文法に無ければ０）
 */
TSSymbol GrammarProfile::FindSymbolWithRole(const Core::Role Wanted) const {
	// 対象範囲の走査
	for(TSSymbol Symbol = 0; Symbol < KindsBySymbol.size(); ++Symbol) {
		// 最初に対応する記号の返戻
		if(KindsBySymbol[Symbol]->Roles.test(static_cast<size_t>(Wanted))) return Symbol;
	}
	// 対応する記号が無い場合の返戻
	return 0;
}

/**
 * 綴りの役割を加えた種別の作成関数
 * 基底の種別と加える役割の集合の組毎に１度だけ作り，同じ基底で同じ役割の作成済の定義を共有する
 * 加える役割の集合の数 C と役割の総数 R に対し O(C + R)
 * @param Kind 綴りの役割を加える基底の種別
 * @param Row 基底の種別の組の先頭の位置
 * @param Class 加える役割の集合の番号
 * @return 役割を加えた種別（役割が増えなければ基底の種別）
 * @throws std::bad_alloc 種別の定義を確保出来ない場合
 * @throws std::length_error 役割の列の上限を超える場合
 * @throws std::system_error 排他を確保出来ない場合
 */
const Core::KindDef &GrammarProfile::CreateLexemeKind(const Core::KindDef &Kind, const size_t Row, const uint32_t Class) const {
	// 作成と作成済の定義の照会の排他
	const std::lock_guard<std::mutex> Lock(LexemeMutex);
	std::atomic<const Core::KindDef *> &Slot = LexemeSlots[Row + Class];
	// 他の照会が作成済の種別の返戻
	if(const Core::KindDef *const Created = Slot.load(std::memory_order_relaxed)) return *Created;
	const Core::RoleSet Roles = Kind.Roles | LexemeClasses[Class];
	const Core::KindDef *Def = &Kind;
	if(Roles != Kind.Roles) {
		// 同じ基底で同じ役割を持つ作成済の定義の共有
		Def = nullptr;
		for(size_t Other = 0; Other < LexemeClasses.size() && !Def; ++Other) {
			if(
				const Core::KindDef *const Existing = LexemeSlots[Row + Other].load(std::memory_order_relaxed);
				Existing && Existing->Roles == Roles
			) Def = Existing;
		}
		// 基底の固定契約を保ち，語の役割だけを加えた変更不能な定義を所有する
		if(!Def) {
			Core::KindDef Fixed = Kind;
			Fixed.Roles = Roles;
			Fixed.InitRoleList();
			LexemeKindDefs.push_back(std::move(Fixed));
			Def = &LexemeKindDefs.back();
		}
	}
	Slot.store(Def, std::memory_order_release);
	// 作成した種別の返戻
	return *Def;
}

/**
 * 固定の語の役割を含む種別の取得関数
 * 綴りの長さ L と綴りを名前に持つ記号の数 K に対し，作成済の組は期待値 O(L + K)，初回の組は加える役割の集合の数 C と役割の総数 R を加えた期待値 O(L + K + C + R)
 * @param Kind パーサーから得た共通の種別
 * @param Lexeme デコード済のトークンの綴り
 * @return 固定の語なら其の役割を加えた種別，其の他は元の種別
 * @throws std::bad_alloc 種別の定義を確保出来ない場合
 * @throws std::length_error 役割の列の上限を超える場合
 * @throws std::system_error 排他を確保出来ない場合
 */
const Core::KindDef &GrammarProfile::GetLexemeKindOf(const Core::KindDef &Kind, const std::string_view Lexeme) const {
	// 固定の綴りより長い構文の本文を読み直さない事の返戻
	if(Lexeme.size() > LexemeLimit) return Kind;
	const std::unordered_map<const Core::KindDef *, LexemeBase>::const_iterator Base = LexemeBases.find(&Kind);
	// 文法の記号の種別でない（役割を加えた後の）種別の返戻
	if(Base == LexemeBases.end()) return Kind;
	const std::unordered_map<std::string_view, LexemeFact>::const_iterator Fact = LexemeFacts.find(Lexeme);
	// 固定の意味を持たない綴りの返戻
	if(Fact == LexemeFacts.end()) return Kind;
	const uint32_t Class =
	Base->second.HasAllLexemes || std::ranges::find(Fact->second.OwnerBases, Base->second.Idx) != Fact->second.OwnerBases.end() ?
	Fact->second.FullClass :
	Fact->second.SemanticClass;
	const size_t Row = Base->second.Idx * LexemeClasses.size();
	// 作成済の種別の返戻
	if(const Core::KindDef *const Created = LexemeSlots[Row + Class].load(std::memory_order_acquire)) return *Created;
	// 初回の照会で作成した種別の返戻
	return CreateLexemeKind(Kind, Row, Class);
}

/**
 * アクセス指定子の語の判定関数
 * トークン長 L に対し期待値 O(L)
 * @param Text 入力のトークン
 * @return アクセス指定子か
 */
bool GrammarProfile::IsAccessWord(const std::string_view Text) const {
	const Core::WordSet Meanings = ReadWordMeanings(Text);
	// 言語のアクセス指定子の綴りとの一致の返戻
	return Meanings.test(static_cast<size_t>(Core::Word::PrivateAccess)) ||
	Meanings.test(static_cast<size_t>(Core::Word::ProtectedAccess)) || Meanings.test(static_cast<size_t>(Core::Word::PublicAccess));
}

/**
 * 型の予約語の判定関数
 * 文法が基本型の種別に含める別名（標準ライブラリーの型名等）と，他の言語だけの予約語を含めない
 * トークン長 L と算術型の予約語の数 K に対し期待値 O(L + K)
 * @param Text 入力のトークン
 * @return 対象言語の真偽値型・戻値の無い型・算術型の予約語か
 */
bool GrammarProfile::IsReservedTypeWord(const std::string_view Text) const {
	const Core::WordSet Meanings = ReadWordMeanings(Text);
	const std::unordered_map<Core::Role, std::vector<std::string_view>>::const_iterator Arithmetic =
	Rules.LexemeRoleSpellings.find(Core::Role::BuiltinArithmeticType);
	// 対象言語の型の予約語の綴りとの一致の返戻
	return Meanings.test(static_cast<size_t>(Core::Word::Boolean)) || Meanings.test(static_cast<size_t>(Core::Word::VoidType)) ||
	Arithmetic != Rules.LexemeRoleSpellings.end() && std::ranges::find(Arithmetic->second, Text) != Arithmetic->second.end();
}

/**
 * 文を始める語の判定関数
 * トークン長 L に対し平均 O(L)
 * @param Text 入力のトークン
 * @return 制御構文又は脱出の語か
 */
bool GrammarProfile::IsStmtWord(const std::string_view Text) const {
	// 綴りに対応する文法の記号の役割の確認
	const TSSymbol Symbol = GetTokenSymbol(Text);
	// 記号の無い語の返戻
	if(!Symbol) return false;
	const Core::RoleSet &Roles = GetKindOf(Symbol).Roles;
	// 制御構文又は脱出の語の返戻
	return Roles.test(static_cast<size_t>(Core::Role::Control)) || Roles.test(static_cast<size_t>(Core::Role::ControlKeyword)) ||
	Roles.test(static_cast<size_t>(Core::Role::ExitKeyword)) || Roles.test(static_cast<size_t>(Core::Role::ValJump)) ||
	std::ranges::find(Reading.StmtWords, Text) != Reading.StmtWords.end();
}

/**
 * 入力トークンの役割を確定する関数
 * トークン長 L に対し期待値 O(L)
 * @param Text 入力又は生成形式の固定トークン
 * @return 対応する固定のトークンの定義（未確認なら無）
 */
const Core::KindDef *GrammarProfile::ReadTokenDef(const std::string_view Text) const {
	// 入力のトークンへ対応する固定定義の返戻
	return Rules.GetTokenDef(Text);
}

/**
 * 記号の名前と同じ綴りの語の意味とトークンの役割の取得関数
 * 綴りから求める値を記号毎に１度だけ求めた控えを，綴りが記号の名前と同じ時だけ使う
 * 綴りの長さ L に対し O(L)
 * @param Symbol パーサーの記号
 * @param Text 葉の綴り
 * @return 語の意味とトークンの役割（表に無い記号か，綴りが記号の名前と違えば `nullptr`）
 */
const SymbolTextFact *GrammarProfile::GetSymbolTextFact(const TSSymbol Symbol, const std::string_view Text) const {
	// 記号の名前と同じ綴りの控えの返戻
	return Symbol < SymbolTextFacts.size() && SymbolNames[Symbol] == Text ? &SymbolTextFacts[Symbol] : nullptr;
}

/**
 * コンストラクター
 * 文法の全ての記号の役割と配置を導出し，同じ性質の共通種別を共有する（整形仕様 5.3）
 * 文法の記号数 N，フィールドの数 F，記号名の長さの和 L，固定の意味を持つ綴りの数 V，共有の種別の数 S，加える役割の集合の数 C，標準対象の効果を確認する種別の数 B，標準対象の数 M，役割の総数 R，役割の導出・インデックス構築・生成形式登録の費用 Q に対し期待値 O(N + F + L + V + S C + B M (M + R) + Q)
 * @param Lang 対象言語と方言
 * @throws std::bad_alloc 文法の役割・テキスト・インデックス又は生成形式の確保に失敗した場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
GrammarProfile::GrammarProfile(const ::Lang Lang) : Lang(Lang) {
	// 言語毎の構文と記法の固定定義の初期化
	Rules.HasDetailedMemberOrder = Lang == Lang::Cpp;
	if(Rules.HasDetailedMemberOrder) Rules.MemberVirtualWord = "virtual";
	Rules.InferredType = [&] -> decltype(Rules.InferredType) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Cpp:
			return Core::InferredTypeNotation::Placeholder;
		case Lang::CSharp:
			return Core::InferredTypeNotation::Implicit;
		case Lang::Java:
		case Lang::Rust:
		case Lang::Kotlin:
		case Lang::Swift:
			return Core::InferredTypeNotation::Named;
		case Lang::TypeScript:
			return Core::InferredTypeNotation::DynamicTop;
		default:
			return Core::InferredTypeNotation::None;
		}
	}();
	Rules.Notation.Doc = [&] -> decltype(Rules.Notation.Doc) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::CSharp:
			return Core::DocStyle::XmlTag;
		case Lang::Rust:
			return Core::DocStyle::MarkdownHeading;
		case Lang::Swift:
			return Core::DocStyle::Callout;
		case Lang::Go:
			return Core::DocStyle::Prose;
		case Lang::Python:
			return Core::DocStyle::Docstring;
		default:
			return Core::DocStyle::AtTag;
		}
	}();
	Rules.Notation.Vocabulary = GetDocVocabulary(Rules.Notation.Doc, Lang);
	Rules.Notation.TagVocabulary = AtTagVocabulary;
	Rules.Notation.IsDocSrcOwned =
	Core::VocabularyOf(Rules.Notation.Vocabulary, Core::DocDescription::Summary).Policy == Core::DocStylePolicy::SrcOwned;
	Rules.Notation.DocTagTerminators = " \t[{";
	// Doxygen のコマンド・C# の要素名・Javadoc のタグだけを大文字・小文字を区別して照合する（整形仕様 8.4）
	Rules.Notation.AreDocTagsCaseSensitive = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java;
	Rules.Notation.DocReferenceAttributes = {
		{"paramref", "name"},
		{"see", "cref"},
		{"see", "href"},
		{"see", "langword"},
		{"seealso", "cref"},
		{"seealso", "href"},
		{"seealso", "langword"},
		{"typeparamref", "name"}
	};
	// 静的解析で示す採用済のドキュメント記法と，其の形式の説明項目の種類の順
	std::tie(Rules.DocForm, Rules.Notation.DocItemOrder) = [&] -> std::pair<std::string_view, std::span<const DocItemOrderEntry>> {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::C:
		case Lang::Cpp:
			return {"Doxygen block-comment syntax", DoxygenItemOrder};
		case Lang::CSharp:
			return {"XML block-comment syntax", XmlItemOrder};
		case Lang::Java:
			return {"Javadoc block-comment syntax", JavadocItemOrder};
		case Lang::Go:
			return {"Go declaration documentation", StructuredItemOrder};
		case Lang::Rust:
			return {"outer Rust block documentation", StructuredItemOrder};
		case Lang::Kotlin:
			return {"KDoc block-comment syntax", KDocItemOrder};
		case Lang::Swift:
			return {"Swift block documentation", StructuredItemOrder};
		case Lang::PHP:
			return {"PHPDoc block-comment syntax", PhpDocItemOrder};
		case Lang::JavaScript:
		case Lang::TypeScript:
			return {"JSDoc block-comment syntax", JsDocItemOrder};
		case Lang::Ruby:
			return {"YARD line documentation", YardItemOrder};
		default:
			return {"", StructuredItemOrder};
		}
	}();
	// 失敗条件のタグ（Doxygen の項目は C と C++ で分けず，綴りを揃えるかは同義のタグの表で決める，整形仕様 8.4.9，8.5.2）
	Rules.Notation.FailureTag =
	Lang == Lang::Ruby ? "@raise" : Core::VocabularyOf(Rules.Notation.TagVocabulary, Core::DocDescription::Failure).Canonical;
	if(Lang.IsCFamily()) {
		Rules.Notation.DocTagTerminators = {};
		Rules.Notation.SummaryTag = Core::VocabularyOf(Rules.Notation.TagVocabulary, Core::DocDescription::Summary).Canonical;
		Rules.Notation.TypeParamTag = DoxygenTypeParamTag;
	} else if(Lang.IsJsTs()) {
		Rules.Notation.SummaryTag = JsDescriptionTag;
		Rules.Notation.AlternateSummaryTag = JsSummaryTag;
		Rules.Notation.TypeParamTag = JsTemplateTag;
	}
	// 引用せずに書いた仮引数名を終える字（Doxygen は説明を区切る `:` を，KDoc は名前に置けない記号を加え，Swift の一覧の名前は空白を含めて `:` 迄とする，整形仕様 8.4.6）
	Rules.Notation.DocParamNameTerminators = [&] -> std::string_view {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::C:
		case Lang::Cpp:
			return " \t:";
		case Lang::Rust:
			return Core::DocLabelTerminators;
		case Lang::Kotlin:
			return " \t!\"#%&'()*+,-/:;=?@[\\]^`{|}~";
		case Lang::Swift:
			return ":";
		default:
			return " \t";
		}
	}();
	// 表示幅４・２のインデントを推奨する言語のネストの段数の上限（幅の狭い言語は同じ桁数へ倍の段が収まる）
	constexpr size_t WideIndentNestingLimit = 32, NarrowIndentNestingLimit = 64;
	Rules.NestingLimit = Lang.IsJsTs() || Lang == Lang::Ruby || Lang == Lang::JSON || Lang == Lang::HTML || Lang == Lang::CSS ?
	NarrowIndentNestingLimit :
	WideIndentNestingLimit;
	// 算術型の証拠は文法の基本型の種別に含まれる別名でなく，言語の予約語から定める
	if(Lang == Lang::C || Lang == Lang::Cpp) {
		std::vector<std::string_view> &ArithmeticSpellings = Rules.LexemeRoleSpellings[Core::Role::BuiltinArithmeticType];
		ArithmeticSpellings = {"char", "double", "float", "int", "long", "short", "signed", "unsigned"};
		Rules.LexemeRoleSpellings[Core::Role::SignedNumericType] = {"double", "float", "int", "long", "short", "signed"};
		Rules.LexemeRoleSpellings[Core::Role::NonnegativeNumericType] = {"unsigned"};
		if(Lang == Lang::Cpp) {
			ArithmeticSpellings.insert(ArithmeticSpellings.begin() + 1, {"char16_t", "char32_t", "char8_t"});
			ArithmeticSpellings.push_back("wchar_t");
			Rules.LexemeRoleSpellings[Core::Role::NonnegativeNumericType] = {"char16_t", "char32_t", "char8_t", "unsigned"};
		}
	}
	if(Lang == Lang::Python) Rules.LexemeRoleSpellings[Core::Role::SignedNumericType] = {"float", "int"};
	Rules.HasLeadingZeroOctal = Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::PHP;
	if(Lang.IsCFamily()) Rules.MemberStaticWord = "static";
	Rules.ShouldOrderMembers =
	Lang == Lang::Cpp || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Rust ||
	Lang == Lang::Kotlin || Lang == Lang::Swift || Lang == Lang::PHP || Lang.IsJsTs() || Lang == Lang::Ruby || Lang == Lang::Python;
	std::unordered_map<std::string_view, Core::RoleSet> MemberRoles;
	std::unordered_set<std::string_view> ImportedMembers; // 明示のインポートだけが導入する標準対象（暗黙の名前を持たない）
	const auto RegisterMember = [this, &MemberRoles, &ImportedMembers](
		const std::string_view Target,
		const std::initializer_list<Core::Role> Roles,
		const Core::Role Owner = Core::Role::Count,
		const bool IsImplicit = true
	) -> void {
		// 対象のメンバーの役割の登録
		for(const Core::Role Role : Roles) MemberRoles[Target].set(static_cast<size_t>(Role));
		if(Owner != Core::Role::Count) BindingOwners.emplace(Target, Owner);
		if(!IsImplicit) ImportedMembers.insert(Target);
		// 終了
		return;
	};
	Rules.MemberTypeModifiers = {"static"};
	switch(Lang.Id) {
	case Lang::CSharp:
		Rules.MemberTypeModifiers = {"const", "static"};
		break;
	case Lang::Rust:
		Rules.HasAssociatedFunctions = true;
		break;
	case Lang::Kotlin:
		Rules.MemberTypeModifiers = {"const"};
		Rules.HasBoundMemberModifiers = true;
		RegisterMember("kotlin.jvm.JvmField", {Core::Role::MemberTypeOperation}, Core::Role::MemberStaticOwner);
		RegisterMember("kotlin.jvm.JvmStatic", {Core::Role::MemberTypeOperation}, Core::Role::MemberStaticOwner);
		break;
	case Lang::Swift:
		Rules.MemberTypeModifiers = {"class", "static"};
		break;
	case Lang::Ruby:
		RegisterMember("attr", {Core::Role::MemberDocumentableCall});
		for(const std::string_view Name : {"attr_accessor", "attr_reader", "attr_writer"}) {
			RegisterMember(Name, {Core::Role::MemberDocumentableCall, Core::Role::MemberInstanceState});
		}
		for(const std::string_view Name : {"extend", "include", "prepend"}) RegisterMember(Name, {Core::Role::MemberRelation});
		Rules.MemberConstructorNames = {"initialize"};
		break;
	case Lang::Python:
		Rules.MemberTypeModifiers.clear();
		Rules.HasBoundMemberModifiers = true;
		RegisterMember("builtins.classmethod", {Core::Role::MemberTypeOperation});
		RegisterMember("builtins.property", {Core::Role::MemberProperty});
		RegisterMember("builtins.staticmethod", {Core::Role::MemberTypeOperation});
		RegisterMember("functools.cached_property", {Core::Role::MemberProperty}, Core::Role::Count, false);
		// 全てのクラスの暗黙の基底の組込の名前
		Rules.ImplicitRootBase = "builtins.object";
		Rules.ImplicitBindingTargets.emplace("object", Rules.ImplicitRootBase);
		Rules.MemberConstructorNames = {"__init__", "__new__"};
		Rules.MemberDestructorNames = {"__del__"};
		break;
	}
	Rules.AccessOrder = [&] -> decltype(Rules.AccessOrder) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::CSharp:
			return std::vector<std::string_view>{"private", "private protected", "protected", "internal", "protected internal", "public"};
		case Lang::Java:
			return std::vector<std::string_view>{"private", "package-private", "protected", "public"};
		case Lang::Kotlin:
			return std::vector<std::string_view>{"private", "protected", "internal", "public"};
		case Lang::Swift:
			return std::vector<std::string_view>{"private", "fileprivate", "internal", "package", "public", "open"};
		case Lang::Cpp:
		case Lang::PHP:
		case Lang::TypeScript:
		case Lang::Ruby:
			return std::vector<std::string_view>{"private", "protected", "public"};
		case Lang::JavaScript:
			return std::vector<std::string_view>{"private", "public"};
		case Lang::Rust:
			return std::vector<std::string_view>{"private", "pub(self)", "pub(super)", "pub(crate)", "pub"};
		default:
			return std::vector<std::string_view>{};
		}
	}();
	Rules.ImplicitAccess = [&] -> decltype(Rules.ImplicitAccess) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Java:
			return "package-private";
		case Lang::Swift:
			return "internal";
		case Lang::Cpp:
		case Lang::CSharp:
		case Lang::Rust:
			return "private";
		default:
			return "public";
		}
	}();
	Rules.ShouldRequireExplicitPrivate = Lang == Lang::Cpp;
	Rules.ShouldRequireExplicitInternal = Lang == Lang::Swift;
	Rules.HasAccessSections = Lang == Lang::Cpp;
	Rules.HasModifierGroups = Lang == Lang::Java;
	Rules.HasReturnLabels = Lang == Lang::Kotlin;
	Rules.HasReturnComments = Lang != Lang::CSS;
	Rules.HasStrictEquality = Lang.IsJsTs();
	Rules.HasPositiveZeroCmp = Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::Python;
	Rules.HasBoundaryCmp = Lang != Lang::JSON && Lang != Lang::HTML && Lang != Lang::CSS;
	Rules.HasZeroCmp = Rules.HasPositiveZeroCmp || Lang == Lang::PHP || Lang == Lang::Ruby;
	Rules.HasZeroInequality = Lang != Lang::Ruby;
	Rules.ShouldPreferBoolXorAssignment =
	Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Rust || Lang == Lang::Ruby ||
	Lang == Lang::Python;
	Rules.ShouldPreferUnitUpdate =
	Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Kotlin ||
	Lang == Lang::PHP;
	Rules.ShouldPreferPrefixUpdate = Rules.ShouldPreferUnitUpdate && Lang != Lang::Go;
	// 演算子の各フィールドを位置で初期化する為，フィールドの宣言順を保つ
	Rules.Operators = {"=", "==", "!=", "===", "!==", "&&", "||", "!", "+", "-", "+=", "-=", "++", "--", ">=", "<=", ">", "<", "."};
	// 論理演算を語で綴る記法
	if(Lang == Lang::Python) {
		Rules.Operators.LogicalAnd = "and";
		Rules.Operators.LogicalOr = "or";
		Rules.Operators.LogicalNot = "not";
	}
	// HTML のトークン化は，開始記号の直後の `>` と `->` と，`--!>` でもコメントを閉じる（WHATWG の abrupt-closing-of-empty-comment と incorrectly-closed-comment）
	Rules.Notation.MarkupCommentAltClose = Lang == Lang::HTML ? "--!>" : "";
	Rules.Notation.MarkupCommentCloseOverlap = Lang == Lang::HTML ? 2 : 0;
	if(Lang == Lang::HTML) {
		Reading.PreserveSpaceVal = "preserve";
		Reading.NativeNamespaceVal = "http://www.w3.org/1999/xhtml";
		Reading.MarkupEncodingAttribute = "encoding";
		Reading.EmbeddedStyleType = "text/css";
		Reading.EmbeddedModuleType = "module";
		Reading.StyleRefElement = "link";
		Reading.StyleRefAttribute = "rel";
		Reading.StyleRefVal = "stylesheet";
		Reading.EmbeddedTypeAttribute = "type";
		Reading.AttributeValQuotes = "\"'";
		Reading.ServerTagOpen = "<%";
		Reading.ServerTagClose = "%>";
		Reading.EmbeddedScriptLang = Lang::JavaScript;
		Reading.EmbeddedStyleLang = Lang::CSS;
		Reading.EmbeddedDataLang = Lang::JSON;
		Reading.EmbeddedScriptTypes = {
			"application/ecmascript",
			"application/javascript",
			"application/x-ecmascript",
			"application/x-javascript",
			"text/ecmascript",
			"text/javascript",
			"text/javascript1.0",
			"text/javascript1.1",
			"text/javascript1.2",
			"text/javascript1.3",
			"text/javascript1.4",
			"text/javascript1.5",
			"text/jscript",
			"text/livescript",
			"text/x-ecmascript",
			"text/x-javascript"
		};
		Reading.EmbeddedDataTypes = {"application/json", "importmap", "speculationrules"};
		Reading.StructuredDataTypePrefix = "application/";
		Reading.StructuredDataTypeSuffix = "+json";
	}
	// 文法のフィールドの共通役割の定義
	const TSLanguage *const Grammar = Lang.GetTreeSitterLang();
	static constexpr std::pair<std::string_view, Core::ChildRole> ChildRoles[]{
		{"alias", Core::ChildRole::Alias},
		{"alternative", Core::ChildRole::Alternative},
		{"argument", Core::ChildRole::ArgField},
		{"arguments", Core::ChildRole::Args},
		{"block", Core::ChildRole::BlockField},
		{"body", Core::ChildRole::Body},
		{"communication", Core::ChildRole::Communication},
		{"condition", Core::ChildRole::Cond},
		{"consequence", Core::ChildRole::Consequence},
		{"declarator", Core::ChildRole::Declarator},
		{"default_value", Core::ChildRole::Val},
		{"directive", Core::ChildRole::DirectiveField},
		{"exceptions", Core::ChildRole::Exceptions},
		{"expr", Core::ChildRole::EvaluationSubject},
		{"function", Core::ChildRole::FunctionField},
		{"guard", Core::ChildRole::Guard},
		{"handler", Core::ChildRole::Alternative},
		{"header", Core::ChildRole::Path},
		{"increment", Core::ChildRole::Increment},
		{"initializer", Core::ChildRole::Initializer},
		{"left", Core::ChildRole::Left},
		{"length", Core::ChildRole::Length},
		{"macro", Core::ChildRole::Macro},
		{"method", Core::ChildRole::MethodField},
		{"name", Core::ChildRole::Name},
		{"namespace", Core::ChildRole::SharedQualifier},
		{"object", Core::ChildRole::ObjectField},
		{"op", Core::ChildRole::Operator},
		{"operand", Core::ChildRole::Operand},
		{"operation", Core::ChildRole::Operator},
		{"operator", Core::ChildRole::OperatorField},
		{"parameter", Core::ChildRole::Params},
		{"parameters", Core::ChildRole::ParamsField},
		{"path", Core::ChildRole::Path},
		{"pattern", Core::ChildRole::Pattern},
		{"placement", Core::ChildRole::Placement},
		{"prefix", Core::ChildRole::Qualifier},
		{"receiver", Core::ChildRole::ReceiverField},
		{"result", Core::ChildRole::Result},
		{"return_type", Core::ChildRole::ReturnType},
		{"returns", Core::ChildRole::ReturnType},
		{"right", Core::ChildRole::Right},
		{"scope", Core::ChildRole::ScopeField},
		{"size", Core::ChildRole::SizeField},
		{"subject", Core::ChildRole::EvaluationSubject},
		{"superclass", Core::ChildRole::Superclass},
		{"target", Core::ChildRole::Target},
		{"type", Core::ChildRole::Type},
		{"update", Core::ChildRole::Update},
		{"value", Core::ChildRole::Val},
		{"variable", Core::ChildRole::Var}
	};
	// 共通の役割を持たないフィールドも，子が自身のフィールドを持つ事実（隠れた規則のフィールドを受け継がない）を保つ為に其の他の役割へコピーする
	FieldRoles.resize(ts_language_field_count(Grammar) + 1, Core::ChildRole::Other);
	FieldRoles.front() = Core::ChildRole::None;
	for(TSFieldId Field = 1; Field < FieldRoles.size(); ++Field) {
		const std::string_view Name = ts_language_field_name_for_id(Grammar, Field);
		for(const std::pair<std::string_view, Core::ChildRole> &Def : ChildRoles) if(Name == Def.first) {
			FieldRoles[Field] = Def.second;
			break;
		}
		ChildRoleMask |= GetFieldBits(Field);
		const size_t RoleIdx = static_cast<size_t>(FieldRoles[Field]);
		if(FieldsByRole.size() <= RoleIdx) FieldsByRole.resize(RoleIdx + 1);
		FieldsByRole[RoleIdx].push_back(Field);
	}
	// 記号毎の定義領域の初期化
	const uint32_t Count = ts_language_symbol_count(Grammar);
	if(Lang == Lang::CSS && !Lang.IsScss) Reading.RejectedSyntax.resize(Count);
	Kinds.resize(Count);
	if(Lang == Lang::Ruby) Reading.LocalBindingKinds.resize(Count);
	if(Lang == Lang::Go) Reading.AutomaticTerminators.resize(Count);
	if(Lang == Lang::TypeScript) Reading.PrefixTypes.resize(Count);
	if(Lang == Lang::TypeScript) Reading.SameLineWords.resize(Count);
	BlankKeys.resize(Count);
	SymbolNames.resize(Count);
	FormDefs.resize(Count);
	// 公開ノード型の名前と名前付か否かを，パーサーの記号から独立した空行比較の値へ投影する
	std::unordered_map<std::string_view, std::array<uint32_t, 2>> BlankKeysByName;
	uint32_t NextBlankKey = 0;
	for(TSSymbol Symbol = 0; Symbol < Count; ++Symbol) {
		Core::KindDef &Kind = Kinds[Symbol];
		SymbolNames[Symbol] = ts_language_symbol_name(Grammar, Symbol);
		if(!Reading.LocalBindingKinds.empty()) Reading.LocalBindingKinds[Symbol] = RubyLocalBindings::ReadKind(SymbolNames[Symbol]);
		const TSSymbolType SymbolType = ts_language_symbol_type(Grammar, Symbol);
		Kind.IsNamed = SymbolType == TSSymbolTypeRegular;
		InitGrammarRoles(Lang, Symbol, Kind);
		if(!Reading.RejectedSyntax.empty()) Reading.RejectedSyntax[Symbol] = SymbolNames[Symbol] == "interpolation";
		if(Lang == Lang::Go) {
			const std::string_view Name = SymbolNames[Symbol];
			AutomaticTerminatorReading &Terminator = Reading.AutomaticTerminators[Symbol];
			Terminator.IsHost = Names::GoSemicolonHost.HasName(Name);
			Terminator.IsWholeToken = Names::GoSemicolonLiteral.HasName(Name);
			Terminator.IsToken = Kind.Roles.test(static_cast<size_t>(Core::Role::LineEndingToken));
		}
		if(Lang == Lang::TypeScript) {
			const std::string_view Name = SymbolNames[Symbol];
			// 連続する前置型の読違を修復する為のトークンと被演算子の対応
			if(Names::TypePrefixOperand.HasName(Name)) Reading.PrefixTypes[Symbol] = PrefixTypePart::Operand;
			else if(Names::TypePrefixWeak.HasName(Name)) Reading.PrefixTypes[Symbol] = PrefixTypePart::Weak;
			else if(Names::TypePrefixOperator.HasName(Name)) Reading.PrefixTypes[Symbol] = PrefixTypePart::Operator;
			else if(Names::TypePrefixKeyword.HasName(Name)) Reading.PrefixTypes[Symbol] = PrefixTypePart::Prefix;
			else if(Names::TypePrefixWrapper.HasName(Name)) Reading.PrefixTypes[Symbol] = PrefixTypePart::Wrapper;
		}
		if(Lang.IsJsTs()) {
			const std::string_view Name = SymbolNames[Symbol];
			// 反復の見出の宣言，公開の指定子の並びとアサーションする型の後の，文を始めれない位置の語
			if(Name == "asserts") Kind.ContinuingWords = {"is"};
			else if(Name == "export_clause") Kind.ContinuingWords = {"from"};
			else if(Name == "variable_declaration") Kind.ContinuingWords = {"in", "of"};
		}
		if(Lang == Lang::TypeScript) {
			const std::string_view Name = SymbolNames[Symbol];
			std::vector<std::string_view> &Words = Reading.SameLineWords[Symbol];
			// 宣言の先頭の語と型仮引数の修飾語，前の改行で構文を続けない後続の対応
			if(Name == "asserts") Words = {"asserts"};
			else if(Name == "interface" || Name == "interface_declaration") Words = {"interface"};
			else if(Name == "internal_module") Words = {"namespace"};
			else if(Kind.IsNamed && Name == "module") Words = {"module"};
			else if(Name == "type_alias_declaration") Words = {"type"};
			else if(Name == "type_parameter") Words = {"const", "in", "out"};
			else if(Name == "array_type" || Name == "lookup_type") Kind.SameLineFollowers = {"["};
			else if(Name == "as_expression") Kind.SameLineFollowers = {"as"};
			else if(Name == "conditional_type") Kind.SameLineFollowers = {"extends"};
			else if(Name == "generic_type" || Name == "instantiation_expression") Kind.SameLineFollowers = {"<"};
			else if(Name == "export_statement" || Name == "import_statement") Kind.SameLineFollowers = {"assert", "with"};
			else if(Name == "non_null_expression" || Name == "public_field_definition" || Name == "variable_declarator") {
				Kind.SameLineFollowers = {"!"};
			} else if(Name == "optional_type") Kind.SameLineFollowers = {"?"};
			else if(Name == "satisfies_expression") Kind.SameLineFollowers = {"satisfies"};
			else if(Name == "type_predicate") Kind.SameLineFollowers = {"is"};
		}
		if(Lang == Lang::Swift) {
			const std::string_view Name = SymbolNames[Symbol];
			// 行頭の開括弧を前の名前の実引数・関連値と読まない事の対応
			if(Name == "attribute" || Name == "enum_entry" || Name == "external_macro_definition") Kind.SameLineFollowers = {"("};
			else if(Name == "call_expression") Kind.SameLineFollowers = {"(", "["};
		} else if(Lang.IsJsTs()) {
			const std::string_view Name = SymbolNames[Symbol];
			// アロー関数の矢印と後置の増減の対応
			if(Name == "arrow_function") Kind.SameLineFollowers = {"=>"};
			else if(Name == "update_expression") Kind.SameLineFollowers = {"++", "--"};
		}
		// TypeScript の型の優先順位は条件・関数・合併・交差・前置・後置の順に強く為る
		Core::TypeBindingDef &Binding = Kind.TypeBinding;
		if(const std::string_view TypeName = SymbolNames[Symbol]; TypeName == "conditional_type") Binding.Precedence = 1;
		else if(TypeName == "constructor_type" || Lang == Lang::TypeScript && TypeName == "function_type" || TypeName == "infer_type") {
			Binding.Precedence = 2;
		} else if(Lang == Lang::TypeScript && TypeName == "union_type") {
			Binding = {.Precedence = 3, .OperandPrecedence = 3, .HasOperand = true, .RequiresCallableGroup = true};
		} else if(Lang == Lang::TypeScript && TypeName == "intersection_type") {
			Binding =
			{.Precedence = 4, .OperandPrecedence = 4, .HasOperand = true, .PreservesGrouping = true, .RequiresCallableGroup = true};
		} else if(TypeName == "index_type_query" || TypeName == "readonly_type" || TypeName == "unique symbol") {
			Binding = {.Precedence = 5, .OperandPrecedence = 5, .HasOperand = true};
		} else if(Lang == Lang::TypeScript && (TypeName == "array_type" || TypeName == "optional_type")) {
			Binding = {.Precedence = 6, .OperandPrecedence = 6, .HasOperand = true};
		} else if(TypeName == "lookup_type") Binding = {.Precedence = 6, .OperandPrecedence = 6, .HasOperand = true, .IsIndex = true};
		else if(TypeName == "rest_type") Binding = {.Precedence = 1, .HasOperand = true};
		else if(Lang == Lang::TypeScript && TypeName == "as_expression" || TypeName == "satisfies_expression") {
			Binding = {.HasOperand = true, .IsOpenTail = true};
		}
		if(Kind.IsNamed) {
			Kind.Evaluation = GetEvaluationDef(Lang, SymbolNames[Symbol], Kind.Roles);
			Kind.Binding = GetBindingSyntax(Lang, SymbolNames[Symbol], Kind.Roles);
			Kind.Bindings = GetBindingDef(Lang, SymbolNames[Symbol]);
			if(
				Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Kotlin ||
				Lang == Lang::Swift
			) {
				Kind.Bindings.IsStaticItem = Kind.Bindings.IsStaticItem || Kind.Binding == Core::BindingSyntax::FunctionDecl ||
				Kind.Binding == Core::BindingSyntax::MemberFunction;
			}
			if(Lang.IsCFamily() && Kind.Binding == Core::BindingSyntax::ClassDecl) Kind.Bindings.Namespace = Core::BindingNamespace::Type;
		}
		// 文法が前置部の読みで種別を分ける一般のアット規則と，実引数の綴りで式文と型の指定に分けるマクロの呼出は，其々１つの構造種別とする（規約 3.4）
		const std::string_view BlankName = Kind.Roles.test(static_cast<size_t>(Core::Role::ComponentPrelude)) ?
		"at_rule" :
		Kind.Roles.test(static_cast<size_t>(Core::Role::MacroTypeSpec)) ?
		"expression_statement" :
		std::string_view(SymbolNames[Symbol]);
		uint32_t &BlankKey = BlankKeysByName[BlankName][Kind.IsNamed];
		if(!BlankKey) BlankKey = ++NextBlankKey;
		BlankKeys[Symbol] = BlankKey;
		// 生成するトークンの種別はテキスト毎に最初の見えるトークンの記号で引き，テキストのパーサーの記号はパーサーがノードに公開する記号をテキスト毎に１度だけ引く
		if(SymbolType == TSSymbolTypeAnonymous) {
			// Go の文法の `\0` は改行・`;` と同じ終端で，EOF では幅０の無名の葉に為る
			if(Lang == Lang::Go && SymbolNames[Symbol].empty()) EofTerminator = Symbol;
			Rules.TokenDefs.try_emplace(SymbolNames[Symbol], Core::FormPart{.Def = &Kind});
			if(const std::string_view Name = SymbolNames[Symbol]; !TokenSymbols.contains(Name)) {
				TokenSymbols.emplace(Name, ts_language_symbol_for_name(Grammar, Name.data(), static_cast<uint32_t>(Name.size()), false));
			}
		}
		// 省略可能な参照の記号を無名の記号に持たない文法では，其の記号を表す名前付の葉の種別を，綴りの定義とする
		if(Kind.IsNamed && Kind.Roles.test(static_cast<size_t>(Core::Role::OptionalAccessToken))) {
			Rules.TokenDefs.try_emplace("?.", Core::FormPart{.Def = &Kind});
		}
	}
	// エラー領域の種別の準備
	ErrorKind.IsNamed = true;
	InitGrammarRoles(Lang, static_cast<TSSymbol>(Count), ErrorKind);
	ErrorElementKind = ErrorKind;
	ErrorElementKind.Roles.set(static_cast<size_t>(Core::Role::MarkupContainer));
	ErrorElementKind.InitRoleList();
	ErrorTagKind = ErrorKind;
	ErrorTagKind.Roles.set(static_cast<size_t>(Core::Role::MarkupOpen));
	ErrorTagKind.Roles.set(static_cast<size_t>(Core::Role::StartTag));
	ErrorTagKind.InitRoleList();
	ErrorConditionalKind = ErrorKind;
	ErrorConditionalKind.Roles.set(static_cast<size_t>(Core::Role::PreprocConditional));
	ErrorConditionalKind.InitRoleList();
	ErrorBlankKey = ++NextBlankKey;
	// 本体の外の地の文は投影が加える逐語の子の為，文法の地の文の役割を持たせず本体の配置から外す（整形仕様 5.6）
	OuterTextKind.IsNamed = true;
	OuterTextKind.Roles.set(static_cast<size_t>(Core::Role::OuterText));
	TrailingDataKind.IsNamed = true;
	TrailingDataKind.Roles.set(static_cast<size_t>(Core::Role::OuterText));
	TrailingDataKind.Roles.set(static_cast<size_t>(Core::Role::TrailingDataSection));
	OuterTextKind.InitRoleList();
	TrailingDataKind.InitRoleList();
	// ドキュメントに使う記法と其の入力のドキュメント形式（同じ形式の行と囲みのドキュメントだけを揃え，Java の Markdown と従来形式は揃えない，整形仕様 8.5）
	Rules.Notation.DocumentForms = GetDocFormsOf(Lang);
	// 使用可能な記法（井桁の行コメントを持つ言語，古典スクリプトの HTML 風コメントを持つ言語，原文の先頭の `#!` を読む言語，ドキュメントの囲みを持つ言語，公式ツールチェーンが定める名前付のディレクティブ記法，整形仕様 4.2，5.3）
	// 開始記号の最初の一致を採る為，重なる記法の登録順を保つ
	const bool HasHashComment = Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::Python;
	const bool HasBlockComment = Lang != Lang::Ruby && Lang != Lang::Python && Lang != Lang::HTML;
	std::vector<Core::AvailableNotation> &Available = Rules.Notation.AvailableNotations;
	if(HasBlockComment && (Lang != Lang::CSS || Lang.IsScss)) Available.push_back({CommentNotation::SlashLine, false});
	if(HasHashComment) Available.push_back({CommentNotation::HashLine, false});
	if(Lang == Lang::JavaScript) {
		Available.push_back({CommentNotation::HtmlOpenLine, false});
		Available.push_back({CommentNotation::HtmlCloseLine, false});
	}
	if(
		Lang == Lang::CSharp || Lang == Lang::Rust || Lang == Lang::Kotlin || Lang == Lang::Swift || Lang.IsJsTs() ||
		Lang == Lang::Ruby || Lang == Lang::Python
	) Available.push_back({CommentNotation::HashBangLine, false});
	if(HasBlockComment) Available.push_back({CommentNotation::Block, false});
	if(Lang == Lang::HTML) Available.push_back({CommentNotation::HtmlBlock, false});
	if(Rules.Notation.GetDocFormOf(CommentNotation::DoubleStarBlock)) {
		Available.push_back({CommentNotation::DoubleStarBlock, false});
	}
	if(Lang.IsCFamily() || Lang == Lang::Rust || Lang.IsScss) Available.push_back({CommentNotation::StarBangBlock, false});
	if(Lang.IsCFamily() || Lang == Lang::Rust) Available.push_back({CommentNotation::SlashBangLine, false});
	if(
		Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Rust || Lang == Lang::Swift ||
		Lang == Lang::TypeScript
	) Available.push_back({CommentNotation::TripleSlashLine, false});
	if(Lang == Lang::Ruby) Available.push_back({CommentNotation::RubyEmbeddedDocument, false});
	Rules.Notation.CanDocBlockStartWithStar = Lang == Lang::Java || Lang == Lang::Kotlin || Lang == Lang::Swift;
	Rules.Notation.IsBlockCommentNested = Lang == Lang::Rust || Lang == Lang::Kotlin || Lang == Lang::Swift;
	Reading.HasCommentDocContent = Lang == Lang::HTML;
	// ERB のテンプレートのタグの中の Ruby のコメントは，処理系が変換したプログラムの先頭の宣言の後に在る為に宣言と為らない
	Reading.HasSingleLineEncodingHeader = Lang == Lang::Ruby && !Lang.IsErb;
	Reading.HasConditionalSecondLineEncoding = Lang == Lang::Python;
	Reading.CanReadUnicodeSpaces = Lang.IsJsTs() || Lang == Lang::CSharp;
	Reading.ShouldRejectControlSpaces = Lang == Lang::PHP;
	Reading.ShouldRejectExtraLeadingBom = Lang.IsCFamily() || Lang == Lang::Java || Lang == Lang::Python || Lang == Lang::JSON;
	Reading.CanReadByteOrderMarkAsSpace = Lang.IsJsTs();
	// 宣言の無い不正な UTF-8 のバイトを受理する位置と UTF-16，UTF-32 の BOM の読み（整形仕様 5.1）
	if(Lang.IsCFamily() || Lang == Lang::PHP || Lang == Lang::CSS) Reading.OpaqueBytes = OpaqueByteScope::All;
	else if(
		Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Kotlin || Lang.IsJsTs() || Lang == Lang::JSON || Lang == Lang::HTML
	) Reading.OpaqueBytes = OpaqueByteScope::Content;
	else if(Lang == Lang::Ruby) Reading.OpaqueBytes = OpaqueByteScope::Comment;
	if(Lang == Lang::CSharp) Reading.WideBom = WideBomReading::Decode;
	// PHP と ERB のテンプレートの処理系は BOM をエンコーディングの指定と見做さない
	if(Lang == Lang::PHP || Lang == Lang::Ruby && Lang.IsErb) Reading.WideBom = WideBomReading::Opaque;
	if(Lang == Lang::HTML) {
		Reading.RawTextEscapeElement = "script";
		Reading.RawTextEscapeOpen = "<!--";
		Reading.RawTextEndOpen = "</";
		Reading.RawTextNameTerminators = "	\n\f\r />";
		Reading.RawTextPlainElement = "style";
	}
	if(Lang == Lang::HTML || Lang == Lang::CSS && !Lang.IsScss) {
		// Encoding Standard のラベルと，其の内で ASCII の値を常に保つエンコーディングのデコード（整形仕様 5.1.2）
		Reading.EncodingPrescanBytes = 1024;
		Reading.BomEncodingName = "utf-8";
		Reading.DeclaredEncodings = EncodingRegistry::Whatwg;
		Reading.EncodingLabels = {
			{"big5", {"big5", "big5-hkscs", "cn-big5", "csbig5", "x-x-big5"}},
			{"euc-jp", {"cseucpkdfmtjapanese", "euc-jp", "x-euc-jp"}},
			{
				"euc-kr",
				{
					"cseuckr",
					"csksc56011987",
					"euc-kr",
					"iso-ir-149",
					"korean",
					"ks_c_5601-1987",
					"ks_c_5601-1989",
					"ksc5601",
					"ksc_5601",
					"windows-949"
				}
			},
			{"gb18030", {"gb18030"}},
			{"gbk", {"chinese", "csgb2312", "csiso58gb231280", "gb2312", "gb_2312", "gb_2312-80", "gbk", "iso-ir-58", "x-gbk"}},
			{"ibm866", {"866", "cp866", "csibm866", "ibm866"}},
			{"iso-2022-jp", {"csiso2022jp", "iso-2022-jp"}},
			{"iso-8859-10", {"csisolatin6", "iso-8859-10", "iso-ir-157", "iso8859-10", "iso885910", "l6", "latin6"}},
			{"iso-8859-13", {"iso-8859-13", "iso8859-13", "iso885913"}},
			{"iso-8859-14", {"iso-8859-14", "iso8859-14", "iso885914"}},
			{"iso-8859-15", {"csisolatin9", "iso-8859-15", "iso8859-15", "iso885915", "iso_8859-15", "l9"}},
			{"iso-8859-16", {"iso-8859-16"}},
			{
				"iso-8859-2",
				{"csisolatin2", "iso-8859-2", "iso-ir-101", "iso8859-2", "iso88592", "iso_8859-2", "iso_8859-2:1987", "l2", "latin2"}
			},
			{
				"iso-8859-3",
				{"csisolatin3", "iso-8859-3", "iso-ir-109", "iso8859-3", "iso88593", "iso_8859-3", "iso_8859-3:1988", "l3", "latin3"}
			},
			{
				"iso-8859-4",
				{"csisolatin4", "iso-8859-4", "iso-ir-110", "iso8859-4", "iso88594", "iso_8859-4", "iso_8859-4:1988", "l4", "latin4"}
			},
			{
				"iso-8859-5",
				{"csisolatincyrillic", "cyrillic", "iso-8859-5", "iso-ir-144", "iso8859-5", "iso88595", "iso_8859-5", "iso_8859-5:1988"}
			},
			{
				"iso-8859-6",
				{
					"arabic",
					"asmo-708",
					"csiso88596e",
					"csiso88596i",
					"csisolatinarabic",
					"ecma-114",
					"iso-8859-6",
					"iso-8859-6-e",
					"iso-8859-6-i",
					"iso-ir-127",
					"iso8859-6",
					"iso88596",
					"iso_8859-6",
					"iso_8859-6:1987"
				}
			},
			{
				"iso-8859-7",
				{
					"csisolatingreek",
					"ecma-118",
					"elot_928",
					"greek",
					"greek8",
					"iso-8859-7",
					"iso-ir-126",
					"iso8859-7",
					"iso88597",
					"iso_8859-7",
					"iso_8859-7:1987",
					"sun_eu_greek"
				}
			},
			{
				"iso-8859-8",
				{
					"csiso88598e",
					"csisolatinhebrew",
					"hebrew",
					"iso-8859-8",
					"iso-8859-8-e",
					"iso-ir-138",
					"iso8859-8",
					"iso88598",
					"iso_8859-8",
					"iso_8859-8:1988",
					"visual"
				}
			},
			{"iso-8859-8-i", {"csiso88598i", "iso-8859-8-i", "logical"}},
			{"koi8-r", {"cskoi8r", "koi", "koi8", "koi8-r", "koi8_r"}},
			{"koi8-u", {"koi8-ru", "koi8-u"}},
			{"macintosh", {"csmacintosh", "mac", "macintosh", "x-mac-roman"}},
			{"replacement", {"csiso2022kr", "hz-gb-2312", "iso-2022-cn", "iso-2022-cn-ext", "iso-2022-kr", "replacement"}},
			{"shift_jis", {"csshiftjis", "ms932", "ms_kanji", "shift-jis", "shift_jis", "sjis", "windows-31j", "x-sjis"}},
			{"utf-16be", {"unicodefffe", "utf-16be"}},
			{"utf-16le", {"csunicode", "iso-10646-ucs-2", "ucs-2", "unicode", "unicodefeff", "utf-16", "utf-16le"}},
			{"utf-8", {"unicode-1-1-utf-8", "unicode11utf8", "unicode20utf8", "utf-8", "utf8", "x-unicode20utf8"}},
			{"windows-1250", {"cp1250", "windows-1250", "x-cp1250"}},
			{"windows-1251", {"cp1251", "windows-1251", "x-cp1251"}},
			{
				"windows-1252",
				{
					"ansi_x3.4-1968",
					"ascii",
					"cp1252",
					"cp819",
					"csisolatin1",
					"ibm819",
					"iso-8859-1",
					"iso-ir-100",
					"iso8859-1",
					"iso88591",
					"iso_8859-1",
					"iso_8859-1:1987",
					"l1",
					"latin1",
					"us-ascii",
					"windows-1252",
					"x-cp1252"
				}
			},
			{"windows-1253", {"cp1253", "windows-1253", "x-cp1253"}},
			{
				"windows-1254",
				{
					"cp1254",
					"csisolatin5",
					"iso-8859-9",
					"iso-ir-148",
					"iso8859-9",
					"iso88599",
					"iso_8859-9",
					"iso_8859-9:1989",
					"l5",
					"latin5",
					"windows-1254",
					"x-cp1254"
				}
			},
			{"windows-1255", {"cp1255", "windows-1255", "x-cp1255"}},
			{"windows-1256", {"cp1256", "windows-1256", "x-cp1256"}},
			{"windows-1257", {"cp1257", "windows-1257", "x-cp1257"}},
			{"windows-1258", {"cp1258", "windows-1258", "x-cp1258"}},
			{"windows-874", {"dos-874", "iso-8859-11", "iso8859-11", "iso885911", "tis-620", "windows-874"}},
			{"x-mac-cyrillic", {"x-mac-cyrillic", "x-mac-ukrainian"}},
			{"x-user-defined", {"x-user-defined"}}
		};
		// ASCII の宣言に書かれた UTF-16 は，宣言のバイト列を読めたエンコーディングへ対応する
		Reading.EncodingPrescanReplacements = {{"utf-16be", "utf-8"}, {"utf-16le", "utf-8"}};
		if(Lang == Lang::HTML) {
			Reading.HasMarkupEncodingPrescan = true;
			Reading.EncodingElementName = "meta";
			Reading.EncodingCharsetAttribute = "charset";
			Reading.EncodingContentAttribute = "content";
			Reading.EncodingPragmaAttribute = "http-equiv";
			Reading.EncodingPragmaVal = "content-type";
			Reading.MetaEncodingReplacements = {{"x-user-defined", "windows-1252"}};
		} else {
			Reading.EncodingBytePrefix = "@charset \"";
			Reading.EncodingByteSuffix = "\";";
		}
	}
	// 行コメントの登録形の判定条件（エンコーディング宣言の記法・本文・本文の中の位置の判定に要る物）
	Core::RegisteredLineForms &Forms = Rules.Notation.OutputForms.Conditions;
	if(Lang == Lang::Ruby || Lang == Lang::Python) {
		Forms.EncodingDeclWord = "coding";
		Forms.EncodingDeclSeparators = ":=";
	}
	switch(Lang.Id) {
	case Lang::Python:
		// 登録語の大小文字を区別して直後の区切と名前を読み，２行目は行頭の空白と書式送の後の記号だけを読む (PEP 263)
		Forms.EncodingNameChars = "-_.";
		Reading.EncodingLineIndent = " 	\f";
		Reading.EncodingNameJoiners = "_";
		Reading.BomEncodingName = "utf-8";
		Reading.DeclaredEncodings = EncodingRegistry::Python;
		Reading.EncodingNamePrefixes =
		{{"iso-8859-1-", "iso-8859-1"}, {"iso-latin-1-", "iso-8859-1"}, {"latin-1-", "iso-8859-1"}, {"utf-8-", "utf-8"}};
		break;
	case Lang::Ruby:
		// シバンの処理系名と起動オプションの値・引数の消費を定義する
		Reading.ShebangInterpreterName = Lang.IsErb ? "" : "ruby";
		Reading.ShebangEncodingOption = 'K';
		Reading.ShebangEncodingNames = {
			{'A', "ascii-8bit"},
			{'E', "euc-jp"},
			{'N', "ascii-8bit"},
			{'S', "windows-31j"},
			{'U', "utf-8"},
			{'a', "ascii-8bit"},
			{'e', "euc-jp"},
			{'n', "ascii-8bit"},
			{'s', "windows-31j"},
			{'u', "utf-8"}
		};
		Reading.ShebangFlagOptions = "SUacdlnpsvwy";
		Reading.ShebangOptions = {
			{"0", ShebangArgument::Optional, {}, "01234567", 3},
			{"C", ShebangArgument::Required},
			{"E", ShebangArgument::Required},
			{"F", ShebangArgument::Optional},
			{"I", ShebangArgument::Required},
			{"W", ShebangArgument::Optional, ":", "01234567", 1},
			{"X", ShebangArgument::Required},
			{"backtrace-limit", ShebangArgument::Required, "="},
			{"copyright", ShebangArgument::None},
			{"crash-report", ShebangArgument::Required, "-="},
			{"debug", ShebangArgument::Optional, "-="},
			{"disable", ShebangArgument::Required, "-="},
			{"dump", ShebangArgument::Required, "="},
			{"e", ShebangArgument::Required},
			{"enable", ShebangArgument::Required, "-="},
			{"encoding", ShebangArgument::Required, "="},
			{"external-encoding", ShebangArgument::Required, "="},
			{"i", ShebangArgument::Optional},
			{"internal-encoding", ShebangArgument::Required, "="},
			{"jit", ShebangArgument::None},
			{"parser", ShebangArgument::Required, "="},
			{"r", ShebangArgument::Required},
			{"rjit", ShebangArgument::Optional, "-="},
			{"verbose", ShebangArgument::None},
			{"version", ShebangArgument::None},
			{"x", ShebangArgument::Optional},
			{"yjit", ShebangArgument::Optional, "-="},
			{"yydebug", ShebangArgument::None}
		};
		// 注記全体の組か囲みの中の組を先に読み，組として読めない注記だけから大小文字を問わず空白を挟み得る登録語を探す
		Forms.IsEncodingWordCaseless = true;
		Forms.CanAllowEncodingSeparatorSpace = true;
		Forms.EncodingMagicCommentNames = {"coding", "encoding"};
		Forms.EncodingNameChars = "-_";
		Reading.EncodingLineIndent = "\t\v\f\r ";
		Reading.DeclaredEncodings = EncodingRegistry::Ruby;
		Forms.MagicCommentMarker = "-*-";
		Forms.MagicCommentSeparators = ":";
		Forms.MagicCommentDelimiters = ";";
		Forms.MagicCommentQuotes = "\"'";
		Forms.MagicCommentNameJoiners = "-_";
		break;
	}
	Reading.HasHaltedData = Lang == Lang::PHP;
	Reading.HaltCallName = Lang == Lang::PHP ? "__halt_compiler" : "";
	Reading.TrailingDataMarker = Lang == Lang::Ruby ? "__END__" : "";
	Rules.StandaloneDataMarker = Reading.TrailingDataMarker;
	Reading.ShouldReadLoneCrAsNewline = Lang != Lang::Go && Lang != Lang::Rust && Lang != Lang::Ruby;
	if(Lang == Lang::CSharp) Reading.UnicodeLineSeparators = {"\xC2\x85", "\xE2\x80\xA8", "\xE2\x80\xA9"};
	if(Lang.IsJsTs()) Reading.UnicodeLineSeparators = {"\xE2\x80\xA8", "\xE2\x80\xA9"};
	Reading.HasOuterText = Lang == Lang::PHP;
	Reading.HasTemplateTags = Lang == Lang::Ruby && Lang.IsErb;
	Reading.HasEmbeddedScripts = Lang == Lang::HTML;
	// tree-sitter-html 0.23.2 の要素名のシリアライズの上限
	Reading.HasLimitedElementNameSerialization = Lang == Lang::HTML;
	Reading.CanMisreadCssLineComments = Lang == Lang::CSS && !Lang.IsScss;
	if(Lang == Lang::CSS) Reading.CondCallName = "if";
	if(Lang == Lang::CSS && Lang.IsScss) {
		Reading.ValueInterpolationOpen = "#{";
		Reading.ValueInterpolationClose = "}";
	}
	Reading.HasJsxText = Lang == Lang::JavaScript || Lang.IsJsx;
	Reading.ShouldRequireFunctionDeclarator = Lang.IsCFamily();
	Reading.SrcGoal = Lang.Goal;
	Reading.IsInMarkup = Lang.IsInMarkup;
	Reading.ShouldNormalizeLineCommentBreaks = Lang == Lang::CSS && Lang.IsScss;
	Reading.ShouldMaskEscapedBackslashes = Lang == Lang::CSS;
	Reading.CanSelectorCommentActAsSpace = Lang == Lang::CSS && Lang.IsScss;
	Reading.CanMisreadTemplateArgs = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::TypeScript;
	Reading.CanMisreadGenericCalls = Lang == Lang::TypeScript;
	Reading.CanMisreadTemplateDecls = Lang == Lang::Cpp;
	Reading.CanMisreadCommandArgBoundary = Lang == Lang::Ruby;
	Reading.HasKeywordClosedBlocks = Lang == Lang::Ruby;
	Reading.CanMisreadCasts = Lang == Lang::CSharp;
	Reading.HasIndentBlocks = Lang == Lang::Python;
	if(Reading.HasIndentBlocks) {
		Reading.SourceIndentTabWidth = 8;
		Reading.IndentResetChars = "\f";
	}
	Reading.HasLineSensitiveBoundary = Lang.IsJsTs() || Lang == Lang::Go || Lang == Lang::Swift;
	Reading.CanCommentLineSeparatorsEndStmts = Lang.IsJsTs();
	const std::span<const std::string_view> Prefixes = GetStrPrefixes(Lang);
	Reading.StrPrefixes.assign(Prefixes.begin(), Prefixes.end());
	Reading.ShouldKeepInterpolationHead = Lang == Lang::PHP;
	Reading.ShouldKeepInterpolationQuotes = Lang == Lang::Python;
	if(Lang == Lang::Python) Reading.LineBoundInterpolationQuotes = "\"'";
	switch(Lang.Id) {
	case Lang::Swift:
		Reading.HashQuotePrefixes = {""};
		Reading.LineBoundInterpolationQuotes = "\"";
		Reading.DoesCloseIndentBindInterpolation = true;
		break;
	case Lang::Rust:
		Reading.HashQuotePrefixes = {"br", "cr", "r"};
		break;
	case Lang::CSharp:
		Reading.VerbatimStrPrefixes = {"$@", "@", "@$"};
		Reading.LineBoundInterpolationQuotes = "\"";
		break;
	}
	if(Lang == Lang::Go) Reading.CommentLineBreaks = {"\n"};
	if(Lang.IsJsTs()) {
		Reading.CommentLineBreaks = {"\n", "\r"};
		Reading.CommentLineBreaks.insert(
			Reading.CommentLineBreaks.end(),
			Reading.UnicodeLineSeparators.begin(),
			Reading.UnicodeLineSeparators.end()
		);
	}
	if(Lang == Lang::Swift) Reading.CommentLineBreaks = {"\n", "\r"};
	Reading.HasRestrictedLineWords = Lang.IsJsTs();
	Reading.CanDeclSpanLines = Lang.IsJsTs() || Lang == Lang::Swift;
	Reading.CanCommentBreaksSplitMembers = Lang == Lang::JavaScript;
	Reading.CanReadNameAsOperator = Lang == Lang::TypeScript;
	Reading.RestrictedLineArrow = Lang.IsJsTs() ? "=>" : "";
	Reading.LeadingBinaryOperatorChars = Lang == Lang::Swift ? "/=-+!*%<>&|^~?" : "";
	Reading.ExprContinuationChars = Lang.IsJsTs() || Lang == Lang::Go || Lang == Lang::Swift ? "([{,;:=?+-*%&|^~<>." : "";
	Reading.HasLeadingBinaryOperators = Lang == Lang::Swift;
	Reading.HasShortVarDecls = Lang == Lang::Go;
	Reading.HasCompositeHeaderExpr = Lang == Lang::Go;
	Reading.HasStructHeaderExpr = Lang == Lang::Rust;
	Reading.HasLambdaHeaderExpr = Lang == Lang::Swift;
	Reading.HasPreprocMacros = Lang.IsCFamily();
	Reading.CanSpliceTrigraphs = Lang == Lang::C;
	if(Reading.HasPreprocMacros) {
		Reading.NullDirectivePlaceholder = "#pragma";
		Reading.VariadicOptional = "__VA_OPT__";
	}
	Reading.PredefinedMacroNames = {"__DATE__", "__FILE__", "__LINE__", "__STDC_HOSTED__", "__TIME__"};
	if(Lang == Lang::Cpp) Reading.PredefinedMacroNames.insert({"__STDCPP_DEFAULT_NEW_ALIGNMENT__", "__cplusplus"});
	else Reading.PredefinedMacroNames.insert({"__STDC_VERSION__", "__STDC__"});
	Reading.ConditionalMacroNames = {
		"__STDCPP_BFLOAT16_T__",
		"__STDCPP_FLOAT128_T__",
		"__STDCPP_FLOAT16_T__",
		"__STDCPP_FLOAT32_T__",
		"__STDCPP_FLOAT64_T__",
		"__STDCPP_STRICT_POINTER_SAFETY__",
		"__STDCPP_THREADS__",
		"__STDC_ANALYZABLE__",
		"__STDC_IEC_559_COMPLEX__",
		"__STDC_IEC_559__",
		"__STDC_IEC_60559_BFP__",
		"__STDC_IEC_60559_COMPLEX__",
		"__STDC_IEC_60559_DFP__",
		"__STDC_IEC_60559_TYPES__",
		"__STDC_ISO_10646__",
		"__STDC_LIB_EXT1__",
		"__STDC_MB_MIGHT_NEQ_WC__",
		"__STDC_NO_ATOMICS__",
		"__STDC_NO_COMPLEX__",
		"__STDC_NO_THREADS__",
		"__STDC_NO_VLA__",
		"__STDC_UTF_16__",
		"__STDC_UTF_32__",
		"__STDC_VERSION__",
		"__STDC__"
	};
	if(Lang == Lang::Cpp) {
		Reading.ConditionalMacroNames.insert(
			{
				"__cpp_aggregate_bases",
				"__cpp_aggregate_nsdmi",
				"__cpp_aggregate_paren_init",
				"__cpp_alias_templates",
				"__cpp_aligned_new",
				"__cpp_attributes",
				"__cpp_auto_cast",
				"__cpp_binary_literals",
				"__cpp_capture_star_this",
				"__cpp_char8_t",
				"__cpp_concepts",
				"__cpp_conditional_explicit",
				"__cpp_consteval",
				"__cpp_constexpr",
				"__cpp_constexpr_dynamic_alloc",
				"__cpp_constexpr_in_decltype",
				"__cpp_constinit",
				"__cpp_decltype",
				"__cpp_decltype_auto",
				"__cpp_deduction_guides",
				"__cpp_delegating_constructors",
				"__cpp_designated_initializers",
				"__cpp_enumerator_attributes",
				"__cpp_exceptions",
				"__cpp_explicit_this_parameter",
				"__cpp_fold_expressions",
				"__cpp_generic_lambdas",
				"__cpp_guaranteed_copy_elision",
				"__cpp_hex_float",
				"__cpp_if_consteval",
				"__cpp_if_constexpr",
				"__cpp_impl_coroutine",
				"__cpp_impl_destroying_delete",
				"__cpp_impl_three_way_comparison",
				"__cpp_implicit_move",
				"__cpp_inheriting_constructors",
				"__cpp_init_captures",
				"__cpp_initializer_lists",
				"__cpp_inline_variables",
				"__cpp_lambdas",
				"__cpp_modules",
				"__cpp_multidimensional_subscript",
				"__cpp_named_character_escapes",
				"__cpp_namespace_attributes",
				"__cpp_noexcept_function_type",
				"__cpp_nontype_template_args",
				"__cpp_nontype_template_parameter_auto",
				"__cpp_nsdmi",
				"__cpp_range_based_for",
				"__cpp_raw_strings",
				"__cpp_ref_qualifiers",
				"__cpp_return_type_deduction",
				"__cpp_rtti",
				"__cpp_rvalue_references",
				"__cpp_size_t_suffix",
				"__cpp_sized_deallocation",
				"__cpp_static_assert",
				"__cpp_static_call_operator",
				"__cpp_structured_bindings",
				"__cpp_template_template_args",
				"__cpp_threadsafe_static_init",
				"__cpp_unicode_characters",
				"__cpp_unicode_literals",
				"__cpp_user_defined_literals",
				"__cpp_using_enum",
				"__cpp_variable_templates",
				"__cpp_variadic_templates",
				"__cpp_variadic_using"
			}
		);
	}
	Reading.BoolNames =
	Reading.HasPreprocMacros ? BoolNameSource::Macro : Lang == Lang::Go ? BoolNameSource::Shadow : BoolNameSource::Literal;
	if(Lang == Lang::C) {
		// 最上位の宣言から確かめる判定の優先順
		Reading.ParenthesizedDeclOwners = {Core::Role::TranslationUnit, Core::Role::CompoundBody, Core::Role::PreprocBranch};
	}
	Reading.HasArrowChainMisreads = Lang.IsJsTs();
	// 関数の外の `await` を古典スクリプトでは名前，モジュールでは `void` と同じ単項の演算子と読む（整形仕様 3.1）
	Reading.ScriptAwaitStandIn = Lang.IsJsTs() ? "Await" : "";
	Reading.ModuleAwaitStandIn = Lang.IsJsTs() ? "void " : "";
	// モジュールは常に厳格モードで読まれる（ECMAScript の言語仕様の 12.7.2，13.5.1.1）
	if(Lang.IsJsTs()) {
		Reading.ModuleReservedNames =
		{"implements", "interface", "let", "package", "private", "protected", "public", "static", "yield"};
		Reading.ModuleNamelessOperator = "delete";
		Reading.PlainValName = "undefined";
	}
	Reading.IsCommonJs = Lang.IsCommonJs;
	Rules.Notation.LineCommentTerminator = Lang == Lang::PHP ? "?>" : "";
	// 行コメントを行の途中で終える改行のテキスト（改行と読む Unicode の区切と Sass の改ページと，保護範囲に残る単独の CR），行末で次の行を繋ぐテキスト（バックスラッシュと其の三連字），トークン化前の Unicode のエスケープ
	Rules.Notation.LineCommentBreaks = [&] -> decltype(Rules.Notation.LineCommentBreaks) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::CSS:
			return std::vector<std::string_view>{"\f"};
		default:
			return Reading.UnicodeLineSeparators;
		}
	}();
	if(Reading.ShouldReadLoneCrAsNewline) Rules.Notation.LineCommentBreaks.push_back("\r");
	if(Lang.IsCFamily()) Rules.Notation.LineSplices = {"?\?/", "\\"};
	// 継続記法と改行の間に水平空白を挟む形は，最新の C++ が行継続と読む（翻訳段階２，整形仕様 3.2）
	// 三連字の継続を読む C の読取規則では行継続でない
	Rules.Notation.CanSpliceAfterSpaces = Lang.IsCFamily() && !Reading.CanSpliceTrigraphs;
	Rules.Notation.ShouldDecodeUnicodeEscapes = Lang == Lang::Java;
	Rules.Notation.HasBracketedDocType = Lang == Lang::Ruby;
	Rules.Notation.HasBareDocType = Lang == Lang::PHP;
	if(Lang == Lang::PHP) {
		Rules.Notation.DocParamSigil = "$";
		Rules.Notation.DocParamMarks = {"&", "..."};
	}
	// コメントの中のコード例の書式（godoc は要素を持たない，C# の XML ドキュメントは `<c>` と `<code>` と整形済の本文の `<pre>` の要素（整形仕様 8.3.4），タグを `\\` でも始めるのは Doxygen だけ）
	// Doxygen の対のコマンド（整形仕様 8.4.8 の 16 種，内容を逐語で読むコード例・外部の値・数式は整形仕様 8.3.4 の保持範囲，内容を本文として読むのは `link` だけ）
	using Paired = Core::PairedCommandRole;
	Rules.Notation.CodeExamples = {
		Lang == Lang::Java ? std::vector<std::string_view>{"{@code", "{@literal"} : std::vector<std::string_view>{},
		Lang.IsCFamily() ? "@\\" : "@",
		Lang.IsCFamily() ?
		std::vector<Core::PairedCommand>{
			{"code", "endcode", Paired::Code},
			{"docbookonly", "enddocbookonly", Paired::Code},
			{"dot", "enddot", Paired::Code},
			{"f$", "f$", Paired::Math},
			{"f(", "f)", Paired::Math},
			{"f[", "f]", Paired::Math},
			{"f{", "f}", Paired::Math},
			{"htmlonly", "endhtmlonly", Paired::Code},
			{"latexonly", "endlatexonly", Paired::Code},
			{"link", "endlink", Paired::Text},
			{"manonly", "endmanonly", Paired::Code},
			{"msc", "endmsc", Paired::Code},
			{"rtfonly", "endrtfonly", Paired::Code},
			{"startuml", "enduml", Paired::Code},
			{"verbatim", "endverbatim", Paired::Code},
			{"xmlonly", "endxmlonly", Paired::Code}
		} :
		std::vector<Core::PairedCommand>{},
		Lang.IsCFamily() ? "{@" : "",
		'@',
		[&] -> std::vector<std::string_view> {
			// 対象の値に対応する設定の選択
			switch(Lang.Id) {
			case Lang::Go:
				return std::vector<std::string_view>{};
			case Lang::CSharp:
				return std::vector<std::string_view>{"c", "code", "pre"};
			default:
				return std::vector<std::string_view>{"code", "pre"};
			}
		}(),
		Lang == Lang::Go ?
		std::vector<std::pair<std::string_view, std::string_view>>{} :
		std::vector<std::pair<std::string_view, std::string_view>>{{"<!--", "-->"}, {"<![CDATA[", "]]>"}}
	};
	// JSDoc と YARD の `@example` の後の行は，次のブロックタグ迄コード例とする
	if(Lang.IsJsTs() || Lang == Lang::Ruby) Rules.Notation.CodeExamples.CodeBlockTags = {"example"};
	if(Lang.IsCFamily()) {
		Rules.Notation.DocInlineTagNames = DoxygenInlineCommands;
		Rules.Notation.DocCommandNames = DoxygenCommands;
		Rules.Notation.DocAttributeCommands = DoxygenAttributeCommands;
	}
	Rules.Notation.HasOptionalFailureType = Lang.IsJsTs();
	Rules.Notation.MemberDocHead = Lang.IsCFamily() ? "<" : "";
	// 通常の独立・行末コメント，ドキュメントの用途毎の採用記法（整形仕様 8.5，HTML のコメントはドキュメントの内容）
	if(Lang != Lang::HTML) {
		using Use = Core::CommentUse;
		const CommentNotation Plain = Lang == Lang::Ruby || Lang == Lang::Python ?
		CommentNotation::HashLine :
		Lang == Lang::CSS && !Lang.IsScss ? CommentNotation::Block : CommentNotation::SlashLine;
		Rules.Notation.OutputForms.Forms.push_back({Use::Plain, Plain});
		// ドキュメントは通常コメントの記法をドキュメントに使う言語で其の記法，其の他は囲みのドキュメントの記法
		if(!Rules.Notation.DocumentForms.empty()) {
			Rules.Notation.OutputForms.Forms.push_back(
				{Use::Doc, Rules.Notation.GetDocFormOf(Plain) ? Plain : CommentNotation::DoubleStarBlock}
			);
		}
	}
	// 本文を値として持つ明示的なドキュメント属性
	if(Lang == Lang::Rust) {
		Rules.Notation.OutputForms.Forms.push_back({Core::CommentUse::Doc, CommentNotation::StarBangBlock, true});
	}
	Rules.Notation.DocAttributeOpen = Lang == Lang::Rust ? "#[" : "";
	// 脱出と返戻の読取規則
	Rules.HasLabelJump = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Go || Lang == Lang::PHP;
	Rules.IsLabelJumpScoped = Lang == Lang::CSharp;
	Rules.HasNumericExitDepth = Lang == Lang::PHP;
	Rules.DoesContinueCountSwitch = Lang == Lang::PHP;
	Rules.IsExitLabelBodyChild = Lang == Lang::Rust;
	Rules.IsExitLabelPrevSibling = Lang == Lang::Kotlin || Lang == Lang::Swift;
	Rules.CanCaseNestInStmt = Lang.IsCFamily();
	Rules.DoesCaseOpenWithStmtEnd = Lang == Lang::PHP;
	Rules.CanCaseFallThrough = Lang.IsCFamily() || Lang.IsJsTs() || Lang == Lang::PHP;
	Rules.CanColonCaseFallThrough = Lang == Lang::Java;
	Rules.CanEmptyCaseFallThrough = Lang == Lang::CSharp;
	Rules.OmittedResult = [&] -> decltype(Rules.OmittedResult) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Cpp:
		case Lang::Go:
		case Lang::Rust:
		case Lang::Kotlin:
		case Lang::Swift:
			return Core::OmittedResultNotation::Unit;
		default:
			return Core::OmittedResultNotation::Inferred;
		}
	}();
	Rules.DoesDeferredCallReturnVal = Lang.IsJsTs() || Lang == Lang::Python || Lang == Lang::PHP || Lang == Lang::Rust;
	Rules.IsTailExprVal = Lang == Lang::Rust;
	Rules.HasStaticCatchReachability = Lang == Lang::CSharp || Lang == Lang::Java;
	Rules.DoesReachabilityUseConstantCond = Lang == Lang::CSharp || Lang == Lang::Java;
	// C / C++ は定数式として，PHP，Ruby，Python はコンパイル時の定数の畳込で，JavaScript はバイトコードの生成で何方の値も用いる
	// TypeScript の制御フローの解析と，Java，C# の到達可能性の解析は真偽値リテラルの値だけを用いる
	Rules.DoesFlowAnalysisUseIntLiteral =
	Lang.IsCFamily() || Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::Python || Lang == Lang::JavaScript;
	Rules.DoesFlowAnalysisUseBoolLiteral =
	Rules.DoesFlowAnalysisUseIntLiteral || Lang == Lang::TypeScript || Lang == Lang::Java || Lang == Lang::CSharp;
	// TypeScript は文の条件・三項の条件・論理積と論理和の被演算子に直に置いたリテラルだけを読み，括弧の中・否定の被演算子・三項の枝の値を用いない
	Rules.DoesFlowAnalysisReadDirectOperandOnly = Lang == Lang::TypeScript;
	Rules.DoesLogicalReturnOperand = Lang.IsJsTs() || Lang == Lang::Python || Lang == Lang::Ruby;
	Rules.DoesConditionalUnifyOperandTypes = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java;
	// C の条件演算子は真偽値リテラルを整数の定数と同じく昇格し，偽の定数を空ポインターの定数とする
	Rules.DoesConditionalTreatBoolAsInt = Lang == Lang::C;
	// TypeScript は判定に置いた `BigInt` のリテラルを真偽の定まった式と診断する (TS2872)
	Rules.DoesDiagnoseSuffixedIntTruth = Lang == Lang::TypeScript;
	Rules.CanOverloadOperators = Lang == Lang::Cpp || Lang == Lang::CSharp;
	// 数値とリテラルの読取規則
	Rules.ShouldPadDecPoint = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Kotlin;
	Rules.BasePrefixLetters = Lang == Lang::Rust || Lang == Lang::Swift ? "xbo" : "";
	Rules.DigitSeparator = Lang.IsCFamily() ? '\'' : Lang == Lang::JSON || Lang == Lang::HTML || Lang == Lang::CSS ? '\0' : '_';
	// 小数部の数字を省いた浮動小数点数 (`1.`) を数値のトークンとして読む言語
	Rules.DoesIntFuseWithDot =
	Lang.IsCFamily() || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::PHP || Lang.IsJsTs() || Lang == Lang::Python;
	// 点の後が名前・点・下線でなければ，小数部を省いた浮動小数点数 (`1.`) を数値のトークンとして読む言語
	Rules.DoesIntDotFuseUnlessNameFollows = Lang == Lang::Rust;
	// 連続する演算子の字を１つの演算子として読み，両側の空白で中置・前置・後置を決める言語
	Rules.DoesInfixFuseWithPrefix = Lang == Lang::Swift;
	// 補間を単独の `{` で開き，文字列の本文の `{{` を波括弧の重ねとして読む言語（Python の f 文字列，C# の補間文字列）
	Rules.DoesInterpolationBraceDouble = Lang == Lang::Python || Lang == Lang::CSharp;
	// 整数部を省いた浮動小数点数 (`.5`) を数値のトークンとして読む言語
	Rules.HasLeadingDotNumber = Rules.DoesIntFuseWithDot || Lang == Lang::CSharp || Lang == Lang::Kotlin || Lang == Lang::CSS;
	switch(Lang.Id) {
	case Lang::C:
	case Lang::Cpp:
		Rules.IntegerLiteralSuffixes.assign(std::begin(LintRules::MacroIntegerSuffixes), std::end(LintRules::MacroIntegerSuffixes));
		Rules.FloatingLiteralSuffixes = LintRules::MacroFloatSuffixes;
		if(Lang == Lang::C) {
			Rules.IntegerLiteralSuffixes.insert(
				Rules.IntegerLiteralSuffixes.end(),
				{"UWB", "Uwb", "WB", "WBU", "WBu", "uWB", "uwb", "wb", "wbU", "wbu"}
			);
			std::ranges::sort(Rules.IntegerLiteralSuffixes);
		}
		break;
	case Lang::CSharp:
		// 各接尾辞で最初に値を表せる型（`int`, `uint`, `long`, `ulong` の順）を選び，単項の負の演算子の直後では `int`，`long` の最小値の絶対値も表せる
		Rules.IntegerLiteralTypes = {
			{"", std::numeric_limits<int32_t>::max(), uint64_t{std::numeric_limits<int32_t>::max()} + 1, 1},
			{"", std::numeric_limits<uint32_t>::max(), std::numeric_limits<uint32_t>::max(), 2},
			{"", std::numeric_limits<int64_t>::max(), uint64_t{std::numeric_limits<int64_t>::max()} + 1, 3},
			{"", std::numeric_limits<uint64_t>::max(), std::numeric_limits<uint64_t>::max(), 4},
			{"L", std::numeric_limits<int64_t>::max(), uint64_t{std::numeric_limits<int64_t>::max()} + 1, 3},
			{"L", std::numeric_limits<uint64_t>::max(), std::numeric_limits<uint64_t>::max(), 4},
			{"U", std::numeric_limits<uint32_t>::max(), std::numeric_limits<uint32_t>::max(), 2},
			{"U", std::numeric_limits<uint64_t>::max(), std::numeric_limits<uint64_t>::max(), 4},
			{"UL", std::numeric_limits<uint64_t>::max(), std::numeric_limits<uint64_t>::max(), 4}
		};
		// 負の演算子の直後の `int`，`long` の最小値の特例は１０進の綴りだけ
		Rules.NegatedIntegerBase = 10;
		Rules.IntegerLiteralSuffixes = {"L", "LU", "Lu", "U", "UL", "Ul", "l", "lU", "lu", "u", "uL", "ul"};
		Rules.FloatingLiteralSuffixes = "DFMdfm";
		break;
	case Lang::Java:
		Rules.IntegerLiteralSuffixes = {"L", "l"};
		Rules.FloatingLiteralSuffixes = "DFdf";
		break;
	case Lang::Kotlin:
		Rules.IntegerLiteralSuffixes = {"L", "U", "UL", "u", "uL"};
		Rules.FloatingLiteralSuffixes = "Ff";
		break;
	case Lang::JavaScript:
	case Lang::TypeScript:
		Rules.IntegerLiteralSuffixes = {"n"};
		Rules.NumericTypeSuffixes = Rules.IntegerLiteralSuffixes;
		break;
	}
	// `-0` は `Double` の `-(0)` と符号が異なり (Swift)，`-1` の推論型は `-(1)` の `number` と異なる (TypeScript)
	Rules.HasNegativeNumLiteral = Lang == Lang::Swift || Lang == Lang::TypeScript;
	switch(Lang.Id) {
	case Lang::Rust:
		// 整数と浮動小数の型の名前を接尾辞とする
		Rules.NumericTypeSuffixes =
		{"usize", "isize", "u128", "i128", "f32", "f64", "u64", "i64", "u32", "i32", "u16", "i16", "u8", "i8"};
		break;
	case Lang::PHP:
		// 各フィールドは１６進・２進・８進の順に添字で参照する
		Rules.ExitDepthBasePrefixes = {"xX", "bB", "oO"};
		break;
	case Lang::Python:
		Rules.ImaginaryLiteralSuffixes = "Jj";
		break;
	case Lang::Go:
		Rules.ImaginaryLiteralSuffixes = "i";
		break;
	}
	Rules.QuotePrefixes = [&] -> decltype(Rules.QuotePrefixes) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Python:
			return "bfru";
		case Lang::PHP:
			return "b";
		default:
			return "";
		}
	}();
	Rules.RawQuotePrefixes = Lang == Lang::Python ? "r" : "";
	Rules.FormatQuotePrefixes = Lang == Lang::Python ? "f" : "";
	Rules.NonDocQuotePrefixes = Lang == Lang::Python ? "bf" : "";
	Rules.IsSingleQuoteBackslashLiteral = Lang == Lang::PHP || Lang == Lang::Ruby;
	Rules.DoesInterpolateDollar = Lang == Lang::PHP;
	Rules.HashInterpolationHeads = Lang == Lang::Ruby ? "{@$" : "";
	Rules.QuotedInterpolationOpen = Lang.IsScss ? "#{" : "";
	if(Lang == Lang::Ruby) {
		Rules.RegexNamedCaptures = {{"(?'", "'"}, {"(?<", ">"}};
		Reading.RegexMatchOperator = "=~";
		Reading.RegexOptions = "adimux";
		Reading.RegexExtendedOption = 'x';
		Reading.RegexCommentOpen = "(?#";
	}
	Rules.HasTripleQuote = Lang == Lang::Python;
	Rules.HasSpacedDimensionSigns = Lang.IsScss;
	Rules.HasTrailingCommaEmptyVal = Lang == Lang::CSS;
	Rules.DoesSingletonCommaDetermineTuple = Lang == Lang::Python;
	Rules.CanLineContinueOnlyInBrackets = Lang == Lang::Python;
	Rules.ShouldProtectBrokenDeclBoundaries = Lang.IsJsTs();
	Rules.HasAngleListSyntax =
	Lang == Lang::Cpp || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Kotlin || Lang == Lang::Rust ||
	Lang == Lang::Swift || Lang == Lang::TypeScript;
	Rules.CanCallFormsDeclare = Lang.IsCFamily();
	Reading.EmptyStmtDef.Def = Find("empty_statement", true);
	// 独立したセミコロンはトークンの性質を保ち，空文の役割だけを加える
	if(const Core::KindDef *const Terminator = Find(";", false)) {
		EmptyStmtKind = *Terminator;
		EmptyStmtKind.Roles.set(static_cast<size_t>(Core::Role::EmptyStmt));
		EmptyStmtKind.InitRoleList();
	}
	Rules.ExprStmtDef.Def = Find("expression_statement", true);
	Rules.ReturnExprDef.Def = Find("return_expression", true);
	Rules.ParenthesizedStmtsDef.Def = Find("parenthesized_statements", true);
	// 真偽値の語を持たない文法は，真偽値の共通の種別で生成する
	const Core::KindDef *const TrueKind = Find("true", true), *const FalseKind = Find("false", true);
	const Core::KindDef *const BoolKind = Find("boolean", true);
	Rules.TrueDef.Def = TrueKind ? TrueKind : BoolKind;
	Rules.FalseDef.Def = FalseKind ? FalseKind : BoolKind;
	Rules.LoopExprDef.Def = Find("loop_expression", true);
	Rules.ImplicitParamDef.Def = Find("implicit_parameter", true);
	Rules.DoubleQuotedDef.Def = Find("encapsed_string", true);
	Rules.PrefixUnaryDef.Def = Find("prefix_unary_expression", true);
	Rules.PrefixDef.Def = Find("prefix_expression", true);
	// 公式ツールチェーンが定める名前付のディレクティブ記法を使用可能な記法へ登録（名前の後の区切にタブも読むか，記号は記法の値が定める）
	if(Lang == Lang::Go) {
		Rules.Notation.AvailableNotations.insert(
			Rules.Notation.AvailableNotations.end(),
			{
				{CommentNotation::CgoExportLine, false},
				{CommentNotation::GccgoExternLine, false},
				{CommentNotation::GoBuildLine, true},
				{CommentNotation::GoDebugLine, true},
				{CommentNotation::GoEmbedLine, true},
				{CommentNotation::GoFixLine, false},
				{CommentNotation::GoGenerateLine, true},
				{CommentNotation::GoLinknameLine, false},
				{CommentNotation::GoNoescapeLine, false},
				{CommentNotation::GoNoinlineLine, false},
				{CommentNotation::GoNoraceLine, false},
				{CommentNotation::GoNosplitLine, false},
				{CommentNotation::GoUintptrescapesLine, false},
				{CommentNotation::GoWasmexportLine, false},
				{CommentNotation::GoWasmimportLine, false},
				{CommentNotation::GoLineLine, false},
				{CommentNotation::GoLineBlock, false}
			}
		);
	} else if(Lang.IsCFamily()) Rules.Notation.AvailableNotations.push_back({CommentNotation::GoBuildLine, true});
	// テンプレートのコメントタグ（整形仕様 4.2.3）
	if(Reading.HasTemplateTags) Rules.Notation.AvailableNotations.push_back({CommentNotation::ErbCommentTag, false});
	const std::string_view ParamTag = Core::VocabularyOf(Rules.Notation.TagVocabulary, Core::DocDescription::Param).Canonical;
	const std::string_view ReturnTag = Core::VocabularyOf(Rules.Notation.TagVocabulary, Core::DocDescription::Return).Canonical;
	// 採用するドキュメント形式が綴りを定める項目だけを揃え，其の他の項目の綴りは保つ（整形仕様 8.5）
	if(Lang.IsCFamily()) {
		// 規約の表が C++ の行にだけ綴りを示す型仮引数・送出例外の項目は，C では綴りを保つ
		// 規約の表が綴りを示さない項目（注意・戻値の値・非推奨・警告・注記）は，寄せの種類として読み，綴りを保つ
		const bool IsCppItemUnified = Lang == Lang::Cpp;
		Rules.Notation.DocTagSynonyms = {
			{"@exception", "@throws", IsCppItemUnified},
			{"@result", ReturnTag},
			{"@returns", ReturnTag},
			{"@short", Rules.Notation.SummaryTag, false},
			{"@throw", "@throws", IsCppItemUnified},
			{R"(\attention)", "@attention", false},
			{"\\brief", Rules.Notation.SummaryTag, false},
			{R"(\deprecated)", "@deprecated", false},
			{"\\exception", "@throws", IsCppItemUnified},
			{R"(\note)", "@note", false},
			{"\\param", ParamTag},
			{"\\result", ReturnTag},
			{"\\return", ReturnTag},
			{"\\returns", ReturnTag},
			{"\\retval", "@retval", false},
			{"\\short", Rules.Notation.SummaryTag, false},
			{R"(\tparam)", DoxygenTypeParamTag, IsCppItemUnified},
			{R"(\throw)", "@throws", IsCppItemUnified},
			{R"(\throws)", "@throws", IsCppItemUnified},
			{R"(\warning)", "@warning", false}
		};
	}
	if(Lang.IsJsTs()) {
		Rules.Notation.DocTagSynonyms = {
			{"@arg", ParamTag},
			{"@argument", ParamTag},
			{"@desc", JsDescriptionTag, false},
			{"@exception", Rules.Notation.FailureTag},
			{"@returns", ReturnTag}
		};
	}
	if(Lang == Lang::Java || Lang == Lang::Kotlin) Rules.Notation.DocTagSynonyms = {{"@exception", Rules.Notation.FailureTag}};
	// 大文字・小文字を区別しない形式では，規約の表が綴りを示す種類の，照合で同じ物と為る別の綴りも揃える（整形仕様 8.4，8.5）
	if(!Rules.Notation.AreDocTagsCaseSensitive && Rules.Notation.Doc == Core::DocStyle::AtTag) {
		for(const Core::DocItemOrderEntry &Entry : Rules.Notation.DocItemOrder) {
			if(Entry.IsUnified) Rules.Notation.DocTagSynonyms.push_back({Entry.Spelling, Entry.Spelling});
		}
	}
	// 共通工程が照合・生成する語の綴り（整形仕様 4.1）
	const auto SetWord = [this](const Core::Word Meaning, std::vector<std::string_view> &&Spellings) -> void {
		// 意味に対応する綴りの格納
		Rules.Words[static_cast<size_t>(Meaning)] = std::move(Spellings);
		// 終了
		return;
	};
	const bool IsC = Lang.IsCFamily(), IsCpp = Lang == Lang::Cpp, IsCSharp = Lang == Lang::CSharp, IsJava = Lang == Lang::Java;
	const bool IsGo = Lang == Lang::Go, IsRust = Lang == Lang::Rust, IsKotlin = Lang == Lang::Kotlin, IsSwift = Lang == Lang::Swift;
	const bool IsPhp = Lang == Lang::PHP, IsJs = Lang.IsJsTs(), IsTs = Lang == Lang::TypeScript, IsRuby = Lang == Lang::Ruby;
	const bool IsPython = Lang == Lang::Python;
	const bool IsCode = IsC || IsCSharp || IsJava || IsGo || IsRust || IsKotlin || IsSwift || IsPhp || IsJs || IsRuby || IsPython;
	if(IsC) {
		SetWord(Core::Word::MacroConcatenation, {"##", "%:%:"});
		SetWord(Core::Word::MacroStringizing, {"#", "%:"});
		SetWord(Core::Word::PreprocAlternateBranch, {"#else"});
		SetWord(Core::Word::PreprocDefined, {"defined"});
		SetWord(Core::Word::PreprocDefinedBranch, {"#elifdef", "#ifdef"});
		SetWord(Core::Word::PreprocUndefinedBranch, {"#elifndef", "#ifndef"});
	}
	if(IsCpp) {
		SetWord(Core::Word::EnumImport, {"enum"});
		SetWord(Core::Word::InlineNamespace, {"inline"});
		SetWord(Core::Word::ScopedEnumModifier, {"class", "struct"});
	}
	if(IsJs) SetWord(Core::Word::YieldName, {"yield"});
	if(IsCpp) SetWord(Core::Word::AbsoluteNamePrefix, {"::"});
	if(IsTs) SetWord(Core::Word::AliasLeadType, {"intrinsic"});
	if(IsTs) SetWord(Core::Word::AssertionLeadType, {"asserts"});
	if(IsCpp) SetWord(Core::Word::Assumption, {"assume"});
	if(IsCSharp) SetWord(Core::Word::AbsoluteNamePrefix, {"global::"});
	if(IsCSharp) {
		SetWord(
			Core::Word::QualifiedResultType,
			{
				"System.Threading.Tasks.Task",
				"System.Threading.Tasks.ValueTask",
				"global::System.Threading.Tasks.Task",
				"global::System.Threading.Tasks.ValueTask"
			}
		);
	}
	if(IsKotlin) SetWord(Core::Word::QualifiedResultType, {"kotlin.Nothing", "kotlin.Unit"});
	if(IsSwift) {
		SetWord(Core::Word::QualifiedResultType, {"Swift.Never", "Swift.Void"});
		SetWord(Core::Word::ForcedTry, {"try!"});
		SetWord(Core::Word::OptionalTry, {"try?"});
	}
	if(IsPython) SetWord(Core::Word::QualifiedResultType, {"typing.Never", "typing.NoReturn"});
	if(IsCSharp || IsRust || IsSwift || IsJs || IsPython) SetWord(Core::Word::AsyncModifier, {"async"});
	if(IsTs) SetWord(Core::Word::ReadonlyModifier, {"readonly"});
	if(IsC || IsCSharp) SetWord(Core::Word::AlternateBranch, {"else"});
	if(IsCSharp) SetWord(Core::Word::AsyncVoidType, {"Task", "ValueTask"});
	if(IsCSharp) SetWord(Core::Word::AttributeTypeSuffix, {"Attribute"});
	if(IsTs) SetWord(Core::Word::AsyncVoidType, {"Promise<void>"});
	if(IsJs) SetWord(Core::Word::AwaitName, {"await"});
	if(IsJs) SetWord(Core::Word::ExportName, {"export"});
	if(IsKotlin) SetWord(Core::Word::LabeledReturn, {"return@"});
	if(IsPython) SetWord(Core::Word::LeadingTypeGeneric, {"typing.Annotated", "typing_extensions.Annotated"});
	if(IsPhp) SetWord(Core::Word::BareCall, {"die"});
	if(IsRuby) SetWord(Core::Word::BareCapture, {"&", "*", "**"});
	if(IsJava || IsKotlin || IsSwift || IsJs || IsRuby) SetWord(Core::Word::BaseRef, {"super"});
	if(IsRuby) SetWord(Core::Word::BlockEnd, {"end"});
	if(IsC) SetWord(Core::Word::Boolean, {"_Bool", "bool"});
	if(IsC) SetWord(Core::Word::NonMacroName, {"_Exit", "abort", "exit", "quick_exit"});
	if(IsC) SetWord(Core::Word::StaticAssertion, {"_Static_assert", "static_assert"});
	if(IsC) SetWord(Core::Word::StringizingAssertion, {"assert"});
	if(IsRuby || IsPython) SetWord(Core::Word::LineContinuation, {"\\"});
	// 戻らない呼出は修飾の有無を問わず処理系が同じ関数と読む綴りの整列
	if(IsC) SetWord(Core::Word::TerminatingCall, {"_Exit", "abort", "exit", "quick_exit", "unreachable"});
	if(IsCpp) {
		SetWord(
			Core::Word::TerminatingCall,
			{
				"::_Exit",
				"::abort",
				"::exit",
				"::quick_exit",
				"::std::_Exit",
				"::std::abort",
				"::std::exit",
				"::std::quick_exit",
				"::std::terminate",
				"::std::unreachable",
				"_Exit",
				"abort",
				"exit",
				"quick_exit",
				"std::_Exit",
				"std::abort",
				"std::exit",
				"std::quick_exit",
				"std::terminate",
				"std::unreachable"
			}
		);
	}
	if(IsC) {
		// 大域脱出と送出は，プロセスを終了する呼出と捕捉・後始末に関する効果が異なる
		std::vector<std::string_view> &Terminal = Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
		Rules.Words[static_cast<size_t>(Core::Word::ProcessExitCall)] = Terminal;
		Rules.StandardImportPrefixes = {{"<setjmp.h>", "longjmp"}, {"<stdlib.h>", ""}};
		Rules.StandardCallHeaders = {{"longjmp", "<setjmp.h>"}};
		if(IsCpp) {
			SetWord(Core::Word::NonExceptionExitCall, {"::longjmp", "::std::longjmp", "longjmp", "std::longjmp"});
			Terminal.insert(
				Terminal.end(),
				{
					"::std::nested_exception::rethrow_nested",
					"::std::rethrow_exception",
					"::std::throw_with_nested",
					"std::nested_exception::rethrow_nested",
					"std::rethrow_exception",
					"std::throw_with_nested"
				}
			);
			Rules.StandardImportPrefixes.emplace("<csetjmp>", "std::longjmp");
			Rules.StandardImportPrefixes.emplace("<cstdlib>", "std::");
			Rules.StandardImportPrefixes.emplace("<exception>", "std::");
			Rules.StandardImportPrefixes.emplace("<utility>", "std::unreachable");
			Rules.StandardCallHeaders.insert(
				{
					{"std::_Exit", "<cstdlib>"},
					{"std::abort", "<cstdlib>"},
					{"std::exit", "<cstdlib>"},
					{"std::longjmp", "<csetjmp>"},
					{"std::nested_exception::rethrow_nested", "<exception>"},
					{"std::quick_exit", "<cstdlib>"},
					{"std::rethrow_exception", "<exception>"},
					{"std::terminate", "<exception>"},
					{"std::throw_with_nested", "<exception>"},
					{"std::unreachable", "<utility>"}
				}
			);
		} else {
			SetWord(Core::Word::NonExceptionExitCall, {"longjmp", "thrd_exit"});
			Rules.StandardImportPrefixes.emplace("<stddef.h>", "unreachable");
			Rules.StandardImportPrefixes.emplace("<threads.h>", "thrd_exit");
			Rules.StandardCallHeaders.emplace("thrd_exit", "<threads.h>");
			Rules.StandardCallHeaders.emplace("unreachable", "<stddef.h>");
		}
		const std::vector<std::string_view> &Exits = Rules.Words[static_cast<size_t>(Core::Word::NonExceptionExitCall)];
		Terminal.insert(Terminal.end(), Exits.begin(), Exits.end());
		Rules.Words[static_cast<size_t>(Core::Word::ImportedTarget)] = Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
		Rules.Words[static_cast<size_t>(Core::Word::StandardTerminalDecl)] =
		Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
		SetWord(Core::Word::JumpBufferType, {"jmp_buf"});
		SetWord(Core::Word::StandardTerminalJump, {"longjmp"});
		SetWord(
			Core::Word::StandardTerminalNoArgs,
			{
				"::abort",
				"::std::abort",
				"::std::terminate",
				"::std::unreachable",
				"abort",
				"std::abort",
				"std::terminate",
				"std::unreachable",
				"unreachable"
			}
		);
	}
	if(IsCSharp) {
		SetWord(Core::Word::ImportedTarget, {"Environment.Exit", "Environment.FailFast"});
		SetWord(
			Core::Word::TerminatingCall,
			{
				"Environment.Exit",
				"Environment.FailFast",
				"System.Environment.Exit",
				"System.Environment.FailFast",
				"System.Runtime.ExceptionServices.ExceptionDispatchInfo.Throw"
			}
		);
		SetWord(
			Core::Word::ProcessExitCall,
			{"Environment.Exit", "Environment.FailFast", "System.Environment.Exit", "System.Environment.FailFast"}
		);
	}
	if(IsCSharp || IsGo || IsJava || IsKotlin || IsPython) Rules.ImportPathSeparator = ".";
	if(IsGo) {
		SetWord(Core::Word::PredeclaredReader, {"any", "cap", "complex", "error", "imag", "len", "max", "min", "real", "string"});
		SetWord(
			Core::Word::PredeclaredScalarType,
			{
				"bool",
				"byte",
				"complex128",
				"complex64",
				"float32",
				"float64",
				"int",
				"int16",
				"int32",
				"int64",
				"int8",
				"rune",
				"uint",
				"uint16",
				"uint32",
				"uint64",
				"uint8",
				"uintptr"
			}
		);
		Rules.StandardImportPrefixes =
		{{"\"log\"", "log."}, {"\"os\"", "os."}, {"\"runtime\"", "runtime."}, {"\"testing\"", "testing."}};
		SetWord(
			Core::Word::TerminatingCall,
			{
				"log.Fatal",
				"log.Fatalf",
				"log.Fatalln",
				"log.Logger.Fatal",
				"log.Logger.Fatalf",
				"log.Logger.Fatalln",
				"log.Logger.Panic",
				"log.Logger.Panicf",
				"log.Logger.Panicln",
				"log.Panic",
				"log.Panicf",
				"log.Panicln",
				"os.Exit",
				"panic",
				"runtime.Goexit",
				"testing.B.FailNow",
				"testing.B.Fatal",
				"testing.B.Fatalf",
				"testing.B.Skip",
				"testing.B.SkipNow",
				"testing.B.Skipf",
				"testing.F.FailNow",
				"testing.F.Fatal",
				"testing.F.Fatalf",
				"testing.F.Skip",
				"testing.F.SkipNow",
				"testing.F.Skipf",
				"testing.T.FailNow",
				"testing.T.Fatal",
				"testing.T.Fatalf",
				"testing.T.Skip",
				"testing.T.SkipNow",
				"testing.T.Skipf",
				"testing.TB.FailNow",
				"testing.TB.Fatal",
				"testing.TB.Fatalf",
				"testing.TB.Skip",
				"testing.TB.SkipNow",
				"testing.TB.Skipf"
			}
		);
		// 組込の宣言を除く対象は，インポートした場合だけ標準対象とする
		const std::vector<std::string_view> &Terminal = Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
		std::vector<std::string_view> &Imported = Rules.Words[static_cast<size_t>(Core::Word::ImportedTarget)];
		Imported = Terminal;
		std::erase(Imported, "panic");
		SetWord(
			Core::Word::ProcessExitCall,
			{"log.Fatal", "log.Fatalf", "log.Fatalln", "log.Logger.Fatal", "log.Logger.Fatalf", "log.Logger.Fatalln", "os.Exit"}
		);
		// テストの打切は，後始末だけを実行して呼出側のゴルーチンを終える
		SetWord(Core::Word::NonExceptionExitCall, {"runtime.Goexit"});
		std::ranges::copy_if(
			Terminal,
			std::back_inserter(Rules.Words[static_cast<size_t>(Core::Word::NonExceptionExitCall)]),
			[](const std::string_view Name) -> bool {
				// テストの型に属する対象かの返戻
				return Name.starts_with("testing.");
			}
		);
	}
	if(IsPhp) SetWord(Core::Word::TerminatingCall, {"\\die", "\\exit", "die", "exit"});
	if(IsPython) {
		SetWord(
			Core::Word::TerminatingCall,
			{
				"_thread.exit",
				"argparse.ArgumentParser.error",
				"argparse.ArgumentParser.exit",
				"optparse.OptionParser.error",
				"os._exit",
				"os.abort",
				"os.execl",
				"os.execle",
				"os.execlp",
				"os.execlpe",
				"os.execv",
				"os.execve",
				"os.execvp",
				"os.execvpe",
				"sys.exit",
				"typing.assert_never",
				"unittest.TestCase.fail",
				"unittest.TestCase.skipTest"
			}
		);
		for(const Core::Word Meaning : {Core::Word::ImportedTarget, Core::Word::TerminatingImport}) {
			Rules.Words[static_cast<size_t>(Meaning)] = Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
		}
		SetWord(Core::Word::ProcessExitCall, {"os._exit", "os.abort"});
	}
	if(IsJava) {
		SetWord(
			Core::Word::TerminatingCall,
			{"Runtime.exit", "Runtime.halt", "System.exit", "java.lang.Runtime.exit", "java.lang.Runtime.halt", "java.lang.System.exit"}
		);
	}
	if(IsRust) {
		SetWord(
			Core::Word::EagerMacroToken,
			{
				"!=",
				"%",
				"%=",
				"&",
				"&=",
				"(",
				")",
				"*",
				"*=",
				"+",
				"+=",
				",",
				"-",
				"-=",
				".",
				"..",
				"..=",
				"/",
				"/=",
				":",
				"::",
				";",
				"<",
				"<<",
				"<<=",
				"<=",
				"=",
				"==",
				">",
				">=",
				">>",
				">>=",
				"[",
				"]",
				"^",
				"^=",
				"{",
				"}"
			}
		);
		SetWord(
			Core::Word::TerminatingCall,
			{
				"std::alloc::handle_alloc_error",
				"std::hint::unreachable_unchecked",
				"std::panic::panic_any",
				"std::panic::resume_unwind",
				"std::process::abort",
				"std::process::exit"
			}
		);
		SetWord(Core::Word::ProcessExitCall, {"std::hint::unreachable_unchecked", "std::process::abort", "std::process::exit"});
		SetWord(
			Core::Word::TerminatingMacro,
			{
				"core::panic",
				"core::todo",
				"core::unimplemented",
				"core::unreachable",
				"panic",
				"std::panic",
				"std::todo",
				"std::unimplemented",
				"std::unreachable",
				"todo",
				"unimplemented",
				"unreachable"
			}
		);
		SetWord(
			Core::Word::OrdinaryMacro,
			{
				"assert",
				"assert_eq",
				"assert_ne",
				"cfg",
				"column",
				"concat",
				"debug_assert",
				"debug_assert_eq",
				"debug_assert_ne",
				"env",
				"eprint",
				"eprintln",
				"file",
				"format",
				"format_args",
				"include_bytes",
				"include_str",
				"line",
				"matches",
				"module_path",
				"option_env",
				"print",
				"println",
				"std::assert",
				"std::assert_eq",
				"std::assert_ne",
				"std::cfg",
				"std::column",
				"std::concat",
				"std::debug_assert",
				"std::debug_assert_eq",
				"std::debug_assert_ne",
				"std::env",
				"std::eprint",
				"std::eprintln",
				"std::file",
				"std::format",
				"std::format_args",
				"std::include_bytes",
				"std::include_str",
				"std::line",
				"std::matches",
				"std::module_path",
				"std::option_env",
				"std::print",
				"std::println",
				"std::stringify",
				"std::vec",
				"std::write",
				"std::writeln",
				"stringify",
				"vec",
				"write",
				"writeln"
			}
		);
		// 展開が破棄を伴う一時値を作らない事も登録する
		SetWord(
			Core::Word::ConstantMacro,
			{
				"cfg",
				"column",
				"concat",
				"env",
				"file",
				"include_bytes",
				"include_str",
				"line",
				"module_path",
				"option_env",
				"std::cfg",
				"std::column",
				"std::concat",
				"std::env",
				"std::file",
				"std::include_bytes",
				"std::include_str",
				"std::line",
				"std::module_path",
				"std::option_env",
				"std::stringify",
				"stringify"
			}
		);
		SetWord(
			Core::Word::OrdinaryAttribute,
			{"allow", "cold", "deny", "deprecated", "doc", "expect", "forbid", "inline", "must_use", "warn"}
		);
	}
	if(IsPhp) SetWord(Core::Word::TerminatingImport, {"\\die", "\\exit", "die", "exit"});
	if(IsGo) SetWord(Core::Word::TerminatingImport, {"log", "os", "runtime", "testing"});
	if(IsJava) SetWord(Core::Word::TerminatingImport, {"java.lang.Runtime", "java.lang.System"});
	if(IsRust) {
		SetWord(
			Core::Word::TerminatingImport,
			{
				"std::alloc::handle_alloc_error",
				"std::hint::unreachable_unchecked",
				"std::panic",
				"std::panic::panic_any",
				"std::panic::resume_unwind",
				"std::process::abort",
				"std::process::exit",
				"std::todo",
				"std::unimplemented",
				"std::unreachable"
			}
		);
	}
	if(IsCSharp) {
		SetWord(Core::Word::TerminatingImport, {"System.Environment", "System.Runtime.ExceptionServices.ExceptionDispatchInfo"});
	}
	if(IsKotlin) SetWord(Core::Word::TerminatingImport, {"kotlin.TODO", "kotlin.error", "kotlin.system.exitProcess"});
	if(IsCpp) for(const std::string_view Name : Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)]) {
		if(Name.starts_with("std::") || Name.starts_with("::std::")) {
			Rules.Words[static_cast<size_t>(Core::Word::TerminatingImport)].push_back(Name);
		}
	}
	if(IsSwift) SetWord(Core::Word::TerminatingImport, {"Swift.fatalError", "Swift.preconditionFailure"});
	if(IsSwift) {
		SetWord(Core::Word::TerminatingCall, {"Swift.fatalError", "Swift.preconditionFailure", "fatalError", "preconditionFailure"});
	}
	if(IsKotlin) {
		SetWord(Core::Word::TerminatingCall, {"TODO", "error", "kotlin.TODO", "kotlin.error", "kotlin.system.exitProcess"});
		SetWord(Core::Word::ProcessExitCall, {"kotlin.system.exitProcess"});
	}
	if(IsRuby) {
		Rules.DoesDefaultCatchSystemExit = false;
		SetWord(
			Core::Word::TerminatingCall,
			{
				"Kernel.abort",
				"Kernel.exec",
				"Kernel.exit",
				"Kernel.exit!",
				"Kernel.fail",
				"Kernel.raise",
				"Kernel.throw",
				"Process.abort",
				"Process.exec",
				"Process.exit",
				"Process.exit!"
			}
		);
		SetWord(Core::Word::ProcessExitCall, {"Kernel.exit!", "Process.exit!"});
		SetWord(Core::Word::SystemExitCall, {"Kernel.abort", "Kernel.exit", "Process.abort", "Process.exit"});
		SetWord(Core::Word::SystemExitHandlerType, {"Exception", "SystemExit"});
		SetWord(Core::Word::SystemExitExcludedType, {"StandardError"});
		SetWord(
			Core::Word::MethodDefinitionCall,
			{"alias_method", "define_method", "define_singleton_method", "remove_method", "undef_method"}
		);
		SetWord(Core::Word::TaggedCatchCall, {"Kernel.catch"});
		SetWord(Core::Word::TaggedThrowCall, {"Kernel.throw"});
		Rules.ImplicitBindingTargets.emplace("catch", "Kernel.catch");
		// 受手を省いて呼べる名前は，全てのオブジェクトが取り込むモジュールの物だけとする
		constexpr std::string_view ImplicitProvider = "Kernel.";
		for(const std::string_view Target : Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)]) {
			if(Target.starts_with(ImplicitProvider)) Rules.ImplicitBindingTargets.emplace(Target.substr(ImplicitProvider.size()), Target);
		}
	}
	// 終端の標準登録と同じ解決先へ，捕捉・後始末に関する効果を対応付ける
	if(IsJava || IsSwift || IsPhp) {
		Rules.Words[static_cast<size_t>(Core::Word::ProcessExitCall)] = Rules.Words[static_cast<size_t>(Core::Word::TerminatingCall)];
	}
	if(IsCpp) SetWord(Core::Word::CatchAllException, {"..."});
	if(IsJs) SetWord(Core::Word::CatchAllException, {"catch"});
	if(IsPython) {
		SetWord(
			Core::Word::SystemExitCall,
			{"_thread.exit", "argparse.ArgumentParser.error", "argparse.ArgumentParser.exit", "optparse.OptionParser.error", "sys.exit"}
		);
		SetWord(Core::Word::SystemExitHandlerType, {"BaseException", "SystemExit"});
		SetWord(
			Core::Word::SystemExitExcludedType,
			{
				"ArithmeticError",
				"AssertionError",
				"AttributeError",
				"BaseExceptionGroup",
				"BlockingIOError",
				"BrokenPipeError",
				"BufferError",
				"ChildProcessError",
				"ConnectionAbortedError",
				"ConnectionError",
				"ConnectionRefusedError",
				"ConnectionResetError",
				"EOFError",
				"Exception",
				"ExceptionGroup",
				"FileExistsError",
				"FileNotFoundError",
				"FloatingPointError",
				"GeneratorExit",
				"ImportError",
				"IndentationError",
				"IndexError",
				"InterruptedError",
				"IsADirectoryError",
				"KeyError",
				"KeyboardInterrupt",
				"LookupError",
				"MemoryError",
				"ModuleNotFoundError",
				"NameError",
				"NotADirectoryError",
				"NotImplementedError",
				"OSError",
				"OverflowError",
				"PermissionError",
				"ProcessLookupError",
				"RecursionError",
				"ReferenceError",
				"RuntimeError",
				"StopAsyncIteration",
				"StopIteration",
				"SyntaxError",
				"SystemError",
				"TabError",
				"TimeoutError",
				"TypeError",
				"UnboundLocalError",
				"UnicodeDecodeError",
				"UnicodeEncodeError",
				"UnicodeError",
				"UnicodeTranslateError",
				"ValueError",
				"ZeroDivisionError"
			}
		);
	}
	// 関数・型の名前と予約語の大文字小文字を区別しない文法の語
	if(IsPhp) {
		for(
			const Core::Word Meaning :
			{
				Core::Word::DynamicScope,
				Core::Word::KeywordCall,
				Core::Word::LogicalWord,
				Core::Word::NeverType,
				Core::Word::TerminatingCall,
				Core::Word::TerminatingImport,
				Core::Word::VoidType
			}
		) Rules.CaseInsensitiveWords.set(static_cast<size_t>(Meaning));
	}
	if(IsCode && !IsRust && !IsKotlin) SetWord(Core::Word::Case, {"case"});
	if(IsCpp) SetWord(Core::Word::Cast, {"static_cast", "const_cast", "reinterpret_cast", "dynamic_cast"});
	else if(IsCSharp || IsRust || IsKotlin || IsSwift || IsTs) SetWord(Core::Word::Cast, {"as"});
	if(IsGo) SetWord(Core::Word::Channel, {"chan"});
	if(IsRuby) SetWord(Core::Word::CondThen, {"then"});
	if(IsCpp) SetWord(Core::Word::ConstantCond, {"constexpr"});
	if(IsJava) SetWord(Core::Word::ConstantDecl, {"final"});
	else if(IsC || IsCSharp || IsGo || IsRust || IsKotlin || IsPhp || IsJs) SetWord(Core::Word::ConstantDecl, {"const"});
	if(IsC) SetWord(Core::Word::ConstQualifier, {"const"});
	if(IsCpp || IsCSharp || IsJava || IsPhp || IsJs) SetWord(Core::Word::Construct, {"new"});
	if(IsKotlin) {
		SetWord(
			Core::Word::DeclModifier,
			{
				"abstract",
				"actual",
				"annotation",
				"companion",
				"const",
				"crossinline",
				"data",
				"enum",
				"expect",
				"external",
				"final",
				"infix",
				"inline",
				"inner",
				"internal",
				"lateinit",
				"noinline",
				"open",
				"operator",
				"out",
				"override",
				"private",
				"protected",
				"public",
				"reified",
				"sealed",
				"suspend",
				"tailrec",
				"value",
				"vararg"
			}
		);
	} else if(IsSwift) {
		SetWord(
			Core::Word::DeclModifier,
			{
				"__consuming",
				"_const",
				"_local",
				"actor",
				"async",
				"borrowing",
				"consuming",
				"convenience",
				"distributed",
				"dynamic",
				"final",
				"indirect",
				"infix",
				"isolated",
				"lazy",
				"mutating",
				"nonisolated",
				"nonmutating",
				"open",
				"optional",
				"override",
				"package",
				"postfix",
				"prefix",
				"required",
				"unowned",
				"weak"
			}
		);
	}
	if(IsC || IsCSharp || IsJava || IsGo || IsSwift || IsPhp || IsJs) SetWord(Core::Word::Default, {"default"});
	if(IsRuby || IsPython) SetWord(Core::Word::Define, {"def"});
	if(IsKotlin) SetWord(Core::Word::DeferredInit, {"lateinit"});
	if(IsPython) SetWord(Core::Word::Delegation, {"from"});
	if(IsGo || IsKotlin) SetWord(Core::Word::DiscardName, {"_"});
	if(IsPhp) SetWord(Core::Word::DynamicScope, {"eval", "extract"});
	if(IsJs) SetWord(Core::Word::DynamicScope, {"eval"});
	if(IsRuby) SetWord(Core::Word::DynamicScope, {"binding", "eval"});
	if(IsC) SetWord(Core::Word::EntryFunction, {"main"});
	if(IsC) SetWord(Core::Word::EntryResultType, {"int", "signed"});
	if(IsKotlin || IsRuby) SetWord(Core::Word::ExprBody, {"="});
	if(IsCSharp || IsPhp || IsJs) SetWord(Core::Word::ExprBody, {"=>"});
	if(IsGo || IsSwift) SetWord(Core::Word::Fallthrough, {"fallthrough"});
	if(IsCode) SetWord(Core::Word::False, {IsPython ? "False" : "false"});
	if(IsGo) SetWord(Core::Word::FunctionHead, {"func"});
	if(IsJs) SetWord(Core::Word::FunctionScopedBinding, {"var"});
	if(IsCSharp || IsKotlin || IsSwift || IsJs) SetWord(Core::Word::Getter, {"get"});
	if(IsJs) SetWord(Core::Word::ImmutableBinding, {"const"});
	if(IsJava) SetWord(Core::Word::ImmutableBinding, {"final"});
	if(IsKotlin) SetWord(Core::Word::ImmutableBinding, {"val"});
	if(IsJs) SetWord(Core::Word::ImportLead, {"import"});
	if(IsCSharp || IsRust || IsKotlin || IsSwift || IsJs || IsRuby || IsPython) SetWord(Core::Word::In, {"in"});
	if(IsCSharp || IsJava) SetWord(Core::Word::InferredType, {"var"});
	if(IsRust || IsKotlin || IsSwift) SetWord(Core::Word::InferredType, {"_"});
	if(IsRuby) SetWord(Core::Word::IterationDo, {"do"});
	if(IsJs) SetWord(Core::Word::IterationOf, {"of"});
	if(IsPhp) SetWord(Core::Word::KeywordCall, {"die", "empty", "eval", "exit", "isset"});
	if(IsKotlin) SetWord(Core::Word::LabeledReceiver, {"super@", "this@"});
	if(IsRuby || IsPython) SetWord(Core::Word::LogicalWord, {"and", "or"});
	if(Lang == Lang::HTML) SetWord(Core::Word::MetadataElement, {"head"});
	if(Lang == Lang::HTML) SetWord(Core::Word::PreserveSpaceAttribute, {"xml:space"});
	if(Lang == Lang::HTML) SetWord(Core::Word::InlineStyleAttribute, {"style"});
	if(Lang == Lang::HTML) SetWord(Core::Word::NamespaceAttribute, {"xmlns"});
	if(IsCSharp) SetWord(Core::Word::OutputArg, {"out"});
	if(IsPhp) SetWord(Core::Word::LogicalWord, {"and", "or", "xor"});
	if(IsRust) SetWord(Core::Word::Loop, {"loop"});
	if(IsRuby || IsPython) SetWord(Core::Word::Negation, {"not"});
	if(IsKotlin) SetWord(Core::Word::NeverType, {"Nothing"});
	if(IsSwift) SetWord(Core::Word::NeverType, {"Never"});
	if(IsPhp || IsTs) SetWord(Core::Word::NeverType, {"never"});
	if(IsPython) SetWord(Core::Word::NeverType, {"Never", "NoReturn"});
	if(IsRust) SetWord(Core::Word::NeverType, {"!"});
	if(IsC) {
		SetWord(Core::Word::NoReturnAttributeName, {"__noreturn__", "noreturn"});
		SetWord(Core::Word::NoReturnAttributeNamespace, {"__gnu__", "gnu"});
		SetWord(Core::Word::NoReturnSpecifier, {"_Noreturn"});
	}
	if(IsCSharp) {
		SetWord(
			Core::Word::NoReturnAttributeName,
			{"DoesNotReturnAttribute", "System.Diagnostics.CodeAnalysis.DoesNotReturnAttribute"}
		);
	}
	if(IsCSharp) SetWord(Core::Word::QueryContinuation, {"into"});
	if(IsJs) SetWord(Core::Word::ReassignableBinding, {"let"});
	if(IsKotlin) SetWord(Core::Word::ReassignableBinding, {"var"});
	if(IsRust) SetWord(Core::Word::RefBinding, {"ref"});
	if(IsRuby) SetWord(Core::Word::RegexDelimiter, {"/"});
	if(IsCode) SetWord(Core::Word::Return, {"return"});
	if(IsCpp || IsCSharp || IsJava || IsKotlin || IsJs) SetWord(Core::Word::Self, {"this"});
	if(IsRust || IsSwift || IsRuby || IsPython) SetWord(Core::Word::Self, {"self"});
	if(IsJs) SetWord(Core::Word::StmtDeclHead, {"class", "function"});
	if(IsKotlin) SetWord(Core::Word::StmtDeclHead, {"fun"});
	if(IsCode || Lang == Lang::CSS) SetWord(Core::Word::StmtEnd, {";"});
	if(Lang == Lang::JSON) SetWord(Core::Word::ListSeparator, {","});
	if(IsCode) SetWord(Core::Word::True, {IsPython ? "True" : "true"});
	// 生成する真値の綴りは先頭の小文字形に固定する
	if(IsPhp) {
		SetWord(
			Core::Word::True,
			{"true", "TRUE", "TRUe", "TRuE", "TRue", "TrUE", "TrUe", "TruE", "True", "tRUE", "tRUe", "tRuE", "tRue", "trUE", "trUe", "truE"}
		);
	}
	if(IsGo || IsRust || IsTs || IsPython) SetWord(Core::Word::TypeDecl, {"type"});
	if(Lang == Lang::C) {
		SetWord(
			Core::Word::TypeOperator,
			{"_Atomic", "__typeof", "__typeof__", "__typeof_unqual", "__typeof_unqual__", "typeof", "typeof_unqual"}
		);
	}
	if(IsJs) SetWord(Core::Word::TypeQuery, {"typeof"});
	if(IsJava || IsPhp || IsJs) SetWord(Core::Word::TypeTest, {"instanceof"});
	if(IsSwift) SetWord(Core::Word::TypeTest, {"is"});
	if(IsC || IsPython) SetWord(Core::Word::VariadicMarker, {"..."});
	if(IsRuby) {
		SetWord(
			Core::Word::VisibilityCall,
			{"module_function", "private", "private_class_method", "protected", "public", "public_class_method"}
		);
	}
	if(IsC || IsCSharp || IsJava || IsPhp || IsTs) SetWord(Core::Word::VoidType, {"void"});
	if(IsKotlin) SetWord(Core::Word::VoidType, {"Unit"});
	if(IsSwift) SetWord(Core::Word::VoidType, {"()", "Void"});
	if(IsPython) SetWord(Core::Word::VoidType, {"None"});
	if(IsRust) SetWord(Core::Word::VoidType, {"()"});
	if(IsCode && !IsGo) SetWord(Core::Word::While, {"while"});
	if(IsGo) SetWord(Core::Word::WildcardImportAlias, {"."});
	if(IsCpp || IsCSharp || IsJava || IsPhp) {
		SetWord(Core::Word::PrivateAccess, {"private"});
		SetWord(Core::Word::ProtectedAccess, {"protected"});
		SetWord(Core::Word::PublicAccess, {"public"});
	}
	if(IsJs) SetWord(Core::Word::PrivateAccess, {"private"});
	if(IsTs) SetWord(Core::Word::DynamicTopType, {"any"});
	if(IsKotlin) SetWord(Core::Word::ThrowHead, {"throw"});
	if(IsC) SetWord(Core::Word::UsingNamespace, {"namespace"});
	if(IsJs) SetWord(Core::Word::NullishVal, {"null", "undefined"});
	if(IsRust) SetWord(Core::Word::DocAttributeName, {"doc"});
	// 標準対象の登録から暗黙名と導入の条件を導き，別名・修飾名の一覧を複製しない
	for(const std::pair<const std::string_view, Core::RoleSet> &Entry : MemberRoles) {
		const std::string_view Target = Entry.first;
		const size_t Dot = Target.rfind('.');
		if(!ImportedMembers.contains(Target)) {
			Rules.ImplicitBindingTargets.emplace(Dot == std::string_view::npos ? Target : Target.substr(Dot + 1), Target);
		}
		if(IsPython) Rules.Words[static_cast<size_t>(Core::Word::ImportedTarget)].push_back(Target);
	}
	if(IsPython) std::ranges::sort(Rules.Words[static_cast<size_t>(Core::Word::ImportedTarget)]);
	Rules.CanContinueWithBrace = Lang == Lang::Kotlin || Lang == Lang::Swift;
	// 固定の語定義を確定した時に，複合ノードの照合の上限を１度求める
	for(size_t Idx = 0; Idx < Rules.Words.size(); ++Idx) for(const std::string_view Spelling : Rules.Words[Idx]) {
		Rules.WordMaxLengths[Idx] = std::max(Rules.WordMaxLengths[Idx], Spelling.size());
	}
	Rules.CanContinueWithCall = Lang == Lang::Kotlin;
	Rules.CanContinueWithMember = Lang == Lang::Swift;
	Rules.CanOmitTrailingSemicolon = Lang == Lang::Go || Lang == Lang::Kotlin || Lang == Lang::Swift;
	Rules.HasDirectivePrologue = Lang.IsJsTs();
	Reading.RepeatedStmtEnd = Lang == Lang::Swift ? StmtEndRun::None : Lang == Lang::Kotlin ? StmtEndRun::Spaced : StmtEndRun::Any;
	Reading.CanAdjoinRootDefs = Lang == Lang::Kotlin;
	Rules.IsWhitespaceSemantic = Lang == Lang::CSS;
	Reading.CanMisreadSelectorCommentBoundary = Lang == Lang::CSS;
	Rules.HasDeferredLiteralBodies = std::ranges::any_of(
		Kinds,
		[](const Core::KindDef &Def) -> bool {
			return Def.Roles.test(static_cast<size_t>(Core::Role::DeferredLiteralStart));
		}
	);
	Rules.HasLineDirectives = Lang.IsCFamily();
	Rules.HasBlockFreeDirectives = Lang == Lang::CSharp;
	Rules.HasTightOperators = Lang == Lang::Swift;
	Rules.HasAutomaticLineTerminator = Lang == Lang::Go;
	Rules.CanAttachTopLevelSemicolon = Lang == Lang::Rust;
	// 解析用の本文を編集して読み直すパーサーの読違
	Reading.CanMisbindConstructionCallee = IsJs;
	Reading.CanMisreadSoftKeywordCalls = Lang == Lang::Python;
	if(Reading.CanMisreadSoftKeywordCalls) Reading.SoftKeywordCallHead = "type";
	Reading.DoesMisbindEmbeddedBranches = Lang == Lang::PHP;
	Reading.DoesMisbindPostfixOperand = Lang == Lang::Swift;
	Reading.CanMisassociateOperators = Lang == Lang::Swift;
	// 部分整形を始めれないエラーを持つ入力の条件（整形仕様 5.4，エラーの回復が領域の境界を失わせる文法と既知の読違）
	Reading.CanRecoveryRestructureDoc = Lang == Lang::HTML;
	Reading.CanAbsorbVerbatimOnError = std::ranges::any_of(
		Kinds,
		[](const Core::KindDef &Def) -> bool {
			return Def.Roles.test(static_cast<size_t>(Core::Role::HeredocBody));
		}
	);
	Reading.VerbatimStart = Lang == Lang::PHP ? "<<<" : "";
	Reading.CanMisreadCustomProperties = Lang == Lang::CSS;
	Reading.CanAbsorbRulesIntoValComments = Lang == Lang::CSS;
	Reading.CanMisreadRuleArgs = Lang.IsScss;
	Reading.UrlFunctionHead = Lang == Lang::CSS ? "url(" : "";
	Reading.BoolNameHeader = Lang.IsCFamily() ? "<stdbool.h>" : "";
	Reading.CustomPropertyHead = Lang == Lang::CSS ? "--" : "";
	if(Lang == Lang::HTML || Lang == Lang::CSS) Reading.ServerTags = {{"<%", "%>"}, {"<?", "?>"}, {"{%", "%}"}, {"{{", "}}"}};
	if(Lang == Lang::CSS) Reading.ModuleClauseWords = {"as", "hide", "show"};
	Reading.PropertySeparator = Lang == Lang::CSS ? ":" : "";
	// 引用毎の終端・エスケープ・補間の登録（複数引用符は通常引用より前に照合する）
	if(Lang == Lang::Python) {
		Reading.Literals.push_back({.Open = "\"\"\"", .Close = "\"\"\"", .CanCrossLine = true});
		Reading.Literals.push_back({.Open = "'''", .Close = "'''", .CanCrossLine = true});
	} else if(Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Kotlin || Lang == Lang::Swift) {
		Reading.Literals.push_back(
			{
				.Open = "\"\"\"",
				.Close = "\"\"\"",
				.Escape = Lang == Lang::Kotlin || Lang == Lang::CSharp ? "" : "\\",
				.Delimiter = Lang == Lang::CSharp ? LiteralDelimiter::Repeated : LiteralDelimiter::Fixed,
				.CanCrossLine = true
			}
		);
	}
	Reading.Literals.push_back(
		{
			.Open = "\"",
			.Close = "\"",
			.Escape = Lang == Lang::HTML ? "" : "\\",
			.CanCrossLine = Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::HTML || Lang == Lang::Rust
		}
	);
	if(Lang != Lang::Swift && Lang != Lang::JSON) {
		Reading.Literals.push_back(
			{
				.Open = "'",
				.Close = "'",
				.Escape = Lang == Lang::HTML ? "" : "\\",
				.CanCrossLine = Lang == Lang::PHP || Lang == Lang::Ruby || Lang == Lang::HTML
			}
		);
	}
	if(Lang.IsJsTs() || Lang == Lang::Go || Lang == Lang::Ruby) {
		Reading.Literals.push_back({.Open = "`", .Close = "`", .Escape = Lang == Lang::Go ? "" : "\\", .CanCrossLine = true});
	}
	if(Lang == Lang::PHP) {
		Reading.Literals.push_back(
			{.Open = "<<<", .Close = "'", .Escape = "", .Delimiter = LiteralDelimiter::LineWord, .CanCrossLine = true}
		);
		Reading.Literals.push_back({.Open = "<<<", .Close = "\"", .Delimiter = LiteralDelimiter::LineWord, .CanCrossLine = true});
		Reading.Literals.push_back({.Open = "<<<", .Close = "", .Delimiter = LiteralDelimiter::LineWord, .CanCrossLine = true});
	} else if(Lang == Lang::Ruby) {
		// 同じ開きでは，語を囲む引用符の在る規則を裸の語より先に登録する
		for(const std::string_view Head : {"<<~", "<<-", "<<"}) for(const std::string_view Quote : {"'", "\"", "`", ""}) {
			Reading.Literals.push_back(
				{
					.Open = Head,
					.Close = Quote,
					.Escape = Quote == "'" ? "" : "\\",
					.Delimiter = LiteralDelimiter::LineWord,
					.CanCrossLine = true
				}
			);
		}
		for(const std::string_view Head : {"%q", "%w", "%i", "%s", "%Q", "%W", "%I", "%r", "%x", "%"}) {
			Reading.Literals.push_back(
				{.Open = Head, .Close = NestingPairChars, .Delimiter = LiteralDelimiter::Paired, .CanCrossLine = true}
			);
		}
	}
	Reading.CanDropTokensOnRecovery = Lang == Lang::Kotlin;
	Reading.CanTolerateTrailingCommaError = Lang == Lang::JSON;
	Reading.HasSingleRootVal = Lang == Lang::JSON;
	// 文法にトークンの無い予約語 (JLS 3.9)
	if(Lang == Lang::Java) Reading.RejectedIdentifiers = {"const", "goto"};
	Reading.HasStrictStrEscapes = Lang == Lang::JSON;
	Reading.ShouldHaveFractionDigits = Lang == Lang::JSON;
	Reading.CanQuoteNul = Lang.IsJsTs();
	Reading.CanCommentNul =
	Lang.IsCFamily() || Lang == Lang::Java || Lang == Lang::Kotlin || Lang == Lang::Swift || Lang == Lang::PHP || Lang.IsJsTs() ||
	Lang == Lang::Ruby || Lang == Lang::CSS;
	Reading.CanAcceptArrowOperand = Lang.IsJsTs();
	Reading.CanAcceptContinuationComment = Lang == Lang::Python;
	Reading.CanAcceptStmtLineBreak = Lang == Lang::Python;
	Reading.CanAcceptVerticalTabSpace =
	Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Kotlin || Lang == Lang::PHP || Lang == Lang::Python ||
	Lang == Lang::JSON || Lang == Lang::CSS;
	Reading.CanAcceptFormFeedSpace = Lang == Lang::Go || Lang == Lang::PHP || Lang == Lang::JSON;
	Reading.CanAcceptRootEmptyStmt = Lang == Lang::Go;
	Rules.HasNumericUnitAdjacency = Lang == Lang::CSS;
	Rules.HasBareControlHeader =
	Lang == Lang::Go || Lang == Lang::Rust || Lang == Lang::Swift || Lang == Lang::Ruby || Lang == Lang::Python || Lang.IsScss;
	if(Lang == Lang::Python) {
		Rules.LexemeRoleSpellings[Core::Role::TrailingOperatorToken] =
		{"//", "@", "and", "else", "if", "in", "is", "is not", "not in", "or"};
	}
	if(Lang == Lang::Ruby) {
		Rules.LexemeRoleSpellings[Core::Role::LeadingClauseToken] = {"else", "elsif", "end", "ensure", "rescue", "when"};
	}
	if(Lang == Lang::Ruby) Reading.ClauseWords = {"do", "else", "elsif", "end", "ensure", "in", "rescue", "then", "when"};
	if(Lang.IsJsTs()) {
		Reading.SeparatingModifiers = {"async"};
		if(Lang == Lang::TypeScript) {
			Reading.SeparatingModifiers =
			{"abstract", "accessor", "async", "declare", "override", "private", "protected", "public", "readonly"};
		}
		Reading.JoiningModifiers = {"static"};
		Reading.AccessorModifiers = {"get", "set"};
	}
	if(Lang == Lang::Go) Rules.LexemeRoleSpellings[Core::Role::LeadingClauseToken] = {"case", "default"};
	if(Lang.IsCFamily() || Lang == Lang::CSharp) {
		Reading.CondEndDirective = "endif";
		Reading.CondDirectives =
		Lang == Lang::CSharp ? std::vector<std::string_view>{"if"} : std::vector<std::string_view>{"if", "ifdef", "ifndef"};
		Reading.CondAlternativeDirectives = Lang == Lang::CSharp ?
		std::vector<std::string_view>{"elif", "else"} :
		std::vector<std::string_view>{"elif", "elifdef", "elifndef", "else"};
	}
	if(Lang.IsCFamily()) {
		Reading.DefDirective = "define";
		Reading.UndefinitionDirective = "undef";
		Reading.InclusionDirectives = {"import", "include_next"};
		Reading.LinkageHead = "extern";
		Reading.LinkageClose = "}";
		Reading.LinkageMarkerDirective = "#pragma ";
		Reading.RawStrPrefixes = {"LR", "R", "UR", "u8R", "uR"};
		if(Lang == Lang::Cpp) Reading.MacroRawStrPrefixes = Reading.RawStrPrefixes;
		if(Lang == Lang::C) {
			Reading.UncertainRawStrPrefixes = Reading.RawStrPrefixes;
			Reading.UncertainRawStrLang = Lang::Cpp;
		}
		Reading.VariadicParam = "__VA_ARGS__";
		Reading.StmtWords = {"break", "continue", "do", "for", "goto", "if", "return", "switch", "while"};
		Reading.InvariantCondNames = {"__cplusplus", "defined"};
		Reading.PrefixOperators = {"!", "&", "*", "+", "-", "alignof", "sizeof", "~"};
		if(Lang == Lang::C) Reading.PrefixOperators.insert("_Alignof");
		else Reading.PrefixOperators.insert({"bitand", "co_await", "compl", "new", "not"});
		// 最長一致を優先し，同じ長さの前処理トークンは文字コード順
		Reading.CondPunctuators = {
			"%:%:",
			"->*",
			"...",
			"<<=",
			"<=>",
			">>=",
			"!=",
			"##",
			"%:",
			"%=",
			"%>",
			"&&",
			"&=",
			"*=",
			"++",
			"+=",
			"--",
			"-=",
			"->",
			".*",
			"/=",
			"::",
			":>",
			"<%",
			"<:",
			"<<",
			"<=",
			"==",
			">=",
			">>",
			"^=",
			"|=",
			"||"
		};
		Reading.HeaderNameDirectives = {"import", "include", "include_next"};
		Reading.ParsedDirectives =
		{"elif", "elifdef", "elifndef", "else", "endif", "if", "ifdef", "ifndef", "import", "include", "include_next"};
	}
	Rules.OperatorPrec = {
		{"!=", 9},
		{"!==", 9},
		{"!in", 10},
		{"!is", 10},
		{"!~", 9},
		{"%", 13},
		{"&", 8},
		{"&&", 5},
		{"&^", 13},
		{"*", 13},
		{"**", 15},
		{"+", 12},
		{"-", 12},
		{"..", 10},
		{"...", 10},
		{"..<", 10},
		{"..=", 10},
		{"/", 13},
		{"//", 13},
		{":", 2},
		{"<", 10},
		{"<<", 11},
		{"<=", 10},
		{"<=>", 9},
		{"==", 9},
		{"===", 9},
		{"=~", 9},
		{">", 10},
		{">=", 10},
		{">>", 11},
		{">>>", 11},
		{"?", 2},
		{"?:", 3},
		{"??", 3},
		{"@", 13},
		{"^", 7},
		{"and", 5},
		{"as", 10},
		{"as?", 10},
		{"in", 10},
		{"instanceof", 10},
		{"is", 10},
		{"is not", 10},
		{"not in", 10},
		{"not_eq", 9},
		{"or", 4},
		{"rescue", 3},
		{"satisfies", 10},
		{"|", 6},
		{"||", 4}
	};
	// JavaScript と TypeScript の展開は範囲の演算でなく，PHP の連結は比較より強くシフトより弱い
	if(Lang.IsJsTs()) Rules.OperatorPrec.erase("...");
	if(IsPhp) Rules.OperatorPrec.emplace(".", 11);
	Rules.CmpOperators = {"!=", "!==", "!~", "<", "<=", "<=>", "==", "===", "=~", ">", ">="};
	for(std::pair<const std::string_view, int> &Entry : Rules.OperatorPrec) {
		const std::string_view Operator = Entry.first;
		int &Prec = Entry.second;
		// ノード毎の文法の種別の補正
		const auto Correct = [&] -> int {
			// 言語毎の演算子の優先順位の取得
			switch(Lang.Id) {
			case Lang::CSharp:
				// C# の `switch`・`with` より強く単項より弱い範囲の返戻
				if(Operator == "..") return 15;
				break;
			case Lang::Kotlin:
				// Kotlin の範囲・中置関数・エルビス・型判定・比較の順の返戻
				if(Operator == "as" || Operator == "as?") return 14;
				if(Operator == ".." || Operator == "..<") return 11;
				if(Operator == "?:") return 9;
				if(Operator == "in" || Operator == "!in" || Operator == "is" || Operator == "!is") return 8;
				if(Operator == "<" || Operator == ">" || Operator == "<=" || Operator == ">=") return 7;
				if(Operator == "==" || Operator == "!=" || Operator == "===" || Operator == "!==") return 6;
				break;
			case Lang::Go:
				// Go の `<<` / `>>` / `&` / `&^` の乗除格，`|` / `^` の加減格，比較の同格の左結合の返戻
				if(Operator == "<<" || Operator == ">>" || Operator == "&") return 13;
				if(Operator == "|" || Operator == "^") return 12;
				if(Rules.CmpOperators.contains(Operator)) return 10;
				break;
			case Lang::Swift:
				// Swift の << >> の乗除より上で前置単項より下，& の乗除格，| ^ の加減格，比較の加減より下の返戻
				if(Operator == "<<" || Operator == ">>") return 14;
				if(Operator == "&") return 13;
				if(Operator == "|" || Operator == "^") return 12;
				if(Rules.CmpOperators.contains(Operator)) return 7;
				if(Operator == "??") return 8;
				if(Operator == "as" || Operator == "as?" || Operator == "is") return 9;
				break;
			case Lang::Rust:
			case Lang::Python:
				// 比較より上のビット演算と，Rust の前置・乗除間の `as`，論理・代入間の範囲の返戻
				if(Operator == "as" && Lang == Lang::Rust) return 14;
				if((Operator == ".." || Operator == "..=") && Lang == Lang::Rust) return 3;
				if(Operator == "&") return 10;
				if(Operator == "^") return 9;
				if(Operator == "|") return 8;
				if(
					Rules.CmpOperators.contains(Operator) || Operator == "is" || Operator == "in" || Operator == "is not" || Operator == "not in"
				) return 7;
				break;
			case Lang::PHP:
				// 連結と累乗の間のシフト・加減・乗除の優先順位の返戻
				if(Prec > 10 && Prec < 14 && Operator != ".") return Prec + 1;
				// PHP の `or`＜`xor`＜`and`＜代入は数値空間に３段を収めれない為，優先度不明の０として内外の括弧を保護する事の返戻
				if(Operator == "and" || Operator == "or" || Operator == "xor") return 0;
				break;
			case Lang::Ruby:
				// Ruby の `|`，`^`，比較，論理演算の順と，`|`，`^` より強い `&` を挟んで１段ずつ上げたシフト以上の返戻
				if(Operator == "&") return 11;
				if(Operator == "|" || Operator == "^") return 10;
				if(Operator == "<" || Operator == "<=" || Operator == ">" || Operator == ">=") return 9;
				if(Rules.CmpOperators.contains(Operator)) return 8;
				if(Operator == "&&") return 7;
				if(Operator == "||") return 6;
				if(Operator == ".." || Operator == "...") return 5;
				if(Operator == "?" || Operator == ":") return 4;
				if(Operator == "and" || Operator == "or") return 1;
				if(Prec > 10 && Prec < 14) return Prec + 1;
				break;
			case Lang::Cpp:
				// 大小の比較とシフトの間の三方比較と，C++ に無い `??` の段へ詰めた其れより弱い二項演算の返戻
				if(Operator == "<=>") return 10;
				if(Prec > 3 && Prec < 11) return Prec - 1;
				break;
			}
			// 共通の優先順位の返戻
			return Prec;
		};
		Prec = Correct();
	}
	if(Lang == Lang::Cpp) {
		// C++ のメンバーへのポインターの演算子は，乗除より強く前置単項より弱い
		Rules.OperatorPrec.insert({{"->*", 14}, {".*", 14}});
		// 代替トークンは，記号で綴る同じ演算子と同じ優先順位を持つ
		for(const auto &[Word, Symbol] : {std::pair("bitand", "&"), std::pair("bitor", "|"), std::pair("xor", "^")}) {
			Rules.OperatorPrec[Word] = Rules.OperatorPrec.at(Symbol);
		}
	}
	if(Lang == Lang::Python) Reading.MisboundBinaryOperators = {"&", "^"};
	if(Lang == Lang::Swift) {
		Reading.MisboundBinaryOperators = {"&"};
		Reading.InfixDeclarationWord = "infix";
		Reading.DefaultPrecedenceGroup = "DefaultPrecedence";
		Reading.PrecedenceAssignmentWord = "assignment";
		Reading.PrecedenceAssociativityWord = "associativity";
		Reading.PrecedenceHigherWord = "higherThan";
		Reading.PrecedenceLowerWord = "lowerThan";
		Reading.PrecedenceAssociativities = {{"left", -1}, {"none", 0}, {"right", 1}};
		// 改行を跨いで宣言へ続く語の記号をスキャナーと共有する
		for(size_t Idx = 0; const char *const Word = tree_sitter_swift_declaration_word(Idx); ++Idx) {
			const uint32_t Length = static_cast<uint32_t>(std::char_traits<char>::length(Word));
			if(const TSSymbol Symbol = ts_language_symbol_for_name(Grammar, Word, Length, false)) {
				Kinds[Symbol].Roles.set(static_cast<size_t>(Core::Role::Modifier));
			}
		}
		// 演算子の宣言と優先順位の記号の取得
		const auto NamedSymbol = [Grammar](const std::string_view Name) -> TSSymbol {
			// 名前付記号の返戻
			return ts_language_symbol_for_name(Grammar, Name.data(), static_cast<uint32_t>(Name.size()), true);
		};
		Reading.OperatorDeclarationSymbol = NamedSymbol("operator_declaration");
		Reading.PrecedenceGroupSymbol = NamedSymbol("precedence_group_declaration");
		Reading.PrecedenceAttributeSymbol = NamedSymbol("precedence_group_attribute");
		Reading.PrecedenceGroups = {
			{"AdditionPrecedence", 12},
			{"AssignmentPrecedence", 1},
			{"BitwiseShiftPrecedence", 14},
			{"CastingPrecedence", 9},
			{"ComparisonPrecedence", 7},
			{"LogicalConjunctionPrecedence", 5},
			{"LogicalDisjunctionPrecedence", 4},
			{"MultiplicationPrecedence", 13},
			{"NilCoalescingPrecedence", 8},
			{"RangeFormationPrecedence", 10},
			{"TernaryPrecedence", 2}
		};
		Rules.OperatorPrec.emplace("as!", 9);
		Rules.OperatorPrec.emplace("&<<", 14);
		Rules.OperatorPrec.emplace("&>>", 14);
		Rules.OperatorPrec.emplace("&*", 13);
		Rules.OperatorPrec.emplace("&+", 12);
		Rules.OperatorPrec.emplace("&-", 12);
		Rules.OperatorPrec["..."] = 10;
		Rules.OperatorPrec["..<"] = 10;
		Rules.OperatorPrec["=="] = 7;
		Rules.OperatorPrec["!="] = 7;
		Rules.OperatorPrec["==="] = 7;
		Rules.OperatorPrec["!=="] = 7;
		Rules.OperatorPrec["~="] = 7;
		Reading.ReassociatedOperators = {
			"!=",
			"!==",
			"%",
			"&",
			"&&",
			"&*",
			"&+",
			"&-",
			"&<<",
			"&>>",
			"*",
			"+",
			"-",
			"...",
			"..<",
			"/",
			"<",
			"<<",
			"<=",
			"==",
			"===",
			">",
			">=",
			">>",
			"??",
			"^",
			"|",
			"||",
			"~="
		};
		Reading.OperatorStandIns = {
			{"!=", "=="},
			{"!==", "!="},
			{"%", "/"},
			{"&", "^"},
			{"*", "/"},
			{"+", "-"},
			{"-", "+"},
			{"/", "*"},
			{"<", ">"},
			{"<<", "^"},
			{"<=", ">"},
			{"==", "!="},
			{"===", "=="},
			{">", "<"},
			{">=", ">"}, // 型変換の後でも型引数の開きへ誤読されない比較の記号
			{">>", "^"},
			{"^", "&"},
			{"|", "^"}
		};
	}
	Rules.AssignmentOperators =
	{"%=", "&&=", "&=", "&^=", "**=", "*=", "+=", "-=", "//=", "/=", "<<=", "=", ">>=", ">>>=", "?\?=", "^=", "|=", "||="};
	for(const std::string_view Operator : Rules.AssignmentOperators) {
		Rules.OperatorPrec.emplace(Operator, Lang == Lang::Ruby ? 2 : 1);
	}
	// 代入の代替トークンも，記号で綴る代入と同じ優先順位を持つ
	if(Lang == Lang::Cpp) for(const std::string_view Operator : {"and_eq", "or_eq", "xor_eq"}) {
		Rules.OperatorPrec.emplace(Operator, Rules.OperatorPrec.at("="));
	}
	if(Lang == Lang::Rust) Reading.MisboundBinaryOperators = Rules.AssignmentOperators;
	if(Lang != Lang::Rust && Lang != Lang::Ruby && Lang != Lang::Python && Lang != Lang::CSS) {
		Rules.FusedPrefixPairs = {"&&", "++", "--"};
	}
	// SCSS の `--` は名前の始まりと読まれる
	if(Lang.IsScss) Rules.FusedPrefixPairs.insert("--");
	if(Lang == Lang::Ruby) Rules.FusedPrefixPairs.insert({"!~", "&."});
	if(Lang == Lang::Kotlin) {
		Rules.FusedPrefixPairs.insert("!!");
		Rules.SeparablePrefixPairs.insert("!!");
	}
	Rules.FusedRangePairs = {".."};
	Rules.OperatorFusionChars = "!%&*+-/:<=>?^|~";
	Rules.AssignmentFusionBefore = ".:<>!=+-*/%&|^?~";
	Rules.AssignmentFusionAfter = "=>~";
	Rules.AttachedOperatorPrefixChars = Lang == Lang::CSS ? "" : "?!";
	Rules.PrefixFormInfixChars = Lang == Lang::CSS ? "+-" : "";
	// CSS Values の数式と Sass の計算の加減算は両側に空白を要する（片側でも密着した `+`，`-` は加減算でない）
	Rules.SpacedInfixChars = Lang == Lang::CSS ? "+-" : "";
	Rules.InterpolationSeparatorChars = Lang.IsScss ? "-/" : "";
	// CSS Values の数式の関数（Sass は其の呼出を計算として評価する，Sass の言語仕様の `FunctionCall`）
	if(Lang == Lang::CSS) {
		Rules.SpacedInfixCallees = {
			"acos",
			"asin",
			"atan",
			"atan2",
			"calc",
			"calc-size",
			"clamp",
			"cos",
			"exp",
			"hypot",
			"log",
			"mod",
			"pow",
			"rem",
			"sign",
			"sin",
			"sqrt",
			"tan"
		};
		// Sass は同じ名前の関数を持つ物を，実引数が全て計算に安全な時だけ計算として評価する
		(Lang.IsScss ? Rules.SafeArgSpacedInfixCallees : Rules.SpacedInfixCallees).insert({"abs", "max", "min", "round"});
		// ベンダー接頭辞付の `calc` は中身を CSS の値として読む特別な関数（Sass の言語仕様の `SpecialFunctionExpression`）
		Rules.VendorPrefixedSpacedInfixCallee = "calc";
		// ベンダー接頭辞は `-` と，`-` で始まらない識別子と `-`（Dart Sass の `unvendor`）
		Rules.VendorPrefixMark = '-';
		// 識別子の `\` は後の１〜６桁の１６進数のコードポイントか，後の字其の物を表す（CSS Syntax の escape，Dart Sass はデコードした名前で色を引く）
		Rules.IdentifierEscapeChar = '\\';
	}
	// 加減算の字の読みが計算の中と外で異なる文法と，計算に安全な値（Sass の言語仕様の calculation-safe）
	if(Lang.IsScss) {
		Rules.HasSpacedInfixScope = true;
		// 真偽値・空の値と，名前付の色（Dart Sass の `colorsByName`）は計算に安全でない値
		Rules.CalculationUnsafeWords = {"false", "null", "true"};
		Rules.ColorNames = {
			"aliceblue",
			"antiquewhite",
			"aqua",
			"aquamarine",
			"azure",
			"beige",
			"bisque",
			"black",
			"blanchedalmond",
			"blue",
			"blueviolet",
			"brown",
			"burlywood",
			"cadetblue",
			"chartreuse",
			"chocolate",
			"coral",
			"cornflowerblue",
			"cornsilk",
			"crimson",
			"cyan",
			"darkblue",
			"darkcyan",
			"darkgoldenrod",
			"darkgray",
			"darkgreen",
			"darkgrey",
			"darkkhaki",
			"darkmagenta",
			"darkolivegreen",
			"darkorange",
			"darkorchid",
			"darkred",
			"darksalmon",
			"darkseagreen",
			"darkslateblue",
			"darkslategray",
			"darkslategrey",
			"darkturquoise",
			"darkviolet",
			"deeppink",
			"deepskyblue",
			"dimgray",
			"dimgrey",
			"dodgerblue",
			"firebrick",
			"floralwhite",
			"forestgreen",
			"fuchsia",
			"gainsboro",
			"ghostwhite",
			"gold",
			"goldenrod",
			"gray",
			"green",
			"greenyellow",
			"grey",
			"honeydew",
			"hotpink",
			"indianred",
			"indigo",
			"ivory",
			"khaki",
			"lavender",
			"lavenderblush",
			"lawngreen",
			"lemonchiffon",
			"lightblue",
			"lightcoral",
			"lightcyan",
			"lightgoldenrodyellow",
			"lightgray",
			"lightgreen",
			"lightgrey",
			"lightpink",
			"lightsalmon",
			"lightseagreen",
			"lightskyblue",
			"lightslategray",
			"lightslategrey",
			"lightsteelblue",
			"lightyellow",
			"lime",
			"limegreen",
			"linen",
			"magenta",
			"maroon",
			"mediumaquamarine",
			"mediumblue",
			"mediumorchid",
			"mediumpurple",
			"mediumseagreen",
			"mediumslateblue",
			"mediumspringgreen",
			"mediumturquoise",
			"mediumvioletred",
			"midnightblue",
			"mintcream",
			"mistyrose",
			"moccasin",
			"navajowhite",
			"navy",
			"oldlace",
			"olive",
			"olivedrab",
			"orange",
			"orangered",
			"orchid",
			"palegoldenrod",
			"palegreen",
			"paleturquoise",
			"palevioletred",
			"papayawhip",
			"peachpuff",
			"peru",
			"pink",
			"plum",
			"powderblue",
			"purple",
			"rebeccapurple",
			"red",
			"rosybrown",
			"royalblue",
			"saddlebrown",
			"salmon",
			"sandybrown",
			"seagreen",
			"seashell",
			"sienna",
			"silver",
			"skyblue",
			"slateblue",
			"slategray",
			"slategrey",
			"snow",
			"springgreen",
			"steelblue",
			"tan",
			"teal",
			"thistle",
			"tomato",
			"transparent",
			"turquoise",
			"violet",
			"wheat",
			"white",
			"whitesmoke",
			"yellow",
			"yellowgreen"
		};
		// `!`，`#` で始まる値，Unicode の範囲と引用符の無い `url(` の値（Dart Sass の `IsCalculationSafeVisitor`）
		Rules.CalculationUnsafeTextMarks = {{0, '!'}, {0, '#'}, {1, '+'}, {3, '('}};
		// 引用符・`$`・括弧を含む実引数は式として読み，其の他を引用符の無い URL とする（Dart Sass の `_tryUrlContents`）
		Rules.UnquotedUrlExcludedChars = "\"$'()";
		Rules.CalculationOperatorChars = "*+-/";
		// 計算の加減算の前後の空白の検査はコメントの端を空白と同じに読む（Dart Sass の評価処理）
		Rules.DoesCommentSeparateSpacedInfix = true;
		// 被演算子の後の `-`，`+` は前が空白の時だけ数値の符号と読み，前がコメントの端なら加減算と読む（Dart Sass の `expression`）
		Rules.DoesSpaceSetSignReading = true;
	}
	Reading.MisparsedCmpLeadChars = "=>";
	Rules.OpenRangeClosers = Lang == Lang::Ruby ? ")]}," : ")]},;";
	Rules.RequiredValParenPrecs = Lang == Lang::Ruby ? std::unordered_set<int>{1} : std::unordered_set<int>{};
	Rules.SignsOverPower = [&] -> decltype(Rules.SignsOverPower) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Python:
			return "-+~";
		case Lang::Ruby:
			return "-";
		default:
			return "";
		}
	}();
	Rules.PowerPrec = Lang == Lang::Python || Lang.IsJsTs() || Lang == Lang::PHP || Lang == Lang::Ruby ? 15 : -1;
	Rules.FoldOperandPrec = Lang == Lang::Cpp ? 16 : 0;
	Rules.TypeTestOperandPrec = Lang == Lang::PHP ? 14 : 0;
	Rules.AssignmentPrec = Lang == Lang::Ruby ? 2 : 1;
	Rules.ConditionalPrec = Lang == Lang::Ruby ? 4 : 2;
	// 区切に挟まれた枝は代入の式を取り，末尾の枝は C，Java，Swift の文法だけが条件演算より弱い式を取らない（条件を枝の間に置く Python は何れも取らない）
	Rules.TrueBranchPrec = Lang == Lang::Python ? Rules.ConditionalPrec : Rules.AssignmentPrec;
	Rules.FalseBranchPrec = Lang == Lang::Cpp || Lang == Lang::CSharp || Lang == Lang::PHP || Lang.IsJsTs() || Lang == Lang::Ruby ?
	Rules.AssignmentPrec :
	Rules.ConditionalPrec;
	if(Lang == Lang::Swift) Rules.DeclModifierArgs = {"nonsending", "safe", "unsafe"};
	// C++ は `new` の型の後の宣言子（ポインター・参照・配列の長さ）の記号
	Rules.TypeContinuationTokens = Lang.IsJsTs() ? std::unordered_set<std::string_view>{"&", "?", "|"} : Lang == Lang::Swift ?
	std::unordered_set<std::string_view>{"&"} :
	Lang == Lang::Cpp ? std::unordered_set<std::string_view>{"&", "&&", "*", "["} : std::unordered_set<std::string_view>{};
	// C++ は型引数に式を取る
	if(Lang == Lang::Cpp) {
		Rules.TypeArgOperatorTokens = {
			"!=",
			"%",
			"&",
			"&&",
			"*",
			"+",
			"++",
			"-",
			"--",
			"->*",
			".*",
			"/",
			":",
			"<<",
			"<=",
			"<=>",
			"=",
			"==",
			">=",
			"?",
			"^",
			"new",
			"sizeof",
			"|",
			"||"
		};
	}
	// 比較の `<` と `>` の間に在っても型引数の並びと読まれ得る記号と語（C++ は定数式の実引数の呼出の括弧を，C# は処理系が型の一部と読む `ref` を，Kotlin は処理系が括弧の中で閉じの欠けた並びの開きと読む `<` と，直後の括弧迄を型の修飾と読む語を含む）
	Rules.TypeArgPartTokens = Lang == Lang::TypeScript ?
	std::unordered_set<std::string_view>{"!", "&", ")", ",", "-", ".", ":", "=>", "[", "]", "typeof", "{", "|", "}"} :
	Lang == Lang::Cpp ?
	std::unordered_set<std::string_view>{"!", "(", ")", "*", ",", "-", "->", ".", "::", "[", "]", "~"} :
	Lang == Lang::CSharp ? std::unordered_set<std::string_view>{")", ",", ".", "::", "[", "]", "ref"} : Lang == Lang::Kotlin ?
	std::unordered_set<std::string_view>{")", ",", ".", "<", "context", "out", "suspend"} :
	Lang == Lang::Swift ?
	std::unordered_set<std::string_view>{"!", "&", ")", ",", ".", ":", "?", "[", "]"} :
	std::unordered_set<std::string_view>{};
	// Kotlin と Swift の型はリテラルを含まない（Swift は整数を型引数に取る）
	if(Lang == Lang::Kotlin) Rules.TypeArgLeafRoles = {Core::Role::IdentifierLeafLike};
	else if(Lang == Lang::Swift) Rules.TypeArgLeafRoles = {Core::Role::IdentifierLeafLike, Core::Role::NumLiteral};
	// Kotlin の処理系は，`<` の後を型の並びと読めて `>` で閉じれば，後続に依らず型引数とする
	Rules.HasContentOnlyTypeArgs = Lang == Lang::Kotlin;
	// C# の文法の曖昧さの解消で型引数の並びを保たせる後続（C# 言語仕様 6.2.5）
	if(Lang == Lang::CSharp) {
		Rules.TypeArgRetainingTokens =
		{"!=", "&", "&&", "(", ")", ",", ".", ":", ";", "<", "<=", "==", "=>", ">=", "?", "[", "]", "^", "as", "is", "|", "||", "}"};
	}
	// Swift の処理系が式の型引数の並びを保たせる後続
	if(Lang == Lang::Swift) Rules.TypeArgRetainingTokens = {"!", "&", "(", ")", ",", ".", ":", ";", "[", "]", "{", "}"};
	Rules.NonAssocPrecs = [&] -> decltype(Rules.NonAssocPrecs) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Rust:
		case Lang::Python:
			return std::unordered_set<int>{7};
		case Lang::Swift:
			return std::unordered_set<int>{7, 10, 14};
		case Lang::Ruby:
			return std::unordered_set<int>{5, 8};
		case Lang::PHP:
			return std::unordered_set<int>{9, 10};
		default:
			return std::unordered_set<int>{};
		}
	}();
	Rules.RightAssocPrecs = [&] -> decltype(Rules.RightAssocPrecs) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::CSharp:
			return std::unordered_set<int>{1, 2, 3};
		case Lang::Swift:
			return std::unordered_set<int>{1, 2, 8};
		case Lang::PHP:
			return std::unordered_set<int>{1, 2, 3};
		case Lang::Ruby:
			return std::unordered_set<int>{2, 4};
		default:
			return std::unordered_set<int>{1, 2};
		}
	}();
	if(Lang.IsJsTs() || Lang == Lang::Cpp) {
		Rules.ProtectedPrecPairs.emplace_back(9, 11);
		Rules.ProtectedPrecPairs.emplace_back(10, 11);
	}
	if(Lang == Lang::Cpp) Rules.ProtectedPrecPairs.emplace_back(8, 11);
	if(Lang.IsJsTs()) for(const int Prec : {4, 5}) {
		Rules.ProtectedPrecPairs.emplace_back(3, Prec);
		Rules.ProtectedPrecPairs.emplace_back(Prec, 3);
	}
	// 宣言と式のノード種別の参照
	// 各文法は式の括弧の種別を何れか１つだけ持つ
	for(const std::string_view Name : {"parenthesized_expression", "parenthesized_statements", "parenthesized_value"}) {
		if(!Rules.ExprParenDef.Def) Rules.ExprParenDef.Def = Find(Name, true);
	}
	Rules.HasBackwardBindingTypeAnnotation = Lang == Lang::Swift;
	Rules.HasReassignableLexicalKeyword = Lang.IsJsTs();
	Rules.ShouldPreserveBindingTypes = IsTs;
	Rules.AreFunctionNamesCaseInsensitive = IsPhp;
	// 文法が予約語を大小を区別しない綴りで読む言語と，ディレクティブの `#` と名前の間に空白を許す言語
	Rules.AreKeywordsCaseInsensitive = IsPhp || Lang == Lang::CSS;
	Rules.SpaceableDirectiveMark = Lang.IsCFamily() || Lang == Lang::CSharp ? '#' : '\0';
	Rules.HasNamespaceFunctionImports = IsPhp;
	if(IsPhp) {
		Rules.ImportPathSeparator = "\\";
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Path);
	}
	Rules.ShouldNormalizeIdentifierNfkc = Lang == Lang::Python;
	Rules.HasFunctionLocalBindings = Lang == Lang::Python;
	Rules.HasBindingIdentity =
	Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Rust ||
	Lang == Lang::Kotlin || Lang == Lang::Swift || Lang == Lang::PHP || Lang.IsJsTs() || Lang == Lang::Ruby || Lang == Lang::Python;
	if(Rules.HasBindingIdentity) {
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Name);
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Body);
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Params);
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Val);
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Type);
	}
	Rules.HasOrderedBindings =
	Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Go || Lang == Lang::Rust ||
	Lang == Lang::Kotlin || Lang == Lang::Swift;
	Rules.HasFixedVarTypes = Rules.HasOrderedBindings; // 変数の型を宣言で定める言語の集合は，宣言の順に名前が見える言語の集合に等しい
	Rules.HasBindingInInitializer =
	Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang == Lang::Swift || Lang == Lang::PHP ||
	Lang == Lang::Ruby;
	Rules.HasBareBindingParams = Lang == Lang::Java || Lang == Lang::Rust;
	Rules.HasOrderedBindingShadow = Lang == Lang::Rust;
	Rules.HasMemberBindingReceiver = Lang == Lang::Kotlin || Lang == Lang::Java;
	Rules.HasLocalBindingPriority = Lang == Lang::Kotlin;
	if(Lang.IsJsTs()) Rules.ImplicitFunctionBinding = "arguments";
	if(Lang == Lang::Kotlin) {
		Rules.ImplicitBindingParam = "it";
		Rules.BindingNameQuote = "`";
	}
	Rules.CanMutateBase = Lang == Lang::Rust;
	Rules.ShouldRemoveMutableMarker = Lang == Lang::Rust;
	Reading.IdentifierRawPrefix = [&] -> decltype(Reading.IdentifierRawPrefix) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Rust:
			return "r#";
		case Lang::CSharp:
			return "@";
		default:
			return "";
		}
	}();
	Reading.IdentifierQuote = Lang == Lang::Kotlin || Lang == Lang::Swift ? "`" : "";
	Reading.LabelPrefix = Lang == Lang::Rust ? "'" : "";
	Reading.LabelDefSuffix = [&] -> decltype(Reading.LabelDefSuffix) {
		// 対象の値に対応する設定の選択
		switch(Lang.Id) {
		case Lang::Kotlin:
			return "@";
		case Lang::Swift:
			return ":";
		default:
			return "";
		}
	}();
	Reading.ShouldDecodeIdentifierEscapes = Lang.IsCFamily() || Lang == Lang::CSharp || Lang == Lang::Java || Lang.IsJsTs();
	Reading.ShouldRestrictBasicIdentifierEscapes = Lang.IsCFamily();
	Reading.ShouldIgnoreIdentifierFormatChars = Lang == Lang::CSharp || Lang == Lang::Java;
	Rules.ShouldPreserveConstantStatus = Lang == Lang::Java;
	Rules.ModifierListDef.Def = Find("modifiers", true);
	AttachForms();
	// 読取規則と種別の固定定義から，投影で詳しく判定する対象だけを１度選ぶ
	ProjectionKinds.reserve(Kinds.size());
	for(const Core::KindDef &Kind : Kinds) {
		const std::string_view Name = GetSymbolName(static_cast<TSSymbol>(ProjectionKinds.size()));
		const bool IsBinary = Kind.Roles.test(static_cast<size_t>(Core::Role::BinaryOperation));
		ProjectionKinds.push_back(
			{
				Lang == Lang::CSharp && Kind.Roles.test(static_cast<size_t>(Core::Role::TypeInferenceInspection)),
				Reading.CanMisreadGenericCalls && IsBinary,
				Reading.CanMisreadTemplateDecls && IsBinary,
				Reading.CanMisreadTemplateArgs && (
					Kind.Roles.test(static_cast<size_t>(Core::Role::MisparsedTemplateHost)) ||
					Kind.Roles.test(static_cast<size_t>(Core::Role::AngleBracketList)) ||
					Kind.Roles.test(static_cast<size_t>(Core::Role::GroupingParen))
				),
				Names::DecodedLiteralPart.HasName(Name),
				Name == "heredoc_body",
				Lang == Lang::Cpp && Name == "field_declaration",
				Lang == Lang::CSharp && (
					Name == "class_declaration" || Name == "enum_declaration" || Name == "interface_declaration" || Name == "record_declaration"
				) || Name == "struct_declaration",
				Lang == Lang::CSS && !Lang.IsScss && Name == "empty_statement",
				Name == "keyframe_block" || Name == "rule_set",
				Name == "at_rule"
			}
		);
		Reading.CanReadContextualTypes = Reading.CanReadContextualTypes || ProjectionKinds.back().CanReadContextualType;
	}
	// 語の意味は文法の固定定義から投影の役割へ対応付け，共通工程へ綴りの比較を持ち込まない
	static constexpr std::pair<Core::Role, Core::Word> KeywordMeanings[] = {
		{Core::Role::AsyncKeyword, Core::Word::AsyncModifier},
		{Core::Role::AwaitKeyword, Core::Word::AwaitName},
		{Core::Role::BaseReceiverKeyword, Core::Word::BaseRef},
		{Core::Role::BlockCloseKeyword, Core::Word::BlockEnd},
		{Core::Role::CaseKeyword, Core::Word::Case},
		{Core::Role::CastKeyword, Core::Word::Cast},
		{Core::Role::ConstantConditionKeyword, Core::Word::ConstantCond},
		{Core::Role::ConstructionKeyword, Core::Word::Construct},
		{Core::Role::DefinitionKeyword, Core::Word::Define},
		{Core::Role::FallthroughKeyword, Core::Word::Fallthrough},
		{Core::Role::FunctionKeyword, Core::Word::FunctionHead},
		{Core::Role::IterationKeyword, Core::Word::In},
		{Core::Role::KeywordWhile, Core::Word::While},
		{Core::Role::LabeledReceiverKeyword, Core::Word::LabeledReceiver},
		{Core::Role::ReadonlyKeyword, Core::Word::ReadonlyModifier},
		{Core::Role::SelfReceiverKeyword, Core::Word::Self},
		{Core::Role::TypeDeclarationKeyword, Core::Word::TypeDecl}
	};
	// 語の照合は入力の固定定義へ集約する
	for(size_t Meaning = 0; Meaning < static_cast<size_t>(Core::Word::Count); ++Meaning) {
		for(const std::string_view Text : Rules.Words[Meaning]) {
			WordTextLimit = std::max(WordTextLimit, Text.size());
			if(!Rules.CaseInsensitiveWords.test(Meaning)) WordMeanings[Text].set(Meaning);
			else {
				std::string Folded(Text);
				for(char &Char : Folded) Char = static_cast<char>(std::tolower(static_cast<unsigned char>(Char)));
				FoldedWordMeanings[std::move(Folded)].set(Meaning);
			}
		}
	}
	// 可視性の語の同一性と優先順は入力側で確定する
	for(const std::string_view Access : Rules.AccessOrder) {
		AccessLimit = std::max(AccessLimit, Access.size());
		for(size_t Start = 0; Start < Access.size();) {
			const size_t End = Access.find(' ', Start);
			if(const std::string_view Token = Access.substr(Start, End - Start); !AccessSymbols.contains(Token)) {
				if(AccessSymbols.size() > 62) throw std::length_error("too many access modifier meanings");
				AccessSymbols.emplace(Token, uint64_t{1} << AccessSymbols.size());
			}
			if(End == std::string_view::npos) break;
			Start = End + 1;
		}
	}
	for(const std::string_view Access : Rules.AccessOrder) Rules.AccessMeanings.push_back(ReadAccessMeaning(Access));
	Rules.ImplicitAccessMeaning = ReadAccessMeaning(Rules.ImplicitAccess);
	Rules.PublicAccessMeaning = ReadAccessMeaning(Rules.GetSpelling(Core::Word::PublicAccess));
	Rules.PrivateAccessMeaning = ReadAccessMeaning(Rules.GetSpelling(Core::Word::PrivateAccess));
	// 静的解析が使う語も，入力時に型・修飾・演算の役割へ確定する
	Rules.LexemeRoleSpellings[Core::Role::MemberTypeOperation] = Rules.MemberTypeModifiers;
	Rules.LexemeRoleSpellings[Core::Role::ExplicitVirtualModifier] =
	{std::begin(LintRules::ExplicitVirtualWords), std::end(LintRules::ExplicitVirtualWords)};
	if(!Rules.MemberStaticWord.empty()) Rules.LexemeRoleSpellings[Core::Role::ModifierStatic] = {Rules.MemberStaticWord};
	Rules.LexemeRoleSpellings[Core::Role::ImmutableTypeQualifier] = {LintRules::ConstQualifier};
	Rules.LexemeRoleSpellings[Core::Role::InstanceStateInvalidModifier] =
	{std::begin(LintRules::InvalidInstanceStateWords), std::end(LintRules::InvalidInstanceStateWords)};
	Rules.LexemeRoleSpellings[Core::Role::MemberClassKeyword] = {"class"};
	Rules.LexemeRoleSpellings[Core::Role::MemberEnumKeyword] = {"enum"};
	Rules.LexemeRoleSpellings[Core::Role::MemberStructKeyword] = {"struct"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierConstantEvaluation] = {"consteval"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierConstantExpression] = {"constexpr"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierConstantInitialization] = {"constinit"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierInline] = {"inline"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierMutable] = {"mutable"};
	Rules.LexemeRoleSpellings[Core::Role::ModifierThreadLocal] = {"thread_local"};
	if(IsSpelling(LintRules::NullWord, Core::Word::NullishVal)) {
		Rules.LexemeRoleSpellings[Core::Role::NullishNull] = {LintRules::NullWord};
	}
	if(IsSpelling(LintRules::UndefinedWord, Core::Word::NullishVal)) {
		Rules.LexemeRoleSpellings[Core::Role::NullishUndefined] = {LintRules::UndefinedWord};
	}
	Rules.LexemeRoleSpellings[Core::Role::VolatileTypeQualifier] = {LintRules::VolatileQualifier};
	Rules.LexemeRoleSpellings[Core::Role::XorAssignmentOperator] = {"^="};
	if(Lang == Lang::Cpp) Rules.LexemeRoleSpellings[Core::Role::XorAssignmentOperator].push_back("xor_eq");
	Rules.LexemeRoleSpellings[Core::Role::XorOperator] =
	{std::begin(LintRules::ExclusiveOrWords), std::end(LintRules::ExclusiveOrWords)};
	if(!Rules.MemberVirtualWord.empty()) Rules.LexemeRoleSpellings[Core::Role::ModifierVirtual] = {Rules.MemberVirtualWord};
	std::unordered_map<std::string_view, Core::RoleSet> LexemeRoles;
	for(const std::pair<Core::Role, Core::Word> &Meaning : KeywordMeanings) {
		Rules.LexemeRoleSpellings[Meaning.first] = Rules.Words[static_cast<size_t>(Meaning.second)];
	}
	for(const std::pair<const Core::Role, std::vector<std::string_view>> &Entry : Rules.LexemeRoleSpellings) {
		for(const std::string_view Lexeme : Entry.second) LexemeRoles[Lexeme].set(static_cast<size_t>(Entry.first));
	}
	// 同じ役割・名前付の性質を持つ記号の種別を共有し，空行比較の値は分離する（共有の候補は同じ役割の集合の定義に限る）
	std::unordered_map<Core::RoleSet, std::vector<const Core::KindDef *>> SharedByRoles;
	KindsBySymbol.reserve(Kinds.size());
	for(const Core::KindDef &Kind : Kinds) {
		std::vector<const Core::KindDef *> &Candidates = SharedByRoles[Kind.Roles];
		if(
			const std::vector<const Core::KindDef *>::const_iterator Found = std::ranges::find_if(
				Candidates,
				[&Kind](const Core::KindDef *const Existing) -> bool {
					// 共有する構文上の性質の一致の返戻
					return Existing->IsNamed == Kind.IsNamed && Existing->CanHoldFields == Kind.CanHoldFields &&
					Existing->Binding == Kind.Binding && Existing->Bindings == Kind.Bindings && Existing->Evaluation == Kind.Evaluation &&
					Existing->TypeBinding == Kind.TypeBinding;
				}
			); Found == Candidates.end()
		) {
			SharedKinds.push_back(Kind);
			Candidates.push_back(&SharedKinds.back());
			KindsBySymbol.push_back(&SharedKinds.back());
		} else KindsBySymbol.push_back(*Found);
	}
	// メソッドの所属でだけ確定する種別も文法の寿命で共有し，投影中には定義を作らない
	for(size_t Symbol = 0; Symbol < KindsBySymbol.size(); ++Symbol) {
		const Core::KindDef *const Base = KindsBySymbol[Symbol];
		if(!Base->Roles.test(static_cast<size_t>(Core::Role::ReturnHintContext)) || ConstructorKinds.contains(Base)) continue;
		Core::KindDef Constructor = *Base;
		Constructor.Roles.set(static_cast<size_t>(Core::Role::MemberConstructor));
		Constructor.Roles.reset(static_cast<size_t>(Core::Role::ReturnHintRequired));
		SharedKinds.push_back(std::move(Constructor));
		ConstructorKinds.emplace(Base, &SharedKinds.back());
		Core::KindDef Returnless = *Base;
		Returnless.Roles.reset(static_cast<size_t>(Core::Role::ReturnHintRequired));
		if(Lang == Lang::PHP) Returnless.Roles.set(static_cast<size_t>(Core::Role::MemberDestructor));
		SharedKinds.push_back(std::move(Returnless));
		ReturnlessKinds.emplace(Base, &SharedKinds.back());
	}
	// 解決した対象の効果を加え，基底と同じ役割を持つ定義を共有する
	const auto RegisterKind =
	[this](const Core::KindDef *const Kind, const std::string_view Lexeme, const Core::RoleSet &Extra, LexemeVariants &Variants) ->
	void {
		// 同じ固定定義の登録済の綴りの照会
		const LexemeVariants::const_iterator Existing = Variants.find(Lexeme);
		// 登録済の種類が要求された役割を持つ場合はコピーと探索を繰り返さない
		if(Existing != Variants.end() && (Existing->second->Roles | Extra) == Existing->second->Roles) return;
		// 基底の固定契約を保ち，語の役割だけを加えた変更不能な定義を所有する
		const Core::KindDef &Base = Existing == Variants.end() ? *Kind : *Existing->second;
		Core::KindDef Fixed = Base;
		Fixed.Roles |= Extra;
		if(Fixed.Roles == Kind->Roles) Variants.insert_or_assign(Lexeme, Kind);
		// 同じ基底と追加の役割を持つ綴りは固定定義を共有する
		else if(
			const LexemeVariants::const_iterator Found = std::ranges::find_if(
				Variants,
				[&Fixed](const std::pair<const std::string_view, const Core::KindDef *> &Entry) -> bool {
					// 同じ基底の固定定義の役割の一致の返戻
					return Entry.second->Roles == Fixed.Roles;
				}
			); Found != Variants.end()
		) Variants.insert_or_assign(Lexeme, Found->second);
		else {
			// 役割を加えた定義の役割の列を作り，共有の種別へ登録する
			Fixed.InitRoleList();
			SharedKinds.push_back(std::move(Fixed));
			Variants.insert_or_assign(Lexeme, &SharedKinds.back());
		}
		// 終了
		return;
	};
	// 解決先を確認する構文だけに，標準対象の効果を加えた変更不能な種別を用意する
	for(const Core::KindDef *const Kind : KindsBySymbol) {
		if(
			BindingKinds.contains(Kind) || !Kind->Roles.test(static_cast<size_t>(Core::Role::MemberDeclCall)) &&
			!Kind->Roles.test(static_cast<size_t>(Core::Role::MemberBindingModifier))
		) continue;
		LexemeVariants &Variants = BindingKinds[Kind];
		for(const std::pair<const std::string_view, Core::RoleSet> &Entry : MemberRoles) {
			RegisterKind(Kind, Entry.first, Entry.second, Variants);
		}
	}
	// 静的解析用の意味は通常の名前・型の葉にも投影し，構文キーワードの適用範囲と分ける
	Core::RoleSet SemanticRoles;
	for(const std::pair<const Core::Role, std::vector<std::string_view>> &Entry : Rules.LexemeRoleSpellings) {
		if(
			Entry.first == Core::Role::TrailingOperatorToken || Entry.first == Core::Role::LeadingClauseToken || std::ranges::any_of(
				KeywordMeanings,
				[&Entry](const std::pair<Core::Role, Core::Word> &Meaning) -> bool {
					// 既存の構文キーワードとして扱う役割かの返戻
					return Entry.first == Meaning.first;
				}
			)
		) continue;
		SemanticRoles.set(static_cast<size_t>(Entry.first));
	}
	// 綴り毎に加える役割の集合へ番号を付け，綴りの種別の定義は最初の照会で作る
	std::unordered_map<Core::RoleSet, uint32_t> ClassIds;
	const auto ReadClass = [this, &ClassIds](const Core::RoleSet &Extra) -> uint32_t {
		// 同じ集合の番号の照会と追加
		const auto [Found, IsAdded] = ClassIds.try_emplace(Extra, static_cast<uint32_t>(LexemeClasses.size()));
		if(IsAdded) LexemeClasses.push_back(Extra);
		// 加える役割の集合の番号の返戻
		return Found->second;
	};
	LexemeFacts.reserve(LexemeRoles.size());
	for(const std::pair<const std::string_view, Core::RoleSet> &Entry : LexemeRoles) {
		LexemeLimit = std::max(LexemeLimit, Entry.first.size());
		LexemeFacts.emplace(
			Entry.first,
			LexemeFact{.FullClass = ReadClass(Entry.second), .SemanticClass = ReadClass(Entry.second & SemanticRoles)}
		);
	}
	// 名前付の候補は全ての綴り，其の他の記号は其の記号の名前の綴りの全ての役割を加え，何れも静的解析用の役割を加える
	LexemeBases.reserve(KindsBySymbol.size());
	for(size_t Symbol = 0; Symbol < KindsBySymbol.size(); ++Symbol) {
		const Core::KindDef *const Kind = KindsBySymbol[Symbol];
		const std::unordered_map<const Core::KindDef *, LexemeBase>::const_iterator Base = LexemeBases.try_emplace(
			Kind,
			LexemeBase{
				.Idx = static_cast<uint32_t>(LexemeBases.size()),
				.HasAllLexemes = Kind->IsNamed && (
					Kind->Roles.test(static_cast<size_t>(Core::Role::Identifier)) ||
					Kind->Roles.test(static_cast<size_t>(Core::Role::CodeOpeningTag)) ||
					Kind->Roles.test(static_cast<size_t>(Core::Role::FallthroughName))
				)
			}
		).first;
		if(
			const std::unordered_map<std::string_view, LexemeFact>::iterator Found = LexemeFacts.find(SymbolNames[Symbol]);
			Found != LexemeFacts.end()
		) Found->second.OwnerBases.push_back(Base->second.Idx);
	}
	LexemeSlots = std::make_unique<std::atomic<const Core::KindDef *>[]>(LexemeBases.size() * LexemeClasses.size());
	// フィールドを持たない中置演算も，投影で補う演算子の役割のビットを確保する
	if(FindSymbolWithRole(Core::Role::NamedInfix) || FindSymbolWithRole(Core::Role::UnfieldedOperator)) {
		ChildRoleMask |= uint64_t{1} << static_cast<uint8_t>(Core::ChildRole::Operator);
	}
	Rules.HasColonBodyEnds = FindSymbolWithRole(Core::Role::ColonBodyEnd);
	// 生成する部品の比較値を採用する形式へ結び付けてから，共通の種別を共有する
	Rules.TrueDef.FixedLexeme = Rules.GetSpelling(Core::Word::True);
	Rules.FalseDef.FixedLexeme = Rules.GetSpelling(Core::Word::False);
	const auto Bind = [this](Core::FormPart &Part) -> void {
		// 生成部品への共通定義の付与
		const size_t Symbol = static_cast<size_t>(Part.Def - Kinds.data());
		Part.BlankKey = BlankKeys[Symbol];
		Part.Forms = Core::CanonicalFormList(FormDefs[Symbol]);
		Part.Def = KindsBySymbol[Symbol];
		Part.Meanings = ReadWordMeanings(Part.FixedLexeme);
		if(!Part.FixedLexeme.empty()) Part.Def = &GetLexemeKindOf(*Part.Def, Part.FixedLexeme);
		if(
			Part.Def->Roles.test(static_cast<size_t>(Core::Role::NumLiteral)) ||
			Part.Def->Roles.test(static_cast<size_t>(Core::Role::IntLiteralCandidate))
		) Part.NumericLiteral = ReadNumericLiteral(Part.FixedLexeme);
		// 終了
		return;
	};
	Core::FormPart *const FixedParts[]{
		&Reading.EmptyStmtDef,
		&Rules.DoubleQuotedDef,
		&Rules.ExprParenDef,
		&Rules.ExprStmtDef,
		&Rules.FalseDef,
		&Rules.ImplicitParamDef,
		&Rules.LoopExprDef,
		&Rules.ModifierListDef,
		&Rules.ParenthesizedStmtsDef,
		&Rules.PrefixDef,
		&Rules.PrefixUnaryDef,
		&Rules.ReturnExprDef,
		&Rules.TrueDef
	};
	for(Core::FormPart *const Part : FixedParts) if(Part->Def) {
		Part->IsNamed = Part->Def->IsNamed;
		Bind(*Part);
	}
	// 式を省いた式文は，文法が空文の専用ノードを持つ場合と同じ役割へ投影する
	if(!Reading.EmptyStmtDef.Def && Rules.ExprStmtDef.Def) {
		Reading.EmptyStmtDef = Rules.ExprStmtDef;
		Core::KindDef Empty = *Rules.ExprStmtDef.Def;
		Empty.Roles.set(static_cast<size_t>(Core::Role::EmptyStmt));
		Empty.InitRoleList();
		SharedKinds.push_back(std::move(Empty));
		Reading.EmptyStmtDef.Def = &SharedKinds.back();
	}
	for(std::pair<const std::string_view, Core::FormPart> &Def : Rules.TokenDefs) {
		Bind(Def.second);
		Def.second.Meanings = ReadWordMeanings(Def.first);
		Def.second.Def = &GetLexemeKindOf(*Def.second.Def, Def.first);
		Def.second.TokenDef = Def.second.Def;
		if(Def.first.size() == 1) Rules.SingleByteTokens[static_cast<unsigned char>(Def.first.front())] = Def.second.Def;
	}
	for(Core::FormPart *const Part : FixedParts) Part->TokenDef = ReadTokenDef(Part->FixedLexeme);
	// 未展開の修飾語は，標準属性の意味と名前の束縛を持たない
	if(Reading.HasPreprocMacros) {
		Core::KindDef MacroAttribute;
		MacroAttribute.IsNamed = true;
		for(const Core::Role Role : {Core::Role::DeclSpecifier, Core::Role::DeclTypeChild, Core::Role::Modifier}) {
			MacroAttribute.Roles.set(static_cast<size_t>(Role));
		}
		MacroAttribute.InitRoleList();
		SharedKinds.push_back(std::move(MacroAttribute));
		Reading.MacroAttributeKind = &SharedKinds.back();
		// マクロの呼出の項目は，関数の範囲・ドキュメント・返戻の契約を持たず，本体の評価の回数も確定しない
		Core::KindDef MacroItem;
		MacroItem.IsNamed = true;
		MacroItem.CanHoldFields = true;
		MacroItem.Roles.set(static_cast<size_t>(Core::Role::MacroCall));
		MacroItem.Evaluation.Rule = Core::EvaluationRule::Eager;
		MacroItem.Evaluation.Children = Core::EvaluationClass::Unknown;
		MacroItem.InitRoleList();
		SharedKinds.push_back(std::move(MacroItem));
		Reading.MacroItemKind = &SharedKinds.back();
		Core::KindDef MacroItemEnd = *Reading.EmptyStmtDef.Def;
		MacroItemEnd.Roles.set(static_cast<size_t>(Core::Role::AttachedEmptyStmt));
		MacroItemEnd.InitRoleList();
		SharedKinds.push_back(std::move(MacroItemEnd));
		Reading.MacroItemEndKind = &SharedKinds.back();
	}
	// マクロのトークン列の中のドキュメントコメントは，照合に使うトークンの為にコメントの役割を持たない（整形仕様 2.1，5.6）
	if(FindSymbolWithRole(Core::Role::PreservedTokenSeq)) {
		Core::KindDef DocToken;
		DocToken.IsNamed = true;
		DocToken.Roles.set(static_cast<size_t>(Core::Role::DocToken));
		DocToken.InitRoleList();
		SharedKinds.push_back(std::move(DocToken));
		DocTokenSymbol = static_cast<TSSymbol>(KindsBySymbol.size());
		KindsBySymbol.push_back(&SharedKinds.back());
	}
	// テンプレートの地の文と其の両側の区切は，PHP の閉タグから開始タグ迄の地の文と同じ役割の逐語の葉（整形仕様 2.6，5.6）
	// 後のタグの中に改行を持たない事が出力本文を変える場合は，其の事を境界の種別で表す（整形仕様 5.2，7.2.2）
	if(Reading.HasTemplateTags) {
		for(const Core::Role Opener : {Core::Role::CodeBoundary, Core::Role::FlatCodeOpener}) {
			Core::KindDef Boundary;
			Boundary.IsNamed = true;
			for(
				const Core::Role Role :
				{
					Core::Role::SrcLeaf,
					Core::Role::InlineText,
					Core::Role::LiteralText,
					Core::Role::CodeBoundary,
					Core::Role::CodeTextBoundary,
					Core::Role::EmbeddedOpeningBoundary,
					Opener
				}
			) Boundary.Roles.set(static_cast<size_t>(Role));
			Boundary.InitRoleList();
			SharedKinds.push_back(std::move(Boundary));
		}
		Reading.TemplateBoundaryKind = &SharedKinds[SharedKinds.size() - 2];
		Reading.FlatTemplateBoundaryKind = &SharedKinds.back();
		// コメントタグの前の地の文は，前のタグを閉じ，後にコードのタグを開かない境界（整形仕様 4.2.3，8.6）
		Core::KindDef Openless;
		Openless.IsNamed = true;
		for(
			const Core::Role Role :
			{Core::Role::SrcLeaf, Core::Role::InlineText, Core::Role::LiteralText, Core::Role::CodeBoundary, Core::Role::CodeTextBoundary}
		) Openless.Roles.set(static_cast<size_t>(Role));
		Openless.InitRoleList();
		SharedKinds.push_back(std::move(Openless));
		Reading.OpenlessTemplateBoundaryKind = &SharedKinds.back();
	}
	// 文法が子に出さない語を持つノードと其の語の種別（C++ の純粋仮想の `= 0` の `0`, Swift の型付の送出の `throws`, CSS の数と単位の間にコメントを持つ数値の数）
	static constexpr std::array<std::pair<std::string_view, std::string_view>, 4> HiddenLexemes{
		{
			{"float_value", "float_value"},
			{"integer_value", "integer_value"},
			{"pure_virtual_clause", "number_literal"},
			{"throws_clause", "throws"}
		}
	};
	for(const auto &[Host, Lexeme] : HiddenLexemes) {
		const TSSymbol Symbol =
		ts_language_symbol_for_name(Lang.GetTreeSitterLang(), Host.data(), static_cast<uint32_t>(Host.size()), true);
		if(Symbol) ProjectionKinds[Symbol].HiddenLexemeKind = Find(Lexeme, true);
	}
	for(std::vector<Core::CanonicalForm> &Forms : FormDefs) {
		for(Core::CanonicalForm &Form : Forms) for(Core::FormPart &Part : Form.Parts) if(Part.Def) {
			Bind(Part);
			Part.TokenDef = ReadTokenDef(Part.FixedLexeme);
		}
	}
	for(Core::CanonicalForm &Form : Rules.GeneratedForms) for(Core::FormPart &Part : Form.Parts) if(Part.Def) {
		Bind(Part);
		Part.TokenDef = ReadTokenDef(Part.FixedLexeme);
	}
	// 語の意味とトークンの役割の表を確定した後の，記号の名前の綴りの値の控え
	SymbolTextFacts.reserve(SymbolNames.size());
	for(const std::string_view Name : SymbolNames) SymbolTextFacts.push_back({ReadWordMeanings(Name), ReadTokenDef(Name)});
	// 導出の途中にだけ使った記号毎の値を捨て，共有定義だけを残す
	std::vector<Core::KindDef>().swap(Kinds);
	// 終了
	return;
}

/**
 * 言語の文法の定義の取得関数
 * 言語と方言の組毎に１度だけ作り，呼出間で変更不能な値として共有する（整形仕様 10.3）
 * 共有済の文法に対し O(1)，初回は文法定義の構築費用
 * @param Lang 対象言語と方言
 * @return 文法の定義
 * @throws std::invalid_argument 文法を持たない言語の場合
 * @throws std::bad_alloc 文法の定義の確保に失敗した場合
 */
const GrammarProfile &GrammarProfile::Resolve(const ::Lang Lang) {
	// 文法変種の共有領域とインデックスの準備
	constexpr size_t FlagBits = 5, GoalCount = static_cast<size_t>(Lang::SrcGoal::Script) + 1, VariantCount = GoalCount << FlagBits;
	constexpr size_t Size = static_cast<size_t>(Lang::Unknown) * VariantCount;
	static_assert(!static_cast<size_t>(Lang::SrcGoal::Undetermined));
	static_assert(static_cast<size_t>(Lang::SrcGoal::Module) < GoalCount);
	static_assert(!(0X1F >> FlagBits)); // 独立した５フラグの組合せの最大値
	static std::array<std::once_flag, Size> Flags;
	static std::array<const GrammarProfile *, Size> Profiles{}; // プロセスの終了迄共有し，終了時の破棄の費用を払わない定義
	if(Lang.Id == Lang::Unknown) throw std::invalid_argument("the language has no grammar");
	const size_t Slot =
	VariantCount * static_cast<size_t>(Lang.Id) + Lang.IsJsx + (Lang.IsScss << 1) + (Lang.IsCommonJs << 2) + (Lang.IsErb << 3) +
	(Lang.IsInMarkup << 4) + (static_cast<size_t>(Lang.Goal) << FlagBits);
	std::call_once(
		Flags[Slot],
		[&] -> void {
			// 言語と方言の組に対応する共有定義の構築
			Profiles[Slot] = new GrammarProfile(Lang);
			// 終了
			return;
		}
	);
	// 共有する文法の定義の返戻
	return *Profiles[Slot];
}

/**
 * マクロのトークン列の中のドキュメントコメントの記号の取得関数
 * O(1)
 * @return 文法の記号の後の番号（トークン列を持たない文法は０）
 */
TSSymbol GrammarProfile::GetDocTokenSymbol() const {
	// 構築時に確定した記号の返戻
	return DocTokenSymbol;
}

/**
 * パーサーが入力末尾で補う自動終端の判定関数
 * O(1)
 * @param Node 判定するパーサーノード
 * @param End パーサーへ渡した入力の末尾位置
 * @return 登録した終端の記号で，入力末尾の欠落でない空の葉なら `true`
 */
bool GrammarProfile::IsEofTerminator(const TSNode Node, const uint32_t End) const {
	// 登録した終端の記号が入力末尾の空の葉かの返戻（他の空ノード・欠落トークンは除く）
	return EofTerminator && !ts_node_is_null(Node) && ts_node_symbol(Node) == EofTerminator && !ts_node_is_named(Node) &&
	!ts_node_is_missing(Node) && !ts_node_child_count(Node) && ts_node_start_byte(Node) == End && ts_node_end_byte(Node) == End;
}

/**
 * 記号の共通のノード種別の取得関数
 * O(1)
 * @param Symbol 文法の記号
 * @return 種別
 * @throws std::out_of_range 照会する添字又は識別子が表に無い場合
 */
const Core::KindDef &GrammarProfile::GetKindOf(const TSSymbol Symbol) const {
	// 記号表の外の記号（パーサーのエラー領域）の種別の返戻
	if(Symbol >= KindsBySymbol.size()) return ErrorKind;
	// 種別の返戻
	return *KindsBySymbol.at(Symbol);
}

/**
 * トークン間の空白に JSX 本文固有の U+0085 と U+200B を加えた行内空白の判定関数
 * O(1)
 * @param Point コードポイント
 * @return JSX の行端で落とす空白なら `true`
 */
bool ReadingRules::IsJsxSpace(const char32_t Point) const {
	// トークン間の空白又は JSX 本文固有の空白の返戻
	return IsSpace(Point) || Point == 0X85 || Point == 0X200B;
}

/**
 * 所属と見出から確定した関数の種別の取得関数
 * 見出の直接の子数 C と名前の長さ L に対し O(C + L)
 * @param Node 入力側の関数ノード
 * @param Name 関数名のテキスト
 * @return 文法上のコンストラクター・型を書けないアクセサー，又は元の関数の種別
 * @throws std::bad_alloc 大小を区別しない名前の確保に失敗した場合
 * @throws std::length_error 名前の長さの上限を超える場合
 * @throws std::out_of_range 文法の記号が表に無い場合
 */
const Core::KindDef &GrammarProfile::GetDeclarationKindOf(const TSNode Node, const std::string_view Name) const {
	// 関数の基底種別と所属の照会
	const Core::KindDef &Base = GetKindOf(ts_node_symbol(Node));
	const std::unordered_map<const Core::KindDef *, const Core::KindDef *>::const_iterator Constructor =
	ConstructorKinds.find(&Base);
	// 所属に依る分類を持たない関数の返戻
	if(Constructor == ConstructorKinds.end()) return Base;
	if(Lang == Lang::PHP) {
		std::string Folded(Name);
		ToLowerAscii(Folded);
		// 戻値型を書けないコンストラクターの返戻
		if(Folded == "__construct") return *Constructor->second;
		// 戻値型を書けないデストラクターの返戻
		if(Folded == "__destruct") return *ReturnlessKinds.at(&Base);
		// 型を明示出来る通常メソッドの返戻
		return Base;
	}
	bool IsStatic = false, IsGetter = false;
	for(uint32_t Idx = 0; Idx < ts_node_child_count(Node); ++Idx) {
		const TSNode Child = ts_node_child(Node, Idx);
		if(ts_node_is_named(Child)) continue;
		const std::string_view Token = GetSymbolName(ts_node_symbol(Child));
		// クラス・オブジェクト・型の何れでも戻値型を書けないセッターの種別の返戻
		if(Token == "set") return *ReturnlessKinds.at(&Base);
		IsStatic |= Token == "static";
		IsGetter |= Token == "get";
	}
	std::string_view Spelling = Name;
	if(Spelling.size() > 1 && (Spelling.front() == '\'' || Spelling.front() == '"') && Spelling.back() == Spelling.front()) {
		Spelling.remove_prefix(1);
		Spelling.remove_suffix(1);
	}
	// オブジェクト・`interface`・静的メソッド・ゲッターは通常の戻値型を持つ（親は根から引き直す為，名前の一致した時だけ引く）
	if(!IsStatic && !IsGetter && Spelling == "constructor") {
		// クラス本体のコンストラクターの返戻
		if(
			const TSNode Parent = ts_node_parent(Node);
			!ts_node_is_null(Parent) && GetKindOf(ts_node_symbol(Parent)).Roles.test(static_cast<size_t>(Core::Role::ClassMembers))
		) return *Constructor->second;
	}
	// 通常の関数形の返戻
	return Base;
}

/**
 * 解決済の標準対象の役割を含む種別の取得関数
 * 対象名の長さ L に対し期待値 O(L)
 * @param Kind 解決前の構文の種別
 * @param Target 束縛・別名から確認した対象名
 * @param Owner 所属するメンバーの所有者（無ければ `nullptr`）
 * @return 対応する効果の種別（未登録なら元の種別）
 */
const Core::KindDef &GrammarProfile::GetBindingKindOf(
	const Core::KindDef &Kind,
	const std::string_view Target,
	const Core::KindDef *const Owner
) const {
	// 標準対象の所有者の条件の照会
	// 所有者の意味を確認出来ない対象の返戻
	if(
		const std::unordered_map<std::string_view, Core::Role>::const_iterator Required = BindingOwners.find(Target);
		Required != BindingOwners.end() && (!Owner || !Owner->Roles.test(static_cast<size_t>(Required->second)))
	) return Kind;
	const std::unordered_map<const Core::KindDef *, LexemeVariants>::const_iterator Variants = BindingKinds.find(&Kind);
	// 解決の対象でない種別の返戻
	if(Variants == BindingKinds.end()) return Kind;
	const LexemeVariants::const_iterator Found = Variants->second.find(Target);
	// 解決した効果の種別の返戻
	return Found == Variants->second.end() ? Kind : *Found->second;
}

/**
 * 空の宣言を無視する記述子の本体を持つ見出の語の判定関数
 * 登録語の最大長で制限した見出の長さ L に対し O(L)
 * @param Text 見出の最初のトークン
 * @return 宣言の並びとして本体を読む登録語なら真
 * @throws std::bad_alloc 大小文字を揃えるテキストのメモリーを確保出来ない場合
 * @throws std::length_error テキストの最大長を超える場合
 */
bool GrammarProfile::IsEmptyDeclBodyKeyword(const std::string_view Text) const {
	static constexpr std::array<std::string_view, 15> Names{
		"@annotation",
		"@character-variant",
		"@color-profile",
		"@counter-style",
		"@font-face",
		"@font-palette-values",
		"@ornaments",
		"@page",
		"@position-try",
		"@property",
		"@styleset",
		"@stylistic",
		"@swash",
		"@view-transition",
		"@viewport"
	};
	// 登録語より長い見出をコピーしない事の返戻
	if(Text.size() > 20) return false; // 最長の登録語の UTF-8 バイト数
	std::string Folded(Text);
	ToLowerAscii(Folded);
	// 大小文字を区別しない登録との一致の返戻
	return std::ranges::binary_search(Names, Folded);
}

/**
 * 記号の投影の判定の対象の取得関数
 * O(1)
 * @param Symbol 文法の記号
 * @return 文法と種別から確定した判定の対象
 */
const ProjectionChecks &GrammarProfile::GetProjectionChecks(const TSSymbol Symbol) const {
	// 記号表の外はエラー領域の判定の返戻
	return Symbol < ProjectionKinds.size() ? ProjectionKinds[Symbol] : ErrorProjectionChecks;
}

/**
 * CSS の宣言とスタイルシートの空白と表示境界の指定の読取関数
 * スタイルシートの空白保持の規則は，対象の要素をセレクターから決めれれば其の対象だけを格納し，決めれない時だけ全ての要素の空白保持とする
 * 本文の長さ L に対し O(L)
 * @param Style 属性値又はスタイルシートの本文
 * @param Targets スタイルシートの空白保持の規則の対象の格納先（属性値の宣言を読むなら `nullptr`）
 * @return 空白保持の指定と，既定の表示境界を使えない指定
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
StyleFacts GrammarProfile::ReadStyleFacts(const std::string_view Style, std::vector<std::string> *const Targets) {
	const bool IsStylesheet = Targets; // 規則のブロックとアットキーワードも読むか
	StyleFacts Facts;
	// コメントを CSS の空白へ換え，引用符とエスケープの内部を保ったテキスト
	std::string Clean;
	Clean.reserve(Style.size());
	unsigned char Quote = '\0';
	uint32_t Blocks = 0, Parens = 0;
	for(size_t Pos = 0; Pos < Style.size(); ++Pos) {
		const unsigned char Char = Style[Pos];
		if(Quote) {
			Clean += Char;
			if(Char == '\\' && Pos + 1 < Style.size()) Clean += Style[++Pos];
			else if(Char == Quote) Quote = '\0';
		} else if(Char == '/' && Pos + 1 < Style.size() && Style[Pos + 1] == '*') {
			const size_t End = Style.find("*/", Pos + 2);
			// 閉じないコメント（確定出来ない指定）の返戻
			if(End == std::string_view::npos) return {true, true};
			Clean += ' ';
			Pos = End + 1;
		} else if(Char == '@' && IsStylesheet && !Blocks && !Parens) {
			// コメントと文字列の外のアットキーワードのデコード
			std::string Keyword;
			size_t End = Pos + 1;
			while(End < Style.size()) {
				uint32_t Point = static_cast<unsigned char>(Style[End]);
				if(Point == '\\' && End + 1 < Style.size()) {
					++End;
					Point = 0;
					uint32_t Digits = 0;
					while(End < Style.size() && Digits < 6) {
						const unsigned char Hex = Style[End];
						const uint32_t Val = Hex >= '0' && Hex <= '9' ?
						Hex - '0' :
						Hex >= 'a' && Hex <= 'f' ? Hex - 'a' + 10 : Hex >= 'A' && Hex <= 'F' ? Hex - 'A' + 10 : 16;
						if(Val == 16) break;
						Point = (Point << 4) + Val;
						++End;
						++Digits;
					}
					if(!Digits) Point = static_cast<unsigned char>(Style[End++]);
					else if(End < Style.size() && IsCssWhitespace(Style[End])) {
						if(Style[End++] == '\r' && End < Style.size() && Style[End] == '\n') ++End;
					}
				} else {
					if(
						!(
							Point >= 'a' && Point <= 'z' || Point >= 'A' && Point <= 'Z' || Point >= '0' && Point <= '9' || Point == '_' || Point == '-' ||
							Point > 0X7F
						)
					) break;
					++End;
				}
				Keyword += Point < 0X80 ? static_cast<char>(Point) : '?';
			}
			ToLowerAscii(Keyword);
			// 外部の表示規則は表示だけを変え得る物とし，中身を読めない空白の処理は既定の儘とする
			Facts.HasDisplayOverride = Facts.HasDisplayOverride || Keyword == "import";
			Clean.append(Style.substr(Pos, End - Pos));
			Pos = End - 1;
		} else {
			if(Char == '\'' || Char == '"') Quote = Char;
			if(Char == '\\' && Pos + 1 < Style.size()) {
				Clean += Char;
				Clean += Style[++Pos];
				continue;
			}
			if(Char == '(' || Char == '[') ++Parens;
			else if((Char == ')' || Char == ']') && Parens) --Parens;
			if(Char == '{' || Char == '}') {
				// 宣言の値でない波括弧（確定出来ない指定）の返戻
				if(!IsStylesheet) return {true, true};
				if(Char == '{') ++Blocks;
				else if(Blocks) --Blocks;
				// 対応する開きの無い閉括弧の返戻
				else return {true, true};
			}
			Clean += Char;
		}
	}
	// 閉じない引用符・規則のブロック（確定出来ない指定）の返戻
	if(Quote || Blocks || Parens) return {true, true};
	// 宣言の名前と値は大小文字を問わない
	ToLowerAscii(Clean);
	// 開いて居る規則のブロックの空白の指定
	struct RuleBlock {
		std::string_view Prelude{}; // 規則の前置部（セレクター，又はアット規則の前置部）
		bool IsInherited = false; // 宣言の対象が外側の規則の対象であるブロックか
		bool IsKeyframes = false; // キーフレームの並びか，其の中のブロックか
		bool IsImportant = false; // 採用した宣言が重要宣言か
		bool ShouldPreserve = false; // 採用した宣言が空白を保持するか
		bool HasPreservedChild = false; // 対象を継ぐ中のブロックに，空白を保持する物が在るか
	};
	std::vector<RuleBlock> OpenRules(1); // 最も外側の宣言の並びと，開いた順の規則のブロック
	// 前置部のアットキーワードの取得
	const auto GetAtKeyword = [](const std::string_view Prelude) -> std::string_view {
		// アットキーワード（アット規則でなければ空）の返戻
		return Prelude.starts_with('@') ? Prelude.substr(0, Prelude.find_first_of(" \t\n\r\f\"'(")) : std::string_view();
	};
	// 宣言毎の走査（同じブロックでは後の同順位の宣言が勝ち，重要宣言は通常の宣言より優先する）
	for(size_t Start = 0; Start < Clean.size();) {
		size_t End = Start, Colon = std::string::npos;
		uint32_t Depth = 0;
		// エスケープ・引用符・括弧の外の `:` と，宣言・セレクターの終わりの `;` / `{` / `}` の探索（属性値は波括弧を持たない）
		for(; End < Clean.size() && (Depth || Quote || Clean[End] != ';' && Clean[End] != '{' && Clean[End] != '}'); ++End) {
			if(const unsigned char Char = Clean[End]; Char == '\\' && End + 1 < Clean.size()) ++End;
			else if(Quote) Quote = Char == Quote ? '\0' : Quote;
			else switch(Char) {
			case '\'':
			case '"':
				Quote = Char;
				break;
			case '(':
				++Depth;
				break;
			case ')':
				// 対応しない閉括弧（確定出来ない指定）の返戻
				if(!Depth) return {true, true};
				--Depth;
				break;
			case ':':
				if(!Depth && Colon == std::string::npos) Colon = End;
				break;
			}
		}
		// 閉じない引用符・括弧（確定出来ない指定）の返戻
		if(Quote || Depth) return {true, true};
		if(End < Clean.size() && Clean[End] == '{') {
			const std::string_view Prelude = TrimCss(std::string_view(Clean).substr(Start, End - Start));
			const std::string_view Keyword = GetAtKeyword(Prelude);
			// キーフレームのセレクターは要素でなく時点を選び，`@scope` の直下の宣言は範囲の根の要素に効く為，何れもセレクターから対象を決めれないアット規則の物とする
			const bool IsInKeyframes = OpenRules.back().IsKeyframes, IsKeyframes = IsInKeyframes || Keyword.ends_with("keyframes");
			OpenRules.push_back({Prelude, IsInKeyframes || !Keyword.empty() && Keyword != "@scope" && !IsKeyframes, IsKeyframes});
			Start = End + 1;
			continue;
		}
		const std::string_view Property =
		TrimCss(std::string_view(Clean).substr(Start, Colon == std::string::npos ? 0 : Colon - Start));
		// エスケープ・ネストの名前（確定出来ない指定）の返戻
		if(Property.find_first_of("\\&") != std::string_view::npos) return {true, true};
		std::string_view Val =
		Colon == std::string::npos ? std::string_view() : TrimCss(std::string_view(Clean).substr(Colon + 1, End - Colon - 1));
		const size_t Bang = Val.rfind('!');
		const bool IsImportantVal = Bang != std::string_view::npos && TrimCss(Val.substr(Bang + 1)) == "important";
		if(IsImportantVal) Val = TrimCss(Val.substr(0, Bang));
		if(Property == "white-space" || Property == "white-space-collapse") {
			// 空でない値で，先の重要宣言に負けない宣言の採用
			if(RuleBlock &Rule = OpenRules.back(); !Val.empty() && (IsImportantVal || !Rule.IsImportant)) {
				Rule.IsImportant = IsImportantVal;
				Rule.ShouldPreserve = ShouldPreserveCssWhitespace(Property, Val);
			}
		}
		// 表示の指定は親と兄弟の内容境界にも作用する為，既定の要素分類から確定しない
		if(Property == "display" || Property == "all") Facts.HasDisplayOverride = true;
		// 流し込みの外の要素は，前後の行内の内容を分けず，其の境界の空白が表示に現れ得る（CSS が無視する無効な値は除き，参照先に依る値は流し込みの外へ置き得る物とする）
		const bool IsFloat = Property == "float";
		if(IsFloat || Property == "position") {
			Facts.HasFlowOverride =
			Facts.HasFlowOverride || Val.find_first_of("(\\") != std::string_view::npos || Val == "inherit" || Val == "revert-layer" || (
				IsFloat ? Val == "inline-end" || Val == "inline-start" || Val == "left" || Val == "right" : Val == "absolute" || Val == "fixed"
			);
		}
		if(End < Clean.size() && Clean[End] == '}') {
			// 括弧の内側の開きと対を成す閉じ（確定出来ない指定）の返戻
			if(OpenRules.size() == 1) return {true, true};
			// セレクターを持たない規則（`@font-face` 等）は要素を対象とせず，対象を決めれない規則は全ての要素を対象とし得る
			// 対象を継ぐブロックの保持は外側の規則へ渡し，前置部は規則毎に１度だけ読む（整形仕様 10.2）
			const RuleBlock Rule = OpenRules.back();
			OpenRules.pop_back();
			if(Rule.ShouldPreserve || Rule.HasPreservedChild) {
				if(Rule.IsInherited) OpenRules.back().HasPreservedChild = true;
				else if(!Rule.Prelude.empty() && !CollectStyleTargets(Rule.Prelude, *Targets)) Facts.ShouldPreserveWhitespace = true;
			}
		}
		Start = End + 1;
	}
	if(!IsStylesheet) Facts.ShouldPreserveWhitespace = OpenRules.front().ShouldPreserve;
	// 空白と表示の指定の返戻
	return Facts;
}

/**
 * 規則のセレクターが対象とする要素の名前・クラス・ID の収集関数
 * セレクター毎に，対象を表す最後の複合セレクターの ID・クラス・要素名の内，先に挙げた物を１つ選ぶ
 * 祖先・属性・状態の条件は対象を狭めるだけなので照合せず，選んだ物を持つ要素を全て対象とし得る物とする
 * セレクターの長さ L に対し O(L)
 * @param Prelude 小文字へ揃え，コメントを空白へ換えたセレクターの並び
 * @param Targets 要素名，`.` で始まるクラス及び `#` で始まる ID の格納先
 * @return 全てのセレクターの対象を決めれれば `true`
 * @throws std::bad_alloc 格納先のメモリーを確保出来ない場合
 * @throws std::length_error 格納先の要素数上限を超える場合
 */
bool GrammarProfile::CollectStyleTargets(const std::string_view Prelude, std::vector<std::string> &Targets) {
	// 名前の字の判定
	const auto IsNameAt = [Prelude](const size_t Pos) -> bool {
		// 英数字・ハイフン・下線・ASCII の外の字かの返戻
		return Pos < Prelude.size() && (
			std::isalnum(static_cast<unsigned char>(Prelude[Pos])) || Prelude[Pos] == '-' || Prelude[Pos] == '_' ||
			static_cast<unsigned char>(Prelude[Pos]) > 0X7F
		);
	};
	std::string_view Target; // 最後の複合セレクターから選んだ対象
	uint32_t Rank = 0, Depth = 0; // 対象の種類の優先順位（無ければ０） // 括弧のネストの深さ
	bool IsCompoundEnd = false; // 複合セレクターの終わりを読んだか
	unsigned char Quote = '\0';
	for(size_t Pos = 0; Pos <= Prelude.size(); ++Pos) {
		// 並びの終わりは，セレクターを区切るカンマと同じく最後のセレクターを終える
		const unsigned char Char = Pos < Prelude.size() ? Prelude[Pos] : ',';
		// 名前を確定出来ないエスケープの返戻
		if(Char == '\\') return false;
		if(Quote) {
			if(Char == Quote) Quote = '\0';
			continue;
		}
		if(Char == '\'' || Char == '"') {
			Quote = Char;
			continue;
		}
		if(Char == '(' || Char == '[') {
			++Depth;
			continue;
		}
		if(Depth) {
			if(Char == ')' || Char == ']') --Depth;
			continue;
		}
		if(Char == ',') {
			// 要素名・クラス・ID を持たないセレクターの返戻
			if(!Rank) return false;
			Targets.emplace_back(Target);
			Rank = 0;
			continue;
		}
		if(IsCssWhitespace(Char) || Char == '>' || Char == '+' || Char == '~' || Char == '|') {
			IsCompoundEnd = true;
			continue;
		}
		if(IsCompoundEnd) Rank = 0;
		IsCompoundEnd = false;
		if(Char == '*' || Char == '&') continue;
		if(Char == ':') {
			while(IsNameAt(Pos + 1)) ++Pos;
			continue;
		}
		const bool HasMark = Char == '#' || Char == '.';
		size_t End = Pos + HasMark;
		while(IsNameAt(End)) ++End;
		// セレクターの字でない事の返戻
		if(End == Pos + HasMark) return false;
		if(const uint32_t Order = Char == '#' ? 3 : HasMark ? 2 : 1; Rank < Order) {
			Target = Prelude.substr(Pos, End - Pos);
			Rank = Order;
		}
		Pos = End - 1;
	}
	// 全てのセレクターの対象を決めた事の返戻
	return true;
}

/**
 * 入力の読取規則の取得関数
 * O(1)
 * @return 言語名を持たない入力の読取規則
 */
const ReadingRules &GrammarProfile::GetReading() const {
	// 入力の読取規則の返戻
	return Reading;
}

/**
 * 対象言語の取得関数
 * O(1)
 * @return 対象言語と方言
 */
::Lang GrammarProfile::GetLang() const {
	// 対象言語の返戻
	return Lang;
}

/**
 * 役割を持つ共通の種別の検索関数
 * 文法の記号数 N に対し O(N)
 * @param Wanted 探す役割
 * @return 種別（文法に無ければ無い）
 */
const Core::KindDef *GrammarProfile::FindKindWithRole(const Core::Role Wanted) const {
	// 結果の格納先
	const Core::KindDef *Result = nullptr;
	for(TSSymbol Symbol = 0; Symbol < KindsBySymbol.size(); ++Symbol) {
		if(KindsBySymbol[Symbol]->Roles.test(static_cast<size_t>(Wanted))) Result = KindsBySymbol[Symbol];
	}
	// 最後に対応した種別の返戻
	return Result;
}

/**
 * トークンのテキストのパーサーの記号の取得関数（整形仕様 5.3，ノード名の照合を此の定義へ集める）
 * トークン長 L に対し期待値 O(L)
 * @param Text トークンのテキスト
 * @return 同じテキストの見えるトークンの記号（文法のトークンでなければ 0）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
TSSymbol GrammarProfile::GetTokenSymbol(const std::string_view Text) const {
	// トークンのテキストに対応する文法記号の検索
	const std::unordered_map<std::string_view, TSSymbol>::const_iterator Found = TokenSymbols.find(Text);
	// トークンの記号の返戻
	return Found == TokenSymbols.end() ? 0 : Found->second;
}

/**
 * 文法に有る子の役割の取得関数
 * O(1)
 * @return 子の役割の集合
 */
uint64_t GrammarProfile::GetChildRoleMask() const {
	return ChildRoleMask;
}

/**
 * 文法の構文・意味の固定の定義の取得関数
 * O(1)
 * @return 言語名を持たない構文・意味の固定の定義（コメントの記法の定義を含む）
 */
const Core::SyntaxRules &GrammarProfile::GetRules() const {
	// 固定の定義の返戻
	return Rules;
}

/**
 * 記号の生成形式の取得関数
 * O(1)
 * @param Symbol 文法の記号
 * @return 記号に使える生成形式
 */
Core::CanonicalFormList GrammarProfile::GetFormsOf(const TSSymbol Symbol) const {
	// 記号表の外には生成形式が無い事の返戻
	return Symbol < FormDefs.size() ? Core::CanonicalFormList(FormDefs[Symbol]) : Core::CanonicalFormList();
}

/**
 * 空行比較の値の取得関数
 * O(1)
 * @param Symbol パーサーの記号
 * @return 公開ノード型の同異だけを表す値
 */
uint32_t GrammarProfile::GetBlankKeyOf(const TSSymbol Symbol) const {
	// 記号表の外のエラー領域と，公開ノード型の比較値の返戻
	return Symbol < BlankKeys.size() ? BlankKeys[Symbol] : ErrorBlankKey;
}

/**
 * 独立した無名の空文・空宣言の種別の取得関数
 * O(1)
 * @return セミコロンのトークンの性質と空文の役割を持つ種別
 */
const Core::KindDef &GrammarProfile::GetEmptyStmtKind() const {
	// 空文の種別の返戻
	return EmptyStmtKind;
}

/**
 * 本体の外の地の文の種別の取得関数（整形仕様 5.6）
 * O(1)
 * @return 投影が本体の外の地の文を逐語の子として保つ種別
 */
const Core::KindDef &GrammarProfile::GetOuterTextKind() const {
	// 種別の返戻
	return OuterTextKind;
}

/**
 * 実行停止後の逐語データの種別の取得関数
 * O(1)
 * @return 根の最後に置くデータの種別
 */
const Core::KindDef &GrammarProfile::GetTrailingDataKind() const {
	// データの種別の返戻
	return TrailingDataKind;
}

/**
 * 全体を保護した構文単位の種別の取得関数（整形仕様 5.4）
 * O(1)
 * @param Symbol 保護する前の構文の記号
 * @return 要素・開始タグ・条件付前処理なら其の役割を残すエラー領域の種別，其の他はエラー領域の種別
 */
const Core::KindDef &GrammarProfile::GetProtectedKindOf(const TSSymbol Symbol) const {
	const Core::RoleSet &Roles = GetKindOf(Symbol).Roles;
	// 条件付前処理を並べる親は，中身を保護した物も行で区切る事の返戻
	if(Roles.test(static_cast<size_t>(Core::Role::PreprocConditional))) return ErrorConditionalKind;
	// 開始タグだけを保護した要素は，其のタグの後を内容として配置する事の返戻
	if(Roles.test(static_cast<size_t>(Core::Role::StartTag))) return ErrorTagKind;
	// 要素を並べる親は，中身を保護した要素も１つの要素として配置する事の返戻
	return Roles.test(static_cast<size_t>(Core::Role::MarkupContainer)) ? ErrorElementKind : ErrorKind;
}

/**
 * 属性から表示の指定を読む関数
 * 流し込みの外の要素 (`float`, `position`) は前後の行内の内容を分けない為，行を区切る要素の境界として扱えない（トークン間空白仕様 3.2.3）
 * 要素名・属性名・値の長さ L に対し O(L)
 * @param Name 大小文字を揃えた要素名
 * @param AttributeName 大小文字を揃えた属性名
 * @param Val 引用符を除いた属性値
 * @return 空白の保持，既定の表示の変更及び流し込みの外への配置の指定（確定出来ない指定は，持つ物とする）
 * @throws std::bad_alloc 処理又は呼出先のメモリーを確保出来ない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
StyleFacts GrammarProfile::ReadMarkupAttributeFacts(
	const std::string_view Name,
	const std::string_view AttributeName,
	const std::string_view Val
) const {
	StyleFacts Facts;
	if(IsSpelling(AttributeName, Core::Word::InlineStyleAttribute)) {
		const std::optional<std::string> Decoded = DecodeMarkupAttribute(Val);
		// デコード出来ない文字参照を含む未確定の指定の返戻
		if(!Decoded) return {true, true};
		Facts = ReadStyleFacts(*Decoded);
	} else if(IsSpelling(AttributeName, Core::Word::PreserveSpaceAttribute)) {
		const std::optional<std::string> Decoded = DecodeMarkupAttribute(Val);
		// デコード出来ない文字参照を含む値は，空白を保持し得る物とする
		Facts.ShouldPreserveWhitespace = !Decoded || *Decoded == Reading.PreserveSpaceVal;
	} else if(Name == "table" && AttributeName == "align") {
		// HTML Standard の既定の表示規則が `float` へ対応付ける値と，確定出来ない値は，表を流し込みの外へ置き得る
		std::optional<std::string> Decoded = DecodeMarkupAttribute(Val);
		if(Decoded) ToLowerAscii(*Decoded);
		Facts.HasFlowOverride = !Decoded || *Decoded == "left" || *Decoded == "right";
	// 要素を表示から除き得る属性は，既定の表示だけでは確定しない
	} else Facts.HasDisplayOverride = AttributeName == "hidden" || AttributeName == "popover";
	// 表示の指定の返戻
	return Facts;
}

/**
 * ドキュメント内の表示規則の読取関数
 * 本文の長さ L に対し O(L)
 * @param Context 要素の名前空間
 * @param Name 大小文字を揃えた要素名
 * @param Content 要素の本文
 * @param Targets 空白保持の規則が対象とする要素名・クラス・ID の格納先
 * @return 表示・流し込みの外への配置の指定と，対象を決めれない空白の保持の指定（スタイルの要素でなければ何れも無い）
 * @throws std::bad_alloc 本文のコピーの確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 * @throws std::length_error 本文又は作業列の要素数上限を超える場合
 */
StyleFacts GrammarProfile::ReadMarkupRules(
	const MarkupContext Context,
	const std::string_view Name,
	const std::string_view Content,
	std::vector<std::string> &Targets
) {
	// 表示規則を持つ名前空間とスタイルの要素でない場合の返戻
	if(
		Context != MarkupContext::Html && Context != MarkupContext::Svg && Context != MarkupContext::SvgText ||
		Name != Resolve(Lang::Get(Lang::HTML)).GetReading().RawTextPlainElement
	) return {};
	// 文字参照を換えない HTML の本文の指定の返戻
	if(Context == MarkupContext::Html) return ReadStyleFacts(Content, &Targets);
	// SVG の本文は埋込コードと同じく，終端を省いた文字参照も字へ換える（整形仕様 5.3.2，5.6）
	MarkupReferences::Content Found = MarkupReferences::Read(Content, false);
	// 字へ換えれない参照を含む未確定の指定の返戻
	if(Found.HasPlainMark) return {true, true};
	for(MarkupReferences::Reference &Ref : Found.References) {
		// 表示規則の読取で確定出来ない値の返戻
		if(!Ref.Val || !*Ref.Val || *Ref.Val > 0X7F) return {true, true};
		// 改行と空白も表示規則の区切として読む
		Ref.IsPlain = true;
	}
	// 本文の指定の返戻
	return Found.References.empty() ?
	ReadStyleFacts(Content, &Targets) :
	ReadStyleFacts(MarkupReferences().Decode(Content, Found), &Targets);
}

/**
 * 属性値のクラス・ID が規則の対象に在るかの判定関数
 * 大小文字を区別しない読み（後方互換の表示）でも対象と為る要素を含める
 * 属性名・属性値の長さ L に対し平均 O(L)
 * @param Targets 規則が対象とする要素名・クラス・ID
 * @param AttributeName 大小文字を揃えた属性名
 * @param Val 引用符を除いた属性値
 * @return 対象のクラス・ID を持つか，値を確定出来なければ `true`
 * @throws std::bad_alloc デコードした値の確保に失敗した場合
 * @throws std::length_error テキストの最大長を超える場合
 */
bool GrammarProfile::IsStyleTarget(
	const std::unordered_set<std::string> &Targets,
	const std::string_view AttributeName,
	const std::string_view Val
) {
	const bool IsClass = AttributeName == "class";
	// クラス・ID でない属性の返戻
	if(!IsClass && AttributeName != "id") return false;
	std::optional<std::string> Decoded = DecodeMarkupAttribute(Val);
	// デコード出来ない文字参照を含む未確定の値の返戻
	if(!Decoded) return true;
	ToLowerAscii(*Decoded);
	for(size_t Start = Decoded->find_first_not_of(" 	\n\r\f"); Start != std::string::npos;) {
		const size_t End = std::min(Decoded->find_first_of(" 	\n\r\f", Start), Decoded->size());
		// 規則の対象のクラス・ID の返戻
		if(Targets.contains((IsClass ? '.' : '#') + Decoded->substr(Start, End - Start))) return true;
		Start = Decoded->find_first_not_of(" 	\n\r\f", End);
	}
	// 規則の対象でない事の返戻
	return false;
}

/**
 * 要素と親の間に補われる要素が規則の対象に在るかの判定関数
 * HTML の構文解析は，`<table>` の直下の `<tr>` を，開始タグを省いた `<tbody>` の中に置く
 * 要素名の長さ L に対し平均 O(L)
 * @param Targets 規則が対象とする要素名・クラス・ID
 * @param Name 大小文字を揃えた要素名
 * @param ParentName 大小文字を揃えた親の要素名（親が要素でなければ空）
 * @return 補われる要素が規則の対象なら `true`
 * @throws std::bad_alloc 照合する名前の確保に失敗した場合
 */
bool GrammarProfile::IsImpliedStyleTarget(
	const std::unordered_set<std::string> &Targets,
	const std::string_view Name,
	const std::string_view ParentName
) {
	// 開始タグを省いた行のグループが規則の対象に在るかの返戻
	return Name == "tr" && ParentName == "table" && Targets.contains("tbody");
}

/**
 * ドキュメントの根に補われる要素が規則の対象に在るかの判定関数
 * HTML の構文解析は，開始タグを省いた `<html>`・`<body>` も補い，表示する内容を全て其の中に置く
 * 要素数 N に対し平均 O(N)
 * @param Targets 規則が対象とする要素名・クラス・ID
 * @param Names 大小文字を揃えた，ドキュメントに在る要素の名前
 * @return 開始タグを省いた根の要素が規則の対象なら `true`
 * @throws std::bad_alloc 照合する名前の確保に失敗した場合
 */
bool GrammarProfile::HasImpliedRootTarget(
	const std::unordered_set<std::string> &Targets,
	const std::span<const std::string> Names
) {
	static constexpr std::string_view Roots[] = {"body", "html"};
	// 規則の対象で，ドキュメントに開始タグの無い根の要素の有無の返戻
	return std::ranges::any_of(
		Roots,
		[&](const std::string_view Root) -> bool {
			// 開始タグを省いた対象かの返戻
			return Targets.contains(std::string(Root)) && std::ranges::find(Names, Root) == Names.end();
		}
	);
}

/**
 * 外部の表示規則を参照する属性の判定関数
 * 要素名・属性名・属性値の長さ L に対し O(L)
 * @param Context 要素の名前空間
 * @param Name 大小文字を揃えた要素名
 * @param AttributeName 大小文字を揃えた属性名
 * @param Val 引用符を除いた属性値
 * @return 外部の表示規則を参照し得れば `true`
 * @throws std::bad_alloc 属性名又はデコードした値の確保に失敗した場合
 * @throws std::invalid_argument 呼出先の引数の契約を満たさない場合
 */
bool GrammarProfile::HasMarkupDisplayRef(
	const MarkupContext Context,
	const std::string_view Name,
	const std::string_view AttributeName,
	const std::string_view Val
) {
	// HTML の外部の表示規則の参照でない名前空間の返戻
	if(Context != MarkupContext::Html) return false;
	const ReadingRules &Rules = Resolve(Lang::Get(Lang::HTML)).GetReading();
	// 表示規則への参照でない属性の返戻
	if(Name != Rules.StyleRefElement || AttributeName != Rules.StyleRefAttribute) return false;
	std::optional<std::string> Decoded = DecodeMarkupAttribute(Val);
	// デコード出来ず用途を確定出来ない参照の返戻
	if(!Decoded) return true;
	ToLowerAscii(*Decoded);
	for(size_t Start = Decoded->find_first_not_of(" 	\n\r\f"); Start != std::string::npos;) {
		const size_t End = std::min(Decoded->find_first_of(" 	\n\r\f", Start), Decoded->size());
		// 外部の表示規則への参照が有る事の返戻
		if(std::string_view(*Decoded).substr(Start, End - Start) == Rules.StyleRefVal) return true;
		Start = Decoded->find_first_not_of(" 	\n\r\f", End);
	}
	// 外部の表示規則へ参照しない事の返戻
	return false;
}

/**
 * 親の文脈から要素の名前空間を確定する関数
 * 要素名の長さ L に対し O(L)
 * @param Parent 親の子を読む文脈
 * @param Name 大小文字を揃えた要素名
 * @return 要素を読む名前空間
 */
GrammarProfile::MarkupContext GrammarProfile::GetMarkupContext(const MarkupContext Parent, const std::string_view Name) {
	// MathML の文字の統合点で，MathML に残る開始タグの判定
	if(Parent == MarkupContext::MathMLText) {
		// MathML に残る開始タグの返戻
		if(Name == "malignmark" || Name == "mglyph") return MarkupContext::MathML;
		// HTML の開始タグとして読む事の返戻
		return GetMarkupContext(MarkupContext::Html, Name);
	}
	// 注記の統合点では SVG の開始タグだけを SVG として読む
	// 注記の統合点で読む名前空間の返戻
	if(Parent == MarkupContext::MathMLAnnotation) return Name == "svg" ? MarkupContext::Svg : MarkupContext::MathML;
	// HTML の外来内容の開始又は親の名前空間の継承
	if(Parent == MarkupContext::Html) {
		// MathML の開始の返戻
		if(Name == "math") return MarkupContext::MathML;
		// SVG の開始の返戻
		if(Name == "svg") return MarkupContext::Svg;
	}
	// 親の名前空間の返戻
	return Parent;
}

/**
 * 統合点の子を読む文脈の取得関数
 * 要素名とエンコーディングの長さ L に対し O(L)
 * @param Context 要素の名前空間
 * @param Name 大小文字を揃えた要素名
 * @param Encoding デコード済の `encoding` 属性値
 * @return 子を読む文脈
 * @throws std::bad_alloc 属性値のコピーの確保に失敗した場合
 * @throws std::length_error 属性値の長さが保持領域の最大長を超える場合
 */
GrammarProfile::MarkupContext GrammarProfile::GetMarkupChildContext(
	const MarkupContext Context,
	const std::string_view Name,
	const std::string_view Encoding
) {
	// 名前空間の統合点の判定
	// SVG の HTML 統合点の子は HTML として読む
	if(Context == MarkupContext::Svg || Context == MarkupContext::SvgText) {
		// SVG の HTML 統合点の子の文脈の返戻
		if(Name == "desc" || Name == "foreignobject" || Name == "title") return MarkupContext::Html;
		// SVG の文字を並べる要素の子の文脈の返戻
		if(Name == "text") return MarkupContext::SvgText;
	}
	if(Context == MarkupContext::MathML) {
		// 開始タグに対応する MathML の文字の統合点の文脈の返戻
		if(Name == "mi" || Name == "mn" || Name == "mo" || Name == "ms" || Name == "mtext") return MarkupContext::MathMLText;
		if(Name == "annotation-xml") {
			std::string Lower(Encoding);
			ToLowerAscii(Lower);
			// HTML のエンコーディングの統合点の返戻
			if(Lower == "application/xhtml+xml" || Lower == "text/html") return MarkupContext::Html;
			// SVG の開始を別に読む MathML の注記の返戻
			return MarkupContext::MathMLAnnotation;
		}
	}
	// 要素の名前空間を保つ文脈の返戻
	return Context;
}

/**
 * 外来内容の要素の子の間の空白の性質の取得関数
 * SVG の図形・構造と MathML の式の並びは空白を表示せず，SVG の文字の並びは空白の有無を表示し，統合点の子は HTML の要素と同じく扱う（整形仕様 5.6，トークン間空白仕様 3.2.3）
 * O(1)
 * @param ChildContext 要素の子を読む文脈
 * @return 子の間の空白の性質
 */
uint8_t GrammarProfile::GetForeignTraits(const MarkupContext ChildContext) {
	// 文字の並びの性質の返戻
	if(ChildContext == MarkupContext::SvgText) return SingleLine;
	// 統合点と，図形・式の並びの性質の返戻
	return ChildContext == MarkupContext::Html || ChildContext == MarkupContext::MathMLText ? Inline : Unspaced;
}

/**
 * HTML の要素の表示と内容の性質の取得関数
 * 要素名長 L と固定の定義数 K に対し O(K L)
 * @param Name 大小文字を揃えた要素名
 * @return 表示・逐語内容・閉方の性質の集合
 */
uint8_t GrammarProfile::GetMarkupTraits(const std::string_view Name) {
	// HTML のユーザーエージェントの既定の表示と要素の構文
	static constexpr std::string_view Blocks[] = {
		"address",
		"article",
		"aside",
		"blockquote",
		"body",
		"caption",
		"center",
		"dd",
		"details",
		"dir",
		"div",
		"dl",
		"dt",
		"fieldset",
		"figcaption",
		"figure",
		"footer",
		"form",
		"h1",
		"h2",
		"h3",
		"h4",
		"h5",
		"h6",
		"header",
		"hgroup",
		"hr",
		"html",
		"legend",
		"li",
		"listing",
		"main",
		"menu",
		"nav",
		"ol",
		"p",
		"plaintext",
		"pre",
		"search",
		"section",
		"summary",
		"table",
		"tbody",
		"td",
		"tfoot",
		"th",
		"thead",
		"tr",
		"ul",
		"xmp"
	};
	static constexpr std::string_view HiddenNames[] = {
		"area",
		"base",
		"basefont",
		"datalist",
		"head",
		"link",
		"meta",
		"noembed",
		"noframes",
		"param",
		"rp",
		"script",
		"style",
		"template",
		"title"
	};
	static constexpr std::string_view Voids[] =
	{"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"};
	static constexpr std::string_view RawNames[] = {"iframe", "noembed", "noframes", "plaintext", "textarea", "title", "xmp"};
	// 要素名に対応する表示と内容の性質の合成
	uint8_t Result = Inline;
	// `open` の無い `dialog` の既定表示（状態属性が有れば呼出側が表示を未確定とする）
	if(Name == "dialog") Result |= MarkupTrait::Hidden;
	if(std::ranges::find(Blocks, Name) != std::end(Blocks)) Result |= Block;
	if(std::ranges::find(HiddenNames, Name) != std::end(HiddenNames)) Result |= MarkupTrait::Hidden;
	if(std::ranges::find(Voids, Name) != std::end(Voids)) Result |= Void;
	if(std::ranges::find(RawNames, Name) != std::end(RawNames)) Result |= Preserve | MarkupTrait::Raw;
	if(Name == "pre" || Name == "listing") Result |= Preserve;
	// 性質の集合の返戻
	return Result;
}

/**
 * 語の最大長の取得関数
 * @return 入力の語として確認する最大バイト数
 */
size_t GrammarProfile::GetWordTextLimit() const {
	return WordTextLimit;
}

/**
 * 戻値型の供給元を確認する関数
 * @param Text 戻値型の名前
 * @return 確認出来た無値・非復帰の型の意味
 * @throws std::bad_alloc 呼出先又は作業データのメモリーを確保出来ない場合
 */
Core::WordSet GrammarProfile::ReadResultMeanings(const std::string_view Text) const {
	// 戻値型の供給元と語の意味の照会
	Core::WordSet Result;
	const size_t Separator = Text.rfind('.');
	// 未登録の供給元の未確認の型の返戻
	if(Separator != std::string_view::npos && !IsSpelling(Text, Core::Word::QualifiedResultType)) return Result;
	const Core::WordSet Tail = ReadWordMeanings(Text.substr(Separator + 1));
	for(const Core::Word Meaning : {Core::Word::VoidType, Core::Word::AsyncVoidType, Core::Word::NeverType}) {
		if(Tail.test(static_cast<size_t>(Meaning))) Result.set(static_cast<size_t>(Meaning));
	}
	// 標準の供給元を確認した戻値型の返戻
	return Result;
}
