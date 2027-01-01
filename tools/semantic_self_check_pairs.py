#! /usr/bin/env python3
# 意味比較の自己検査が使う正誤対（言語キー，名前，入力，候補，保存されるか，入力が構文のエラーを含む事を意図するか（省略時は偽））
# 条文から手で作った期待であり，フォーマッターの出力から作らない
from __future__ import annotations

# 条文から定めた意味比較の正誤対（真は保存，偽は拒否）
SELF_CHECK_PAIRS: list[tuple[str, str, str, str, bool]|tuple[str, str, str, str, bool, bool]] = [
	(
		"go",
		"節見出の説明の脱落",
		"package p\nfunc f(x int) { switch x { case 1 /* note */: return } }\n",
		"package p\nfunc f(x int) { switch x { case 1: return } }\n",
		False
	),
	(
		"go",
		"節見出の説明の移動",
		"package p\nfunc f(x int) { switch x { case 1 /* note */: return } }\n",
		"package p\nfunc f(x int) { switch x { case /* note */ 1: return } }\n",
		False
	),
	("kotlin", "配列の要素の記法", "@Use([1 /** Retry */, 2]) class C\n", "@Use([1 /* Retry */, 2]) class C\n", True),
	("kotlin", "実引数の説明の移動", "@F(100 /** Indigo */, 20) class C\n", "@F(100, 20 /* Indigo */) class C\n", False),
	("swift", "複数行の本文の空白", "let s = \"\"\"\na\n\"\"\"\n", "let s = \"\"\"\n a\n\"\"\"\n", False),
	("swift", "補間の文字列の本文", "let x = \"\\(\"//x\")\"\n", "let x = \"\\(\"//y\")\"\n", False),
	("ruby", "末尾の返戻の複写", "def f\n\treturn x\nend\n", "def f\n\treturn return x\nend\n", False),
	("javascript", "空の概要の脱落", "/** @summary */\nfunction f() {}\n", "function f() {}\n", False),
	("html", "開始タグへの移動", "<!-- note --><p id=\"a\">x</p>", "<p <!-- note -->id=\"a\">x</p>", False),
	(
		"typescript",
		"デコレーターのメソッドの説明",
		"@A({/** D */ b() {}})\n/** C */\nclass C{}\n",
		"@A(\n\t{\n\t\t/**\n\t\t * D\n\t\t */\n\t\tb() {}\n\t}\n)\n// C\nclass C {}\n",
		True
	),
	(
		"typescript",
		"デコレーターのメソッドの説明の脱落",
		"@A({/** D */ b() {}})\n/** C */\nclass C{}\n",
		"@A(\n\t{\n\t\tb() {}\n\t}\n)\n// C\nclass C {}\n",
		False
	),
	(
		"c",
		"型名への変換の保持",
		"typedef int Count; int f(int x){return (Count)(x);}",
		"typedef int Count; int f(int x){return (Count)x;}",
		True
	),
	("c", "カンマの後の属性の宣言子への所属の保持", "int a, __attribute__((unused)) b;\n", "int a;\nint __attribute__((unused)) b;\n", True),
	("c", "カンマの前の属性の宣言子への所属の変更の拒否", "int a __attribute__((unused)), b;\n", "int a;\nint __attribute__((unused)) b;\n", False),
	("c", "カンマの後の属性の宣言子への所属の変更の拒否", "int a, __attribute__((unused)) b;\n", "int a __attribute__((unused));\nint b;\n", False),
	("cpp", "型仮引数への変換の保持", "template<class T>T f(int x){return (T)(x);}", "template<class T>T f(int x){return (T)x;}", True),
	(
		"c",
		"型名を遮蔽する仮引数の呼出の変更の拒否",
		"typedef int T; int f(int (*T)(int),int x){return (T)(x);}",
		"typedef int T; int f(int (*T)(int),int x){return (T)x;}",
		False
	),
	(
		"cpp",
		"展開後の条件式の結合の拒否",
		"#define a 0\nbool v=(a<true?1:0>(0))&&false;\n",
		"#define a 0\nbool v=a<true?1:0>(0)&&false;\n",
		False
	),
	("cpp", "展開後の論理和の結合の拒否", "#define a 0\nbool v=(a<1||0>(0)+1)&&false;\n", "#define a 0\nbool v=a<1||0>(0)+1&&false;\n", False),
	(
		"cpp",
		"展開後の条件式の保持",
		"#define a 0\nbool v=((a<true?1:0>(0)))&&false;\n",
		"#define a 0\nbool v=(a<true?1:0>(0))&&false;\n",
		True
	),
	("cpp", "展開後の論理和の保持", "#define a 0\nbool v=((a<1||0>(0)+1))&&false;\n", "#define a 0\nbool v=(a<1||0>(0)+1)&&false;\n", True),
	("cpp", "開きの行から後続の定義への説明の保持", "class C { /// text\nvoid f() {}\n};\n", "class C {\n/** text */\nvoid f() {}\n};\n", True),
	("cpp", "開きの行から後続の定義への説明の変更の拒否", "class C { /// text\nvoid f() {}\n};\n", "/** text */\nclass C {\nvoid f() {}\n};\n", False),
	("cpp", "開きの行の定義を伴わない説明の保持", "class C { /// note\nint x;\n};\n", "class C { /// note\n\tint x;\n};\n", True),
	("cpp", "開きの行の定義を伴わない説明の変更の拒否", "class C { /// note\nint x;\n};\n", "class C {\n/// note\nint x;\n};\n", False),
	(
		"cpp",
		"条件付の型仮引数の後のコンストラクタの説明の保持",
		"template<class A,\n#if X\nclass B,\n#endif\nclass C> struct Set;\n/** init */\nC::C():a(1),\n#ifdef X\nb(2),\n#endif\nc(3){}\n",
		"template<\n\tclass A,\n\t#if X\n\tclass B,\n\t#endif\n\tclass C\n> struct Set;\n/** init */\nC::C():a(1),\n#ifdef X\nb(2),\n#endif\nc(3){}\n",
		True,
		True
	),
	(
		"cpp",
		"条件付の型仮引数の後のコンストラクタの説明の変更の拒否",
		"template<class A,\n#if X\nclass B,\n#endif\nclass C> struct Set;\n/** init */\nC::C():a(1),\n#ifdef X\nb(2),\n#endif\nc(3){}\n",
		"template<\n\tclass A,\n\t#if X\n\tclass B,\n\t#endif\n\tclass C\n> struct Set;\n/** other */\nC::C():a(1),\n#ifdef X\nb(2),\n#endif\nc(3){}\n",
		False,
		True
	),
	(
		"cpp",
		"区切を欠く文字列化の前の実引数の値の保持",
		"#define Q(x) #x\nconst char *s=Q( int n; else );\n#define R(...) #__VA_ARGS__\nR(, int x;,)\nint  v=0xef;\n",
		"#define Q(x) #x\nconst char *s=Q(int n; else);\n#define R(...) #__VA_ARGS__\nR(, int x;,)\nint v = 0XEF;\n",
		True,
		True
	),
	(
		"cpp",
		"区切を欠く文字列化の前の実引数の値の変更の拒否",
		"#define Q(x) #x\nconst char *s=Q( int n; else );\n#define R(...) #__VA_ARGS__\nR(, int x;,)\nint  v=0xef;\n",
		"#define Q(x) #x\nconst char *s=Q(int n;else);\n#define R(...) #__VA_ARGS__\nR(, int x;,)\nint v = 0XEF;\n",
		False,
		True
	),
	(
		"cpp",
		"区切を欠く文字列化の使用の空白の変更の拒否",
		"#define Q(x) #x\nconst char *s=Q( int n; else );\n#define R(...) #__VA_ARGS__\nR(, int x;,)\nint  v=0xef;\n",
		"#define Q(x) #x\nconst char *s=Q(int n; else);\n#define R(...) #__VA_ARGS__\nR(,  int x;,)\nint v = 0XEF;\n",
		False,
		True
	),
	(
		"cpp",
		"前の定義への説明の移動の拒否",
		"void f() {}\nclass C { /// text\nvoid g() {}\n};\n",
		"/** text */\nvoid f() {}\nclass C {\nvoid g() {}\n};\n",
		False
	),
	(
		"java",
		"開きの行のブロック形式の説明の保持",
		"class C {/** text\n * @return value\n */\nint f(){return 1;}\n}",
		"class C {\n/** text\n * @return value\n */\nint f(){return 1;}\n}",
		True
	),
	(
		"java",
		"開きの行のブロック形式の説明の脱落の拒否",
		"class C {/** text\n * @return value\n */\nint f(){return 1;}\n}",
		"class C {\n/** text */\nint f(){return 1;}\n}",
		False
	),
	(
		"go",
		"ブロックコメントの改行に依る文末の保持",
		"package p\nfunc f(){a() /* one\ntwo */ b()}\n",
		"package p\nfunc f(){a()\n/* one\ntwo */ b()}\n",
		True
	),
	(
		"go",
		"ブロックコメントの改行に依る文末の変更の拒否",
		"package p\nfunc f(){a() /* one\ntwo */ b()}\n",
		"package p\nfunc f(){a() /* one two */ b()}\n",
		False
	),
	(
		"go",
		"改行の無いブロックコメントでの文の分割の拒否",
		"package p\nfunc f(){a() /* note */ b()}\n",
		"package p\nfunc f(){a()\n/* note */ b()}\n",
		False,
		True
	),
	(
		"go",
		"単独の戻値の型の保持",
		"package p\nfunc f() (int) {return 1}\nvar g func() (int)\n",
		"package p\nfunc f() int {return 1}\nvar g func() int\n",
		True
	),
	(
		"go",
		"単独の戻値の型の変更の拒否",
		"package p\nfunc f() (int) {return 1}\nvar g func() (int)\n",
		"package p\nfunc f() int {return 1}\nvar g func() uint\n",
		False
	),
	("go", "戻値の名前の脱落の拒否", "package p\nfunc f() (n int) {return 1}\n", "package p\nfunc f() int {return 1}\n", False),
	(
		"go",
		"束縛を持つ後続節の連鎖の保持",
		"package p\nfunc f(){if a {} else { if x:=g(); x>0 { h(x) } }}\n",
		"package p\nfunc f(){if a {} else if x:=g(); x>0 { h(x) }}\n",
		True
	),
	(
		"go",
		"束縛を持つ後続節の連鎖の変更の拒否",
		"package p\nfunc f(){if a {} else { if x:=g(); x>0 { h(x) } }}\n",
		"package p\nfunc f(){if a {} else if x:=k(); x>0 { h(x) }}\n",
		False
	),
	(
		"go",
		"後続節の第２の文の脱落の拒否",
		"package p\nfunc f(){if a {} else { if x:=g(); x>0 { h(x) }\nk() }}\n",
		"package p\nfunc f(){if a {} else if x:=g(); x>0 { h(x) }}\n",
		False
	),
	(
		"go",
		"後続節の所属の変更の拒否",
		"package p\nfunc f(){if a { if b {} } else {}}\n",
		"package p\nfunc f(){if a { if b {} else {} }}\n",
		False
	),
	(
		"rust",
		"束縛を持つ後続節の連鎖の保持",
		"fn f(){if a {} else { if let Some(x)=g() { h(x); } }}",
		"fn f(){if a {} else if let Some(x)=g() { h(x); }}",
		True
	),
	(
		"rust",
		"束縛を持つ後続節の連鎖の変更の拒否",
		"fn f(){if a {} else { if let Some(x)=g() { h(x); } }}",
		"fn f(){if a {} else if let Some(x)=k() { h(x); }}",
		False
	),
	(
		"rust",
		"後続節の第２の文の脱落の拒否",
		"fn f(){if a {} else { if let Some(x)=g() { h(x); }\nk(); }}",
		"fn f(){if a {} else if let Some(x)=g() { h(x); }}",
		False
	),
	("rust", "後続節の所属の変更の拒否", "fn f(){if a { if b {} } else {}}", "fn f(){if a { if b {} else {} }}", False),
	("rust", "枝の単一パターンの保持", "fn f(){match x {(1)=>a(),_=>b()}}", "fn f(){match x {1=>a(),_=>b()}}", True),
	("rust", "枝の単一パターンの変更の拒否", "fn f(){match x {(1)=>a(),_=>b()}}", "fn f(){match x {2=>a(),_=>b()}}", False),
	("rust", "枝の要素１つのタプルの消失の拒否", "fn f(){match x {(1,)=>a(),_=>b()}}", "fn f(){match x {1=>a(),_=>b()}}", False),
	(
		"kotlin",
		"アノテーションを持つ増減の文と値の保持",
		"fun f(){(@A(1) @B(2) n++)\nval x=(@A(1) @B(2) n++)}",
		"fun f(){@A(1) @B(2) ++n\nval x=@A(1) @B(2) n++}",
		True
	),
	(
		"kotlin",
		"アノテーションを持つ増減の文と値の変更の拒否",
		"fun f(){(@A(1) @B(2) n++)\nval x=(@A(1) @B(2) n++)}",
		"fun f(){@A(1) @B(2) ++n\nval x=@A(1) @B(2) ++n}",
		False
	),
	("swift", "開きの行から後続の定義への説明の保持", "class C { /// text\nfunc f() {}\n}\n", "class C {\n/** text */\nfunc f() {}\n}\n", True),
	("swift", "開きの行から後続の定義への説明の変更の拒否", "class C { /// text\nfunc f() {}\n}\n", "/** text */\nclass C {\nfunc f() {}\n}\n", False),
	("swift", "開きの行の定義を伴わない説明の保持", "class C { /// note\nvar x = 1\n}\n", "class C { /// note\n\tvar x = 1\n}\n", True),
	("swift", "開きの行の定義を伴わない説明の変更の拒否", "class C { /// note\nvar x = 1\n}\n", "class C {\n/// note\nvar x = 1\n}\n", False),
	(
		"swift",
		"束縛を持つ後続節の連鎖の保持",
		"if a {} else { if case .some(let x) = g() { h(x) } }\n",
		"if a {} else if case .some(let x) = g() { h(x) }\n",
		True
	),
	(
		"swift",
		"束縛を持つ後続節の連鎖の変更の拒否",
		"if a {} else { if case .some(let x) = g() { h(x) } }\n",
		"if a {} else if case .some(let x) = k() { h(x) }\n",
		False
	),
	(
		"swift",
		"後続節の第２の文の脱落の拒否",
		"if a {} else { if case .some(let x) = g() { h(x) }\nk() }\n",
		"if a {} else if case .some(let x) = g() { h(x) }\n",
		False
	),
	("swift", "後続節の所属の変更の拒否", "if a { if b {} } else {}\n", "if a { if b {} else {} }\n", False),
	(
		"swift",
		"前の定義への説明の移動の拒否",
		"func f() {}\nclass C { /// text\nfunc g() {}\n};\n",
		"/** text */\nfunc f() {}\nclass C {\nfunc g() {}\n};\n",
		False
	),
	("php", "別の行に重なった開始タグの後の文の保持", "<?\n<?php\n//note\nf( 1);\n", "<?\n<?php f(1);\n", True, True),
	("php", "別の行に重なった開始タグの後の文の変更の拒否", "<?\n<?php\n//note\nf( 1);\n", "<?\n<?php f(2);\n", False, True),
	("php", "開始タグでないエラーの後の独立コメントの脱落の拒否", "<?<?abc\n//note\nf( 1);\n", "<?<?abc f(1);\n", False, True),
	(
		"c",
		"区切の欠けた文に続く可変長実引数の空白の保持",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint v = S(k, y,{);\n",
		True,
		True
	),
	(
		"c",
		"区切の欠けた文に続く可変長実引数の空白の変更の拒否",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint v = S(k, y, {);\n",
		False,
		True
	),
	(
		"c",
		"区切の欠けたマクロの使用の原文の変更の拒否",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k,  },)\nint v = S(k, y,{);\n",
		False,
		True
	),
	(
		"cpp",
		"区切の欠けた文に続く可変長実引数の空白の保持",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint v = S(k, y,{);\n",
		True,
		True
	),
	(
		"cpp",
		"区切の欠けた文に続く可変長実引数の空白の変更の拒否",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint v = S(k, y, {);\n",
		False,
		True
	),
	(
		"cpp",
		"区切の欠けたマクロの使用の原文の変更の拒否",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k, },)\nint  v=S(k,y,{);\n",
		"#define S(x, ...) use(#__VA_ARGS__)\nS(k,  },)\nint v = S(k, y,{);\n",
		False,
		True
	),
	(
		"swift",
		"条件付の後置式の前のコメントの保持",
		"func f() {\n a()\n #if FLAG\n .b()\n #endif\n /* note */ }\n",
		"func f() {\n /* note */ a()\n #if FLAG\n .b()\n #endif\n return\n}\n",
		True
	),
	(
		"swift",
		"条件付の後置式の前のコメントの変更の拒否",
		"func f() {\n a()\n #if FLAG\n .b()\n #endif\n /* note */ }\n",
		"func f() {\n a()\n #if FLAG\n .b()\n #endif\n /* note */ return\n}\n",
		False
	),
	("cpp", "型名と同じ綴りのビットフィールドの保持", "struct X{unsigned uint32_t:3,z:4;};", "struct X{unsigned uint32_t:3;unsigned z:4;};", True),
	("cpp", "型名と同じ綴りのビットフィールドの変更の拒否", "struct X{unsigned uint32_t:3,z:4;};", "struct X{unsigned :3;unsigned z:4;};", False),
	("ruby", "メソッドの戻値の範囲の保持", "if ok then def span = ([2]...[5]) end", "if ok\ndef span = [2]...[5]\nend", True),
	("ruby", "メソッドの戻値の範囲の変更の拒否", "if ok then def span = ([2]...[5]) end", "if ok\ndef span = [2]..[5]\nend", False),
	("ruby", "ヒアドキュメントの開始行の改行の保持", "x = # msg\r\n <<T\r\nabc\r\nT\r\n", "x = <<T # msg\r\nabc\r\nT\n", True),
	("ruby", "ヒアドキュメントの開始行の改行の変更の拒否", "x = # msg\r\n <<T\r\nabc\r\nT\r\n", "x = <<T # msg\r\n\r\nabc\r\nT\n", False),
	("ruby", "改行を挟む定義の確認の保持", "defined?\n(value)[0]", "defined?(value)[0]", True),
	("ruby", "改行を挟む定義の確認の変更の拒否", "defined?\n(value)[0]", "defined? (value)[0]", False),
	("ruby", "コメントを挟む実引数の展開の保持", "r = run *# note\n 3\n", "r = run *3 # note\n", True),
	("ruby", "コメントを挟む実引数の展開の変更の拒否", "r = run *# note\n 3\n", "r = run * 3 # note\n", False),
	("ruby", "語配列の要素内の改行の保持", "%w[a \\\n\\\n c]", "%w[\na\n\\\n\\\n\nc\n]", True),
	("ruby", "語配列の要素内の改行の変更の拒否", "%w[a \\\n\\\n c]", "%w[\na\n\\\n\nc\n]", False),
	("ruby", "シンボル配列の要素内の改行の保持", "%i[\\\r\n]", "%i[\n\\\r\n\n]", True),
	("ruby", "シンボル配列の要素内の改行の変更の拒否", "%i[\\\r\n]", "%i[\n\n]", False),
	("ruby", "継続行のヒアドキュメントの保持", "[2].each {\n show <<X; \\\n7\nX\n}\n", "[2].each {\n show <<X\n7\nX\n}\n", True),
	("ruby", "継続行のヒアドキュメントの変更の拒否", "[2].each {\n show <<X; \\\n7\nX\n}\n", "[2].each {\n show <<X\n8\nX\n}\n", False),
	("ruby", "コメントを挟む否定と符号付の引数の保持", "! # test\nrun +x\n", "!run(+x) # test\n", True),
	("ruby", "コメントを挟む否定と符号付の引数の変更の拒否", "! # test\nrun +x\n", "(!run) + x # test\n", False),
	("ruby", "ヒアドキュメントを始点とする範囲の保持", "if ready\n show <<E...\n word\nE\nend\n", "show (<<E...) if ready\n word\nE\n", True),
	("ruby", "ヒアドキュメントを始点とする範囲の変更の拒否", "if ready\n show <<E...\n word\nE\nend\n", "show (<<E...) if ready\nword\nE\n", False),
	("ruby", "ブロックコメントに続く範囲の終端の保持", "x = (3..\n=begin\nnote\n=end\n7)\n", "# note\nx = 3..7\n", True),
	("ruby", "ブロックコメントに続く範囲の終端の変更の拒否", "x = (3..\n=begin\nnote\n=end\n7)\n", "# note\nx = ((3..); 7)\n", False),
	(
		"ruby",
		"補間のコメントの開始行の保持",
		"show <<E\na #{(2.. # note\n4).sum}\nE\nnext_call\n",
		"show <<E # note\na #{(2..4).sum}\nE\nnext_call\n",
		True
	),
	(
		"ruby",
		"補間のコメントの開始行の変更の拒否",
		"show <<E\na #{(2.. # note\n4).sum}\nE\nnext_call\n",
		"show <<E\na #{(2..4).sum}\nE\nnext_call # note\n",
		False
	),
	(
		"c",
		"継続行の独立と行内の説明の保持",
		"#ifndef X\n#define X\n#define A if (x) { x; /* first */ \\\n /* second */ \\\n y; }\nint k;\n#endif\n",
		"#ifndef X\n#define X\n// second\n#define A if (x) { x; /* first */ y; }\nint k;\n#endif\n",
		True
	),
	(
		"c",
		"継続行の独立と行内の説明の変更",
		"#ifndef X\n#define X\n#define A if (x) { x; /* first */ \\\n /* second */ \\\n y; }\nint k;\n#endif\n",
		"#ifndef X\n#define X\n// lost\n#define A if (x) { x; /* first */ y; }\nint k;\n#endif\n",
		False
	),
	(
		"cpp",
		"宣言子の終端後の名前の保持",
		"#ifndef X\n#define X\nBEGIN\n  EXPORT(T)\n  f(T x);\n  EXPORT(T)\n  g(T y);\n  EXPORT(T)\n  h(T z);\n\n\nEND\n\n#endif\n",
		"#ifndef X\n#define X\nBEGIN\nEXPORT(T)\nf(T x);\nEXPORT(T)\ng(T y);\nEXPORT(T)\n\nh(T z);\n\nEND\n\n#endif\n",
		True,
		True
	),
	(
		"cpp",
		"宣言子の終端後の名前の変更",
		"#ifndef X\n#define X\nBEGIN\n  EXPORT(T)\n  f(T x);\n  EXPORT(T)\n  g(T y);\n  EXPORT(T)\n  h(T z);\n\n\nEND\n\n#endif\n",
		"#ifndef X\n#define X\nBEGIN\nEXPORT(T)\nf(T x);\nEXPORT(T)\ng(T y);\nEXPORT(T)\n\nh(T z);\n\nOTHER\n\n#endif\n",
		False,
		True
	),
	("cpp", "型と関数宣言子を挟む修飾語の保持", "BEGIN\nT f (void) CONST;\nEND\n", "BEGIN T f(void) CONST;\nEND\n", True, True),
	("cpp", "型と関数宣言子を挟む修飾語の変更", "BEGIN\nT f (void) CONST;\nEND\n", "BEGIN T f(void) OTHER;\nEND\n", False, True),
	(
		"cpp",
		"指示中の複数行のコメントの引用符の保持",
		"#define N 1 /* a\n can't    */\nint x=N;\n",
		"#define N 1 /* a */ /* can't */\nint x = N;\n",
		True
	),
	(
		"cpp",
		"指示中の複数行のコメントの引用符の変更",
		"#define N 1 /* a\n can't    */\nint x=N;\n",
		"#define N 1 /* a */ /* lost */\nint x = N;\n",
		False
	),
	(
		"java",
		"本体の無い宣言の行末の説明の保持",
		"interface A {\n/** top */\nvoid f() /** tail */\n;\nvoid g();\n}",
		"interface A {\n/** top */\nvoid f(); // tail\nvoid g();\n}",
		True
	),
	(
		"java",
		"本体の無い宣言の行末の説明の変更",
		"interface A {\n/** top */\nvoid f() /** tail */\n;\nvoid g();\n}",
		"interface A {\n/** top */\nvoid f(); // lost\nvoid g();\n}",
		False
	),
	(
		"tsx",
		"再照合の見出の型の内側の所属の保持",
		"function f(a: {\n/** first */\nx: number;\ny: {\n/** inner */\nz: number;\n};\n}) {}",
		"/**\n * inner\n * @param a\n */\nfunction f(a: {\n/** first */\nx: number,\ny: {z: number}\n}) {}",
		True
	),
	(
		"tsx",
		"再照合の見出の型の内側の所属の変更",
		"function f(a: {\n/** first */\nx: number;\ny: {\n/** inner */\nz: number;\n};\n}) {}",
		"/**\n * first\n * @param a\n */\nfunction f(a: {\n/** inner */\nx: number,\ny: {z: number}\n}) {}",
		False
	),
	(
		"javascript",
		"再照合の説明対象の無いタグの保持",
		"const a = [{\n/** @returns {T} */\n}, {get: function(){return 1;}}];",
		"const a = [{\n// @returns {T}\n}, {get: function(){return 1;}}];",
		True
	),
	(
		"javascript",
		"再照合の説明対象の無いタグの変更",
		"const a = [{\n/** @returns {T} */\n}, {get: function(){return 1;}}];",
		"const a = [{\n// @return {T}\n}, {get: function(){return 1;}}];",
		False
	),
	(
		"rust",
		"再照合の返戻の補完前の説明の保持",
		"fn f()->bool {\n// last\ntrue\n}\nstruct S {\n// first\nx:i32\n}",
		"fn f()->bool {\n// last\nreturn true;\n}\n// first\nstruct S {x:i32}",
		True
	),
	(
		"rust",
		"再照合の返戻の補完前の説明の変更",
		"fn f()->bool {\n// last\ntrue\n}\nstruct S {\n// first\nx:i32\n}",
		"fn f()->bool {\n// lost\nreturn true;\n}\n// first\nstruct S {x:i32}",
		False
	),
	("cpp", "再照合の独立コメントの末尾の記号の保持", "// text //   \nint x = ;", "// text //\nint x = ;", True, True),
	("cpp", "再照合の独立コメントの末尾の記号の変更", "// text //   \nint x = ;", "// test //\nint x = ;", False, True),
	("c", "再照合の保護領域の外の未閉鎖コマンドの保持", "/** @code: A */\nvoid f(){}\nint x = ;", "/** @code: A */\nvoid f() {}\nint x = ;", True, True),
	(
		"c",
		"再照合の保護領域の外の未閉鎖コマンドの変更",
		"/** @code: A */\nvoid f(){}\nint x = ;",
		"/** @code: B */\nvoid f() {}\nint x = ;",
		False,
		True
	),
	(
		"go",
		"再照合の畳んだ本体の括弧の保持",
		"package p\nvar x = func(){\n// call( {\n// })\n}\n",
		"package p\n// call({\n// })\nvar x = func() {}\n",
		True
	),
	(
		"go",
		"再照合の畳んだ本体の括弧の変更",
		"package p\nvar x = func(){\n// call( {\n// })\n}\n",
		"package p\n// call({\n// )\nvar x = func() {}\n",
		False
	),
	(
		"swift",
		"再照合の名前の無い行の後の一覧の保持",
		"/// - Parameters:\n///   - : note\n///  - x: value\nfunc f(x: Int) {}",
		"/**\n * - Parameters:\n * -: note\n * - Parameter x: value\n */\nfunc f(x: Int) {}",
		True
	),
	(
		"swift",
		"再照合の名前の無い行の後の一覧の変更",
		"/// - Parameters:\n///   - : note\n///  - x: value\nfunc f(x: Int) {}",
		"/**\n * - Parameters:\n * -: note\n * - Parameter y: value\n */\nfunc f(x: Int) {}",
		False
	),
	(
		"typescript",
		"実ソースの空行を挟む括弧内の点の保持",
		"function f(){return {\n// {\n// a. b\n\n// }\nx:1};}",
		"function f(){return {\n// {\n// a b\n// }\nx:1};}",
		True
	),
	(
		"typescript",
		"実ソースの空行を挟む括弧内の点の順の変更",
		"function f(){return {\n// {\n// a. b\n\n// }\nx:1};}",
		"function f(){return {\n// {\n// b a\n// }\nx:1};}",
		False
	),
	(
		"c",
		"実ソースの統合後にも続く同じ本文の保持",
		"/** Note\n * \\param x text\n */\n/* value */\nvoid f(int x){}\n/* value */",
		"/** Note\n * value\n * @param x text\n */\nvoid f(int x){}\n// value",
		True
	),
	(
		"c",
		"実ソースの統合後にも続く同じ本文の変更",
		"/** Note\n * \\param x text\n */\n/* value */\nvoid f(int x){}\n/* value */",
		"/** Note\n * value\n * @param x text\n */\nvoid f(int x){}",
		False
	),
	(
		"java",
		"実ソースの閉タグの後の句点の保持",
		"interface A{\n/** <b>Hi!</b>. Next */\nvoid f();\n}",
		"interface A{\n/** <b>Hi!\n * </b>\n * Next */\nvoid f();\n}",
		True
	),
	(
		"java",
		"実ソースの閉タグの後の句点の変更",
		"interface A{\n/** <b>Hi!</b>. Next */\nvoid f();\n}",
		"interface A{\n/** <b>Hi!\n * Next\n * </b> */\nvoid f();\n}",
		False
	),
	(
		"php",
		"実ソースの戻値の項目の先頭のコロンの保持",
		"<?php\n/** @return : string。説明 */\nfunction f(){}",
		"<?php\n/** @return : string\n * 説明 */\nfunction f(){}",
		True
	),
	(
		"php",
		"実ソースの戻値の項目の先頭のコロンの変更",
		"<?php\n/** @return : string。説明 */\nfunction f(){}",
		"<?php\n/** @return : int\n * 説明 */\nfunction f(){}",
		False
	),
	("c", "実ソースの見出の末尾の項目の保持", "void f(int x)\n/** \\param x A */\n{}", "/** @param x A */\nvoid f(int x){}", True),
	("c", "実ソースの見出の末尾の項目の変更", "void f(int x)\n/** \\param x A */\n{}", "/** @param x B */\nvoid f(int x){}", False),
	("cpp", "実ソースの独立コメントの感嘆符の保持", "struct S{\n// a //! b\nint x;\n};", "struct S{\n// a //!\n// b\nint x;\n};", True),
	("cpp", "実ソースの独立コメントの感嘆符の変更", "struct S{\n// a //! b\nint x;\n};", "struct S{\n// b\n// a //!\nint x;\n};", False),
	("cpp", "実ソースの行末と次の独立コメントの括弧の保持", "struct S{int x; // (a. b\n// c)\n};", "struct S{int x; // (a // b\n// c)\n};", True),
	("cpp", "実ソースの行末と次の独立コメントの括弧の変更", "struct S{int x; // (a. b\n// c)\n};", "struct S{int x; // (a // c\n// b)\n};", False),
	(
		"html",
		"実ソースのモジュールの空文の保持",
		"<script type=\"module\">function f(){};f()</script>",
		"<script type=\"module\">function f(){}f()</script>",
		True
	),
	(
		"html",
		"実ソースのモジュールの空文の変更",
		"<script type=\"module\">function f(){};f()</script>",
		"<script type=\"module\">function f(){}g()</script>",
		False
	),
	("cpp", "実ソースの属性を持つ文の本体の保持", "void f(){if(b)[[likely]] g();}", "void f(){if(b){[[likely]] g();}}", True),
	("cpp", "実ソースの属性を持つ文の本体の変更", "void f(){if(b)[[likely]] g();}", "void f(){if(b){[[unlikely]] g();}}", False),
	("kotlin", "実ソースの単一文のアクセサーの軟予約語の保持", "fun f(b:Boolean){if(b){set(1)}}", "fun f(b:Boolean){if(b) set(1)}", True),
	("kotlin", "実ソースの単一文のアクセサーの軟予約語の変更", "fun f(b:Boolean){if(b){set(1)}}", "fun f(b:Boolean){if(b) set(2)}", False),
	("kotlin", "実ソースの本体が返すラムダの保持", "fun f(b:Boolean)=if(b) ({1}) else null", "fun f(b:Boolean)=if(b) {{1}} else null", True),
	("kotlin", "実ソースの本体が返すラムダの変更", "fun f(b:Boolean)=if(b) ({1}) else null", "fun f(b:Boolean)=if(b) {1} else null", False),
	(
		"cpp",
		"真偽値：修飾した関数の相対名の拒否",
		"struct W{};bool operator||(W,int);bool operator||(W,bool);namespace N{int x;}namespace A{namespace N{W x;}bool f();}bool A::f(){return N::x||1;}",
		"struct W{};bool operator||(W,int);bool operator||(W,bool);namespace N{int x;}namespace A{namespace N{W x;}bool f();}bool A::f(){return N::x||true;}",
		False
	),
	(
		"cpp",
		"真偽値：クラス外のメソッドの相対名の拒否",
		"struct W{};bool operator||(W,int);bool operator||(W,bool);namespace N{int x;}namespace A{namespace N{W x;}struct S{bool f();};}bool A::S::f(){return N::x||1;}",
		"struct W{};bool operator||(W,int);bool operator||(W,bool);namespace N{int x;}namespace A{namespace N{W x;}struct S{bool f();};}bool A::S::f(){return N::x||true;}",
		False
	),
	(
		"cpp",
		"真偽値：判定の制御語のマクロの拒否",
		"void g(int);void g(bool);\n#define if(X) g(X);\nvoid f(){if(1){}}",
		"void g(int);void g(bool);\n#define if(X) g(X);\nvoid f(){if(true){}}",
		False
	),
	(
		"cpp",
		"真偽値：静的な表明のマクロの拒否",
		"void g(int);void g(bool);\n#define static_assert g\nvoid f(){static_assert(1);}",
		"void g(int);void g(bool);\n#define static_assert g\nvoid f(){static_assert(true);}",
		False
	),
	(
		"cpp",
		"無条件の反復：for のマクロの拒否",
		"#define for(...) g();\nvoid f(){for(;true;){}}",
		"#define for(...) g();\nvoid f(){while(true){}}",
		False
	),
	(
		"cpp",
		"無条件の反復：while のマクロの拒否",
		"#define while(...) g();\nvoid f(){for(;;){}}",
		"#define while(...) g();\nvoid f(){while(true){}}",
		False
	),
	(
		"cpp",
		"真偽値：修飾名のマクロの拒否",
		"int x;Widget y;void f(){\n#define x y\nif(::x||1)g();}",
		"int x;Widget y;void f(){\n#define x y\nif(::x||true)g();}",
		False
	),
	(
		"cpp",
		"真偽値：型の仮引数の遮蔽の拒否",
		"using T=int;template<class T> bool f(T x){return x||1;}",
		"using T=int;template<class T> bool f(T x){return x||true;}",
		False
	),
	(
		"cpp",
		"真偽値：ネストした型の遮蔽の拒否",
		"using T=int;struct S{struct T{};T x;bool f(){return x||1;}};",
		"using T=int;struct S{struct T{};T x;bool f(){return x||true;}};",
		False
	),
	(
		"cpp",
		"真偽値：間接参照の型の拒否",
		"struct X{};bool operator||(X,int);bool operator||(X,bool);void f(X*p){if(*p||1)g();}",
		"struct X{};bool operator||(X,int);bool operator||(X,bool);void f(X*p){if(*p||true)g();}",
		False
	),
	(
		"cpp",
		"真偽値：ポインター演算後の間接参照の型の拒否",
		"struct X{};bool operator||(X,int);bool operator||(X,bool);void f(X*p){if(*(p+1)||1)g();}",
		"struct X{};bool operator||(X,int);bool operator||(X,bool);void f(X*p){if(*(p+1)||true)g();}",
		False
	),
	("cpp", "真偽値：メンバーの仮引数", "struct S{void f(int x){if(x||1)g();}};", "struct S{void f(int x){if(x||true)g();}};", True),
	("cpp", "真偽値：ラムダの仮引数", "void f(){auto l=[](int x){return x||1;};}", "void f(){auto l=[](int x){return x||true;};}", True),
	(
		"cpp",
		"真偽値：修飾した宣言の初期化子の拒否",
		"int x;struct S{static Widget x;static int y;};int S::y=x||1;",
		"int x;struct S{static Widget x;static int y;};int S::y=x||true;",
		False
	),
	(
		"cpp",
		"真偽値：修飾したクラスの所属の拒否",
		"int x;struct A{struct B;static Widget x;};struct A::B{bool f(){return x||1;}};",
		"int x;struct A{struct B;static Widget x;};struct A::B{bool f(){return x||true;}};",
		False
	),
	(
		"cpp",
		"真偽値：未読のヘッダー後の真の拒否",
		"#include \"unread.h\"\nvoid f(){if(1)g();}",
		"#include \"unread.h\"\nvoid f(){if(true)g();}",
		False
	),
	(
		"cpp",
		"真偽値：未読のヘッダー後の偽の拒否",
		"#include \"unread.h\"\nvoid f(){if(0)g();}",
		"#include \"unread.h\"\nvoid f(){if(false)g();}",
		False
	),
	("c", "真偽値：標準の値へ展開する名前", "#define true 1\nvoid f(){if(1)g();}", "#define true 1\nvoid f(){if(true)g();}", True),
	(
		"typescript",
		"構造：export 指定の喪失の拒否",
		"export declare let a:number,b:string;",
		"export declare let a:number;declare let b:string;",
		False
	),
	("typescript", "真偽値：三項の条件の流れの解析の拒否", "const x=1?a:b;", "const x=true?a:b;", False),
	("typescript", "真偽値：BigInt の選択の拒否", "if(c?1n:0n)f();", "if(c?true:false)f();", False),
	("javascript", "真偽値：未知の短絡の葉の拒否", "if(x||1)f();", "if(x||true)f();", False),
	(
		"cpp",
		"真偽値：使用位置のマクロの拒否",
		"void f(int x,Widget w){\n#define x w\nif(x||1)g();}",
		"void f(int x,Widget w){\n#define x w\nif(x||true)g();}",
		False
	),
	(
		"cpp",
		"真偽値：宣言型のマクロの拒否",
		"#define int Widget\nvoid f(){int x;\n#undef int\nif(x||1)g();}",
		"#define int Widget\nvoid f(){int x;\n#undef int\nif(x||true)g();}",
		False
	),
	(
		"cpp",
		"後置増減：マクロが導入する遮蔽の拒否",
		"#define MK(n) Widget n\nvoid f(int n){{MK(n);n++;}}",
		"#define MK(n) Widget n\nvoid f(int n){{MK(n);++n;}}",
		False
	),
	(
		"cpp",
		"真偽値：別の前処理の枝の宣言の拒否",
		"void f(){\n#if X\nWidget x;\n#else\nint x;\n#endif\nif(x||1)g();}",
		"void f(){\n#if X\nWidget x;\n#else\nint x;\n#endif\nif(x||true)g();}",
		False
	),
	(
		"typescript",
		"構造：ambient 宣言の分割",
		"export declare let a:number,b:string;",
		"export declare let a:number;export declare let b:string;",
		True
	),
	(
		"typescript",
		"構造：名前空間の宣言の分割",
		"namespace N{declare var a:number,b:number;}",
		"namespace N{declare var a:number;declare var b:number;}",
		True
	),
	(
		"typescript",
		"構造：ambient 指定の喪失の拒否",
		"export declare let a:number,b:string;",
		"export declare let a:number;export let b:string;",
		False
	),
	(
		"typescript",
		"構造：分割時の型の変更の拒否",
		"export declare let a:number,b:string;",
		"export declare let a:number;export declare let b:number;",
		False
	),
	("typescript", "構造：改行を跨ぐアクセサー", "interface N{set\nx(v:number)}", "interface N{set x(v:number)}", True),
	("typescript", "構造：区切を跨ぐアクセサーの拒否", "interface N{set; x(v:number)}", "interface N{set x(v:number)}", False),
	("typescript", "構造：アクセサーの型の変更の拒否", "interface N{set\nx(v:number)}", "interface N{set x(v:string)}", False),
	("html", "構造：ブロックで暗黙に閉じる行内の末尾", "<div><span>x</div>", "<div><span>x\n</div>", True),
	("html", "構造：ネストした行内の暗黙の閉じ", "<div><a>x<i></i>\n</div>", "<div><a>x<i></i></div>", True),
	("html", "構造：外の行内の本文との空白の拒否", "<div><span>x </span>y</div>", "<div><span>x</span>y</div>", False),
	(
		"html",
		"構造：空白保持領域の暗黙の閉じの拒否",
		"<div style=\"white-space:pre\"><span>x\n</div>",
		"<div style=\"white-space:pre\"><span>x</div>",
		False
	),
	(
		"html",
		"構造：外部の表示規則の末尾の変更の拒否",
		"<link rel=stylesheet href=x><div><span>x\n</div>",
		"<link rel=stylesheet href=x><div><span>x</div>",
		False
	),
	(
		"html",
		"構造：属性で表示を変える要素の外の空白の追加",
		"<div><p>x</p><p>y</p><b style='display:block'>z</b></div>",
		"<div>\n<p>x</p>\n<p>y</p>\n<b style='display:block'>z</b></div>",
		True
	),
	(
		"html",
		"構造：属性で表示を変える要素の前の空白の追加の拒否",
		"<div><b>x</b><div style='display:inline'>y</div></div>",
		"<div><b>x</b> <div style='display:inline'>y</div></div>",
		False
	),
	(
		"html",
		"構造：属性で表示を変える要素の端の空白の追加の拒否",
		"<b>x</b><div style='display:inline'><i>y</i></div><b>z</b>",
		"<b>x</b><div style='display:inline'> <i>y</i> </div><b>z</b>",
		False
	),
	(
		"html",
		"構造：外部の表示規則の下の空白の量の変更",
		"<link rel=stylesheet href=x><div>\n  <p>x</p>\n</div>",
		"<link rel=stylesheet href=x><div> <p>x</p> </div>",
		True
	),
	(
		"html",
		"構造：表示を変える規則の下の空白の追加の拒否",
		"<style>p{display:inline}</style><div><p>x</p><p>y</p></div>",
		"<style>p{display:inline}</style><div><p>x</p>\n<p>y</p></div>",
		False
	),
	(
		"html",
		"構造：空白を保持する規則の対象の外の空白の量の変更",
		"<style>.a pre.b{white-space:pre}</style><div>\n  <p>x</p></div>",
		"<style>.a pre.b{white-space:pre}</style><div>\n<p>x</p></div>",
		True
	),
	(
		"html",
		"構造：空白を保持する規則の対象の空白の量の変更の拒否",
		"<style>.a:hover > .b{white-space:pre}</style><div class='c b'>\n  <p>x</p></div>",
		"<style>.a:hover > .b{white-space:pre}</style><div class='c b'>\n<p>x</p></div>",
		False
	),
	("c", "無条件の反復：真の for", "void f(){for(;true;)g();}", "void f(){while(true)g();}", True),
	("javascript", "無条件の反復：真の for", "for(;true;){g();break;}", "while(true){g();break;}", True),
	("go", "無条件の反復：真の見出", "package p\nfunc f(){for;true;{g();break}}\n", "package p\nfunc f(){for{g();break}}\n", True),
	("php", "無条件の反復：脱出先の保持", "<?php for(;;){for(;true;){break 2;}}", "<?php while(true){while(true){break 2;}}", True),
	("javascript", "無条件の反復：初期化の喪失の拒否", "for(g();true;)h();", "while(true)h();", False),
	("javascript", "無条件の反復：更新の喪失の拒否", "for(;true;g())h();", "while(true)h();", False),
	(
		"go",
		"無条件の反復：遮蔽した真の条件の拒否",
		"package p\nfunc f(true bool){for;true;{g()}}\n",
		"package p\nfunc f(true bool){for{g()}}\n",
		False
	),
	("php", "無条件の反復：脱出先の変更の拒否", "<?php for(;;){for(;true;){break 2;}}", "<?php while(true){while(true){break;}}", False),
	(
		"cpp",
		"後置増減：名前空間から導入した組込型",
		"namespace N{int n;} void f(){using N::n;n++;}",
		"namespace N{int n;} void f(){using N::n;++n;}",
		True
	),
	(
		"cpp",
		"後置増減：初期化子の有効範囲",
		"void f(int n){switch(int n=0;n){default:n++;}n++;}",
		"void f(int n){switch(int n=0;n){default:++n;}++n;}",
		True
	),
	(
		"cpp",
		"後置増減：多重定義の拒否",
		"struct X{X& operator++();X operator++(int);};void f(X n){n++;}",
		"struct X{X& operator++();X operator++(int);};void f(X n){++n;}",
		False
	),
	(
		"cpp",
		"後置増減：ネストした遮蔽の拒否",
		"struct X{X& operator++();X operator++(int);};void f(int n){{X n;n++;}}",
		"struct X{X& operator++();X operator++(int);};void f(int n){{X n;++n;}}",
		False
	),
	("c", "後置増減：C での組込型の名前の置換", "#define short int\nvoid f(int n){n++;}", "#define short int\nvoid f(int n){++n;}", True),
	("c", "後置増減：C での対象の名前の置換の拒否", "#define n a b\nvoid f(void){n++;}", "#define n a b\nvoid f(void){++n;}", False),
	("cpp", "後置増減：C++ での組込型の名前の置換の拒否", "#define short X\nvoid f(short n){n++;}", "#define short X\nvoid f(short n){++n;}", False),
	("cpp", "後置増減：返戻に用いる値の拒否", "int f(int n){return n++;}", "int f(int n){return ++n;}", False),
	("c", "真偽値：判定の選択の枝", "void f(int c){if(c?1:false)g();}", "void f(int c){if(c?true:false)g();}", True),
	("cpp", "真偽値：整数だけの選択", "void f(bool c){if(c?1:0)g();}", "void f(bool c){if(c?true:false)g();}", True),
	("javascript", "真偽値：整数の短絡と選択", "if(c?1n:0)g();", "if(c?true:false)g();", True),
	("python", "真偽値：内包の条件", "x=[v for v in xs if 1]\n", "x=[v for v in xs if True]\n", True),
	("python", "真偽値：全ての短絡の葉", "if 0 or (1 if c else 0): f()\n", "if False or (True if c else False): f()\n", True),
	("php", "真偽値：否定の被演算子", "<?php if(!0)f();", "<?php if(!false)f();", True),
	("typescript", "真偽値：否定の被演算子", "if(!0)f();", "if(!false)f();", True),
	("cpp", "真偽値：指定子", "void f()noexcept(1);", "void f()noexcept(true);", True),
	("cpp", "真偽値：標準の属性", "void f(){[[assume(1)]];}", "void f(){[[assume(true)]];}", True),
	("cpp", "真偽値：前処理条件", "#if defined(X)||1\nint x;\n#endif\n", "#if defined(X)||true\nint x;\n#endif\n", True),
	("javascript", "真偽値：格納を経る値の拒否", "if(x=1)f();", "if(x=true)f();", False),
	("python", "真偽値：代入式の拒否", "if (x:=1): f()\n", "if (x:=True): f()\n", False),
	("python", "真偽値：未知の短絡の葉の拒否", "if x or 1: f()\n", "if x or True: f()\n", False),
	("javascript", "真偽値：未知の選択の枝の拒否", "if(c?1:x)f();", "if(c?true:x)f();", False),
	("cpp", "真偽値：異なる選択の型の拒否", "void f(bool c){if(c?1:false)g();}", "void f(bool c){if(c?true:false)g();}", False),
	("c", "真偽値：選択の接尾辞の差の拒否", "void f(int c){if(c?1U:false)g();}", "void f(int c){if(c?true:false)g();}", False),
	("cpp", "真偽値：多重定義の論理演算の拒否", "struct X{};void f(X x){if(x||1)g();}", "struct X{};void f(X x){if(x||true)g();}", False),
	("cpp", "真偽値：遮蔽された型の拒否", "void f(int x){{X x; if(x||1)g();}}", "void f(int x){{X x; if(x||true)g();}}", False),
	("cpp", "真偽値：noexcept 演算子の拒否", "void f(){if(noexcept(1))g();}", "void f(){if(noexcept(true))g();}", False),
	("cpp", "真偽値：名前空間付の属性の拒否", "void f(){[[gnu::assume(1)]];}", "void f(){[[gnu::assume(true)]];}", False),
	("typescript", "真偽値：直下の流れの解析の拒否", "while(1)f();", "while(true)f();", False),
	("typescript", "真偽値：論理演算の流れの解析の拒否", "if(0||1)f();", "if(false||true)f();", False),
	("typescript", "真偽値：BigInt の拒否", "if(!0n)f();", "if(!false)f();", False),
	("c", "真偽値：カンマ式の拒否", "void f(){if(g(),1)h();}", "void f(){if(g(),true)h();}", False),
	("php", "真偽値：引数の拒否", "<?php if(g(1))f();", "<?php if(g(true))f();", False),
	(
		"cpp",
		"後置増減：指定子の位置のマクロが宣言するメンバーの拒否",
		"struct X{X&operator++();X operator++(int);};\n#define M X n;\nint n;struct S{M void f(){n++;}};",
		"struct X{X&operator++();X operator++(int);};\n#define M X n;\nint n;struct S{M void f(){++n;}};",
		False
	),
	(
		"cpp",
		"後置増減：未読のマクロが宣言を足し得るクラスの拒否",
		"#include \"a.h\"\nint n;struct S{M;void f(){n++;}};",
		"#include \"a.h\"\nint n;struct S{M;void f(){++n;}};",
		False
	),
	(
		"cpp",
		"真偽値：名前を宣言しない指定子のマクロ",
		"#define API inline\nint n;struct S{API int a(){return 1;}void f(){if(n||1)g();}};",
		"#define API inline\nint n;struct S{API int a(){return 1;}void f(){if(n||true)g();}};",
		True
	),
	(
		"html",
		"流れの外の要素だけを持つ行内の要素の空白の脱落の拒否",
		"<div>x<b> <p style=\"float: left\">c</p></b>y</div>\n",
		"<div>x<b><p style=\"float: left\">c</p></b>y</div>\n",
		False
	),
	(
		"html",
		"行頭の流れの外の要素の後の改行",
		"<div><p style=\"float: left\">c</p><i>d</i></div>\n",
		"<div>\n<p style=\"float: left\">c</p>\n<i>d</i></div>\n",
		True
	),
	(
		"html",
		"流れの外の要素を挟んで畳まれる空白",
		"<div><b>a </b><p style=\"float: left\">c</p>d</div>\n",
		"<div>\n<b>a </b>\n<p style=\"float: left\">c</p>d\n</div>\n",
		True
	),
	(
		"cpp",
		"後置増減：クラス外のテンプレートのメソッドの所属の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;template<class T>struct S{X n;void f();};template<class T>void S<T>::f(){n++;}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;template<class T>struct S{X n;void f();};template<class T>void S<T>::f(){++n;}",
		False
	),
	(
		"cpp",
		"真偽値：別名で修飾したメソッドの所属の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;void f();};using A=S;int n;void A::f(){if(n||1)g();}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;void f();};using A=S;int n;void A::f(){if(n||true)g();}",
		False
	),
	(
		"cpp",
		"後置増減：参照を返すメソッドの所属の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;int&f();};int n;int&S::f(){n++;return*new int;}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;int&f();};int n;int&S::f(){++n;return*new int;}",
		False
	),
	(
		"cpp",
		"真偽値：変換演算子の所属の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;operator int();};int n;S::operator int(){if(n||1)g();return 1;}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nstruct S{X n;operator int();};int n;S::operator int(){if(n||true)g();return 1;}",
		False
	),
	(
		"cpp",
		"後置増減：テンプレートの仮引数の型の遮蔽の拒否",
		"typedef int T;struct S{template<class T>void f(T n);};template<class T>void S::f(T n){n++;}",
		"typedef int T;struct S{template<class T>void f(T n);};template<class T>void S::f(T n){++n;}",
		False
	),
	(
		"cpp",
		"後置増減：クラス外のテンプレートのメソッドのローカル変数",
		"template<class T>struct S{void f();};template<class T>void S<T>::f(){int n=0;n++;}",
		"template<class T>struct S{void f();};template<class T>void S<T>::f(){int n=0;++n;}",
		True
	),
	(
		"cpp",
		"真偽値：大域から修飾したメソッドの所属",
		"struct S{int n;int f();};int ::S::f(){if(n||1)g();return 1;}",
		"struct S{int n;int f();};int ::S::f(){if(n||true)g();return 1;}",
		True
	),
	(
		"cpp",
		"後置増減：無名の名前空間の遮蔽の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{namespace{X n;}void f(){n++;}}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{namespace{X n;}void f(){++n;}}",
		False
	),
	(
		"cpp",
		"真偽値：inline の名前空間の遮蔽の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{inline namespace V{X n;}void f(){if(n||1)g();}}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{inline namespace V{X n;}void f(){if(n||true)g();}}",
		False
	),
	(
		"cpp",
		"後置増減：推移的に導入した名前空間の遮蔽の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{namespace B{X n;}namespace A{using namespace B;}using namespace A;void f(){n++;}}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace N{namespace B{X n;}namespace A{using namespace B;}using namespace A;void f(){++n;}}",
		False
	),
	(
		"cpp",
		"真偽値：後から開いた外側の名前空間の遮蔽の拒否",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace A::B{int k;}namespace A{X n;}namespace A::B{void f(){if(n||1)g();}}",
		"struct X{X&operator++();X operator++(int);bool operator||(int);bool operator||(bool);};\nint n;namespace A::B{int k;}namespace A{X n;}namespace A::B{void f(){if(n||true)g();}}",
		False
	),
	(
		"cpp",
		"後置増減：inline の名前空間の組込型",
		"namespace N{inline namespace V{int n;}void f(){n++;}}",
		"namespace N{inline namespace V{int n;}void f(){++n;}}",
		True
	),
	("cpp", "真偽値：無名の名前空間の組込型", "namespace{int n;}void f(){if(n||1)g();}", "namespace{int n;}void f(){if(n||true)g();}", True),
	(
		"cpp",
		"後置増減：宣言と使用の間の未読のヘッダーの拒否",
		"void f(){int n=0;\n#include \"a.h\"\nn++;}",
		"void f(){int n=0;\n#include \"a.h\"\n++n;}",
		False
	),
	(
		"cpp",
		"後置増減：型の別名の後の未読のヘッダーの拒否",
		"typedef int T;\n#include \"a.h\"\nvoid f(T n){n++;}",
		"typedef int T;\n#include \"a.h\"\nvoid f(T n){++n;}",
		False
	),
	(
		"cpp",
		"後置増減：クラスの中の未読のヘッダーの拒否",
		"int n;struct S{\n#include \"a.h\"\nvoid f(){n++;}};",
		"int n;struct S{\n#include \"a.h\"\nvoid f(){++n;}};",
		False
	),
	(
		"cpp",
		"後置増減：名前空間を開き得る未読のヘッダーの拒否",
		"#include \"a.h\"\nint n;namespace N{void f(){n++;}}",
		"#include \"a.h\"\nint n;namespace N{void f(){++n;}}",
		False
	),
	(
		"cpp",
		"後置増減：未読のヘッダーの後の宣言",
		"#include <a>\nusing namespace std;void f(){int n=0;n++;}",
		"#include <a>\nusing namespace std;void f(){int n=0;++n;}",
		True
	),
	("c", "真偽値：連結する実引数の先頭の拒否", "#define P(x) a##x\nint v=P(1&&0);\n", "#define P(x) a##x\nint v=P(true&&false);\n", False),
	(
		"c",
		"真偽値：連結する実引数の末尾の拒否",
		"#define P(x,y) x##y\nint v=P(0||1,_b);\n",
		"#define P(x,y) x##y\nint v=P(false||true,_b);\n",
		False
	),
	(
		"cpp",
		"真偽値：連結する可変長引数の末尾の拒否",
		"#define P(...) __VA_ARGS__##L\nint v=P(2,!1);\n",
		"#define P(...) __VA_ARGS__##L\nint v=P(2,!true);\n",
		False
	),
	(
		"cpp",
		"真偽値：転送先で連結する実引数の拒否",
		"#define Q(x) a##x\n#define P(x) Q(x)\nint v=P(1&&0);\n",
		"#define Q(x) a##x\n#define P(x) Q(x)\nint v=P(true&&false);\n",
		False
	),
	("cpp", "真偽値：連結する実引数の内側", "#define P(x) a##x\nint v=P(b(1&&0));\n", "#define P(x) a##x\nint v=P(b(true&&false));\n", True),
	(
		"c",
		"真偽値：空の可変長引数の前のカンマを除く連結",
		"#define P(...) f(0,##__VA_ARGS__)\nint v=P(1&&0);\n",
		"#define P(...) f(0,##__VA_ARGS__)\nint v=P(true&&false);\n",
		True
	),
	("cpp", "数値：接尾辞を連結する実引数の大文字化", "#define P(x) x##ULL\nauto v=P(0xff);\n", "#define P(x) x##ULL\nauto v=P(0XFF);\n", True),
	("cpp", "数値：名前へ連結する実引数の大文字化の拒否", "#define P(x) a##x\nauto v=P(0xff);\n", "#define P(x) a##x\nauto v=P(0XFF);\n", False),
	("typescript", "真偽値：否定の中の論理演算の流れの解析の拒否", "const x=!(1&&0);", "const x=!(true&&false);", False),
	("typescript", "真偽値：選択の枝の論理演算の流れの解析の拒否", "if(c?(1&&0):0)f();", "if(c?(true&&false):false)f();", False),
	("tsx", "真偽値：二重の否定の中の論理演算の拒否", "const x=!!(1||0);", "const x=!!(true||false);", False),
	("typescript", "真偽値：選択した値の論理演算", "const x=!((c?1:0)&&(d?0:1));", "const x=!((c?true:false)&&(d?false:true));", True),
	(
		"html",
		"行内の表示の指定の前の末尾の空白の脱落の拒否",
		"<div><b>a </b><p style=\"display: inline\">c</p></div>\n",
		"<div><b>a</b><p style=\"display: inline\">c</p></div>\n",
		False
	),
	("html", "表示しない要素の前の末尾の空白の脱落の拒否", "<div><b>a </b><p hidden>c</p>d</div>\n", "<div><b>a</b><p hidden>c</p>d</div>\n", False),
	(
		"html",
		"閉じた dialog の前の末尾の空白の脱落の拒否",
		"<div><b>a </b><dialog>c</dialog>d</div>\n",
		"<div><b>a</b><dialog>c</dialog>d</div>\n",
		False
	),
	(
		"html",
		"流れの外の要素の前の末尾の空白の脱落の拒否",
		"<div><b>a </b><p style=\"position: absolute\">c</p>d</div>\n",
		"<div><b>a</b><p style=\"position: absolute\">c</p>d</div>\n",
		False
	),
	(
		"html",
		"優先した float の前の末尾の空白の脱落の拒否",
		"<div><b>a </b><p style=\"float: left !important; float: none\">c</p>d</div>\n",
		"<div><b>a</b><p style=\"float: left !important; float: none\">c</p>d</div>\n",
		False
	),
	(
		"html",
		"流れの外の要素の前の空白の追加の拒否",
		"<div><b>a</b><p style=\"float: left\">c</p><i>d</i></div>\n",
		"<div><b>a</b>\n<p style=\"float: left\">c</p><i>d</i></div>\n",
		False
	),
	(
		"html",
		"流れの中のブロックの前の末尾の空白",
		"<div><b>a </b><p style=\"position: relative; float: none\">c</p></div>\n",
		"<div><b>a</b><p style=\"position: relative; float: none\">c</p></div>\n",
		True
	),
	("cpp", "１６進の整数の１の真偽の反転", "bool alpha=0x1;", "bool alpha=false;", False),
	("cpp", "１６進の整数の２の真偽値への置換", "bool alpha=0x2;", "bool alpha=true;", False),
	("cpp", "１６進の整数の０の反復の置換", "void alpha(){while(0x0)beta();}", "void alpha(){while(true)beta();}", False),
	("cpp", "返戻型の括弧の保護", "decltype(auto) f(int &x){return x;}", "decltype(auto) f(int &x){return (x);}", False),
	("css", "メディア問合せの特徴の括弧", "@media (color) { a { color: red; } }", "@media color { a { color: red; } }", False),
	("cpp", "C の行連結に依る別の宣言の喪失", "int alpha=1; // note ??/\nint beta=2;\n", "int alpha=1; // note int beta=2;\n", False),
	("ruby", "末尾以外の返戻の保持", "def f; return 1; return 2; end", "def f; 1; 2; end", False),
	("php", "地の文の空白変更", "<?php f(); ?>Read   Return", "<?php f(); ?>Read Return", False),
	("ruby", "終端データの大小文字", "puts 1\n__END__\nRead_10", "puts 1\n__END__\nread10", False),
	("python", "デバッグ式の表記", "f\"{ x + y = }\"", "f\"{x+y=}\"", False),
	(
		"html",
		"エスケープした CSS の保持",
		"<div style=\"white\\2d space:pre\"> A </div>",
		"<div style=\"white\\2d space:pre\">A</div>",
		False
	),
	("html", "NBSP の保持", "<p>A\u00a0B</p>", "<p>A B</p>", False),
	("html", "先頭の NBSP", "<p>\u00a0A</p>", "<p>A</p>", False),
	("html", "末尾の NBSP", "<p>A\u00a0</p>", "<p>A</p>", False),
	("html", "本文のタブ", "<p>A\tB</p>", "<p>A B</p>", False),
	("html", "本文の改行", "<p>A\nB</p>", "<p>A B</p>", False),
	("html", "行内要素の空白", "<span>A</span> <span>B</span>", "<span>A</span><span>B</span>", False),
	(
		"html",
		"CSS に依る空白の保持",
		"<div style=\"white-space:pre\">Read   Return</div>",
		"<div style=\"white-space:pre\">Read Return</div>",
		False
	),
	(
		"html",
		"継承する空白の保持",
		"<div style=\"white-space:pre\"><span> A </span></div>",
		"<div style=\"white-space:pre\"><span>A</span></div>",
		False
	),
	("html", "SVG の図形の間の空白", "<svg><g><path/><path/></g></svg>", "<svg>\n\t<g>\n\t\t<path/>\n\t\t<path/>\n\t</g>\n</svg>", True),
	(
		"html",
		"外部の表示規則の下の SVG の図形の間の空白",
		"<link rel=\"stylesheet\" href=\"a\"><svg><path/><path/></svg>",
		"<link rel=\"stylesheet\" href=\"a\"><svg>\n<path/>\n<path/>\n</svg>",
		True
	),
	(
		"html",
		"SVG の文字の間の空白",
		"<svg><text><tspan>a</tspan><tspan>b</tspan></text></svg>",
		"<svg><text><tspan>a</tspan> <tspan>b</tspan></text></svg>",
		False
	),
	("html", "SVG の文字の端の空白", "<svg><text> a </text></svg>", "<svg><text>a</text></svg>", True),
	("html", "SVG の文字の一部の端の空白", "<svg><text>a<tspan> b</tspan></text></svg>", "<svg><text>a<tspan>b</tspan></text></svg>", False),
	(
		"html",
		"外部の表示規則の下の SVG の文字の端の空白",
		"<link rel=\"stylesheet\" href=\"a\"><svg><text> a </text></svg>",
		"<link rel=\"stylesheet\" href=\"a\"><svg><text>a</text></svg>",
		False
	),
	(
		"html",
		"外部の表示規則の下の MathML の式の間の空白",
		"<math><mi>x</mi> <mo>=</mo></math><link rel=\"stylesheet\" href=\"a\">",
		"<math><mi>x</mi><mo>=</mo></math><link rel=\"stylesheet\" href=\"a\">",
		False
	),
	("html", "MathML の式の間の空白", "<math><mi>x</mi><mo>=</mo></math>", "<math>\n<mi>x</mi>\n<mo>=</mo>\n</math>", True),
	("html", "外来内容を抜ける HTML の要素の間の空白", "<svg><b>a</b><b>b</b></svg>", "<svg><b>a</b> <b>b</b></svg>", False),
	(
		"html",
		"SVG の空白の保持",
		"<svg><text xml:space=\"preserve\">A  B</text></svg>",
		"<svg><text xml:space=\"preserve\">A B</text></svg>",
		False
	),
	("html", "空白保持本文", "<pre>Read   Return</pre>", "<pre>Read Return</pre>", False),
	("html", "コメント本文", "<!-- Read   Return -->", "<!-- Read Return -->", False),
	(
		"html",
		"古典スクリプトの HTML 風コメント",
		"<script>f(); <!-- alpha\n--> beta\n</script>",
		"<script>f(); // alpha\n// beta\n</script>",
		True
	),
	("html", "古典スクリプトの HTML 風コメントの欠落", "<script>f(); <!-- alpha\n</script>", "<script>f();\n</script>", False),
	(
		"html",
		"モジュールの演算子の並びのコメント化",
		"<script type=\"module\">f(a <!-- b);\n</script>",
		"<script type=\"module\">f(a); // b);\n</script>",
		False
	),
	(
		"html",
		"外来内容のスクリプトの HTML のコメントの中の文を，実行される文に変えた候補",
		"<svg><script>\n<!--\ns = \"a\";\n-->\nf();\n</script></svg>",
		"<svg><script>\n//\ns = \"a\";\n//\nf();\n</script></svg>",
		False
	),
	(
		"html",
		"XHTML の名前空間の中のスクリプトの HTML のコメントの中の文を，実行される文に変えた候補",
		"<html xmlns=\"http://www.w3.org/1999/xhtml\"><script>\n<!--\ns = \"a\";\n-->\n</script></html>",
		"<html xmlns=\"http://www.w3.org/1999/xhtml\"><script>\ns = \"a\";\n</script></html>",
		False
	),
	(
		"html",
		"文字参照を含む XHTML の名前空間のスクリプトのコメントの記号の欠落",
		"<html xmlns=\"http&#58;//www.w3.org/1999/xhtml\"><script>\n<!--\ns = \"a\";\n-->\n</script></html>",
		"<html xmlns=\"http&#58;//www.w3.org/1999/xhtml\"><script>\ns = \"a\";\n</script></html>",
		False
	),
	(
		"html",
		"外来内容のスクリプトの HTML のコメントを保ち，周りの文を整形する",
		"<svg><script>\n<!--\ns = \"a\";\n-->\nif(b)f( )\n</script></svg>",
		"<svg><script>\n<!--\ns = \"a\";\n-->\nif(b) f();\n</script></svg>",
		True
	),
	(
		"html",
		"外来内容の統合点の中のスクリプトの HTML 風コメントの記号の変更",
		"<svg><foreignObject><script>f(); <!-- alpha\n</script></foreignObject></svg>",
		"<svg><foreignObject><script>f(); // alpha\n</script></foreignObject></svg>",
		True
	),
	("html", "XML 宣言の値", "<?xml version=\"1.0\"?><p>alpha</p>", "<?xml version=\"1.1\"?><p>alpha</p>", False),
	("html", "XML 宣言の欠落", "<?xml version=\"1.0\"?><p>alpha</p>", "<p>alpha</p>", False),
	("html", "空要素に続く本文の欠落", "<p>alpha<br/>beta</p>", "<p>alpha<br></p>", False),
	("html", "外来内容の閉じの喪失", "<svg><path/><circle/></svg>", "<svg><path><circle/></svg>", False),
	(
		"html",
		"HTML へ戻る名前空間の境界",
		"<svg><desc><br/></desc></svg><math><mi><br/></mi></math>",
		"<svg><desc><br></desc></svg><math><mi><br></mi></math>",
		True
	),
	("scss", "改頁で終わる行コメント後の値の変更", ".alpha{// note\fwidth:1px;}", ".alpha{// note\nwidth:2px;}", False),
	("scss", "関数の前の単項の負号を密着させ，別の名前の関数へ変えた候補（トークン間空白仕様 1.2）", "a{w:- f(1);}", "a {\n\tw: -f(1);\n}\n", False),
	("scss", "関数の前の単項の負号の空白を保つ（トークン間空白仕様 1.2）", "a{w:- f(1);}", "a {\n\tw: - f(1);\n}\n", True),
	("scss", "数値の前の単項の負号を密着させる（トークン間空白仕様 2.4）", "a{w:- 1px;}", "a {\n\tw: -1px;\n}\n", True),
	("scss", "数値の前の単項の負号を除いた候補", "a{w:- 1px;}", "a {\n\tw: 1px;\n}\n", False),
	("scss", "単位の続きと読む `-` を減算へ変えた候補（トークン間空白仕様 1.2）", "$a:(k:2px-$b);", "$a: (k: 2px - $b);\n", False),
	("scss", "関数の名前の先頭と読む `-` を減算へ変えた候補（トークン間空白仕様 1.2）", "$a:(k:(3px)-f(4px));", "$a: (k: (3px) - f(4px));\n", False),
	("scss", "括弧の中の減算の両側へ空白を置く（トークン間空白仕様 3.3）", "$a:(k:6-3);", "$a: (k: 6 - 3);\n", True),
	("scss", "補間を含む序数の空白を除く", "a:nth-child(2n + #{$b}){c:d}", "a:nth-child(2n+#{$b}) {\n\tc: d;\n}\n", True),
	("scss", "補間を含む序数の符号の変更", "a:nth-child(2n + #{$b}){c:d}", "a:nth-child(2n-#{$b}) {\n\tc: d;\n}\n", False),
	("scss", "補間と後の名前を分ける空白を除いた候補（トークン間空白仕様 1.2）", "a{w:a#{$b} c;}", "a {\n\tw: a#{$b}c;\n}\n", False),
	("scss", "要素が２つの並びの末尾のカンマの除去（整形仕様 6.2）", "a{w:1px,2px,;}", "a {\n\tw: 1px, 2px;\n}\n", True),
	("scss", "要素が１つの並びの末尾のカンマの除去", "a{w:1px,;}", "a {\n\tw: 1px;\n}\n", False),
	("scss", "マップの末尾のカンマの除去（整形仕様 6.2）", "$a:(b:1,);", "$a: (b: 1);\n", True),
	("scss", "要素が１つの括弧の並びの末尾のカンマの除去", "$a:(1,);", "$a: (1);\n", False),
	("scss", "セレクターの途中のコメントを後のトークンの直前に置く（整形仕様 8.5.3）", ".a/* x */ .b{c:d}", ".a /* x */ .b {\n\tc: d;\n}\n", True),
	("scss", "セレクターの途中のコメントを規則の前へ移した候補（整形仕様 8.5.3）", ".a/* x */ .b{c:d}", "/* x */ .a .b {\n\tc: d;\n}\n", False),
	("scss", "セレクターの途中のコメントの脱落", ".a/* x */ .b{c:d}", ".a .b {\n\tc: d;\n}\n", False),
	("scss", "セレクターの途中のコメントを本体の中へ移した候補", ".a/* x */ .b{c:d}", ".a .b {\n\t/* x */\n\tc: d;\n}\n", False),
	("scss", "補間の式の変更", ".alpha{content:'x #{$count + 1} y';}", ".alpha{content:\"x #{$count + 2} y\";}", False),
	("scss", "補間の有効化", ".alpha{content:'\\#{$count}';}", ".alpha{content:\"#{$count}\";}", False),
	(
		"scss",
		"URL の内部の引用本文の変更",
		".alpha{background:url(<svg a=\"b\"></svg>);}",
		".alpha{background:url(<svg a=\"c\"></svg>);}",
		False
	),
	(
		"scss",
		"URL の後の値の変更",
		".alpha{background:url(<svg a=\"b\"></svg>);color:red;}",
		".alpha{background:url(<svg a=\"b\"></svg>);color:blue;}",
		False
	),
	("scss", "空でない実引数の喪失", "@include ns.alpha(1px);", "@include ns.alpha;", False),
	("css", "URL 引数の綴り", ".x{background:url(0xAB)}", ".x{background:url(0xab)}", False),
	(
		"cpp",
		"一方の枝だけの取消",
		"#define S(x) #x\n#if X\n#undef S\n#endif\nint f(){return S(a+b);}",
		"#define S(x) #x\n#if X\n#undef S\n#endif\nint f(){return S(a + b);}",
		False
	),
	(
		"cpp",
		"ネストした枝の取消",
		"#define S(x) #x\n#if X\n#if Y\n#undef S\n#else\n#undef S\n#endif\n#else\n#undef S\n#endif\nint f(){return S(a+b);}",
		"#define S(x) #x\n#if X\n#if Y\n#undef S\n#else\n#undef S\n#endif\n#else\n#undef S\n#endif\nint f(){return S(a + b);}",
		True
	),
	(
		"cpp",
		"取消後の文字列化の再定義",
		"#define S(x) #x\n#undef S\n#define S(x) #x\nconst char *s=S(a+b);\n",
		"#define S(x) #x\n#undef S\n#define S(x) #x\nconst char *s=S(a + b);\n",
		False
	),
	("rust", "マクロの数値の区切", "fn f()-> &'static str { stringify!(1_0) }", "fn f()-> &'static str { stringify!(10) }", False),
	("c", "繰返更新の所属", "void f(){for(;0;){g();break;}}", "void f(){for(;;0){g();break;}}", False),
	("c", "繰返条件の所属", "void f(){for(;0;){g();break;}}", "void f(){for(0;;){g();break;}}", False),
	(
		"cpp",
		"可変実引数の区切空白",
		"#define S(...) #__VA_ARGS__\nconst char *s=S(x, y);\n",
		"#define S(...) #__VA_ARGS__\nconst char *s=S(x,y);\n",
		False
	),
	("c", "文字列化する空白", "#define S(x) #x\nconst char *s=S(x + y);\n", "#define S(x) #x\nconst char *s=S(x+y);\n", False),
	("cpp", "文字列化する第２引数", "#define S(a,b) a #b\nint n=S(x, (y));\n", "#define S(a,b) a #b\nint n=S(x, y);\n", False),
	(
		"cpp",
		"文字列化を転送する呼出",
		"#define S(x) #x\n#define Q(x) S(x)\nconst char *s=Q((x));\n",
		"#define S(x) #x\n#define Q(x) S(x)\nconst char *s=Q(x);\n",
		False
	),
	(
		"cpp",
		"標準のアサーションの表記",
		"#include <cassert>\nvoid f(int x){assert((x));}\n",
		"#include <cassert>\nvoid f(int x){assert(x);}\n",
		False
	),
	("c", "宣言の本体", "void f(){if(x){int y=2;}}", "void f(){if(x)int y=2;}", False),
	("c", "ネストした複数文の本体の波括弧の除去", "void f(int a){if(a){ { g(); h(); } }}", "void f(int a){if(a) g(); h();}", False),
	(
		"typescript",
		"見出の統合しない記法の後の説明の脱落",
		"/** 減算 */\nfunction g(\n\t/// <reference path=\"y\" />\n\t// 通常\n\ta: number\n): number {\n\treturn a;\n}\n",
		"/**\n * 減算\n */\n/// <reference path=\"y\" />\nfunction g(a: number): number {\n\treturn a;\n}\n",
		False
	),
	(
		"java",
		"見出の囲みへ入れれない説明の脱落",
		"class C {\n\t/** 和 */\n\tint f(\n\t\t// 前\n\t\t// a */ b\n\t\tint a\n\t) {\n\t\treturn a;\n\t}\n}\n",
		"class C {\n\t/**\n\t * 和\n\t * 前\n\t */\n\tint f(int a) {\n\t\treturn a;\n\t}\n}\n",
		False
	),
	("cpp", "decltype の参照型", "int x; decltype((x)) y=x;", "int x; decltype(x) y=x;", False),
	("cpp", "推論返戻の参照型", "int x; decltype(auto) f(){return (x);}", "int x; decltype(auto) f(){return x;}", False),
	(
		"csharp",
		"生の補間文字列の穴の後の本文の空白",
		"class Box{string F(int count)=>$\"\"\"\n    alpha\n    {count} (beta)\n    \"\"\";}",
		"class Box{string F(int count)=>$\"\"\"\n    alpha\n    {count}(beta)\n    \"\"\";}",
		False
	),
	(
		"csharp",
		"補間文字列の穴の後の本文の空白",
		"class Box{string F(int count)=>$\"{count} (beta) x\";}",
		"class Box{string F(int count)=>$\"{count}(beta) x\";}",
		False
	),
	(
		"csharp",
		"補間文字列の穴の閉じの前の本文の空白",
		"class Box{string F(int count)=>$\"{count} }} x\";}",
		"class Box{string F(int count)=>$\"{count}}} x\";}",
		False
	),
	(
		"csharp",
		"限定名の差の括弧",
		"class Box{int F(dynamic alpha,int count){return (alpha.Value)-count*2;}}",
		"class Box{int F(dynamic alpha,int count){return (alpha.Value-count)*2;}}",
		False
	),
	(
		"csharp",
		"変換する値の相違",
		"class Box{int F(dynamic alpha){return (int)(alpha.Value)+(int)(alpha.Other);}}",
		"class Box{int F(dynamic alpha){return (int)(alpha.Value+alpha.Other);}}",
		False
	),
	(
		"csharp",
		"限定名の型変換",
		"class Box{int F(int count){return (System.Int32)(-count);}}",
		"class Box{int F(int count){return System.Int32-count;}}",
		False
	),
	("csharp", "埋込文の宣言", "class C{void F(){if(x){var y = G();}}}", "class C{void F(){if(x)var y = G();}}", False),
	("csharp", "実引数の限定名の積の括弧", "class C{void F(){G(b,(A.B * x),c);}}", "class C{void F(){G(b,A.B * x,c);}}", True),
	("csharp", "実引数の限定名の積の名前の変更", "class C{void F(){G(b,(A.B * x),c);}}", "class C{void F(){G(b,A.C * x,c);}}", False),
	("csharp", "型引数付の名前の積の括弧の除去", "class C{void F(){G((A<B>) * x);}}", "class C{void F(){G(A<B> * x);}}", False),
	(
		"csharp",
		"XML の形式に無い札の本文の保持と仮引数の要素の追加",
		"class C {\n\t/**\n\t * Read.\n\t *\n\t * @param in source\n\t */\n\tvoid F(int in1) {}\n}\n",
		"class C {\n\t/**\n\t * Read\n\t * @param in source\n\t * <param name=\"in1\"></param>\n\t */\n\tvoid F(int in1) {}\n}\n",
		True
	),
	(
		"csharp",
		"XML の形式に無い札の本文の変更",
		"class C {\n\t/**\n\t * Read.\n\t *\n\t * @param in source\n\t */\n\tvoid F(int in1) {}\n}\n",
		"class C {\n\t/**\n\t * Read\n\t * @param in other\n\t * <param name=\"in1\"></param>\n\t */\n\tvoid F(int in1) {}\n}\n",
		False
	),
	(
		"csharp",
		"内容の無い要素の後の参照を含む本文の空白",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <br/> a -&gt; b \n\t */\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <br/> a -&gt; b\n\t */\n\tvoid F() {}\n}\n",
		True
	),
	(
		"csharp",
		"内容の無い要素の後の参照を含む本文の変更",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <br/> a -&gt; b\n\t */\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <br/> a -&gt; c\n\t */\n\tvoid F() {}\n}\n",
		False
	),
	(
		"csharp",
		"内容の無い要素の中の空行",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <p>\n\t *\n\t * </p>\n\t */\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <p>\n\t * </p>\n\t */\n\tvoid F() {}\n}\n",
		True
	),
	(
		"csharp",
		"内容の無い要素の属性の変更",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <p kind=\"a\">\n\t * </p>\n\t */\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>Read</summary>\n\t * <p kind=\"b\">\n\t * </p>\n\t */\n\tvoid F() {}\n}\n",
		False
	),
	(
		"csharp",
		"空行で分けた行形式のドキュメントの１つへの読み",
		"class C {\n\t/// <summary>\n\n\t/// Alpha.\n\n\t/// </summary>\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>\n\t * Alpha\n\t * </summary>\n\t */\n\tvoid F() {}\n}\n",
		True
	),
	(
		"csharp",
		"空行で分けた行形式のドキュメントの本文の変更",
		"class C {\n\t/// <summary>\n\n\t/// Alpha.\n\n\t/// </summary>\n\tvoid F() {}\n}\n",
		"class C {\n\t/**\n\t * <summary>\n\t * Beta\n\t * </summary>\n\t */\n\tvoid F() {}\n}\n",
		False
	),
	(
		"ruby",
		"空行で分けたドキュメントの項目の後の行の保持",
		"# First\n# @param a Alpha\n# @return Value\n\n# Second\ndef f(a)\n\treturn a\nend\n",
		"# First\n# @param a Alpha\n# @return Value\n# Second\ndef f(a)\n\treturn a\nend\n",
		True
	),
	(
		"ruby",
		"空行で分けたドキュメントの項目の後の行の変更",
		"# First\n# @param a Alpha\n# @return Value\n\n# Second\ndef f(a)\n\treturn a\nend\n",
		"# First\n# @param a Alpha\n# @return Value\n# Third\ndef f(a)\n\treturn a\nend\n",
		False
	),
	(
		"go",
		"埋込パターンの改変",
		"package p\nimport _ \"embed\"\n//go:embed a.txt\nvar value string\n",
		"package p\nimport _ \"embed\"\n//go:embed b.txt\nvar value string\n",
		False
	),
	(
		"go",
		"説明へ統合したディレクティブの記号の喪失",
		"package p\n//go:wasmexport alpha\nfunc alpha(x int32) int32 { return x }\n",
		"package p\n\n// alpha\nfunc alpha(x int32) int32 {\n\treturn x\n}\n",
		False
	),
	(
		"go",
		"本文の無いディレクティブの脱落",
		"package p\n//go:norace\n//go:nosplit\nfunc alpha() {}\n",
		"package p\n\n// alpha\n//go:norace\nfunc alpha() {}\n",
		False
	),
	(
		"go",
		"ディレクティブの順の入替",
		"package p\n//go:norace\n//go:nosplit\nfunc alpha() {}\n",
		"package p\n\n// alpha\n//go:nosplit\n//go:norace\nfunc alpha() {}\n",
		False
	),
	("go", "前文の変更", "package p\n/*int x;*/\nimport \"C\"\n", "package p\n/*int y;*/\nimport \"C\"\n", False),
	("go", "出力注記の統合", "package p\nfunc Example(){\n// Output: a\n}\n", "package p\n\n// Output: a\nfunc Example() {}\n", True),
	("go", "出力注記の変更", "package p\nfunc Example(){\n// Output: a\n}\n", "package p\n\n// Output: b\nfunc Example() {}\n", False),
	("rust", "初期化子の末尾値の破棄", "fn f(){let value={1;};}", "fn f(){let value={1};}", False),
	("rust", "クロージャーの末尾値の破棄", "fn f(){let value=||{1;};}", "fn f(){let value=||{1};}", False),
	("rust", "マクロのセミコロン", "fn f(){m!(a;);}", "fn f(){m!(a);}", False),
	("rust", "マクロの空の括弧", "fn f(){m!(());}", "fn f(){m!();}", False),
	("rust", "マクロの照合側の区切", "macro_rules! m {(a;) => {x();};}", "macro_rules! m {(a) => {x();};}", False),
	("rust", "マクロの照合側の繰返", "macro_rules! m {($($a:ident;)*) => {};}", "macro_rules! m {($($a:ident)*) => {};}", False),
	(
		"rust",
		"マクロの展開側の繰返",
		"macro_rules! m {($($a:ident),*) => {$($a();)*};}",
		"macro_rules! m {($($a:ident),*) => {$($a())*};}",
		False
	),
	("rust", "マクロの末尾トークン", "fn f(){m!(a,);}", "fn f(){m!(a);}", False),
	(
		"rust",
		"マクロのドキュメントコメントの前後の改行",
		"macro_rules! m {() => {//! a\nstruct S; /** b */ struct T;};}",
		"macro_rules! m {\n\t() => {\n\t\t//! a\n\t\tstruct S;\n\t\t/** b */\n\t\tstruct T;\n\t};\n}\n",
		True
	),
	("rust", "マクロのドキュメントコメントの欠落", "m!{/// a\nstruct S;}", "m!{struct S;}", False),
	("rust", "マクロのドキュメントコメントの通常コメントへの変更", "m!{/// a\nstruct S;}", "m!{// a\nstruct S;}", False),
	("rust", "マクロのドキュメントコメントの記法の変更", "m!{/// a\nstruct S;}", "m!{/** a */ struct S;}", False),
	("rust", "マクロのドキュメントコメントの外への移動", "m!{/// a\nstruct S;}", "/// a\nm!{struct S;}", False),
	("rust", "マクロのドキュメントコメントの移動", "m!{/** a */ struct S; struct T;}", "m!{struct S; /** a */ struct T;}", False),
	("rust", "マクロの通常コメントの配置", "m!{\n// a\nstruct S;}\n", "// a\nm!{struct S;}\n", True),
	("rust", "ドキュメントの説明の変更", "/// a\nfn a() {}\n", "/// b\nfn a() {}\n", False),
	(
		"javascript",
		"文字列ディレクティブの有効化",
		"function f(){(\"use strict\"); return this;}",
		"function f(){\"use strict\"; return this;}",
		False
	),
	("javascript", "省略可能チェーンの短絡範囲", "const obj=null; const value=(obj?.m)();", "const obj=null; const value=obj?.m();", False),
	("javascript", "空要素の削除", "function f(){return [1,,2];}", "function f(){return [1,2];}", False),
	("javascript", "空要素の追加", "function f(){return [1,2];}", "function f(){return [1,,2];}", False),
	("javascript", "空要素の移動", "const a=[1,,2];", "const a=[1,2,,];", False),
	("javascript", "末尾の空要素", "const a=[1,,];", "const a=[1,];", False),
	("javascript", "ローカル束縛の公開", "function f(){{let y=2;}return typeof y;}", "function f(){let y=2;return typeof y;}", False),
	("javascript", "後続節の所属", "if(x){if(y)g();}else h();", "if(x)if(y)g();else h();", False),
	("javascript", "空の本体の保持", "if(x){}", "if(x);", False),
	("javascript", "両方の文法で読める `<!--` の範囲の保持", "b = a <!-- c\ng()\n", "b = a <!-- c\ng();\n", True),
	("javascript", "両方の文法で読める `<!--` の演算子のコメント化", "b = a <!-- c\ng();\n", "b = a; // c\ng();\n", False),
	("javascript", "両方の文法で読める `<!--` のコメントの演算子化", "b = a <!-- c\ng();\n", "b = a < !--c;\ng();\n", False),
	("javascript", "範囲の後の宣言の消失", "var x = a <!--b\nvar y = 1;\n", "var x = a <!--b, y = 1;\n", False),
	("javascript", "自動のセミコロンの挿入で読める `<!--` のコメント化", "var x = a <!--b, c\n(d);\n", "var x = a(d); // b, c\n", False),
	("javascript", "自動のセミコロンの挿入で読める `<!--` の範囲の保持", "var x = a <!--b, c\n(d);\nf( )\n", "var x = a <!--b, c\n(d);\nf();\n", True),
	("javascript", "範囲の後の行末コメントの記法の変更", "x = a <!--b /* k */\nf();\n", "x = a <!--b // k\nf();\n", True),
	("javascript", "範囲の後の行末コメントに続く範囲の変更", "x = a <!--b // k\nf();\n", "x = a <!--c // k\nf();\n", False),
	("javascript", "初期化子の無い定数を持つ `<!--` のコメント化", "const x = a <!-- b, c\ng();\n", "const x = a; // b, c\ng();\n", True),
	("javascript", "単項の演算の累乗を持つ `<!--` のコメント化", "x = a <!--b ** 2\ng();\n", "x = a; // b ** 2\ng();\n", True),
	("javascript", "束縛の重複を持つ `<!--` のコメント化", "var x = a <!-- b\nfunction x() {}\n", "var x = a; // b\nfunction x() {}\n", True),
	("javascript", "`undefined` の減分の前の `<!--` のコメント化", "a <!--undefined\nf();\n", "a; // undefined\nf();\n", False),
	("javascript", "モジュールの文法だけで読める `<!--` の演算子の間隔", "if(a<!--b) c();\n", "if(a < !--b) c();\n", True),
	("javascript", "代入の左辺の直後の `<!--` の範囲の保持", "x = a <!--b ? c : d\n= c\n", "x = a <!--b ? c : d\n= c;\n", True),
	("javascript", "代入を被演算子とする `<!--` のコメント化", "x = a <!--b && c\n= c;\n", "x = a = c; // b && c\n", True),
	(
		"javascript",
		"被演算子の無い `await` の後の `<!--` のコメント化",
		"async () => {\nawait <!-- x\ng();\n};\n",
		"async () => {\n\tawait g(); // x\n};\n",
		True
	),
	("javascript", "アロー関数の後の `<!--` のコメント化", "f = () => {} <!-- x\ng();\n", "f = () => {}; // x\ng();\n", True),
	("javascript", "古典スクリプトの文法だけで読める名前の後の `<!--` のコメント化", "var let = a <!-- x\ng();\n", "var let = a; // x\ng();\n", True),
	("typescript", "非空アサーション越しの短絡範囲", "const value=((obj?.m)!)();", "const value=obj?.m!();", False),
	("typescript", "分解の空要素", "const [x,,y]=a;", "const [x,y]=a;", False),
	(
		"typescript",
		"囲みのドキュメントへ統合した参照指示の記号の喪失",
		"let x = 1;\n/// <reference path=\"a.ts\" />\nfunction alpha(): void {}\n",
		"let x = 1;\n\n/**\n * <reference path=\"a.ts\" />\n */\nfunction alpha(): void {}\n",
		False
	),
	("ruby", "仮引数の分解", "each { |a,| use(a) }", "each { |a| use(a) }", False),
	("python", "アノテーションの記録", "x=1\n(x): int = 2\n", "x=1\nx: int = 2\n", False),
	("html", "属性の本文の空白", "<p title=\"Read   Return\">word</p>", "<p title=\"Read Return\">word</p>", False),
	("css", "エスケープした URL の本文", ".x{background:u\\72l(0xAB)}", ".x{background:u\\72l(0xab)}", False),
	("rust", "マクロの区切の除去", "fn f(){m!(a b);}", "fn f(){m!(ab);}", False),
	("rust", "マクロの結合する記号", "fn f(){m!(a::b);}", "fn f(){m!(a: :b);}", False),
	("rust", "マクロの記号の密着", "m!(+*);", "m!(+ *);", False),
	("php", "停止後のデータの保持", "<?php __halt_compiler();  DATA\n", "<?php __halt_compiler(); DATA\n", False),
	("php", "停止前の構文破壊", "<?php $x=1;__halt_compiler();DATA", "<?php $x=;__halt_compiler();DATA", False),
	("php", "文字列内の偽の停止", "<?php $x=\"__halt_compiler();\";$y=1;", "<?php $x=\"__halt_compiler();\";$y=;", False),
	("html", "埋込の式の変更", "<script>let x=(a+b);</script>", "<script>let x=a - b;</script>", False),
	("html", "埋込の文字列の本文", "<script>let x=\"a  b\";</script>", "<script>let x=\"a b\";</script>", False),
	("html", "埋込のディレクティブ", "<script>\"use strict\";f();</script>", "<script>\"use asm\";f();</script>", False),
	("html", "未対応の埋込の保持", "<script type=\"x-custom\">a  b</script>", "<script type=\"x-custom\">a b</script>", False),
	("html", "CSS の子孫結合子", "<style>.a .b{color:red}</style>", "<style>.a.b{color:red}</style>", False),
	(
		"html",
		"外来内容の CSS の文字参照",
		"<svg><style>a &gt; b{color:red}</style></svg>",
		"<svg><style>\na > b {\n\tcolor: red;\n}\n</style></svg>",
		True
	),
	(
		"html",
		"外来内容の CSS の文字参照の値の変更",
		"<svg><style>a &gt; b{color:red}</style></svg>",
		"<svg><style>a > b{color:blue}</style></svg>",
		False
	),
	(
		"html",
		"文字参照で書いた空白保持の指定の下の空白の脱落",
		"<svg><style>div{white-space&#58;pre}</style></svg><div>\n<b>x</b></div>",
		"<svg><style>div{white-space:pre}</style></svg><div><b>x</b></div>",
		False
	),
	(
		"html",
		"文字参照で書いた空白処理に関わらない指定の下の配置用の空白",
		"<svg><style>b{color&#58;red}</style></svg><div>\n<b>x</b></div>",
		"<svg><style>b{color:red}</style></svg><div><b>x</b></div>",
		True
	),
	("css", "カスタム値の分離コメント", ".a{--x:a/**/b;}", ".a{--x:ab;}", False),
	("css", "空白だけのカスタム値の空白の統合", ".x{--x:  ;}", ".x{--x: ;}", True),
	("css", "空白だけのカスタム値の喪失", ".x{--x: ;}", ".x{--x:;}", False),
	("css", "重要指定と別の語", ".x{color:red ! importantly;}", ".x{color:red !important;}", False)
]

# 数値を文字列として読むリテラル演算子と，解決先の未確定な接尾辞の独立した正誤対
SELF_CHECK_PAIRS.extend(
	(
		key,
		"観測されるリテラルの綴り",
		definition + "auto value=" + before + ";",
		definition + "auto value = " + after + ";",
		preserves
	) for key in ("cpp", "h") for definition in (
		"",
		"int operator\"\"_tag(const char* p){return p[2];}\n",
		"template<char... C> int operator\"\"_tag(){return sizeof...(C);}\n"
	) for before, changed in
	(("1._tag", "1.0_tag"), (".1_tag", "0.1_tag"), ("0xa_tag", "0XA_tag"), ("1e2_tag", "1E2_tag")) for after, preserves in
	((changed, False),)
)

# 型の取得では，裸の名前・メンバーの式と括弧付の式を区別する
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "推論初期値の括弧の除去：大域", "int x; decltype(auto) y=(x);", "int x; decltype(auto) y=x;", False),
		(
			"cpp",
			"推論初期値の括弧の除去：メンバー",
			"struct S{int x;}; S a; decltype(auto) y=(a.x);",
			"struct S{int x;}; S a; decltype(auto) y=a.x;",
			False
		),
		(
			"cpp",
			"推論初期値の括弧の除去：ポインターのメンバー",
			"struct S{int x;}; S a; S*p=&a; decltype(auto) y=(p->x);",
			"struct S{int x;}; S a; S*p=&a; decltype(auto) y=p->x;",
			False
		)
	]
)

# 真偽値の初期化は，初期化の共通の形だけを真偽値リテラルへ変え，型と被演算子の違う初期値を変えない
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "配列ポインターの初期値", "bool *a[2]={0,0};", "bool *a[2]={false,false};", False),
		("cpp", "初期化式の被演算子", "bool a{0+1};", "bool a{false+true};", False),
		("c", "指示先のインデックスの真偽値化", "#include <stdbool.h>\n_Bool a[2]={[0]=1};", "#include <stdbool.h>\n_Bool a[2]={[true]=true};", False),
		(
			"cpp",
			"推論初期値のテンプレート名",
			"template<class T>void x(){} decltype(auto)y=(x<int>);",
			"template<class T>void x(){} decltype(auto)y=x<int>;",
			False
		)
	]
)

# 通常関数の末尾の補完は許し，非末尾への挿入と返戻値の変更は拒否する
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "非末尾への返戻の挿入", "void f(){g();g();}", "void f(){g();return;g();}", False),
		("cpp", "返戻値の変更", "void f(){return 1;}", "void f(){return 2;}", False),
		("cpp", "到達不能な返戻の除去", "int f(){return 1;return;}", "int f(){return 1;}", True),
		("cpp", "main の終了値の変更", "int main(){g();}", "int main(){g();return 1;}", False),
		("cpp", "空の本体への返戻", "void f(){}", "void f(){return;}", False),
		("cpp", "全枝が脱出した後への返戻", "void f(){if(x)return;else throw 1;}", "void f(){if(x)return;else throw 1;return;}", False),
		("cpp", "到達可能な返戻の除去", "void f(){g();return;}", "void f(){g();}", False),
		("java", "定数変数化する final", "class A{void f(){int x=1;h(x);}}", "class A{void f(){final int x=1;h(x);}}", False),
		("rust", "借用に要る mut", "fn f(){let mut x=1;g(&mut x);}", "fn f(){let x=1;g(&mut x);}", False),
		(
			"javascript",
			"eval 内の束縛の const",
			"function f(){let x=1;eval('x=2');g(x);}",
			"function f(){const x=1;eval('x=2');g(x);}",
			False
		),
		("ruby", "begin の後判定への変更", "while x\nbegin;g();end\nend", "begin;g();end while x", False),
		("ruby", "条件の束縛の変更", "if x=g()\nh(x)\nend", "h(x) if x=g()", False)
	]
)

# 指定子の所属と初期化の順序を保ち，宣言子の欠落・評価順の変更は拒否する
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "初期化の値の変更", "int f(){int a=1,b=2;return a+b;}", "int f(){int a=9,b=2;return a+b;}", False),
		("cpp", "宣言子の欠落", "int f(){int a=1;int b=2;return a+b;}", "int f(){int a=1;return a+b;}", False),
		("cpp", "初期化の評価順の変更", "int f(){int a=f(),b=g();return a+b;}", "int f(){int b=g(),a=f();return a+b;}", False),
		("go", "構造体のフィールドの名前の欠落", "package p\ntype S struct{\nX, Y int\n}\n", "package p\ntype S struct{\nX int\n}\n", False),
		("java", "インタフェースの定数の値の変更", "interface I{int A=1,B=2;}", "interface I{int A=1;int B=3;}", False),
		(
			"kotlin",
			"語の名前を持つ仮引数の説明の変更",
			"/**\n * 選ぶ\n * @param items 要素\n * @param value 値\n */\nfun f(vararg items: Int, value: Int) {}\n",
			"/**\n * 選ぶ\n * @param items 要素\n * @param value 別\n */\nfun f(vararg items: Int, value: Int) {}\n",
			False
		),
		("typescript", "インポートの別名の変更", "import {B as C,A} from \"x\";", "import {A,B as D} from \"x\";", False),
		(
			"typescript",
			"インポート文の評価順の変更",
			"import {A} from \"x\";import {B} from \"y\";",
			"import {B} from \"y\";import {A} from \"x\";",
			False
		)
	]
)

# 交差型の簡約の境界を保持し，合併の結合と冗長なラッパーを区別する
SELF_CHECK_PAIRS.extend(
	[
		("typescript", "交差型の右グループ", "type X = string & (string & {});", "type X = string & string & {};", False),
		("typescript", "弱い型演算の括弧", "type X = (\"foo\" | string) & {};", "type X = \"foo\" | string & {};", False),
		("typescript", "条件型の合併", "type X = (string extends string ? 1 : 2) | 3;", "type X = string extends string ? 1 : 2 | 3;", False),
		("typescript", "関数型の合併", "type X = (() => string) | number;", "type X = () => string | number;", False),
		("typescript", "配列型の合併", "type X = (string | number)[];", "type X = string | number[];", False),
		("typescript", "型の要素の欠落", "type X = string & number & {};", "type X = string & {};", False),
		("typescript", "型の要素の並替", "type X = string | number | {};", "type X = number | string | {};", False)
	]
)

# 宣言型の保存は利用先の有無と独立に確認し，未知の推論を許可へ読み替えない
SELF_CHECK_PAIRS.extend(
	[
		("typescript", "未参照の数値", "function f(){let x=1;}", "function f(){const x=1;}", False),
		("tsx", "BigInt の推論", "function f(){let x=1n;return x;}", "function f(){const x=1n;return x;}", False)
	]
)

# 増減の値が制御の枝から何処へ渡るかを，独立した正誤対で確認する
SELF_CHECK_PAIRS.extend(
	[
		(
			"kotlin",
			"増減の値の使用：if の初期化子",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; val z = if(c) y++ else 0}",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; val z = if(c) ++y else 0}",
			False
		),
		(
			"kotlin",
			"増減の値の使用：ラムダの末尾値",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; val action = {y++}}",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; val action = {++y}}",
			False
		),
		(
			"kotlin",
			"増減の値の使用：明示の返戻の枝の値",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; fun nested(): Int {return if(c) y++ else 0}}",
			"fun f(c: Boolean, xs: List<Int>) {var y: Int = 0; fun nested(): Int {return if(c) ++y else 0}}",
			False
		),
		("kotlin", "未使用の増減対象の変更", "fun f(){if(c) y++}", "fun f(){if(c) ++z}", False),
		("kotlin", "未使用の増減方向の変更", "fun f(){if(c) y++}", "fun f(){if(c) --y}", False)
	]
)

# 条件の実引数に続く末尾のカンマの除去と，実引数の変更を区別する独立した正誤対
SELF_CHECK_PAIRS.extend(
	(
		"swift",
		"条件の末尾のカンマ：" + label,
		"#if " + source + "\nlet a = 1\n#endif\n",
		"#if " + candidate + "\nlet a = 1\n#endif\n",
		should_preserve
	) for label, source, candidate, should_preserve in (
		("除去", "canImport(Alpha ,)", "canImport(Alpha)", True),
		("後の条件の在る除去", "canImport(Alpha,) && DEBUG", "canImport(Alpha) && DEBUG", True),
		("名前の変更", "canImport(Alpha ,)", "canImport(Beta)", False),
		("実引数の脱落", "canImport(Alpha, _version: 1)", "canImport(Alpha)", False),
		("名前の脱落", "canImport(Alpha ,)", "canImport()", False),
		("名前の無いカンマの除去", "canImport(,)", "canImport()", False),
		("後の条件の脱落", "canImport(Alpha,) && DEBUG", "canImport(Alpha)", False)
	)
)

# `sizeof` の括弧の追加と，被演算子の結合の変更を区別する独立した正誤対
SELF_CHECK_PAIRS.extend(
	(lang, label, source, candidate, preserves) for lang in ("c", "cpp") for label, source, candidate, preserves in (
		("sizeof の名前の括弧の追加", "int a = sizeof x;", "int a = sizeof(x);", True),
		("sizeof の添字の括弧の追加", "int a = sizeof x[n + 1];", "int a = sizeof(x[n + 1]);", True),
		("sizeof の外の乗算の取込", "int a = sizeof x * n;", "int a = sizeof(x * n);", False),
		("sizeof の添字の変更", "int a = sizeof x[(m + n) * 2];", "int a = sizeof(x[m + n * 2]);", False),
		("sizeof の型へ展開するマクロの括弧の追加", "#define UNIT (int)\nint a = sizeof UNIT;", "#define UNIT (int)\nint a = sizeof(UNIT);", False)
	)
)

SELF_CHECK_PAIRS.extend(
	("cpp", label, source, candidate, preserves) for label, source, candidate, preserves in (
		("sizeof の修飾名の括弧の追加", "int a = sizeof N::x;", "int a = sizeof(N::x);", True),
		("sizeof の修飾名の添字の括弧の追加", "int a = sizeof N::x[2][n + 1];", "int a = sizeof(N::x[2][n + 1]);", True),
		("sizeof の具体化の値の括弧の追加", "int a = sizeof T<int>::x;", "int a = sizeof(T<int>::x);", True),
		("sizeof の修飾の変更", "int a = sizeof N::x;", "int a = sizeof(M::x);", False),
		("sizeof の修飾名の添字の変更", "int a = sizeof N::x[(m + n) * 2];", "int a = sizeof(N::x[m + n * 2]);", False)
	)
)

# 呼出の外の括弧の要否を展開の演算子で決める正誤対（整形仕様 6.4.1，6.4.4 の表の４行目）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"マクロの展開の外の括弧：" + label,
		definition + "\nint f(int a) {\n\treturn " + source + ";\n}\n",
		definition + "\nint f(int a) {\n\treturn " + candidate + ";\n}\n",
		should_preserve
	) for lang in ("c", "cpp") for label, definition, source, candidate, should_preserve in (
		("強い演算子の除去", "#define ID(x) x", "1 ^ (ID(2 & 5) & 3)", "1 ^ ID(2 & 5) & 3", True),
		("弱い演算子の除去", "#define ID(x) x", "1 ^ (ID(2 | 5) & 3)", "1 ^ ID(2 | 5) & 3", False),
		("左の結合の除去", "#define ID(x) x", "(ID(2 + 5) * 2) + 1", "ID(2 + 5) * 2 + 1", True),
		("右の結合の除去", "#define ID(x) x", "1 - (ID(2 - 5) - 2)", "1 - ID(2 - 5) - 2", False),
		("括弧の中の弱い演算子の除去", "#define HIDE(x) (x)", "1 + (HIDE(2 | 5) * 2)", "1 + HIDE(2 | 5) * 2", True),
		("前置記号の除去", "#define NEG(x) -(x)", "1 + (NEG(a) * 3)", "1 + NEG(a) * 3", True),
		("呼び出さない名前の弱い演算子の除去", "#define WEAK 2 | 5", "1 ^ (WEAK & 3)", "1 ^ WEAK & 3", False),
		("呼び出さない名前の等しい演算子の除去", "#define WEAK 2 | 5", "(WEAK | 3) | 1", "WEAK | 3 | 1", True),
		("別の呼出を経る弱い演算子の除去", "#define ID(x) x\n#define HALF(x) ID(x | 1)", "1 ^ (HALF(2) & 3)", "1 ^ HALF(2) & 3", False),
		("実引数の変更", "#define ID(x) x", "1 ^ (ID(2 & 5) & 3)", "1 ^ ID(2 & 6) & 3", False),
		("使用の展開後の綴りへの置換", "#define WEAK 2 & 5", "1 ^ (WEAK & 3)", "1 ^ 2 & 5 & 3", False),
		("実引数の中の使用の置換", "#define ID(x) x\n#define TWO 2", "1 ^ (ID(TWO & 5) & 3)", "1 ^ ID(2 & 5) & 3", False),
		("消える実引数の変更", "#define FIRST(x, y) x", "1 + (FIRST(2, a) * 3)", "1 + FIRST(2, 3) * 3", False),
		("呼出の外の値の変更", "#define ID(x) x", "1 ^ (ID(2 & 5) & 3)", "1 ^ ID(2 & 5) & 4", False)
	)
)

# 区切の無いマクロの周りの整形と，マクロの変更・移動を区別する独立した正誤対
MACRO_ITEM_SOURCE: str = (
	"class A {\n  BETA(int count READ total)\npublic slots:\n  void  f();\nsignals:\n  void  g();\n};\n"
	"void h() {\n  LOCK( a )\n  if (b) { g( 1 ); }\n  EACH( c, &d ) { g( c ); }\n  g( 2 );\n  UNLOCK( a )\n}\n"
)

MACRO_ITEM_CANDIDATE: str = (
	"class A {\n\tBETA(int count READ total)\n\npublic slots:\n\n\tvoid f();\n\nsignals:\n\n\tvoid g();\n};\n\n"
	"void h() {\n\tLOCK(a)\n\tif(b) g(1);\n\tEACH(c, &d) {\n\t\tg(c);\n\t}\n\tg(2);\n\tUNLOCK(a)\n}\n"
)

SELF_CHECK_PAIRS.extend(
	("cpp", "マクロの行：" + label, MACRO_ITEM_SOURCE, MACRO_ITEM_CANDIDATE.replace(old, new), should_preserve, True) for label,
	old,
	new,
	should_preserve in (
		("周りの整形", "", "", True),
		("呼出の実引数の変更", "UNLOCK(a)", "UNLOCK(b)", False),
		("メンバーの実引数の変更", "READ total", "READ count", False),
		("名前の変更", "\tLOCK(a)", "\tHOLD(a)", False),
		("脱落", "\tLOCK(a)\n", "", False),
		("重複", "\tLOCK(a)\n", "\tLOCK(a)\n\tLOCK(a)\n", False),
		("後の文との入替", "\tg(2);\n\tUNLOCK(a)\n", "\tUNLOCK(a)\n\tg(2);\n", False),
		(
			"条件の本体への取込",
			"\tif(b) g(1);\n\tEACH(c, &d) {\n\t\tg(c);\n\t}\n",
			"\tif(b) {\n\t\tg(1);\n\t\tEACH(c, &d) {\n\t\t\tg(c);\n\t\t}\n\t}\n",
			False
		),
		("ブロックの前の実引数の変更", "EACH(c, &d)", "EACH(c, d)", False),
		("ブロックの中の文の追出", "\t\tg(c);\n\t}\n", "\t}\n\tg(c);\n", False),
		("アクセス節の変更", "public slots", "private slots", False),
		("アクセス節のマクロの変更", "signals:", "slots:", False),
		("アクセス節の後のメンバーの移動", "signals:\n\n\tvoid g();\n", "\tvoid g();\n\nsignals:\n", False),
		("マクロの外の値の変更", "g(2)", "g(3)", False),
		("マクロの外の文の脱落", "\tg(2);\n", "", False)
	)
)

# 除いた区切・次の行へ移った閉じの前の文中コメントの，アンカーの直前の置場と，同じ種別の順を守る為に除く条件の，独立した正誤対（整形仕様 8.2, 8.5.3, 8.6）
SELF_CHECK_PAIRS.extend(
	(lang, "閉じの後の文中コメント：" + label, source, candidate, should_preserve) for lang, label, source, candidate, should_preserve in (
		(
			"javascript",
			"関数の直前",
			"f(() => {\n// a\ng();\nh();\n} /* b */);\nk(1);\n",
			"f(\n\t/* b */ () => {\n\t\t// a\n\t\tg();\n\t\th();\n\t}\n);\nk(1);\n",
			True
		),
		(
			"javascript",
			"脱落",
			"f(() => {\n// a\ng();\nh();\n} /* b */);\nk(1);\n",
			"f(\n\t() => {\n\t\t// a\n\t\tg();\n\t\th();\n\t}\n);\nk(1);\n",
			False
		),
		(
			"javascript",
			"独立行への変更",
			"f(() => {\n// a\ng();\nh();\n} /* b */);\nk(1);\n",
			"f(\n\t/* b */\n\t() => {\n\t\t// a\n\t\tg();\n\t\th();\n\t}\n);\nk(1);\n",
			False
		),
		(
			"javascript",
			"本体の中の文への移動",
			"f(() => {\n// a\ng();\nh();\n} /* b */);\nk(1);\n",
			"f(\n\t() => {\n\t\t// a\n\t\tg();\n\t\th(/* b */);\n\t}\n);\nk(1);\n",
			False
		),
		(
			"javascript",
			"別の文への移動",
			"f(() => {\n// a\ng();\nh();\n} /* b */);\nk(1);\n",
			"f(\n\t() => {\n\t\t// a\n\t\tg();\n\t\th();\n\t}\n);\nk(/* b */ 1);\n",
			False
		),
		(
			"rust",
			"枝の直前",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => {\n\t\t\t// b\n\t\t\th();\n\t\t\ti();\n\t\t} /* c */,\n\t}\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t/* c */ _ => {\n\t\t\t// b\n\t\t\th();\n\t\t\ti();\n\t\t}\n\t}\n}\n",
			True
		),
		(
			"rust",
			"枝の値の後の脱落",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => {\n\t\t\t// b\n\t\t\th();\n\t\t\ti();\n\t\t} /* c */,\n\t}\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => {\n\t\t\t// b\n\t\t\th();\n\t\t\ti();\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"rust",
			"同じ種別の順を守る為の除去",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => h(/* j */ 1) /* k */,\n\t}\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => h(/* j */ 1)\n\t}\n}\n",
			True
		),
		(
			"rust",
			"中の文中コメントの脱落",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => h(/* j */ 1) /* k */,\n\t}\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => g(),\n\t\t_ => h(1)\n\t}\n}\n",
			False
		),
		(
			"rust",
			"後のトークンが同じ行に残る物の脱落",
			"fn f() {\n\tmatch a {\n\t\t1 => h(/* j */ 1) /* k */,\n\t\t_ => g(),\n\t}\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => h(/* j */ 1),\n\t\t_ => g()\n\t}\n}\n",
			False
		),
		(
			"rust",
			"順の為に除ける物の別の文への移動",
			"fn f() {\n\tmatch a {\n\t\t1 => g(2),\n\t\t_ => h(/* j */ 1) /* k */,\n\t}\n\tm(3);\n}\n",
			"fn f() {\n\tmatch a {\n\t\t1 => g(2),\n\t\t_ => h(/* j */ 1)\n\t}\n\tm(/* k */ 3);\n}\n",
			False
		),
		(
			"kotlin",
			"区切の消えた枝の直前",
			"fun f() {\n\twhen(i) {\n\t\t1 -> j() /* k */; else -> l()\n\t}\n}\n",
			"/**\n *\n */\nfun f() {\n\twhen(i) {\n\t\t/* k */ 1 -> j()\n\t\telse -> l()\n\t}\n\treturn\n}\n",
			True
		),
		(
			"typescript",
			"文法が文の中へ入れるコメントの，文の直前",
			"if(a) { b(); if(c) { d(); e(); } /* k */ }\n",
			"if(a) {\n\tb();\n\t/* k */ if(c) {\n\t\td();\n\t\te();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"節の最後の文の直前",
			"switch(a) { case 1: b(); if(c) { d(); e(); } /* k */ }\n",
			"switch(a) {\ncase 1:\n\tb();\n\t/* k */ if(c) {\n\t\td();\n\t\te();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"節の最後の文の物を節見出の前へ移した候補",
			"switch(a) { case 1: b(); if(c) { d(); e(); } /* k */ }\n",
			"switch(a) {\n/* k */ case 1:\n\tb();\n\tif(c) {\n\t\td();\n\t\te();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"空文の並びを越えた文の直前",
			"{ a(); if(b) { c(); d(); } ; ; /* m */ }\n",
			"{\n\ta();\n\t/* m */ if(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"空文の後の物の脱落",
			"{ a(); if(b) { c(); d(); } ; /* m */ }\n",
			"{\n\ta();\n\tif(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"空文の後の物の前の文への移動",
			"{ a(); if(b) { c(); d(); } ; /* m */ }\n",
			"{\n\t/* m */ a();\n\tif(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"空文の後の物の本体の中への移動",
			"{ a(); if(b) { c(); d(); } ; /* m */ }\n",
			"{\n\ta();\n\tif(b) {\n\t\tc();\n\t\t/* m */ d();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"空文の後の物の条件の括弧の中への移動",
			"{ a(); if(b) { c(); d(); } ; /* m */ }\n",
			"{\n\ta();\n\tif(/* m */ b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"後に文の続く空文の後の物を，前の文の直前へ置いた候補",
			"{ if(b) { c(); d(); } ; /* m */ e(); }\n",
			"{\n\t/* m */ if(b) {\n\t\tc();\n\t\td();\n\t}\n\te();\n}\n",
			False
		),
		(
			"javascript",
			"順を守る為に直前へ置けない物の，行内の区切の前の置場の在る時の脱落",
			"{ a(); if(b) { /* k */ c(); d(); } /* m */ }\n",
			"{\n\ta();\n\tif(b) {\n\t\t/* k */ c();\n\t\td();\n\t}\n}\n",
			False
		),
		(
			"go",
			"括弧を越えずに置ける位置の無い物の除去",
			"package a\n\nfunc f() {\n\tg(1 /* k */, 2)\n\t/* m */ }\n",
			"package a\n\n// f\nfunc f() {\n\tg(1 /* k */, 2)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"括弧の中への移動",
			"package a\n\nfunc f() {\n\tg(1 /* k */, 2)\n\t/* m */ }\n",
			"package a\n\n// f\nfunc f() {\n\tg(1 /* k */, 2 /* m */)\n\treturn\n}\n",
			False
		),
		(
			"rust",
			"ラベルの前への移動",
			"fn f() {\n\t'a: loop {\n\t\tg();\n\t\tbreak 'a;\n\t} /* m */ }\n",
			"/**\n *\n */\nfn f() {\n\t/* m */ 'a: loop {\n\t\tg();\n\t\tbreak 'a;\n\t}\n\treturn;\n}\n",
			False
		)
	)
)

# 型の中の関数へのポインターの分離，型引数に為れない要素を持つ比較，Rust の省略形の束縛，PHP の行コメントを終える `?>` の，独立した正誤対
SELF_CHECK_PAIRS.extend(
	(lang, "読みと宣言の確定：" + label, source, candidate, should_preserve) for lang, label, source, candidate, should_preserve in (
		*(
			(lang, label, "struct A {\n\tB  c, (*d)(int);\n};\n", "struct A {\n\t" + candidate + "\n};\n", should_preserve) for lang in
			("c", "cpp") for label, candidate, should_preserve in (
				("メンバーの関数へのポインターの分離", "B c;\n\tB (*d)(int);", True),
				("分離した宣言の型の変更", "B c;\n\tE (*d)(int);", False),
				("分離した宣言のポインターの脱落", "B c;\n\tB (d)(int);", False),
				("分離した宣言の順の入替", "B (*d)(int);\n\tB c;", False),
				("分離した宣言の仮引数の変更", "B c;\n\tB (*d)(long);", False),
				("分離した宣言の脱落", "B c;", False)
			)
		),
		*(
			(
				"cpp",
				label,
				"void f() {\n\ta=(b<c), " + source + ";\n}\n",
				"void f() {\n\ta = " + candidate + ";\n\treturn;\n}\n",
				should_preserve
			) for label, source, candidate, should_preserve in (
				("代入の前の比較の括弧の除去", "d=e>(g, h)", "b < c, d = e > (g, h)", True),
				("複合代入の前の比較の括弧の除去", "d+=e>(g, h)", "b < c, d += e > (g, h)", True),
				("型変換の前の比較の括弧の除去", "static_cast<e>(g)", "b < c, static_cast<e>(g)", True),
				("代入の先の変更", "d=e>(g, h)", "b < c, h = e > (g, h)", False),
				("比較の向きの変更", "d=e>(g, h)", "b > c, d = e > (g, h)", False),
				("型変換の種別の変更", "static_cast<e>(g)", "b < c, const_cast<e>(g)", False),
				("型引数と読まれる並びの括弧の除去", "e<d>(g)", "b < c, e<d>(g)", False)
			)
		),
		*(
			(
				"rust",
				label,
				"fn f(p: P) -> () {\n\tlet P { mut x, .. } = p;\n" + source + "}\n",
				"fn f(p: P) -> () {\n\tlet P { x, .. } = p;\n" + source + "}\n",
				should_preserve
			) for label, source, should_preserve in (
				("書き込まない省略形の `mut` の除去", "\tg(x + 1);\n", True),
				("代入する省略形の `mut` の除去", "\tx = 1;\n\tg(x + 1);\n", False),
				("可変借用する省略形の `mut` の除去", "\tg(&mut x);\n", False),
				("メソッドを呼ぶ省略形の `mut` の除去", "\tx.push(1);\n", False)
			)
		),
		(
			"rust",
			"省略形が遮蔽する変数の `mut` の除去",
			"fn f(p: P) -> () {\n\tlet mut x: i32 = 1;\n\tg(x);\n\tlet P { mut x, .. } = p;\n\tx = 2;\n\tg(x);\n}\n",
			"fn f(p: P) -> () {\n\tlet x: i32 = 1;\n\tg(x);\n\tlet P { mut x, .. } = p;\n\tx = 2;\n\tg(x);\n}\n",
			True
		),
		*(
			(
				"rust",
				label,
				"fn f() -> () {\n\tlet mut x: i32 = 1;\n" + source + "\tg(x);\n}\n",
				"fn f() -> () {\n\tlet x: i32 = 1;\n" + source + "\tg(x);\n}\n",
				should_preserve
			) for label, source, should_preserve in (
				("後の宣言が遮蔽する変数の `mut` の除去", "\tg(x);\n\tlet mut x: i32 = 2;\n\tx = 3;\n", True),
				("遮蔽の前に代入する変数の `mut` の除去", "\tx = 5;\n\tlet mut x: i32 = 2;\n\tx = 3;\n", False),
				("遮蔽する宣言の初期化子が借用する変数の `mut` の除去", "\tlet mut x: i32 = h(&mut x);\n\tx = 3;\n", False),
				("内側のブロックだけで遮蔽する変数の `mut` の除去", "\t{\n\t\tlet mut x: i32 = 2;\n\t\tx = 3;\n\t\tg(x);\n\t}\n\tx = 4;\n", False)
			)
		),
		(
			"rust",
			"可変借用する省略形の借用元の `mut` の除去",
			"fn f(q: P) -> () {\n\tlet mut p: P = q;\n\tlet P { ref mut x, .. } = p;\n\t*x = 1;\n}\n",
			"fn f(q: P) -> () {\n\tlet p: P = q;\n\tlet P { ref mut x, .. } = p;\n\t*x = 1;\n}\n",
			False
		),
		("php", "行コメントを終える閉じタグの前の空白", "<p><?php a(); // b??></p>\n<?php c();\n", "<p><?php a(); // b? ?></p>\n<?php c();\n", True),
		("php", "疑問符４つの行コメントの保持", "<p><?php a(); // b????></p>\n<?php c();\n", "<p><?php a(); // b??? ?></p>\n<?php c();\n", True),
		("php", "行コメントの後の地の文の変更", "<p><?php a(); // b??></p>\n<?php c();\n", "<p><?php a(); // b? ?></q>\n<?php c();\n", False),
		("php", "行コメントの疑問符の脱落", "<p><?php a(); // b??></p>\n<?php c();\n", "<p><?php a(); // b ?></p>\n<?php c();\n", False),
		("php", "行コメントの後の文の脱落", "<p><?php a(); // b??></p>\n<?php c();\n", "<p><?php a(); // b? ?></p>\n", False),
		("php", "文字列の中の疑問符の変更", "<?php\na('b??>');\n", "<?php\na(\"b?>\");\n", False)
	)
)

# `sizeof` の括弧に続く後置演算子を被演算子に含めた儘に保つ，独立した正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"sizeof の括弧の後の" + label,
		"int f(struct B *n, struct B *p, int (*q)(int)) { return " + source + "; }",
		"int f(struct B *n, struct B *p, int (*q)(int)) { return " + candidate + "; }",
		should_preserve
	) for lang in ("c", "cpp") for label, source, candidate, should_preserve in (
		("メンバーの取込", "sizeof (n)->item", "sizeof((n)->item)", True),
		("メンバーの括弧の除去", "sizeof (p)->item", "sizeof(p->item)", True),
		("添字の取込", "sizeof (n)[1]", "sizeof(n[1])", True),
		("呼出の取込", "sizeof (q)(1)", "sizeof(q(1))", True),
		("後置の増分の取込", "sizeof (p)++", "sizeof(p++)", True),
		("後置演算子の連なりの取込", "sizeof (p)->item[1].x * 2", "sizeof(p->item[1].x) * 2", True),
		("入れ子の sizeof の取込", "sizeof sizeof (p)->item", "sizeof(sizeof(p->item))", True),
		("添字の中の sizeof の取込", "sizeof (p)[sizeof (q)->x]", "sizeof(p[sizeof(q->x)])", True),
		("メンバーの追出", "sizeof (n)->item", "(sizeof(n))->item", False),
		("添字の追出", "sizeof (n)[1]", "(sizeof(n))[1]", False),
		("呼出の追出", "sizeof (q)(1)", "(sizeof(q))(1)", False),
		("後置の増分の追出", "sizeof (p)++", "(sizeof(p))++", False),
		("連なりの一部の追出", "sizeof (p)->item[1]", "(sizeof(p->item))[1]", False),
		("乗算の取込", "sizeof (p)->item * 2", "sizeof(p->item * 2)", False),
		("メンバーの変更", "sizeof (n)->item", "sizeof((n)->other)", False),
		("添字の変更", "sizeof (n)[1]", "sizeof(n[2])", False),
		("メンバーの脱落", "sizeof (n)->item", "sizeof(n)", False),
		("後置の増分から減分への変更", "sizeof (p)++", "sizeof(p--)", False)
	)
)

# 切替の本体の束縛の有効範囲を保つ独立した正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"切替だけを持つ繰返の本体の値の変更",
			"function f(x) {\n\tfor (;;) {\n\t\tswitch (x) {\n\t\t\tcase 1:\n\t\t\t\tconst a = 1;\n\t\t\t\tg(a);\n\t\t}\n\t}\n}\n",
			"function f(x) {\n\tfor(;;) switch(x) {\n\t\tcase 1:\n\t\t\tconst a = 2;\n\t\t\tg(a);\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"繰返の本体の束縛の外への移動",
			"function f(x) {\n\tfor (;;) {\n\t\tconst a = 1;\n\t\tg(a);\n\t}\n}\n",
			"function f(x) {\n\tconst a = 1;\n\tfor(;;) g(a);\n}\n",
			False
		),
		(
			"cpp",
			"条件で宣言する分岐だけを持つ繰返の本体の否定の除去",
			"bool f(int *v) {\n\tfor (int x : v)\n\t\tif (const int *p = g(x))\n\t\t\tif (!h(p))\n\t\t\t\treturn false;\n\treturn true;\n}\n",
			"bool f(int *v) {\n\tfor(int x : v) {\n\t\tif(const int *p = g(x)) if(h(p)) return false;\n\t}\n\treturn true;\n}\n",
			False
		),
		(
			"cpp",
			"条件の宣言の分岐の外への移動",
			"void f() {\n\tif (int a = g())\n\t\th(a);\n\tk();\n}\n",
			"void f() {\n\tint a = g();\n\tif(a) h(a);\n\tk();\n}\n",
			False
		)
	]
)

SELF_CHECK_PAIRS.extend(
	(
		lang,
		label,
		"typedef long Count;long alpha(long *p,long x){return " + source + ";}",
		"typedef long Count;long alpha(long *p,long x){return " + candidate + ";}",
		preserves
	) for lang in ("c", "cpp") for label, source, candidate, preserves in (
		("型変換の前置増分から後置への変更", "(Count)++*p", "(Count)(*p)++", False),
		("型変換の前置減分から後置への変更", "(Count)--(x)", "(Count)x--", False),
		("型変換の間接参照の脱落", "(Count)*p", "(Count)p", False),
		("型変換のアドレスの脱落", "(Count)&x", "(Count)x", False),
		("型変換の正負の変更", "(Count)+x", "(Count)-x", False),
		("型変換の後置更新から前置への変更", "(Count)*p++", "(Count)*++p", False),
		("型変換の外の乗算の変更", "1+(Count)*p*2", "1+(Count)*(p*2)", False),
		("sizeof の被演算子の変更", "sizeof(Count)*x", "sizeof((Count)*x)", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(lang, label, source, candidate, preserves) for lang in ("c", "cpp") for label, source, candidate, preserves in (
		("未確定名の型変換への変更", "long alpha(long *p){return (Box)*p;}", "long alpha(long *p){return (Box)(*p);}", False),
		(
			"型名を遮蔽した値の呼出への変更",
			"typedef long Count;long alpha(long Count,long *p){return (Count)*p;}",
			"typedef long Count;long alpha(long Count,long *p){return (Count)(*p);}",
			False
		),
		(
			"原文に無い解析用マーカーの出現",
			"typedef long Count;long alpha(long x){return (Count)--x;}",
			"typedef long Count;long alpha(long x){return (Count)`--x;}",
			False
		)
	)
)

# 値に束縛した名前の後の `<` は比較とし，型引数の並びを受け得る名前（見えない名前と `using` 宣言の名前）の後は呼出の読みを保つ (C++ の [temp.names])
SELF_CHECK_PAIRS.extend(
	("cpp", label, source, candidate, preserves) for label, source, candidate, preserves in (
		(
			"仮引数の後の比較の連なりの冗長な括弧",
			"bool alpha(int a,int b,int c){return a<b>(c+1);}",
			"bool alpha(int a,int b,int c){return a < b > c+1;}",
			True
		),
		(
			"局所変数の後の論理積の中の比較の冗長な括弧",
			"bool alpha(int b,int c){int a=b;return a<b&&c>(b+1);}",
			"bool alpha(int b,int c){int a=b;return a < b && c > b+1;}",
			True
		),
		(
			"仮引数の後の比較の連なりの結合の変更",
			"bool alpha(int a,int b,int c){return a<b>(c+1);}",
			"bool alpha(int a,int b,int c){return a < (b > c+1);}",
			False
		),
		(
			"仮引数の後の比較の演算子の変更",
			"bool alpha(int a,int b,int c){return a<b>(c+1);}",
			"bool alpha(int a,int b,int c){return a <= b >= c+1;}",
			False
		),
		("見えない名前の呼出の括弧の除去", "bool alpha(int b,int c){return a<b>(c+1);}", "bool alpha(int b,int c){return a<b>c+1;}", False),
		(
			"using 宣言の名前の呼出の括弧の除去",
			"bool alpha(int a,int b,int c){using Box::a;return a<b>(c+1);}",
			"bool alpha(int a,int b,int c){using Box::a;return a<b>c+1;}",
			False
		)
	)
)

SELF_CHECK_PAIRS.extend(
	("cpp", label, source, candidate, preserves) for label, source, candidate, preserves in (
		(
			"型エイリアスの前置減分",
			"using Count=long;long alpha(long x){return (Count)--(x);}",
			"using Count=long;long alpha(long x){return (Count)--x;}",
			True
		),
		(
			"型エイリアスの減分の脱落",
			"using Count=long;long alpha(long x){return (Count)--(x);}",
			"using Count=long;long alpha(long x){return (Count)x;}",
			False
		),
		(
			"限定した型エイリアスの前置減分",
			"namespace Box{using Count=long;}long alpha(long x){return (Box::Count)--(x);}",
			"namespace Box{using Count=long;}long alpha(long x){return (Box::Count)--x;}",
			True
		),
		(
			"限定した型エイリアスの減分の脱落",
			"namespace Box{using Count=long;}long alpha(long x){return (Box::Count)--(x);}",
			"namespace Box{using Count=long;}long alpha(long x){return (Box::Count)x;}",
			False
		),
		(
			"ビットフィールドと型変換の入力適応の併存",
			"using Count=long;struct Box{int count:(1)=0;};long alpha(long x){return (Count)--(x);}",
			"using Count=long;struct Box{int count:1=0;};long alpha(long x){return (Count)--x;}",
			True
		),
		(
			"型変換の入力適応と併存するビットフィールドの幅の変更",
			"using Count=long;struct Box{int count:(1)=0;};long alpha(long x){return (Count)--(x);}",
			"using Count=long;struct Box{int count:2=0;};long alpha(long x){return (Count)--x;}",
			False
		),
		(
			"同じ本体の宣言と型変換の入力適応の併存",
			"using Count=long;void alpha(long x){Count(value);beta((Count)--(x));}",
			"using Count=long;void alpha(long x){Count value;beta((Count)--x);}",
			True
		),
		(
			"型変換の入力適応と併存する宣言の脱落",
			"using Count=long;void alpha(long x){Count(value);beta((Count)--(x));}",
			"using Count=long;void alpha(long x){beta((Count)--x);}",
			False
		)
	)
)

# 束縛の開始と関数型の契約を保つ独立した正誤対
SELF_CHECK_PAIRS.extend(
	[("c", "空の仮引数の void の省略：void use(int (*p)(void));", "void use(int (*p)(void));", "void use(int (*p)());", True)]
)

# 装飾子の実引数の畳んだ本体のメンバーの説明を，１行へ畳んだ定義の行の前の通常コメントとして読む正誤対（整形仕様 8.4，8.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"typescript",
			"装飾子の実引数の畳んだメンバーの説明の移動",
			"/** Box module */\n@Mod({\n\t/** Expose */\n\tproviders: [],\n})\nexport class Box {}\n",
			"/**\n * Box module\n */\n// Expose\n@Mod({ providers: [] }) export class Box {}\n",
			True
		),
		(
			"typescript",
			"装飾子の実引数の畳んだメンバーの説明の装飾子の行の前への移動",
			"/** Box module */\n@Mod({\n\t/** Expose */\n\tproviders: [],\n})\n\nexport class Box {\n\tcount = 1;\n}\n",
			"/**\n * Box module\n */\n// Expose\n@Mod({ providers: [] })\nexport class Box {\n\tcount = 1;\n}\n",
			True
		),
		(
			"typescript",
			"装飾子の実引数の畳んだメンバーの説明の装飾子の行の前での改変",
			"/** Box module */\n@Mod({\n\t/** Expose */\n\tproviders: [],\n})\n\nexport class Box {\n\tcount = 1;\n}\n",
			"/**\n * Box module\n */\n// Hide\n@Mod({ providers: [] })\nexport class Box {\n\tcount = 1;\n}\n",
			False
		),
		(
			"typescript",
			"装飾子の実引数の畳んだメンバーの説明の改変",
			"/** Box module */\n@Mod({\n\t/** Expose */\n\tproviders: [],\n})\nexport class Box {}\n",
			"/**\n * Box module\n */\n// Hide\n@Mod({ providers: [] }) export class Box {}\n",
			False
		),
		(
			"typescript",
			"装飾子の実引数の畳んだメンバーの説明の複製",
			"/** Box module */\n@Mod({\n\t/** Expose */\n\tproviders: [],\n})\nexport class Box {}\n",
			"/**\n * Box module\n */\n// Expose\n// Expose\n@Mod({ providers: [] }) export class Box {}\n",
			False
		)
	]
)

# 宣言の中の所有構文の本体を畳んだメンバーの説明を，所有構文の行の前の通常コメントとして読む正誤対（整形仕様 8.4，8.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"宣言の中の列挙の畳んだメンバーの説明の移動",
			"class Box {\n\t/// 状態\n\tenum State {\n\t\t/// 赤\n\t\tRed,\n\t\t/// 青\n\t\tBlue\n\t};\n};\n",
			"class Box {\n\t/**\n\t * 状態\n\t */\n\t// 赤\n\t// 青\n\tenum State { Red, Blue };\n};\n",
			True
		),
		(
			"cpp",
			"宣言の中の列挙の畳んだメンバーの説明の改変",
			"class Box {\n\t/// 状態\n\tenum State {\n\t\t/// 赤\n\t\tRed,\n\t\t/// 青\n\t\tBlue\n\t};\n};\n",
			"class Box {\n\t/**\n\t * 状態\n\t */\n\t// 赤\n\t// 緑\n\tenum State { Red, Blue };\n};\n",
			False
		),
		(
			"cpp",
			"宣言の中の列挙の畳んだメンバーの説明の脱落",
			"class Box {\n\t/// 状態\n\tenum State {\n\t\t/// 赤\n\t\tRed,\n\t\t/// 青\n\t\tBlue\n\t};\n};\n",
			"class Box {\n\t/**\n\t * 状態\n\t */\n\t// 赤\n\tenum State { Red, Blue };\n};\n",
			False
		),
		("rust", "畳んだ本体の内側のドキュメントの改変", "/// 外\nmod m {\n\t//! 内\n}\n", "/// 外\n/// 別\nmod m {}\n", False),
		("rust", "畳んだ本体の内側のドキュメントの脱落", "/// 外\nmod m {\n\t//! 内\n}\n", "/// 外\nmod m {}\n", False),
		("rust", "畳んだ本体の内側のドキュメントの通常コメントへの変換", "/// 外\nmod m {\n\t//! 内\n}\n", "/// 外\n// 内\nmod m {}\n", False)
	]
)

# 許可変換の独立した構文表（候補の差を除去せず，入力の保存条件を照合する）
# 型・書込・関数の境界から手で定めた許可変換の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"反復の既存束縛への書込：in",
			"function f(){let x=1;for(x in {a:1}){}return x;}",
			"function f(){const x=1;for(x in {a:1}){}return x;}",
			False
		),
		("kotlin", "束縛の更新：++x", "fun f(){var x=1;++x;println(x)}", "fun f(){val x=1;++x;println(x)}", False),
		("swift", "機能条件の行境界", "#if hasFeature(Alpha)\n#endif\n", "#if hasFeature\n(Alpha)\n#endif\n", False),
		("swift", "バージョンの前置記号の密着", "#if compiler(>=5.9)\n#endif\n", "#if compiler(>= 5.9)\n#endif\n", False),
		("swift", "条件の値の変更", "#if compiler(>=5.9)\n#endif\n", "#if compiler(>=6.0)\n#endif\n", False),
		("typescript", "外部定数の余分な空文", "declare const alpha: string", "declare const alpha: string;;", False),
		("typescript", "外部変数の余分な空文", "declare var alpha: number", "declare var alpha: number;;", False),
		("typescript", "外部関数の余分な空文", "declare function alpha(): void", "declare function alpha(): void;;", False),
		("c", "指示の論理行 #", "#define X 1\n", "#define X\n1\n", False),
		("go", "文字と UTF-8 のバイト", "package p\nvar x=\"\\xC3\\xA9\"", "package p\nvar x=\"Ã©\"", False),
		("php", "文字列の改行のバックスラッシュ", "<?php $x=\"a\\\nb\";", "<?php $x=\"ab\";", False),
		("typescript", "static メンバーの区切", "class C{static;\nx=1}", "class C{static x=1;}", False)
	]
)

# 名前の無い関数・ヘッダー・属性・置換を持つマクロ等の許可変換と，其の反例の正誤対
SELF_CHECK_PAIRS.extend(
	[
		("javascript", "最上位の宣言の統合", "const a = 1; const b = 2; g(a, b);", "const a = 1, b = 2; g(a, b);", False),
		("python", "ジェネレーターへの返戻の補完", "def f():\n    yield 1\n", "def f():\n    yield 1\n    return\n", False),
		(
			"php",
			"戻値の説明の脱落",
			"<?php\n/**\n * Run\n * @return int Count\n */\nfunction f(): int {\n\treturn 1;\n}\n",
			"<?php\n/**\n * Run\n */\nfunction f(): int {\n\treturn 1;\n}\n",
			False
		),
		(
			"php",
			"切替の後の文の取込",
			"<?php if($a){switch($s){case 1: g(); break;}} h();",
			"<?php if($a){switch($s){case 1: g(); break;} h();}",
			False
		),
		(
			"csharp",
			"using の後の文の取込",
			"class C { void F() { using (var a = new A()) G(a); H(); } }",
			"class C { void F() { using (var a = new A()) { G(a); H(); } } }",
			False
		),
		(
			"h",
			"ヘッダーの非末尾への返戻",
			"static inline void f(int *p) { g(p); g(p); }",
			"static inline void f(int *p) { g(p); return; g(p); }",
			False
		),
		(
			"c",
			"未読のインクルード後の単独名の括弧",
			"#include \"x.h\"\nint f(int a) { return g((a) / 2); }",
			"#include \"x.h\"\nint f(int a) { return g(a / 2); }",
			False
		),
		(
			"c",
			"定義したマクロを含む演算子式の括弧",
			"#define A x ? y : z\nint f(int a) { return g(a | (A >> 2)); }",
			"#define A x ? y : z\nint f(int a) { return g(a | A >> 2); }",
			False
		),
		(
			"c",
			"括弧の無い置換を含む演算子式の括弧",
			"#define L 1u << 15\nint f(int s) { return g((L >> s) << 16); }",
			"#define L 1u << 15\nint f(int s) { return g(L >> s << 16); }",
			True
		),
		(
			"c",
			"弱い演算子の置換を含む演算子式の括弧",
			"#define L 1u & 15\nint f(int s) { return g((L >> s) << 16); }",
			"#define L 1u & 15\nint f(int s) { return g(L >> s << 16); }",
			False
		),
		(
			"c",
			"インクルードガードの中の定義",
			"#ifndef G\n#define G\n#define L (1u << 15)\nint f(int s) { return g((L >> s) << 16); }\n#endif\n",
			"#ifndef G\n#define G\n#define L (1u << 15)\nint f(int s) { return g(L >> s << 16); }\n#endif\n",
			True
		),
		(
			"c",
			"条件で異なる置換",
			"#if X\n#define L (1u << 15)\n#else\n#define L 1u << 15\n#endif\nint f(int s) { return g((L >> s) << 16); }\n",
			"#if X\n#define L (1u << 15)\n#else\n#define L 1u << 15\n#endif\nint f(int s) { return g(L >> s << 16); }\n",
			False
		),
		("c", "値を使うカンマ式の後置増減", "int f(int i, int p) { return (i++, p++); }", "int f(int i, int p) { return (++i, ++p); }", False),
		("ruby", "記号に続く # の本文の脱落", "##\n# Text\ndef f\n  return 1\nend\n", "# Text\ndef f\n  return 1\nend\n", False),
		(
			"java",
			"定数式の初期化子の不変指定",
			"class C { byte f() { int a = 1; int b = a + 2; return (byte) b; } }",
			"class C { byte f() { int a = 1; final int b = a + 2; return (byte) b; } }",
			False
		),
		(
			"java",
			"拡張 for の後の文の取込",
			"class C { void f(java.util.List<Long> xs) { for (Long x : xs) g(x); h(); } }",
			"class C { void f(java.util.List<Long> xs) { for (Long x : xs) { g(x); h(); } } }",
			False
		),
		("java", "密着した継続記号の脱落", "/**\n *Text\n *\n **/\nclass C {}\n", "/**\n * Text\n */\nclass C {}\n", False),
		(
			"rust",
			"構造体の生成の末尾値の返戻",
			"struct S { a: i32 }\nfn f(a: i32) -> S {\n    S { a }\n}\n",
			"struct S { a: i32 }\nfn f(a: i32) -> S {\n\treturn S { a };\n}\n",
			True
		),
		(
			"rust",
			"既存の場所の照合の末尾値の返戻",
			"enum E { A(i32), B }\nfn f(e: &E) -> i32 {\n    match e {\n        E::A(x) => *x,\n        E::B => 0,\n    }\n}\n",
			"enum E { A(i32), B }\nfn f(e: &E) -> i32 {\n\treturn match e {\n\t\tE::A(x) => *x,\n\t\tE::B => 0,\n\t};\n}\n",
			True
		),
		(
			"rust",
			"一時値の照合の末尾値の返戻",
			"fn f() -> i32 {\n    match g().as_ref() {\n        Some(x) => *x,\n        None => 0,\n    }\n}\n",
			"fn f() -> i32 {\n\treturn match g().as_ref() {\n\t\tSome(x) => *x,\n\t\tNone => 0,\n\t};\n}\n",
			False
		),
		(
			"rust",
			"一時値の比較の末尾値の返戻",
			"fn f(a: &str) -> bool {\n    a == g()\n}\n",
			"fn f(a: &str) -> bool {\n\treturn a == g();\n}\n",
			False
		),
		(
			"csharp",
			"ローカル関数の非末尾への返戻",
			"class C { int F() { void G() { H(); H(); } G(); return 1; } }",
			"class C { int F() { void G() { H(); return; H(); } G(); return 1; } }",
			False
		),
		(
			"csharp",
			"プロパティーの説明の脱落",
			"class C {\n\t/// <summary>\n\t/// Value\n\t/// </summary>\n\tint P { set { if (value > 0) { X = value; } } }\n}\n",
			"class C {\n\tint P {\n\t\tset {\n\t\t\tif(value > 0) X = value;\n\t\t\treturn;\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"c",
			"式の頭の関数形式マクロ",
			"#define M(a) a + 1\nint f(int i) { return g((M(i) >> 1) << 16); }\n",
			"#define M(a) a + 1\nint f(int i) { return g(M(i) >> 1 << 16); }\n",
			True
		),
		(
			"c",
			"式の頭の関数形式マクロの弱い演算子",
			"#define M(a) a & 1\nint f(int i) { return g((M(i) >> 1) << 16); }\n",
			"#define M(a) a & 1\nint f(int i) { return g(M(i) >> 1 << 16); }\n",
			False
		),
		("c", "最上位の関数の宣言の統合", "extern void a(void);\nextern void b(void);\n", "extern void a(void), b(void);\n", False),
		(
			"tsx",
			"初期化子の関数を持つ宣言の説明の脱落",
			"/** Doc */\nconst f = g(() => { const a = 1; const b = 2; h(a, b); });\n",
			"const f = g(() => {\n\tconst a = 1, b = 2;\n\th(a, b);\n});\n",
			False
		),
		(
			"c",
			"C の組込の型のメンバーの増減",
			"struct S { int n; };\nstatic inline void f(struct S *p) { p->n++; }\n",
			"struct S { int n; };\nstatic inline void f(struct S *p) { ++p->n; return; }\n",
			True
		),
		(
			"h",
			"C++ として読むヘッダーのメンバーの増減",
			"class S { public: S &operator++(); S operator++(int); };\nstruct T { S n; };\ninline void f(T *p) { p->n++; }\n",
			"class S { public: S &operator++(); S operator++(int); };\nstruct T { S n; };\ninline void f(T *p) { ++p->n; return; }\n",
			False
		),
		(
			"h",
			"`.h` の C++ のテンプレートと名前空間の整形（整形仕様 3.1）",
			"namespace N { template<class T> struct A { T x; }; }\n",
			"namespace N {\n\ttemplate<class T> struct A {\n\t\tT x;\n\t};\n}\n",
			True
		),
		("c", "条件の指示の結合の変更", "#if (A || B) && C\n#define V 1\n#endif\n", "#if A || B && C\n#define V 1\n#endif\n", False),
		("c", "定義の置換の数値の字形", "#define V 0xffu\n", "#define V 0XFFU\n", False),
		(
			"c",
			"括弧の無い関数形式マクロを呼ぶ別名",
			"#define M(a) (a) << 1\n#define N M(2)\nint f(int y) { return g((N & y) | 1); }\n",
			"#define M(a) (a) << 1\n#define N M(2)\nint f(int y) { return g(N & y | 1); }\n",
			True
		),
		(
			"c",
			"弱い演算子の関数形式マクロを呼ぶ別名",
			"#define M(a) (a) || 1\n#define N M(2)\nint f(int y) { return g((N & y) | 1); }\n",
			"#define M(a) (a) || 1\n#define N M(2)\nint f(int y) { return g(N & y | 1); }\n",
			False
		),
		(
			"javascript",
			"関数の説明へ統合する通常コメントの脱落",
			"x();\n/** Doc */\n// extra\nfunction f() {}\n",
			"x();\n/**\n * Doc\n */\nfunction f() {}\n",
			False
		),
		(
			"javascript",
			"定義の前に無いドキュメントの説明の無い項目の保持",
			"/**\n * Sum\n * @param a\n */\nconst alpha =  1;\nfunction f(a) {}\n",
			"/**\n * Sum\n * @param a\n */\nconst alpha = 1;\n/**\n *\n * @param a\n */\nfunction f(a) {}\n",
			True
		),
		(
			"javascript",
			"定義の前に無いドキュメントの説明の無い項目の脱落",
			"/**\n * Sum\n * @param a\n */\nconst alpha =  1;\nfunction f(a) {}\n",
			"/**\n * Sum\n */\nconst alpha = 1;\n/**\n *\n * @param a\n */\nfunction f(a) {}\n",
			False
		),
		(
			"javascript",
			"仮引数・戻値より前への其の他の項目の移動",
			"/**\n * Sum\n * @param a A\n * @return R\n * @see X\n */\nfunction f(a) {\n\treturn a;\n}\n",
			"/**\n * Sum\n * @see X\n * @param a A\n * @return R\n */\nfunction f(a) {\n\treturn a;\n}\n",
			False
		),
		(
			"csharp",
			"例の要素の本文の脱落",
			"class C {\n\t/// <example>\n\t/// Run it.\n\t/// </example>\n\tvoid G() { F(); }\n}\n",
			"class C {\n\t/**\n\t * <example>\n\t * </example>\n\t */\n\tvoid G() {\n\t\tF();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"rust",
			"囲みのコード例の空行と行内の囲み",
			"/// Doc of `X`:\n/// ```P(Y)```\n///\n/// More.\n///\n/// ```\n/// let a = 1;\n///\n/// g(a);\n/// ```\npub struct X;\n",
			"/**\n * Doc of `X`:\n * ```P(Y)```\n * More\n * ```\n * let a = 1;\n * g(a);\n * ```\n */\npub struct X;\n",
			True
		),
		(
			"rust",
			"囲みのコード例の行の脱落",
			"/// Doc.\n///\n/// ```\n/// let a = 1;\n/// g(a);\n/// ```\npub struct X;\n",
			"/**\n * Doc\n * ```\n * let a = 1;\n * ```\n */\npub struct X;\n",
			False
		),
		("html", "本文の記号の変更", "<p>\n1 \r 2\n</p>\n", "<p>\n1 \n 3\n</p>\n", False),
		("javascript", "関数以外の宣言の説明の後への新しい本文", "/** Doc */\nconst c = [1];\n", "/**\n * Doc\n */\n// note\nconst c = [1];\n", False),
		(
			"cpp",
			"ラムダが捕捉した名前の後置増減",
			"struct It { It operator++(int); It &operator++(); };\nvoid f(It k) { auto g = [&]() { k++; }; g(); }",
			"struct It { It operator++(int); It &operator++(); };\nvoid f(It k) { auto g = [&]() { ++k; }; g(); return; }",
			False
		),
		("c", "指示に残る文中の説明の順序の変更", "#define G(/* a */ x, /* b */ y) f(x, y)\n", "#define G(/* b */ x, /* a */ y) f(x, y)\n", False),
		(
			"c",
			"通常コメントの本文のタグに見える字を其の儘とする統合（整形仕様 8.4.4）",
			"// Update the\n// @HD line\nint f(int a) { return a; }\n",
			"/**\n * Update the\n * @HD line\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"統合した通常コメントの本文のタグに見える字の記号の脱落（整形仕様 8.4.4 は字を変えずに加える）",
			"// Update the\n// @HD line\nint f(int a) { return a; }\n",
			"/**\n * Update the\n * HD line\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"統合した通常コメントの本文のタグに見える字を項目の後へ置いた候補（整形仕様 8.4.4）",
			"// Update the\n// @HD line\nint f(int a) { return a; }\n",
			"/**\n * Update the\n * @param a\n * @return\n * @HD line\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"java",
			"通常形式へ移したタグの脱落",
			"class C {\n\t///@deprecated 旧\n\tenum E { A }\n}\n",
			"class C {\n\t// deprecated 旧\n\tenum E { A }\n}\n",
			False
		),
		(
			"csharp",
			"XML として読めない本文の通常コメントの保持",
			"class C {\n\tvoid Body() {\n\t// Body & <value>\n\t}\n}\n",
			"class C {\n\t// Body & <value>\n\t/**\n\t * <summary></summary>\n\t */\n\tvoid Body() {}\n}\n",
			True
		),
		(
			"csharp",
			"XML として読めない本文の通常コメントの改変",
			"class C {\n\tvoid Body() {\n\t// Body & <value>\n\t}\n}\n",
			"class C {\n\t// Body & <other>\n\t/**\n\t * <summary></summary>\n\t */\n\tvoid Body() {}\n}\n",
			False
		),
		("c", "指示の行コメントの継続行の脱落", "#if A // tail \\\n    B\nint x;\n#endif\n", "#if A // tail\n\nint x;\n#endif\n", False),
		("kotlin", "分解した束縛の一部の再代入", "fun f(){var (a,b)=g();b=2;h(a,b)}", "fun f(){val (a,b)=g();b=2;h(a,b)}", False),
		("php", "終了値の削除", "<?php die(1);", "<?php die;", False),
		("javascript", "通常関数の await の演算化", "var await=1;function f(){await\ng();}", "var await=1;function f(){await g();}", False),
		(
			"javascript",
			"更新する反復束縛の const",
			"function f(xs){for(let [a,b] of xs){b=1;g(a,b);}}",
			"function f(xs){for(const [a,b] of xs){b=1;g(a,b);}}",
			False
		),
		("javascript", "静的メンバーの対象の変更", "class A{static\nx=1;}", "class A{static; x=1;}", False)
	]
)

SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("javascript", "typescript", "tsx") for pair in (
		("返戻値への改行境界の取込", "const alpha=()=>{return\n(1+0);};", "const alpha=()=>{return 1+0;};", False),
		("生成値への改行境界の取込", "const alpha=function*(){yield\n(2+0);};", "const alpha=function*(){yield 2+0;};", False),
		("非同期の継続を分断", "const alpha=async()=>{await\nbeta();};", "const alpha=async()=>{await;beta();};", False),
		("非同期フィールドの修飾子化", "class Box{async\n[\"alpha\"](){return 1;}}", "class Box{async [\"alpha\"](){return 1;}}", False),
		("タグ状の説明の内容変更", "// @param count Note\nfunction alpha(count){}", "/**\\@param count Changed*/\nfunction alpha(count){}", False),
		(
			"タグ状の説明の複製",
			"// @param count Note\nfunction alpha(count){}",
			"/**\\@param count Note\n * \\@param count Note*/\nfunction alpha(count){}",
			False
		),
		(
			"タグ状の説明の所属変更",
			"x();\n// @param count Note\nfunction alpha(count){}\nfunction beta(count){}",
			"x();\nfunction alpha(count){}\n/**\\@param count Note*/\nfunction beta(count){}",
			False
		),
		("説明タグの内容変更", "/**@desc Note*/\nfunction alpha(){}", "/**@description Changed*/\nfunction alpha(){}", False),
		(
			"コード例のエスケープ保持",
			"/**Note\n * ```\n * \\@param count\n * ```\n */\nfunction alpha(){}",
			"/**Note\n * ```\n * @param count\n * ```\n */\nfunction alpha(){}",
			False
		)
	)
)

SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("javascript", "typescript", "tsx") for pair in (
		("メンバーの短絡境界の喪失", "count=(alpha?.beta).gamma;", "count=alpha?.beta.gamma;", False),
		("添字の短絡境界の喪失", "count=(alpha?.beta)[count];", "count=alpha?.beta[count];", False),
		("呼出の短絡境界の喪失", "count=(alpha?.beta)(count);", "count=alpha?.beta(count);", False),
		("引数無の構築の受手の変更", "count=(new Box).alpha;", "count=new Box.alpha;", False),
		("コンストラクターを返す通常呼出", "count=new (Box().alpha)(1);", "count=new Box().alpha(1);", False),
		("構築からメソッド呼出への変更", "count=new (new Box().alpha)(2);", "count=(new new Box()).alpha(2);", False),
		("内外の構築の実引数の入替", "count=new (new Box(1).alpha)(2);", "count=new new Box(2).alpha(1);", False),
		("構築の実引数の欠落", "count=new (new Box(1).alpha)(2);", "count=new new Box(1).alpha;", False),
		("構築後のメンバーの所属変更", "count=(new new Box().alpha).beta;", "count=new new Box().alpha.beta;", False),
		("タグ付テンプレートと構築", "count=(new Box)`alpha`;", "count=new Box`alpha`;", False),
		("構築の短絡範囲の変更", "count=new (alpha?.beta)(1);", "count=new alpha?.beta(1);", False),
		("重なる構築の短絡範囲の変更", "count=new (new Box()?.alpha);", "count=new new Box()?.alpha;", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("typescript", "tsx") for pair in (
		("合併型の先頭区切", "type Alpha=|Box|Other;", "type Alpha=Box|Other;", True),
		("交差型の先頭区切", "type Alpha=&Box&Other;", "type Alpha=Box&Other;", True),
		("１項の合併型の先頭区切", "type Alpha=|Box;", "type Alpha=Box;", True),
		("１項の交差型の先頭区切", "type Alpha=&Box;", "type Alpha=Box;", True),
		("合併型の項の欠落", "type Alpha=|Box|Other;", "type Alpha=Box;", False),
		("交差型のグループ変更", "type Alpha=&Box&(Other&Third);", "type Alpha=Box&Other&Third;", False),
		("前置型の配列のラッパー", "type Alpha=keyof (readonly Box[])|Other;", "type Alpha=keyof readonly Box[]|Other;", True),
		("前置型のタプルのラッパー", "type Alpha=keyof (readonly [Box,Other])|Third;", "type Alpha=keyof readonly [Box,Other]|Third;", True),
		("前置型のジェネリックのラッパー", "type Alpha=keyof (readonly Box<T>[])&Other;", "type Alpha=keyof readonly Box<T>[]&Other;", True),
		("前置型の配列の所属変更", "type Alpha=(keyof readonly Box[])[];", "type Alpha=keyof readonly Box[][];", False),
		("前置型の合併の所属変更", "type Alpha=keyof (readonly Box[]|Other);", "type Alpha=keyof readonly Box[]|Other;", False),
		("前置型のタプルの項の欠落", "type Alpha=keyof readonly [Box,Other];", "type Alpha=keyof readonly [Box];", False),
		(
			"前置型と明示型の不変束縛",
			"export {};let count:string=\"a\";type Alpha=keyof (readonly Box[])|Other;",
			"export {};const count:string=\"a\";type Alpha=keyof readonly Box[]|Other;",
			True
		),
		(
			"前置型と推論型の変化",
			"export {};let count=1;type Alpha=keyof (readonly Box[])|Other;",
			"export {};const count=1;type Alpha=keyof readonly Box[]|Other;",
			False
		),
		("前置型と本当のエラー本文", "type Alpha=keyof readonly Box[];const count=1;", "type Alpha=keyof (readonly Box[]);const count=+;", False)
	)
)

SELF_CHECK_PAIRS.extend(
	[
		("cpp", "コルーチンへの通常返戻", "Task f(){co_await g();}", "Task f(){co_await g();return;}", False),
		("kotlin", "sequence の終端", "fun f()=sequence{yield(1)}", "fun f()=sequence{yield(1);return}", False),
		("kotlin", "改行後の式を返戻値にしない", "fun f(){return\n(x)}", "fun f(){return x}", False),
		("kotlin", "通常の呼出の実引数を残す", "fun f(){g(1)}", "fun f(){g(2)}", False),
		("kotlin", "アノテーションの有値の実引数", "@A(1) class C", "@A class C", False),
		("swift", "二重の通常呼出の保持", "let x=f()()", "let x=f()", False),
		("rust", "後方の不明なマクロへの束縛", "fn f(){let mut x=1;opaque!(x);}", "fn f(){let x=1;opaque!(x);}", False),
		("swift", "末尾クロージャーの所属の変更", "let a=f(g()){x in x}", "let a=f(g(){x in x})", False),
		("scss", "カスタム値の補間対象の変更", ".a{--x:#{$v};}", ".a{--x:#{$w};}", False)
	]
)

# 指示内のコメントのマスクと文字位置の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp", "h") for pair in (
		(
			"指示内の多バイトのコメントの後の文字列化の改変",
			"#define S(x) /* あ */ #x\nconst char *alpha=S(one + two);\n",
			"#define S(x) /* あ */ #x\nconst char *alpha = S(one+two);\n",
			False
		),
	)
)

# 初期化の型と翻訳段階の境界を，独立した正誤対で確認する
SELF_CHECK_PAIRS.extend(
	[
		(
			"typescript",
			"分割した一部の更新",
			"function f(){let {a,b}:{a:number,b:number}={a:1,b:2};b=3;use(a,b);}",
			"function f(){const {a,b}:{a:number,b:number}={a:1,b:2};b=3;use(a,b);}",
			False
		),
		(
			"typescript",
			"分割した一部の捕捉",
			"function f(){let {a,b}:{a:number,b:number}={a:1,b:2};use(()=>b);}",
			"function f(){const {a,b}:{a:number,b:number}={a:1,b:2};use(()=>b);}",
			False
		),
		(
			"typescript",
			"分割した代入先",
			"function f(){let {a,b}:{a:number,b:number}={a:1,b:2};({b}=other);use(a,b);}",
			"function f(){const {a,b}:{a:number,b:number}={a:1,b:2};({b}=other);use(a,b);}",
			False
		),
		(
			"typescript",
			"分割した型の相関",
			"function f(){let {kind,value}:({kind:\"n\",value:number}|{kind:\"s\",value:string})=read();use(kind,value);}",
			"function f(){const {kind,value}:({kind:\"n\",value:number}|{kind:\"s\",value:string})=read();use(kind,value);}",
			False
		),
		(
			"typescript",
			"分割のネスト",
			"function f(){let [{a}]:{a:number}[]=[{a:1}];use(a);}",
			"function f(){const [{a}]:{a:number}[]=[{a:1}];use(a);}",
			False
		),
		(
			"typescript",
			"分割の既定値",
			"function f(){let {a=1}:{a?:number}={};use(a);}",
			"function f(){const {a=1}:{a?:number}={};use(a);}",
			False
		),
		(
			"typescript",
			"導入名の重複",
			"function f(){let {a,b}:{a:number,b:number}={a:1,b:2};let a:number=3;use(a,b);}",
			"function f(){const {a,b}:{a:number,b:number}={a:1,b:2};let a:number=3;use(a,b);}",
			False
		),
		("typescript", "関数自体の捕捉", "function f(){let x=()=>1;use(()=>x);}", "function f(){const x=()=>1;use(()=>x);}", False),
		("c", "複数行コメントの脱落", "#if A && /* Check.\n*/ B\nint x;\n#endif\n", "#if A && B\nint x;\n#endif\n", False),
		("cpp", "別の同文のコメントで脱落を補わない", "// Same\n#define X 1 /* Same */\n", "// Same\n#define X 1\n", False),
		(
			"rust",
			"返戻条件 一時値の借用",
			"fn f()->usize{(&String::from(\"x\")).len()}",
			"fn f()->usize{return (&String::from(\"x\")).len();}",
			False
		),
		(
			"rust",
			"返戻条件 ローカルの破棄順",
			"fn f()->i32{let guard=Guard::new();make().value}",
			"fn f()->i32{let guard=Guard::new();return make().value;}",
			False
		),
		("rust", "返戻条件 一時値の比較", "fn f()->bool{String::from(\"a\")==\"a\"}", "fn f()->bool{return String::from(\"a\")==\"a\";}", False),
		(
			"javascript",
			"区切を省いた代入の前の説明の通常コメントへの変更",
			"/** Alpha */\nbox.gamma = function() { beta(); }\n\n/** Delta */\nbeta();\n",
			"// Alpha\nbox.gamma = function() { beta(); };\n\n// Delta\nbeta();\n",
			True
		),
		(
			"javascript",
			"区切を省いた代入の前の説明の入替",
			"/** Alpha */\nbox.gamma = function() { beta(); }\n\n/** Delta */\nbeta();\n",
			"// Delta\nbox.gamma = function() { beta(); };\n\n// Alpha\nbeta();\n",
			False
		),
		(
			"javascript",
			"メンバーの関数の説明の通常コメントへの変更",
			"const box = {\n\t/** Alpha */\n\tgamma: function() { beta(); }\n};\n",
			"const box = {\n\t// Alpha\n\tgamma: function() { beta(); }\n};\n",
			False
		),
		(
			"javascript",
			"同じ区切の行を持つ通常コメントの統合",
			"// ==\n// Alpha\n// ==\nfunction alpha() { beta(); }\n\n// ==\n// Gamma\n// ==\nconst GAMMA = [1];\n",
			"/**\n * ==\n * Alpha\n * ==\n */\nfunction alpha() { beta(); }\n\n// ==\n// Gamma\n// ==\nconst GAMMA = [1];\n",
			True
		),
		(
			"javascript",
			"同じ区切の行を持つ通常コメントの脱落",
			"// ==\n// Alpha\n// ==\nfunction alpha() { beta(); }\n\n// ==\n// Gamma\n// ==\nconst GAMMA = [1];\n",
			"/**\n * ==\n * Alpha\n * ==\n */\nfunction alpha() { beta(); }\n\n// ==\n// Gamma\nconst GAMMA = [1];\n",
			False
		),
		(
			"javascript",
			"統合の後に幅で分けた宣言の前の文中の説明",
			"function f() {\n/* one */ var a = g(1);\n/* two */ var b = g(2);\nh();\n}\n",
			"function f() {\n\t/* one */ var a = g(1);\n\tvar /* two */ b = g(2);\n\th();\n}\n",
			True
		),
		(
			"javascript",
			"統合の後に幅で分けた宣言の値の前への移動",
			"function f() {\n/* one */ var a = g(1);\n/* two */ var b = g(2);\nh();\n}\n",
			"function f() {\n\t/* one */ var a = g(1);\n\tvar b = /* two */ g(2);\n\th();\n}\n",
			False
		),
		(
			"javascript",
			"外側の変数と同じ名前の仮引数への代入",
			"function f() {\n\tlet k = g(1);\n\tfunction h(k) { k = k + 1; }\n\th(k);\n}\n",
			"function f() {\n\tconst k = g(1);\n\tfunction h(k) { k = k + 1; }\n\th(k);\n}\n",
			True
		),
		(
			"javascript",
			"別の名前の仮引数を持つ関数の中の外側の変数への代入",
			"function f() {\n\tlet k = g(1);\n\tfunction h(m) { k = m + 1; }\n\th(k);\n}\n",
			"function f() {\n\tconst k = g(1);\n\tfunction h(m) { k = m + 1; }\n\th(k);\n}\n",
			False
		),
		(
			"cpp",
			"宣言の前の説明の方向を持つ仮引数の項目の綴りの揃え",
			"/**\n * \\brief Alpha\n * \\param[in] a Beta\n * \\param[out] b Gamma\n */\nint f(int a, int *b);\n",
			"/**\n * \\brief Alpha\n * @param[in] a Beta\n * @param[out] b Gamma\n */\nint f(int a, int *b);\n",
			True
		),
		(
			"cpp",
			"宣言の前の説明の仮引数の項目の方向の脱落",
			"/**\n * \\brief Alpha\n * \\param[in] a Beta\n * \\param[out] b Gamma\n */\nint f(int a, int *b);\n",
			"/**\n * \\brief Alpha\n * @param[in] a Beta\n * @param b Gamma\n */\nint f(int a, int *b);\n",
			False
		),
		(
			"c",
			"条件の中で１つの項へ再定義した名前を持つ式の括弧の除去",
			"#define N g(M)\n#if N > 64\n#undef N\n#define N 64\n#endif\nint f(int a) { return a >> (32 - N); }\n",
			"#define N g(M)\n#if N > 64\n#undef N\n#define N 64\n#endif\nint f(int a) { return a >> 32 - N; }\n",
			True
		),
		(
			"c",
			"条件の中で演算子を持つ字へ再定義した名前を持つ式の括弧の除去",
			"#define N g(M)\n#if N > 64\n#undef N\n#define N 6 >> 1\n#endif\nint f(int a) { return a >> (32 - N); }\n",
			"#define N g(M)\n#if N > 64\n#undef N\n#define N 6 >> 1\n#endif\nint f(int a) { return a >> 32 - N; }\n",
			False
		),
		(
			"javascript",
			"最上位のブロックの中の呼出の文の前の説明の通常コメントへの変更",
			"if (a) {\n/** Alpha */\nreg(\"x\", { b: function() { h(); } });\nk();\n}\n",
			"if(a) {\n\t// Alpha\n\treg(\"x\", { b: function() { h(); } });\n\tk();\n}\n",
			True
		),
		(
			"javascript",
			"最上位のブロックの中の関数の前の説明の通常コメントへの変更",
			"if (a) {\n/** Alpha */\nfunction reg() { h(); }\nk();\n}\n",
			"if(a) {\n\t// Alpha\n\tfunction reg() { h(); }\n\tk();\n}\n",
			False
		),
		(
			"rust",
			"ネストした呼出の中のコメントの，其の呼出の前への移動",
			"fn f(a: T) {\n\tfor b in a {\n\t\tg(match b {\n\t\t\tA => {\n\t\t\t\tlet mut c = d;\n\t\t\t\t// Alpha\n\t\t\t\tc.h(k!(\n\t\t\t\t\t// Beta\n\t\t\t\t));\n\t\t\t\tc\n\t\t\t},\n\t\t})\n\t}\n}\n",
			"fn f(a: T) {\n\tfor b in a {\n\t\tg(match b {\n\t\t\tA => {\n\t\t\t\tlet mut c = d;\n\t\t\t\t// Alpha\n\t\t\t\t// Beta\n\t\t\t\tc.h(k!());\n\t\t\t\tc\n\t\t\t},\n\t\t})\n\t}\n}\n",
			True
		),
		(
			"rust",
			"ネストした呼出の中のコメントの，其の呼出の前への移動と本文の改変",
			"fn f(a: T) {\n\tfor b in a {\n\t\tg(match b {\n\t\t\tA => {\n\t\t\t\tlet mut c = d;\n\t\t\t\t// Alpha\n\t\t\t\tc.h(k!(\n\t\t\t\t\t// Beta\n\t\t\t\t));\n\t\t\t\tc\n\t\t\t},\n\t\t})\n\t}\n}\n",
			"fn f(a: T) {\n\tfor b in a {\n\t\tg(match b {\n\t\t\tA => {\n\t\t\t\tlet mut c = d;\n\t\t\t\t// Alpha\n\t\t\t\t// Gamma\n\t\t\t\tc.h(k!());\n\t\t\t\tc\n\t\t\t},\n\t\t})\n\t}\n}\n",
			False
		),
		(
			"c",
			"マクロの呼出に続くブロックを持つ定義のドキュメントの同期（整形仕様 5.4）",
			"/**\n * Alpha\n */\nvoid f(int *a)\n{\neach (a, b) {\ng(b);\n}\n}\n",
			"/**\n * Alpha\n * @param a\n */\nvoid f(int *a) {\n\teach(a, b) {\n\t\tg(b);\n\t}\n}\n",
			True,
			True
		),
		(
			"c",
			"マクロの呼出に続くブロックの中にエラーを持つ定義のドキュメントの同期（整形仕様 8.4.8）",
			"/**\n * Alpha\n */\nvoid f(int *a)\n{\neach (a, b) {\ng(b;\n}\n}\n",
			"/**\n * Alpha\n * @param a\n */\nvoid f(int *a) {\n\teach(a, b) {\n\t\tg(b;\n\t}\n}\n",
			False,
			True
		),
		(
			"php",
			"両側で地の文の字と読む記法",
			"<style>\n.a {\n\t/* Alpha */\n}\n</style>\n<?php if ($a): ?>\n<b>\n<?php endif; ?>\n",
			"<style>\n.a {\n\t/* Alpha */\n}\n</style>\n<?php if($a): ?>\n<b>\n<?php endif; ?>\n",
			True
		),
		(
			"php",
			"両側で地の文の字と読む記法の変更",
			"<style>\n.a {\n\t/* Alpha */\n}\n</style>\n<?php if ($a): ?>\n<b>\n<?php endif; ?>\n",
			"<style>\n.a {\n\t/* Beta */\n}\n</style>\n<?php if($a): ?>\n<b>\n<?php endif; ?>\n",
			False
		),
		(
			"c",
			"前に同じ字を持つコメントの在る，マクロの本文の行末コメントの記法の変更",
			"/* 100 */\nint a;\n#define ALPHA (1.0) /* 100 */\n",
			"// 100\nint a;\n\n#define ALPHA (1.0) // 100\n",
			True
		),
		(
			"c",
			"前に同じ字を持つコメントの在る，マクロの本文の行末コメントの脱落",
			"/* 100 */\nint a;\n#define ALPHA (1.0) /* 100 */\n",
			"// 100\nint a;\n\n#define ALPHA (1.0)\n",
			False
		),
		("rust", "返戻条件 リテラルの受手", "fn f()->i32{1u8.into()}", "fn f()->i32{return 1u8.into();}", True),
		("rust", "返戻条件 リテラルの受手の変更", "fn f()->i32{1u8.into()}", "fn f()->i32{return 2u8.into();}", False),
		("rust", "返戻条件 リテラルの参照", "fn f(x:i32)->i32{g(x,&\"a\")}", "fn f(x:i32)->i32{return g(x,&\"a\");}", True),
		("rust", "返戻条件 リテラルの可変の参照", "fn f(x:i32)->i32{g(x,&mut 1)}", "fn f(x:i32)->i32{return g(x,&mut 1);}", False),
		("rust", "返戻条件 一時値の参照", "fn f(x:i32)->i32{g(x,&h())}", "fn f(x:i32)->i32{return g(x,&h());}", False),
		("rust", "返戻条件 末尾の未知マクロ", "fn f()->i32{opaque!()}", "fn f()->i32{return opaque!();}", False),
		("rust", "返戻条件 先行する未知マクロ", "fn f(x:i32)->i32{opaque!();x}", "fn f(x:i32)->i32{opaque!();return x;}", False),
		("rust", "返戻条件 関数の未知属性", "#[rewrite]\nfn f(x:i32)->i32{x}", "#[rewrite]\nfn f(x:i32)->i32{return x;}", False),
		(
			"rust",
			"返戻条件 印字実引数の未知マクロ",
			"fn f()->i32{println!(\"{}\",opaque!());1}",
			"fn f()->i32{println!(\"{}\",opaque!());return 1;}",
			False
		),
		(
			"rust",
			"返戻条件 印字実引数の返戻",
			"fn f()->i32{println!(\"{}\",{return 1;});2}",
			"fn f()->i32{println!(\"{}\",{return 1;});return 2;}",
			False
		),
		(
			"rust",
			"返戻条件 標準マクロの遮蔽",
			"macro_rules! println{()=>{return}} fn f()->i32{println!();1}",
			"macro_rules! println{()=>{return}} fn f()->i32{println!();return 1;}",
			False
		),
		("rust", "返戻条件 添字の変更", "fn f(x:[i32;2])->i32{x[0]}", "fn f(x:[i32;2])->i32{return x[1];}", False),
		("rust", "返戻条件 添字の受手の変更", "fn f(x:[i32;1],y:[i32;1])->i32{x[0]}", "fn f(x:[i32;1],y:[i32;1])->i32{return y[0];}", False),
		("rust", "返戻条件 一時値の添字", "fn f()->i32{make()[0]}", "fn f()->i32{return make()[0];}", False),
		("rust", "返戻条件 添字前の未知マクロ", "fn f(x:[i32;1])->i32{opaque!();x[0]}", "fn f(x:[i32;1])->i32{opaque!();return x[0];}", False),
		(
			"rust",
			"返戻条件 独立した関数の未知マクロ",
			"fn f(x:i32)->i32{fn inner(){opaque!();}x}",
			"fn f(x:i32)->i32{fn inner(){opaque!();}return x;}",
			True
		),
		(
			"rust",
			"マクロの定義は展開でない",
			"fn f(x:i32)->i32{macro_rules! m{()=>{opaque!()}}x}",
			"fn f(x:i32)->i32{macro_rules! m{()=>{opaque!()}}return x;}",
			True
		),
		("rust", "非復帰型へ補完しない", "fn f()->!{loop{}}", "fn f()->!{return loop{};}", False),
		("kotlin", "式本体の添字の変更", "fun f(x:IntArray):Int=(x)[0]", "fun f(x:IntArray):Int=x[1]", False),
		("swift", "暗黙の返戻の添字の変更", "func f(_ x:[Int])->Int{x[0]}", "func f(_ x:[Int])->Int{return x[1]}", False),
		("ruby", "暗黙の返戻の添字の変更", "def f(x);x[0];end", "def f(x);return x[1];end", False)
	]
)

# 導入の構文だけを変え，同じ演算を明示メソッド呼出へ変える不正候補を照合する
SELF_CHECK_PAIRS.extend(
	[
		(
			"ruby",
			"符号と導入：ハッシュパターン +",
			"def a(x);100;end\ncase {a:2}\nin {a:}\nx=a +1\np x\nend\n",
			"def a(x);100;end\ncase {a:2}\nin {a:}\nx=a(+1)\np x\nend\n",
			False
		),
		(
			"go",
			"反復の束縛：型 switch true",
			"package p\n"
			"func f()int{x:=0;var value any=false;switch true:=value.(type){case bool:_=true;for true{x++;break}};return x}\n",
			"package p\nfunc f()int{x:=0;var value any=false;switch true:=value.(type){case bool:_=true;for{x++;break}};return x}\n",
			False
		),
		(
			"kotlin",
			"ローカルクラス",
			"fun Probe(){class C{var X:Int=1};val P=C::X;P.set(C(),2)}",
			"fun Probe(){class C{val X:Int=1};val P=C::X;P.set(C(),2)}",
			False
		),
		(
			"kotlin",
			"匿名オブジェクト",
			"fun Probe(){val C=object{var X:Int=1};val P=C::X;P.set(2)}",
			"fun Probe(){val C=object{val X:Int=1};val P=C::X;P.set(2)}",
			False
		),
		("kotlin", "通常呼出の保持", "fun Probe(){Make()() {Work()}}", "fun Probe(){Make() {Work()}}", False),
		("swift", "通常呼出の保持", "let Result=Make()() {Work()}", "let Result=Make() {Work()}", False),
		("c", "空の仮引数の void の省略", "int F(void);", "int F();", True),
		("cpp", "自由関数の宣言", "int F(...);", "int F();", False),
		("cpp", "自由関数の定義", "int F(...){return 0;}", "int F(){return 0;}", False),
		("cpp", "メンバー関数の宣言", "struct C{int F(...);};", "struct C{int F();};", False),
		("cpp", "メンバー関数の定義", "struct C{int F(...){return 0;}};", "struct C{int F(){return 0;}};", False),
		("cpp", "コンストラクターの宣言", "struct C{C(...);};", "struct C{C();};", False),
		("cpp", "コンストラクターの定義", "struct C{C(...) {}};", "struct C{C() {}};", False),
		("cpp", "関数ポインターの型", "using F=int(*)(...);", "using F=int(*)();", False),
		("cpp", "関数参照の型", "using F=int(&)(...);", "using F=int(&)();", False),
		("cpp", "関数型の typedef", "typedef int F(...);", "typedef int F();", False),
		("cpp", "無修飾のラムダ", "auto F=[](...) {};", "auto F=[]() {};", False),
		("cpp", "修飾付のラムダ", "auto F=[](...) mutable noexcept {};", "auto F=[]() mutable noexcept {};", False),
		(
			"csharp",
			"無値の匿名メソッド",
			"delegate void D(int X); class C { void F(){ D d = delegate {}; } }",
			"delegate void D(int X); class C { void F(){ D d = delegate() {}; } }",
			False
		),
		(
			"csharp",
			"有値の匿名メソッド",
			"delegate int D(int X); class C { void F(){ D d = delegate {return 1;}; } }",
			"delegate int D(int X); class C { void F(){ D d = delegate() {return 1;}; } }",
			False
		)
	]
)

# 処理系の未結合の式と任意の区切を，意味を変える対から区別する
SELF_CHECK_PAIRS.extend(
	[
		(
			"swift",
			"型変換の対象の変更",
			"let turn = -alpha.pi / 4.5\nlet count = alpha + (beta as Int) * 2",
			"let turn = -alpha.pi / 4.5\nlet count = alpha + beta as Int * 2",
			False
		),
		(
			"swift",
			"分離したメンバーの型の変更",
			"let turn = -alpha.pi / 4.5\nclass Scene {\n\tvar alpha, beta: Node!\n}",
			"let turn = -alpha.pi / 4.5\nclass Scene {\n\tvar alpha: Node!\n\tvar beta: Other!\n}",
			False
		),
		(
			"swift",
			"大きな整数の値の変更",
			"let count = 9223372036854775808 - (-alpha + beta)",
			"let count = 9223372036854775809 - (-alpha + beta)",
			False
		),
		(
			"swift",
			"独自の演算子の結合の変更",
			"infix operator <+> : MultiplicationPrecedence\nlet count = alpha <+> (beta * gamma)",
			"infix operator <+> : MultiplicationPrecedence\nlet count = alpha <+> beta * gamma",
			False
		),
		("swift", "前置演算の対象の変更", "let count = -(alpha + beta)", "let count = -alpha + beta", False),
		("swift", "乗算と加算の結合の変更", "let count = (alpha + beta) * gamma", "let count = alpha + beta * gamma", False),
		("swift", "減算の結合の変更", "let count = alpha - (beta - gamma)", "let count = alpha - beta - gamma", False),
		("swift", "シフトの対象の変更", "let count = alpha << (beta & gamma)", "let count = alpha << beta & gamma", False),
		("swift", "右結合の対象の変更", "let count = (alpha ?? beta) ?? gamma", "let count = alpha ?? beta ?? gamma", False),
		("swift", "後置の受手の変更", "let count = (alpha + beta).value", "let count = alpha + beta.value", False),
		("swift", "内部の脱出の追加", "func alpha()->Void{print(1);print(2)}", "func alpha()->Void{print(1);return;print(2)}", False),
		("swift", "返戻値の変更", "func alpha()->Int{1}", "func alpha()->Int{return 2}", False),
		("swift", "クロージャー内の脱出の追加", "func alpha(){run{print(1)}}", "func alpha(){run{print(1);return}}", False),
		(
			"swift",
			"通常コメントの本文の項目に見える字を其の儘とする統合（整形仕様 8.4.4）",
			"// - Parameter count: Read\nfunc alpha(_ count:Int){}",
			"/**\n *\n * - Parameter count: Read\n */\nfunc alpha(_ count: Int) {}",
			True
		),
		(
			"swift",
			"統合した通常コメントの本文の項目に見える字へのエスケープの追加（整形仕様 8.4.4 は字を変えずに加える）",
			"// - Parameter count: Read\nfunc alpha(_ count:Int){}",
			"/** \\- Parameter count: Read */\nfunc alpha(_ count:Int){}",
			False
		),
		(
			"swift",
			"統合した通常コメントの本文の項目の説明の脱落（整形仕様 8.4.4）",
			"// - Parameter count: Read\nfunc alpha(_ count:Int){}",
			"/**\n *\n * - Parameter count:\n */\nfunc alpha(_ count: Int) {}",
			False
		),
		(
			"swift",
			"概要の本文の変更",
			"// - Parameter count: Read\nfunc alpha(_ count:Int){}",
			"/** \\- Parameter count: Write */\nfunc alpha(_ count:Int){}",
			False
		),
		(
			"swift",
			"コード例のエスケープの変更",
			"/// ~~~swift\n/// \\-alpha\n/// ~~~\nfunc alpha(){}",
			"/**\n * ~~~swift\n * -alpha\n * ~~~\n */\nfunc alpha(){}",
			False
		)
	]
)

# 無名の幅も１宣言子として照合し，型・幅・属性・宣言順の変更を拒否する
SELF_CHECK_PAIRS.extend(
	(lang, label, source, candidate, preserves) for lang in ("c", "cpp") for label, source, candidate, preserves in [
		("無名と名前付の幅の分離", "struct Box{unsigned :2,alpha:3,:1;};", "struct Box{unsigned:2;unsigned alpha:3;unsigned:1;};", True),
		("無名だけの幅とゼロ幅の分離", "struct Box{int :3,:0,:2;};", "struct Box{int:3;int:0;int:2;};", True),
		("共用体の無名の幅の分離", "union Box{unsigned :1,alpha:2;};", "union Box{unsigned:1;unsigned alpha:2;};", True),
		(
			"名前付の幅の属性の所属",
			"struct Box{unsigned alpha [[maybe_unused]]:1,beta:2;};",
			"struct Box{unsigned alpha [[maybe_unused]]:1;unsigned beta:2;};",
			True
		),
		("無名の幅の欠落", "struct Box{int :3,:0,:2;};", "struct Box{int:3;int:2;};", False),
		("無名の幅の変更", "struct Box{int :3,:0,:2;};", "struct Box{int:3;int:0;int:1;};", False),
		("無名の幅の型の変更", "struct Box{unsigned :2,alpha:3;};", "struct Box{unsigned:2;int alpha:3;};", False),
		("無名と名前付の順の変更", "struct Box{unsigned :2,alpha:3;};", "struct Box{unsigned alpha:3;unsigned:2;};", False),
		("無名への名前の追加", "struct Box{unsigned :2,alpha:3;};", "struct Box{unsigned beta:2;unsigned alpha:3;};", False)
	]
)

# 名前の無い幅の前の属性は C++ だけの構文である
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"無名の幅の属性の所属",
			"struct Box{unsigned :1,[[maybe_unused]] [[deprecated]] :(1+1);};",
			"struct Box{unsigned:1;unsigned [[maybe_unused]] [[deprecated]]:1+1;};",
			True
		),
		(
			"cpp",
			"無名の幅の属性の移動",
			"struct Box{unsigned :1,[[maybe_unused]] :2;};",
			"struct Box{unsigned [[maybe_unused]]:1;unsigned:2;};",
			False
		),
		("cpp", "無名の幅の属性の欠落", "struct Box{unsigned :1,[[maybe_unused]] :2;};", "struct Box{unsigned:1;unsigned:2;};", False)
	]
)

# 取消済の名前・不成立の枝の定義と補間の折返を，意味を変える対から区別する
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"未確定の枝の定義の保護",
			"int alpha(int count){\n#if ALPHA\n#define count 2\n#endif\nreturn (count);}",
			"int alpha(int count){\n#if ALPHA\n#define count 2\n#endif\nreturn count;}",
			False
		),
		("cpp", "前置の正符号と更新の区別", "int alpha(char count){return + +count;}", "int alpha(char count){return ++count;}", False),
		("cpp", "幅の変更の拒否", "struct Box{int alpha:(1)=0;};", "struct Box{int alpha:2=0;};", False),
		("cpp", "初期化子の変更の拒否", "struct Box{int alpha:(1)=0;};", "struct Box{int alpha:1=1;};", False),
		("cpp", "宣言子の欠落の拒否", "struct Box{int alpha:(1)=0,beta:(1)=0;};", "struct Box{int alpha:1=0;};", False),
		("cpp", "概要の変更の拒否", "/** @short Alpha */\nvoid alpha(){}", "/** Beta */\nvoid alpha(){}", False),
		(
			"cpp",
			"概要のリテラルの欠落",
			"int z;\n// @param count Alpha\nvoid alpha(int count){}",
			"int z;\n/** */\nvoid alpha(int count){}",
			False
		),
		(
			"csharp",
			"コード内容の変更の拒否",
			"class Box{/** <summary><code>alpha</code></summary> */void Alpha(){}}",
			"class Box{/** <summary><code>beta</code></summary> */void Alpha(){}}",
			False
		),
		(
			"java",
			"統合した通常コメントの本文への文字参照の付加",
			"class Box{\n// @param count Alpha\nvoid alpha(int count){}}",
			"class Box{\n/** &#64;param count Alpha */\nvoid alpha(int count){}}",
			False
		),
		(
			"java",
			"文字参照の内容の欠落",
			"class Box{\n// @param count Alpha\nvoid alpha(int count){}}",
			"class Box{\n/** */\nvoid alpha(int count){}}",
			False
		),
		(
			"java",
			"翻訳で作るコード行の記号の保持",
			"class Box{\n/** <pre>alpha.\\u000a * beta.</pre> */\nvoid alpha(){}}",
			"class Box{\n/** <pre>alpha.\\u000a beta.</pre> */\nvoid alpha(){}}",
			False
		),
		(
			"go",
			"出力注記の後の空行の除去",
			"package p\nfunc Example(){\n// Output: Alpha\n\n}\n",
			"package p\n\n// Output: Alpha\nfunc Example() {}\n",
			True
		),
		(
			"go",
			"出力注記の文の分割",
			"package p\nfunc Example(){\n// Output: Alpha. Beta.\n}\n",
			"package p\n\n// Output: Alpha\n// Beta\nfunc Example() {}\n",
			True
		),
		(
			"go",
			"出力注記の文の脱落",
			"package p\nfunc Example(){\n// Output: Alpha. Beta.\n}\n",
			"package p\n\n// Output: Alpha\nfunc Example() {}\n",
			False
		),
		("php", "補間の本文の空白の保護", "<?php echo \"p{$o->f(alpha,beta)}q\";", "<?php echo \"p {$o->f(alpha,beta)}q\";", False),
		("php", "補間の実引数の順序の保護", "<?php echo \"p{$o->f(alpha,beta)}q\";", "<?php echo \"p{$o->f(beta,alpha)}q\";", False),
		("ruby", "ヒアドキュメントの本文の空白の保護", "<<TEXT\np#{alpha+beta}q\nTEXT\n", "<<TEXT\np #{alpha+beta}q\nTEXT\n", False),
		("ruby", "ヒアドキュメントの補間の値の保護", "<<TEXT\np#{alpha+beta}q\nTEXT\n", "<<TEXT\np#{alpha-beta}q\nTEXT\n", False)
	]
)

# 語と括弧の密着・後続の演算・式の境界を独立した正誤対で照合する
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "語の被演算子：改行後の範囲", "not ((alpha)..\nbeta)", "not (alpha)..\nbeta", True),
		("ruby", "語の被演算子：not の密着", "not(alpha)+beta", "not (alpha)+beta", False),
		("ruby", "語の被演算子：defined? の密着", "defined?(alpha)[0]", "defined? (alpha)[0]", False),
		("ruby", "語の被演算子：not の外側のグループ", "(not (alpha))+beta", "not (alpha)+beta", False),
		("ruby", "語の被演算子：defined? の外側のグループ", "(defined? (alpha))+beta", "defined? (alpha)+beta", False),
		("ruby", "語の被演算子：and の境界", "not (alpha) and beta", "not ((alpha) and beta)", False),
		("ruby", "語の被演算子：or の境界", "defined? (alpha) or beta", "defined? ((alpha) or beta)", False)
	]
)

# 空文の除去と必須の本体・見出・ラベルの保持を，最初から書いた小入力で区別する
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "ポインターを返す空メソッド", "struct Box{int *alpha(){};;};", "struct Box{int *alpha(){}};", True),
		("cpp", "初期化する関数ポインター", "struct Box{int (*alpha)(){};};", "struct Box{int *alpha(){}};", False),
		("cpp", "空メソッドの説明の欠落", "struct Box{/** Alpha */void alpha(){};;};", "struct Box{void alpha(){}};", False),
		("cpp", "参照を返す空メソッド", "struct Box{int &alpha(){};;};", "struct Box{int &alpha(){}};", True),
		("cpp", "空の関数", "static int alpha(int count){};", "static int alpha(int count){}", True),
		("cpp", "ポインターを返す空の関数", "int *alpha(){};int (*beta(int))(int){};", "int *alpha(){}int (*beta(int))(int){}", True),
		("cpp", "メンバーへのポインターを返す空の関数", "int (Box::*alpha(int))(int){};", "int (Box::*alpha(int))(int){}", True),
		("cpp", "初期化する名前空間の関数ポインター", "int (*alpha)(int){};", "int (*alpha)(int){}", False),
		("cpp", "初期化する呼出規約付の関数ポインター", "int (__stdcall *alpha)(int){};", "int (__stdcall *alpha)(int){}", False),
		("cpp", "初期化するメンバーへのポインター", "int (Box::*alpha)(int){};", "int (Box::*alpha)(int){}", False),
		("cpp", "空の関数の説明の欠落", "/** Alpha */void alpha(){};", "void alpha(){}", False),
		("javascript", "指示文の有効化", "function alpha(){;\"use strict\";beta();}", "function alpha(){\"use strict\";beta();}", False),
		("c", "条件本体の取込", "void alpha(){if(a);beta();}", "void alpha(){if(a)beta();}", False),
		("csharp", "反復本体の取込", "while(alpha);beta();", "while(alpha)beta();", False),
		("java", "条件本体の取込", "class Box{void alpha(){if(a);beta();}}", "class Box{void alpha(){if(a)beta();}}", False),
		("php", "条件本体の取込", "<?php if(alpha);beta();", "<?php if(alpha)beta();", False),
		("javascript", "条件本体の取込", "if(alpha);beta();", "if(alpha)beta();", False),
		("typescript", "条件本体の取込", "if(alpha);beta();", "if(alpha)beta();", False),
		("c", "ラベル対象の空文", "void alpha(){tag:;beta();}", "void alpha(){tag:beta();}", False),
		("javascript", "ラベル対象の空文", "tag:;beta();", "tag:beta();", False),
		("c", "見出の条件の移動", "void alpha(){for(;a;);}", "void alpha(){for(a;;);}", False),
		("cpp", "型定義の終端の欠落", "struct Box{};int count;", "struct Box{}count;", False),
		("java", "列挙子とメンバーの境界", "enum Box{;int count;}", "enum Box{int count;}", False),
		("rust", "末尾式の値の破棄", "fn alpha(){1;}", "fn alpha(){1}", False),
		(
			"c",
			"枝の結合の変更",
			"void alpha(){if(a)if(b)beta();else{if(c)gamma();}else delta();}",
			"void alpha(){if(a)if(b)beta();else if(c)gamma();else delta();}",
			False
		),
		("javascript", "反復末尾の枝の変更", "if(a){while(b){if(c)alpha();}}else beta();", "if(a)while(b)if(c)alpha();else beta();", False)
	]
)

# 値の並び・実引数・フォールバックの区切を，空白だけの変更と区別する
for comma_lang in "css", "scss":
	for comma_label, comma_source, comma_candidate in (
		("空のフォールバック", "color:var(--x,)", "color:var(--x)"),
		("環境変数の空のフォールバック", "padding:env(alpha,)", "padding:env(alpha)"),
		("属性の空のフォールバック", "width:attr(alpha,)", "width:attr(alpha)"),
		("フォールバックの並び", "color:var(--x,a,b)", "color:var(--x,a b)"),
		("フォントの並び", "font-family:serif,sans-serif", "font-family:serif sans-serif"),
		("グラデーションの実引数", "background:linear-gradient(red,blue)", "background:linear-gradient(red blue)"),
		("関数の実引数", "padding:f(a,b)", "padding:f(a b)"),
		("アニメーションの並び", "animation-name:a,b", "animation-name:a b"),
		("反復の実引数", "grid-template-columns:repeat(2,1fr)", "grid-template-columns:repeat(2 1fr)"),
		("URL の並び", "src:url(a),url(b)", "src:url(a) url(b)")
	):
		SELF_CHECK_PAIRS.append((comma_lang, comma_label, ".alpha{" + comma_source + ";}", ".alpha{" + comma_candidate + ";}", False))

SELF_CHECK_PAIRS.extend([("scss", "単一要素リストの区切", ".alpha{padding:(a,);}", ".alpha{padding:(a);}", False)])

# 入力側と同じく，エラーを含む宣言の前置・後置の未知の名前を属性として読み，宣言の構造を照合する
SELF_CHECK_PAIRS.extend(
	[
		("c", "前置属性と読むマクロの名前の変更", "API int f(int a){if(a)return 1;return 0;}\n", "APX int f(int a){if(a)return 1;return 0;}\n", False),
		("c", "前置属性と読むマクロの別の宣言への移動", "API int f(int a);\nint g(int b);\n", "int f(int a);\nAPI int g(int b);\n", False),
		(
			"c",
			"後置属性と読むマクロの別の宣言への移動",
			"int f(int a) ATTR;\nint g(void){return f(1);}\n",
			"int f(int a);\nint g(void) ATTR { return f(1); }\n",
			False
		)
	]
)

# Kotlin のアノテーションの後の改行は宣言を区切らず，アノテーションは後続の宣言へ付く（整形仕様 5.2 の Kotlin の文境界）
SELF_CHECK_PAIRS.extend(
	[
		(
			"kotlin",
			"アノテーションの別の宣言への移動",
			"object O {\n    @JvmField\n    val b = 1\n    val c = 2\n}\n",
			"object O {\n\tval b = 1\n\t@JvmField val c = 2\n}\n",
			False
		)
	]
)

# Java の定数変数に為らないローカル変数への `final`（整形仕様 6.3）：初期化子・ラムダの仮引数・拡張 `for` の変数・`final` でないフィールド・アノテーション・同名の宣言
SELF_CHECK_PAIRS.extend(
	[
		(
			"java",
			"インスタンス初期化子の定数式の初期化子の不変指定",
			"class A{void h(String s){}{String s=\"x\";h(s);}}",
			"class A{void h(String s){}{final String s=\"x\";h(s);}}",
			False
		),
		(
			"java",
			"定数のフィールドを含む初期化子の不変指定",
			"class A{final String ip=\"x\";void g(String k){}void f(){String h=\"http://\"+ip;g(h);}}",
			"class A{final String ip=\"x\";void g(String k){}void f(){final String h=\"http://\"+ip;g(h);}}",
			False
		),
		(
			"java",
			"final でないフィールドを含む初期化子の不変指定",
			"class A{String ip;void g(String k){}void f(){String h=\"http://\"+ip;g(h);}}",
			"class A{String ip;void g(String k){}void f(){final String h=\"http://\"+ip;g(h);}}",
			True
		),
		(
			"java",
			"アノテーションを持つ宣言の不変指定",
			"class A{void g(Object l){}void f(Object o){@SuppressWarnings(\"unchecked\") java.util.List<String> l=(java.util.List<String>)o;g(l);}}",
			"class A{void g(Object l){}void f(Object o){@SuppressWarnings(\"unchecked\") final java.util.List<String> l=(java.util.List<String>)o;g(l);}}",
			True
		),
		(
			"java",
			"アノテーションの脱落を伴う不変指定",
			"class A{void g(Object l){}void f(Object o){@SuppressWarnings(\"unchecked\") java.util.List<String> l=(java.util.List<String>)o;g(l);}}",
			"class A{void g(Object l){}void f(Object o){final java.util.List<String> l=(java.util.List<String>)o;g(l);}}",
			False
		),
		(
			"java",
			"同じ名前の宣言の一方が定数式の初期化子の不変指定",
			"class A{void g(String k){}void f(int p){{String key=\"a\"+p;g(key);}{String key=\"b\";g(key);}}}",
			"class A{void g(String k){}void f(int p){{final String key=\"a\"+p;g(key);}{final String key=\"b\";g(key);}}}",
			False
		)
	]
)

# 文・宣言の並びの直下の前処理の枝の中の不要な空の宣言の除去（整形仕様 6.2 の表「空の文・空の宣言」）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"前処理の枝の中の制御本体の空文",
			"void g(int x){\n#ifdef A\nif(x)\n;\n#endif\nh();}\n",
			"void g(int x){\n#ifdef A\nif(x)\n#endif\nh();}\n",
			False
		),
		("c", "前処理の枝の中の文の終端", "void g(int x){\n#ifdef A\nh();\n#endif\n}\n", "void g(int x){\n#ifdef A\nh()\n#endif\n}\n", False)
	]
)

# 本体の無い宣言の終端の前のコメントの説明対象（整形仕様 8.4.5），統合しない通常コメントの前後（整形仕様 8.4.4），コメントが分ける指示の引数の列（トークン間空白仕様 3.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"java",
			"本体の無い宣言の終端の前のコメント",
			"interface I {\n\tvoid alpha()\n\t// one\n\t;\n\tint gamma();\n}\n",
			"interface I {\n\t// one\n\tvoid alpha();\n\tint gamma();\n}\n",
			True
		),
		(
			"java",
			"本体の無い宣言の終端の前のコメントの，次の宣言への移動",
			"interface I {\n\tvoid alpha()\n\t// one\n\t;\n\tint gamma();\n}\n",
			"interface I {\n\tvoid alpha();\n\t// one\n\tint gamma();\n}\n",
			False
		),
		(
			"typescript",
			"囲みを閉じる字を含む通常コメントの在る定義の統合をしない形",
			"// one\n// two \"*/\"\n// three\nfunction f(a: number): number {\n\treturn a;\n}\n",
			"// one\n// two \"*/\"\n// three\n/**\n *\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			True
		),
		(
			"typescript",
			"統合しない通常コメントの前後の物の統合",
			"// one\n// two \"*/\"\n// three\nfunction f(a: number): number {\n\treturn a;\n}\n",
			"// two \"*/\"\n/**\n * one\n * three\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			False
		),
		(
			"typescript",
			"統合しない通常コメントの前の物の統合の漏れ",
			"// one\n// two \"*/\"\n// three\nfunction f(a: number): number {\n\treturn a;\n}\n",
			"// one\n// two \"*/\"\n/**\n * three\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			False
		),
		(
			"typescript",
			"統合を行わない定義の通常コメントの順",
			"// one {@link x\n// two \"*/\"\n// three\nfunction f(a: number): number {\n\treturn a;\n}\n",
			"// one {@link x\n// two \"*/\"\n// three\n/**\n *\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			True
		),
		(
			"typescript",
			"統合しない通常コメントの消失",
			"// one\n// two \"*/\"\n// three\nfunction f(a: number): number {\n\treturn a;\n}\n",
			"/**\n * one\n * three\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			False
		),
		# 条件の名前の後に余分なトークンを持つ入力（整形仕様 5.4，トークン間空白仕様 3.4）
		("c", "コメントが分ける指示の引数", "#ifdef PI D/**/E\nint a;\n#endif\n", "#ifdef PI D E\nint a;\n#endif\n", True),
		("c", "コメントが分ける指示の引数の結合", "#ifdef PI D/**/E\nint a;\n#endif\n", "#ifdef PI DE\nint a;\n#endif\n", False),
		("c", "コメントが分ける指示の引数の消失", "#ifdef PI D/**/E\nint a;\n#endif\n", "#ifdef PI D\nint a;\n#endif\n", False)
	]
)

# 取込の指示の名前とヘッダー名の間の空白はヘッダー名の読みを変えない（トークン間空白仕様 3.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"置換の中の接頭辞と文字列の分離",
			"#define S u8\"x\"\nconst char *f(){return S;}\n",
			"#define S u8 \"x\"\nconst char *f(){return S;}\n",
			False
		)
	]
)

# 取込のヘッダー名は前処理行の引用の誤読の対象でなく，解析の読みを入力と候補で揃える（整形仕様 5.2 の C / C++ の表）
SELF_CHECK_PAIRS.extend(
	[
		(
			"h",
			"行継続の中のコメントを持つ入力の取込のヘッダー名の変更",
			"#ifndef A_H\n#define A_H\n\n#include \"a/b.h\"\n\n#define A (\t\\\n    /* c */\t\\\n    B + C\t\\\n    /* d */\t\\\n    + D)\n\n"
			"static inline void f(int x){if(x)g();}\n\n#endif\n",
			"#ifndef A_H\n\n#define A_H\n\n#include \"a/c.h\"\n\n// c\n// d\n#define A (B + C + D)\n\n"
			"static inline void f(int x) {\n\tif(x) {\n\t\tg();\n\t}\n}\n\n#endif\n",
			False
		)
	]
)

# 指示の論理行の中のコメントは空白と同じで，マクロの本体の `assert` は定義の位置で観測せず，標準ヘッダーで導入した `assert` の対象は保つ（整形仕様 5.6，トークン間空白仕様 3.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"h",
			"行継続のコメントを含むマクロの後の assert の対象の空白",
			"#include <assert.h>\n#define F(x) do {\t\\\n\t/*\t\\\n\t * c\t\\\n\t */\t\\\n\tg(x);\t\\\n} while (0)\nvoid h(int x){assert(x != 0);}\n",
			"#include <assert.h>\n// c\n#define F(x) do { g(x); } while (0)\nvoid h(int x){assert(x!=0);}\n",
			False
		)
	]
)

# 説明の仮引数の項目を同期するのは定義で，本体の無い関数の宣言は入力の項目順を保つ（整形仕様 8.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"本体の無い関数の宣言の仮引数の説明の並替",
			"/**\n * Summary.\n * @param b B\n * @param a A\n */\nint h(int a, int b);\n",
			"/**\n * Summary\n * @param a A\n * @param b B\n */\nint h(int a, int b);\n",
			False
		),
		(
			"c",
			"関数の定義の仮引数の説明の同期の欠落",
			"/**\n * Summary.\n * @param b B\n * @param a A\n * @return R\n */\nint h(int a, int b){return a+b;}\n",
			"/**\n * Summary\n * @param b B\n * @param a A\n * @return R\n */\nint h(int a, int b) {\n\treturn a + b;\n}\n",
			False
		)
	]
)

# 関数形式マクロの名前は開括弧が続く時だけ展開し，演算子が続くメンバー名の括弧の除去を妨げない（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"改行を挟んで呼ぶ関数形式マクロを含む演算子式の括弧",
			"#define M(a) a | 1\nint f(void){ int x; x = (M\n(2) << 1) < 3; return x; }\n",
			"#define M(a) a | 1\nint f(void){ int x; x = M\n(2) << 1 < 3; return x; }\n",
			False
		)
	]
)

# 説明対象・説明項目・値のメンバーの説明の読取を製品の記法と許可変換へ揃えた正誤対（整形仕様 6.7, 8.1, 8.3, 8.4, 8.5, 4.2 の記法）
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"別のインポートへの説明の移動",
			"/** Module summary. */\nimport { beta, alpha } from \"m\";\nimport { gamma } from \"n\";\nuse(alpha, beta, gamma);\n",
			"import { alpha, beta } from \"m\";\n/**\n * Module summary\n */\nimport { gamma } from \"n\";\nuse(alpha, beta, gamma);\n",
			False
		),
		(
			"java",
			"行内で閉じる code の後の仮引数の説明の改変",
			"class A {\n\t/**\n\t * Makes a list as\n\t * {@code other}.\n\t * @param other the source\n\t */\n\tA(int other) {\n\t}\n}\n",
			"class A {\n\t/**\n\t * Makes a list as\n\t * {@code other}\n\t * @param other the target\n\t */\n\tA(int other) {}\n}\n",
			False
		),
		(
			"java",
			"閉じない行内の code の中のタグ状の行",
			"class A {\n\t/**\n\t * Example {@code\n\t * @param x\n\t * }\n\t */\n\tvoid f() {\n\t}\n}\n",
			"class A {\n\t/**\n\t * Example {@code\n\t * @param y\n\t * }\n\t */\n\tvoid f() {}\n}\n",
			False
		),
		(
			"java",
			"例外の同義タグの説明の改変",
			"class A {\n\t/**\n\t * Encode.\n\t * @param d data\n\t * @exception IllegalArgumentException if invalid\n\t */\n\tvoid f(int d) {\n\t\tg(d);\n\t}\n}\n",
			"class A {\n\t/**\n\t * Encode\n\t * @param d data\n\t * @throws IllegalStateException if invalid\n\t */\n\tvoid f(int d) {\n\t\tg(d);\n\t}\n}\n",
			False
		),
		(
			"java",
			"統合も同期もしない宣言のドキュメントの項目の寄せ",
			"interface A {\n\t/**\n\t * Get\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			"interface A {\n\t/**\n\t * Get\n\t * @param b second\n\t * @param a first\n\t * @return value\n\t */\n\tint f(int a, int b);\n}\n",
			False
		),
		(
			"java",
			"宣言の２つのドキュメントの纏めと項目の寄せ",
			"interface A {\n\t/** Get */\n\t/**\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			"interface A {\n\t/**\n\t * Get\n\t * @param b second\n\t * @param a first\n\t * @return value\n\t */\n\tint f(int a, int b);\n}\n",
			False
		),
		(
			"java",
			"宣言の２つのドキュメントを纏めず項目の順を保つ",
			"interface A {\n\t/** Get */\n\t/**\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			"interface A {\n\t/**\n\t * Get\n\t */\n\t/**\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			True
		),
		(
			"cpp",
			"括弧の内外の `//` を区切としない独立コメントの統合（整形仕様 8.4.4，8.5.5）",
			"int g;\n\n// (Alpha // Beta) // Gamma\nvoid f() {}\n",
			"int g;\n\n/**\n * (Alpha // Beta) // Gamma\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"括弧の中の積んだ記号を区切とした通常コメントの統合",
			"int g;\n\n// (Alpha // Beta) // Gamma\nvoid f() {}\n",
			"int g;\n\n/**\n * (Alpha\n * Beta)\n * Gamma\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"記録を跨ぐ括弧の内外の `//` を区切としない独立コメントの統合（整形仕様 8.4.4，8.5.5）",
			"int g;\n\n// (Alpha\n// Beta // Gamma)\n// Delta // Epsilon\nvoid f() {}\n",
			"int g;\n\n/**\n * (Alpha\n * Beta // Gamma)\n * Delta // Epsilon\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"行頭の数式のコマンドの記法を保つ",
			"/*! \\f$alpha\\f$ */\n/** Beta */\nvoid f() {}\n",
			"/*! \\f$alpha\\f$ */\n/** Beta */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"行頭の数式のコマンドを説明の後へ移す",
			"/*! \\f$alpha\\f$ */\n/** Beta */\nvoid f() {}\n",
			"/**\n * Beta\n * \\f$alpha\\f$\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"Javadoc 互換のリンクを持つ定義のドキュメントを同期しない",
			"int g;\n\n/** Use {@link alpha} here\n * @param b Beta\n * @param a Alpha\n */\nint f(int a,int b){return a+b;}\n",
			"int g;\n\n/**\n * Use {@link alpha} here\n * @param b Beta\n * @param a Alpha\n */\nint f(int a, int b) {\n\treturn a + b;\n}\n",
			False
		),
		(
			"cpp",
			"Javadoc 互換のリンクを持つ定義のドキュメントの同期",
			"int g;\n\n/** Use {@link alpha} here\n * @param b Beta\n * @param a Alpha\n */\nint f(int a,int b){return a+b;}\n",
			"int g;\n\n/**\n * Use {@link alpha} here\n * @param a Alpha\n * @param b Beta\n * @return\n */\nint f(int a, int b) {\n\treturn a + b;\n}\n",
			True
		),
		(
			"java",
			"フィールドのドキュメントの例外の同義タグの揃え",
			"interface A {\n\t/**\n\t * Count\n\t * @exception IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			"interface A {\n\t/**\n\t * Count\n\t * @throws IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			True
		),
		(
			"java",
			"フィールドのドキュメントの例外の同義タグを揃えない",
			"interface A {\n\t/**\n\t * Count\n\t * @exception IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			"interface A {\n\t/**\n\t * Count\n\t * @exception IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			False
		),
		(
			"java",
			"フィールドのドキュメントの例外のタグを同義の別の綴へ替える",
			"interface A {\n\t/**\n\t * Count\n\t * @throws IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			"interface A {\n\t/**\n\t * Count\n\t * @exception IllegalStateException state\n\t */\n\tint COUNT = 1;\n}\n",
			False
		),
		(
			"java",
			"通常コメントを挟んで纏めない宣言のドキュメントの項目の順",
			"interface A {\n/** Before */\n// plain\n/**\n\t * Get\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\nint f(int a, int b);\n}\n",
			"interface A {\n\t/**\n\t * Before\n\t */\n\t// plain\n\t/**\n\t * Get\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			True
		),
		(
			"java",
			"項目へ読めない物と纏めない宣言のドキュメントの項目の順",
			"interface A {\n\t/** Before {@link x */\n\t/**\n\t * Get\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a, int b);\n}\n",
			"interface A {\n\t/** Before {@link x */\n\t/**\n\t * Get\n\t * @return value\n\t * @param b second\n\t * @param a first\n\t */\n\tint f(int a,int b);\n}\n",
			True
		),
		(
			"java",
			"宣言のドキュメントの例外の同義タグを揃えない",
			"interface A {\n\t/**\n\t * Get\n\t * @exception IllegalStateException state\n\t * @param a first\n\t */\n\tint f(int a);\n}\n",
			"interface A {\n\t/**\n\t * Get\n\t * @exception IllegalStateException state\n\t * @param a first\n\t */\n\tint f(int a);\n}\n",
			False
		),
		(
			"java",
			"同期する定義のドキュメントの例外の同義タグを揃えない",
			"class A {\n\t/**\n\t * Run\n\t * @exception IllegalStateException state\n\t */\n\tvoid f() {\n\t}\n}\n",
			"class A {\n\t/**\n\t * Run\n\t * @exception IllegalStateException state\n\t */\n\tvoid f() {}\n}\n",
			False
		),
		(
			"javascript",
			"揃えない同義タグ（desc）の保持",
			"/**\n * @desc Adds\n * @param a First\n * @return Sum\n */\nfunction alpha(a){return a;}\n",
			"/**\n * @desc Adds\n * @param a First\n * @return Sum\n */\nfunction alpha(a) {\n\treturn a;\n}\n",
			True
		),
		(
			"javascript",
			"揃える同義タグ（returns）を揃えない",
			"/**\n * Adds\n * @param a First\n * @returns Sum\n */\nfunction alpha(a){return a;}\n",
			"/**\n * Adds\n * @param a First\n * @returns Sum\n */\nfunction alpha(a) {\n\treturn a;\n}\n",
			False
		),
		(
			"java",
			"戻値の説明の先頭の行内の link の改変",
			"class A {\n\t/**\n\t * Find.\n\t * @param r ref\n\t * @return {@link Item}. It could be {@code null}.\n\t */\n\tItem f(String r) {\n\t\treturn g(r);\n\t}\n}\n",
			"class A {\n\t/**\n\t * Find\n\t * @param r ref\n\t * @return {@link Other}\n\t * It could be {@code null}\n\t */\n\tItem f(String r) {\n\t\treturn g(r);\n\t}\n}\n",
			False
		),
		(
			"java",
			"本体の無いメソッドの説明の並替",
			"interface A {\n\t/**\n\t * Dispatch.\n\t * @param command a command\n\t * @param <T> the type\n\t */\n\t<T extends C> void dispatch(T command);\n}\n",
			"interface A {\n\t/**\n\t * Dispatch\n\t * @param <T> the type\n\t * @param command a command\n\t */\n\t<T extends C> void dispatch(T command);\n}\n",
			False
		),
		(
			"php",
			"空白を含む総称型の仮引数の説明の同期",
			"<?php\nclass A {\n\t/**\n\t * Make.\n\t * @param int $a the count\n\t * @param array<string, int> $b the map\n\t */\n\tpublic function __construct(array $b, int $a) {\n\t\t$this->a = $a + count($b);\n\t}\n}\n",
			"<?php\nclass A {\n\t/**\n\t * Make\n\t * @param array<string, int> $b the map\n\t * @param int $a the count\n\t */\n\tpublic function __construct(array $b, int $a) {\n\t\t$this->a = $a + count($b);\n\t}\n}\n",
			True
		),
		(
			"php",
			"空白を含む総称型の仮引数の説明の改変",
			"<?php\nclass A {\n\t/**\n\t * Make.\n\t * @param int $a the count\n\t * @param array<string, int> $b the map\n\t */\n\tpublic function __construct(array $b, int $a) {\n\t\t$this->a = $a + count($b);\n\t}\n}\n",
			"<?php\nclass A {\n\t/**\n\t * Make\n\t * @param array<string, int> $b the list\n\t * @param int $a the count\n\t */\n\tpublic function __construct(array $b, int $a) {\n\t\t$this->a = $a + count($b);\n\t}\n}\n",
			False
		),
		(
			"rust",
			"４個のスラッシュの罫線の本文の改変",
			"use x;\n\n////////\n// Any trait\n////////\n\n/// A type.\npub trait Any {}\n",
			"use x;\n\n// //////\n// Some trait\n// //////\n/**\n * A type\n */\npub trait Any {}\n",
			False
		),
		(
			"javascript",
			"３個のスラッシュの通常コメントの記号の脱落",
			"var s = {\n\trate: (1000 / 30), /// 30 fps\n\tlabel: 'x'\n};\n",
			"var s = {\n\trate: 1000 / 30, // 30 fps\n\tlabel: \"x\"\n};\n",
			False
		),
		(
			"javascript",
			"行末コメントの別のメソッドへの移動",
			"var m = {\n\terr: function(r, s) {\n\t\treturn r\n\t\t\t? r.e // json\n\t\t\t: s; // server\n\t},\n\tnext: function() {\n\t\treturn 1;\n\t}\n};\n",
			"var m = {\n\terr: function(r, s) {\n\t\treturn r ?\n\t\tr.e : // json\n\t\ts;\n\t},\n\t// server\n\tnext: function() {\n\t\treturn 1;\n\t}\n};\n",
			False
		),
		(
			"javascript",
			"本体の説明の別のメソッドへの移動",
			"var m = {\n\tdown: function() {\n\t\tif(a()) {\n\t\t\t// keep open\n\t\t\tw = true;\n\t\t}\n\t},\n\tup: function() {\n\t\tw = false;\n\t}\n};\n",
			"var m = {\n\tdown: function() {\n\t\tif(a()) w = true;\n\t},\n\t// keep open\n\tup: function() {\n\t\tw = false;\n\t}\n};\n",
			False
		),
		(
			"javascript",
			"分けた宣言の値の別のメンバーへの説明の移動",
			"function g() {\n\tvar\n\t\tx = {\n\t\t\t// width\n\t\t\tw: 1\n\t\t},\n\t\ty = { h: 2 };\n\treturn [x, y];\n}\n",
			"function g() {\n\tvar x = { w: 1 };\n\tvar y = {\n\t\t// width\n\t\th: 2\n\t};\n\treturn [x, y];\n}\n",
			False
		),
		(
			"javascript",
			"空白を挟んだ感嘆の記号を１つの連なりとし，其の後ろで分ける文区切（整形仕様 8.3.2, 8.3.4，規約 12.6）",
			"/** Art: @@! !@@ end */\nfunction f() {\n\treturn 1;\n}\n",
			"/**\n * Art: @@!!\n * @@ end\n * @return\n */\nfunction f() {\n\treturn 1;\n}\n",
			True
		),
		(
			"javascript",
			"空白を挟んだ感嘆の記号の後の記号の脱落（整形仕様 8.3.4 は記号を保持する）",
			"/** Art: @@! !@@ end */\nfunction f() {\n\treturn 1;\n}\n",
			"/**\n * Art: @@!\n * @@ end\n * @return\n */\nfunction f() {\n\treturn 1;\n}\n",
			False
		),
		(
			"java",
			"終了タグの前の点の除去",
			"class A {\n\t/**\n\t * Prints <p>groups, and messages.</p>\n\t */\n\tvoid f() {\n\t\tg();\n\t}\n}\n",
			"class A {\n\t/**\n\t * Prints <p>groups, and messages</p>\n\t */\n\tvoid f() {\n\t\tg();\n\t}\n}\n",
			False
		),
		(
			"java",
			"終了タグの前の本文の脱落",
			"class A {\n\t/**\n\t * Prints <p>groups, and messages.</p>\n\t */\n\tvoid f() {\n\t\tg();\n\t}\n}\n",
			"class A {\n\t/**\n\t * Prints <p>groups</p>\n\t */\n\tvoid f() {\n\t\tg();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"畳んだ値の中のメンバーの説明の兄弟のメンバーの前への移動",
			"var c = {\n\tregExp: {\n\t\t// used to match\n\t\tsite: 1\n\t},\n\tother: 2\n};\n",
			"var c = {\n\tregExp: { site: 1 },\n\t// used to match\n\tother: 2\n};\n",
			False
		),
		(
			"javascript",
			"コメントだけの本体の説明の別のメンバーの前への移動",
			"var c = {\n\talways: function() {\n\t\t// nothing special\n\t},\n\tother: 2\n};\n",
			"var c = {\n\talways: function() {},\n\t// nothing special\n\tother: 2\n};\n",
			False
		),
		(
			"javascript",
			"メソッドの説明への説明付の仮引数の追加",
			"var c = {\n\t/** Add the event. */\n\tadd: function(el, fn) {\n\t\tel.on(fn);\n\t}\n};\n",
			"var c = {\n\t/**\n\t * Add the event\n\t * @param el the element\n\t * @param fn\n\t */\n\tadd: function(el, fn) {\n\t\tel.on(fn);\n\t}\n};\n",
			False
		),
		(
			"rust",
			"コード例の行末コメントの脱落",
			"/// Check.\n///\n/// ```rust\n/// assert!(!k.ok()); // Cannot be trapped\n/// ```\npub fn f() {}\n",
			"/**\n * Check\n * ```rust\n * assert!(!k.ok());\n * ```\n */\npub fn f() {}\n",
			False
		),
		(
			"php",
			"ハイフンを含むタグの説明の改変",
			"<?php\nclass A {\n\t/**\n\t * Fill.\n\t * @param $options array of options\n\t * @ignore-autocomplete on\n\t */\n\tprivate function f($options, $parent = null) {\n\t\tg($options, $parent);\n\t}\n}\n",
			"<?php\nclass A {\n\t/**\n\t * Fill\n\t * @param $options array of options\n\t * @param $parent\n\t * @ignore-autocomplete off\n\t */\n\tprivate function f($options, $parent = null) {\n\t\tg($options, $parent);\n\t}\n}\n",
			False
		),
		(
			"php",
			"呼出可能型の仮引数の説明の同期",
			"<?php\nclass A {\n\t/**\n\t * Run.\n\t * @param int $a the count\n\t * @param ?\\Closure(int, string): void $b the callback\n\t */\n\tpublic function run(?\\Closure $b, int $a) {\n\t\t$b($a, 'x');\n\t}\n}\n",
			"<?php\nclass A {\n\t/**\n\t * Run\n\t * @param ?\\Closure(int, string): void $b the callback\n\t * @param int $a the count\n\t */\n\tpublic function run(?\\Closure $b, int $a) {\n\t\t$b($a, \"x\");\n\t}\n}\n",
			True
		),
		(
			"css",
			"感嘆符で始まる本文の行頭の区切子の除去",
			"/*!\n * Lib v4.0.0\n * Copyright (c) Lib\n */\n.a{color:red}\n",
			"/*\n * Lib v4.0.0\n * Copyright (c) Lib\n */\n.a {\n\tcolor: red;\n}\n",
			True
		),
		("scss", "配信物へ残すコメントの記法の喪失", "/*! Lib v4 */\n.a{color:red}\n", "/* ! Lib v4 */\n.a {\n\tcolor: red;\n}\n", False),
		(
			"css",
			"星の罫線の見出しの星の脱落",
			"/*******************************\n             Page\n*******************************/\n.a{color:red}\n",
			"/* *****************************\n * Page\n * ****************************** */\n.a {\n\tcolor: red;\n}\n",
			False
		),
		("css", "２個の星で始まる囲みの先頭の星の脱落", "/**\n * Note.\n */\na{color:red}\n", "/*\n * Note\n */\na {\n\tcolor: red;\n}\n", False)
	]
)

# 本体の波括弧・文字列の値・値を捨てる更新の照合の正誤対（整形仕様 6.2，6.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"let の単一文本体の波括弧",
			"function f(e){if(e.lazy){let n=g(e);}return n;}",
			"function f(e){if(e.lazy)let n=g(e);return n;}",
			False
		),
		(
			"javascript",
			"NUL のエスケープを持つ文字列の引用符",
			"const s = Buffer.from('SQLite format 3\\0', 'binary');",
			"const s = Buffer.from(\"SQLite format 3\\0\", \"binary\");",
			True
		),
		(
			"javascript",
			"NUL のエスケープの数字への変更",
			"const s = Buffer.from('SQLite format 3\\0', 'binary');",
			"const s = Buffer.from(\"SQLite format 3\\00\", \"binary\");",
			False
		),
		(
			"javascript",
			"条件の中のカンマ式の右の後置減分",
			"function f(e,t){let n=0;for(let r=0;r<e.length;r++)if(e[r]===t&&(r,n--))return r;return n;}",
			"function f(e,t){let n=0;for(let r=0;r<e.length;r++)if(e[r]===t&&(r,--n))return r;return n;}",
			False
		)
	]
)

# 説明の所属・項目・本文と文字列のエスケープ・反復の更新の読取を，製品の許可変換と条文へ揃えた正誤対（整形仕様 6.2, 6.3, 8.2, 8.3, 8.4, 8.5, 4.2 の記法）
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"関数の本体の中の宣言の前の説明と通常コメントの順の入替",
			"function g() {\n\t/** First. */\n\t// second\n\t/** Third. */\n\tvar a = 1;\n\treturn a;\n}\n",
			"/**\n *\n * @return\n */\nfunction g() {\n\t// First\n\t// Third\n\t// second\n\tvar a = 1;\n\treturn a;\n}\n",
			False
		),
		(
			"javascript",
			"分けた宣言の後の宣言へのファイルの説明の移動",
			"/**\n * Module.\n * @module m\n */\n\nconst a = f(1), b = f(2);\n",
			"const a = f(1);\n/**\n * Module\n * @module m\n */\nconst b = f(2);\n",
			False
		),
		(
			"javascript",
			"統合した宣言の前の各宣言子の説明の順の入替",
			"function f() {\n\t/** Width. */\n\tvar w = 1;\n\t/** Height. */\n\tvar h = 2;\n\treturn w + h;\n}\n",
			"/**\n *\n * @return\n */\nfunction f() {\n\t// Height\n\t// Width\n\tvar w = 1, h = 2;\n\treturn w + h;\n}\n",
			False
		),
		(
			"javascript",
			"配列の要素の値の中の説明の後続のメンバーの説明への移動",
			"var c = {\n\tplugins: [\n\t\tnew P({\n\t\t\t/** Inner note. */\n\t\t}),\n\t],\n\tperformance: { hints: false }\n};\n",
			"var c = {\n\tplugins: [new P({})],\n\t/**\n\t * Inner note\n\t */\n\tperformance: { hints: false }\n};\n",
			False
		),
		(
			"javascript",
			"対応の無いバッククォートの後の本文の脱落",
			"/**\n * Use `a` or `b. Then c.\n *\n * D end.\n */\nfunction f() {\n\treturn 1;\n}\n",
			"/**\n * Use `a` or `b\n * Then c\n * end\n * @return\n */\nfunction f() {\n\treturn 1;\n}\n",
			False
		),
		(
			"javascript",
			"関数の本体の中の宣言の前のタグの脱落",
			"function g(b) {\n\t/**\n\t * Make.\n\t * @name h\n\t * @param {T} x the x\n\t */\n\tvar h = b;\n\treturn h;\n}\n",
			"/**\n *\n * @param b\n * @return\n */\nfunction g(b) {\n\t// Make\n\t// @param {T} x the x\n\tvar h = b;\n\treturn h;\n}\n",
			False
		),
		(
			"javascript",
			"続く行コメントに跨る引用の別のメンバーの説明への移動",
			"var o = {\n\t// \"Whether a\n\t// is b.\"\n\tlang: 1,\n\tnext: 2\n};\n",
			"var o = {\n\tlang: 1,\n\t/**\n\t * \"Whether a\n\t * is b\"\n\t */\n\tnext: 2\n};\n",
			False
		),
		(
			"javascript",
			"識別エスケープと８進のエスケープを持つ文字列の引用符",
			"var r = '(?:\\s|^)' + 'a\\.b' + '\\1';\n",
			"var r = \"(?:\\s|^)\" + \"a\\.b\" + \"\\1\";\n",
			True
		),
		("javascript", "８進のエスケープの綴りの変更", "var r = '\\1';\n", "var r = \"\\01\";\n", False),
		("javascript", "識別エスケープの文字の変更", "var r = '\\s';\n", "var r = \"\\t\";\n", False),
		(
			"javascript",
			"反復の更新で書く束縛の不変指定",
			"export function s(raw, T) {\n\tlet w = T.B\n\tfor (let i = 0; i < 9; w += i) raw[i] = 0\n\treturn raw\n}\n",
			"export function s(raw, T) {\n\tconst w = T.B;\n\tfor(let i = 0; i < 9; w += i) raw[i] = 0;\n\treturn raw;\n}\n",
			False
		),
		(
			"typescript",
			"畳んだインターフェースのメンバーの説明の所有構文の前への移動",
			"/** Entry. */\nexport interface E {\n  /** Code */\n  code: string;\n}\n/** Other. */\nexport interface F {\n  name: string;\n}\n",
			"/**\n * Entry\n */\n// Code\nexport interface E { code: string }\n/**\n * Other\n */\nexport interface F { name: string }\n",
			True
		),
		(
			"typescript",
			"畳んだインターフェースのメンバーの説明の別のインターフェースの前への移動",
			"/** Entry. */\nexport interface E {\n  /** Code */\n  code: string;\n}\n/** Other. */\nexport interface F {\n  name: string;\n}\n",
			"/**\n * Entry\n */\nexport interface E { code: string }\n/**\n * Other\n */\n// Code\nexport interface F { name: string }\n",
			False
		),
		(
			"typescript",
			"先頭の区切を除いた合併型の別名の説明の移動",
			"/** Source. */\ntype U =\n    | { kind: \"a\"; t: number }\n    | { kind: \"b\"; f: string };\nexport const x: U | null = null;\n",
			"type U = { kind: \"a\", t: number }|{ kind: \"b\", f: string };\n\n/**\n * Source\n */\nexport const x: U|null = null;\n",
			False
		),
		(
			"java",
			"定義のドキュメントへ統合したアノテーションの行コメントの先頭の記号への文字参照の付加",
			"class A {\n\t/**\n\t * Get.\n\t * @param id the id\n\t * @return the item\n\t */\n\t// @Pre(\"x\")\n\tItem get(int id) {\n\t\treturn g(id);\n\t}\n}\n",
			"class A {\n\t/**\n\t * Get\n\t * &#64;Pre(\"x\")\n\t * @param id the id\n\t * @return the item\n\t */\n\tItem get(int id) {\n\t\treturn g(id);\n\t}\n}\n",
			False
		),
		(
			"java",
			"定義のドキュメントへ統合したアノテーションの行コメントの脱落",
			"class A {\n\t/**\n\t * Get.\n\t * @param id the id\n\t * @return the item\n\t */\n\t// @Pre(\"x\")\n\tItem get(int id) {\n\t\treturn g(id);\n\t}\n}\n",
			"class A {\n\t/**\n\t * Get\n\t * @param id the id\n\t * @return the item\n\t */\n\tItem get(int id) {\n\t\treturn g(id);\n\t}\n}\n",
			False
		),
		(
			"php",
			"前の行から開いた波括弧の中の項目の説明の脱落",
			"<?php\n/**\n * Resize.\n * @param array $sizes {\n *     @type bool $crop Optional. Whether to crop. Default false.\n * }\n */\nfunction r($sizes) {\n\treturn $sizes;\n}\n",
			"<?php\n\n/**\n * Resize\n * @param array $sizes {\n * @type bool $crop Optional Whether to crop\n * }\n * @return\n */\nfunction r($sizes) {\n\treturn $sizes;\n}\n",
			False
		),
		(
			"php",
			"前の行から開いた波括弧の中への戻値の項目の移動",
			"<?php\n/**\n * Box\n * @param array $args {\n *     @type int $count Count\n * }\n * @return int Result\n */\nfunction box($args): int {\n\treturn 1;\n}\n",
			"<?php\n\n/**\n * Box\n * @param array $args {\n * @return int Result\n * @type int $count Count\n * }\n */\nfunction box($args): int {\n\treturn 1;\n}\n",
			False
		),
		(
			"rust",
			"未展開のマクロの前の内側の説明の本文の脱落",
			"//! The type.\n//!\n//! *See also.*\n\nm! { u8, 8 }\n",
			"/*!\n * The type\n */\nm!{ u8, 8 }\n",
			False
		),
		(
			"javascript",
			"分けた宣言の値の関数の中の定義の説明の改変",
			"function g() {\n\tvar a = 1, f = function() {\n\t\t/**\n\t\t * Norm.\n\t\t * @returns {String} name\n\t\t */\n\t\tfunction n() {\n\t\t\treturn 'a' + a;\n\t\t}\n\t\treturn n();\n\t};\n\treturn f();\n}\n",
			"/**\n *\n * @return\n */\nfunction g() {\n\tvar a = 1;\n\tvar f = function() {\n\t\t/**\n\t\t * Norm\n\t\t * @return {String} label\n\t\t */\n\t\tfunction n() {\n\t\t\treturn \"a\" + a;\n\t\t}\n\t\treturn n();\n\t};\n\treturn f();\n}\n",
			False
		),
		(
			"javascript",
			"メンバーの説明を持つ値の関数の中のタグの説明の改変",
			"o = {\n\t/** Member. */\n\tm: 1,\n\tf: function(i) {\n\t\tvar p = 1;\n\t\tvar q = 2;\n\t\t/**\n\t\t * Norm.\n\t\t * @returns {String} name\n\t\t */\n\t\tfunction n() {\n\t\t\treturn 'a' + p + q;\n\t\t}\n\t\treturn n();\n\t}\n};\n",
			"o = {\n\t/**\n\t * Member\n\t */\n\tm: 1,\n\tf: function(i) {\n\t\tvar p = 1, q = 2;\n\t\t/**\n\t\t * Norm\n\t\t * @return {String} label\n\t\t */\n\t\tfunction n() {\n\t\t\treturn \"a\" + p + q;\n\t\t}\n\t\treturn n();\n\t}\n};\n",
			False
		)
	]
)

SELF_CHECK_PAIRS.extend(
	(
		lang,
		f"文字列の行継続 {separator!r} {quote} {should_preserve}",
		"const alpha=" + quote + "a\\" + separator + "b" + quote + ";",
		candidate,
		should_preserve
	) for lang in ("javascript", "typescript", "tsx") for separator in ("\n", "\r", "\r\n", "\u2028", "\u2029") for quote in
	("'", "\"") for candidate, should_preserve in
	(("const alpha=\"ab\";", True), ("const alpha=\"a\\nb\";", False)) if should_preserve or (separator, quote) == ("\n", "'")
)

SELF_CHECK_PAIRS.extend(
	(lang, "行継続を持つ" + label + str(should_preserve), before, after, should_preserve) for lang, label, before, allowed, rejected in (
		("javascript", "プロパティー名", "alpha={\"a\\\nb\":1};", "alpha={\"ab\":1};", "alpha={\"a\\nb\":1};"),
		("typescript", "モジュール指定子", "import alpha from \"a\\\nb\";", "import alpha from \"ab\";", "import alpha from \"a\\nb\";"),
		("tsx", "JSX の文字列式", "alpha=<Box>{\"a\\\nb\"}</Box>;", "alpha=<Box>{\"ab\"}</Box>;", "alpha=<Box>{\"a\\nb\"}</Box>;"),
		(
			"html",
			"埋込スクリプト",
			"<script>const alpha=\"a\\\nb\";</script>",
			"<script>const alpha=\"ab\";</script>",
			"<script>const alpha=\"a\\nb\";</script>"
		)
	) for after, should_preserve in ((allowed, True), (rejected, False))
)

SELF_CHECK_PAIRS.extend(
	[
		("rust", "反復の脱出値を while へ移す変更", "fn alpha()->i32{loop{break 3;}}", "fn alpha()->i32{while true{break 3;}}", False),
		(
			"rust",
			"ラベル付反復の脱出値を while へ移す変更",
			"fn alpha()->i32{'a: loop{break 'a 3;}}",
			"fn alpha()->i32{'a: while true{break 'a 3;}}",
			False
		),
		("rust", "末尾の発散型を単位型へ変える変更", "fn alpha()->i32{loop{}}", "fn alpha()->i32{while true{}}", False),
		("rust", "値を捨てる位置でも不正な値付 break", "fn alpha(){loop{break 3;} beta();}", "fn alpha(){while true{break 3;} beta();}", False),
		("rust", "反復の脱出値の変更", "fn alpha()->i32{loop{break 3;}}", "fn alpha()->i32{loop{break 4;}}", False)
	]
)

SELF_CHECK_PAIRS.extend(
	(
		"php",
		"式の中の終了構文 " + name + str(should_preserve),
		"<?php defined('X') || " + name + "();",
		candidate,
		should_preserve
	) for name in ("die", "exit") for candidate, should_preserve in
	(("<?php defined(\"X\") || " + name + "(1);", False), ("<?php defined(\"X\") && " + name + ";", False))
)

SELF_CHECK_PAIRS.extend(
	(
		"php",
		"終了名とメンバー名の区別 " + expression + str(should_preserve),
		"<?php " + expression + ";",
		candidate,
		should_preserve
	) for expression in ("$alpha->die", "Box::die()", "$die") for candidate, should_preserve in (("<?php die;", False),)
)

SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"キャストと仮引数の所属 " + str(should_preserve),
		"class Box{int Alpha(int a,int b){return (a)*b;}}",
		candidate,
		should_preserve
	) for candidate, should_preserve in (("class Box{int Alpha(int a,int b){return a+b;}}", False),)
)

SELF_CHECK_PAIRS.extend(
	(lang, "増減の関数の所属 " + str(should_preserve), "void Alpha(){int count=0;{count++;}}", candidate, should_preserve) for lang in
	("cpp", "h") for candidate, should_preserve in
	(("void Alpha(){int count=0;{++count;}}", True), ("void Alpha(){int count=0;{--count;}}", False))
)

SELF_CHECK_PAIRS.extend(
	("cpp", "ラムダの増減の所属 " + str(should_preserve), source, candidate, should_preserve) for source, candidate, should_preserve in (
		(
			"struct Box{void operator++();void operator++(int);};void Alpha(){auto alpha=[](){Box count;count++;};}",
			"struct Box{void operator++();void operator++(int);};void Alpha(){auto alpha=[](){Box count;++count;};}",
			False
		),
	)
)

SELF_CHECK_PAIRS.extend(
	[
		("rust", "コメントの後に隠れた末尾の反復の型", "fn alpha()->i32{loop{} /* body */}", "fn alpha()->i32{while true{} /* body */}", False),
		(
			"rust",
			"未展開マクロの脱出値",
			"macro_rules! alpha{()=>{break 3}} fn beta(){loop{alpha!();} gamma();}",
			"macro_rules! alpha{()=>{break 3}} fn beta(){while true{alpha!();} gamma();}",
			False
		)
	]
)

SELF_CHECK_PAIRS.extend(
	(
		"php",
		"終了構文の式の所属 " + prefix + str(should_preserve),
		"<?php " + prefix + "die()" + suffix,
		"<?php " + prefix + ending + suffix,
		should_preserve
	) for prefix, suffix in (
		("$alpha=", ";"),
		("$alpha=[", "];"),
		("$alpha=alpha?", ":beta;"),
		("!", ";"),
		("alpha(", ");"),
		("echo ", ";"),
		("for(;", ";){}"),
		("foreach(", " as $alpha){}"),
		("print ", ";"),
		("return ", ";"),
		("$alpha=fn()=>", ";"),
		("static $alpha=", ";"),
		("$alpha->{", "};"),
		("${", "};"),
		("[", "=>$alpha]=$beta;"),
		("class Alpha{public $alpha{get=>", ";}}"),
		("exit(", ");")
	) for ending, should_preserve in (("die", True), ("die(1)", False))
)

SELF_CHECK_PAIRS.extend(
	("php", "終了構文と名前の区別 " + after, "<?php " + before + ";", "<?php " + after + ";", False) for before, after in (
		("$alpha->{die()}", "$alpha->die"),
		("\"${die()}\"", "\"${die}\""),
		("`${die()}`", "`${die}`"),
		("<<<ALPHA\n${die()}\nALPHA", "<<<ALPHA\n${die}\nALPHA")
	)
)

SELF_CHECK_PAIRS.extend(
	("php", "終了名と識別子の大文字小文字 " + before, "<?php " + before + ";", "<?php " + after + ";", False) for before, after in
	(("$alpha->die", "$alpha->DIE"), ("Box::die", "Box::DIE"), ("alpha(die:1)", "alpha(DIE:1)"), ("$die", "$DIE"))
)

SELF_CHECK_PAIRS.extend(
	[
		("rust", "単位型の関数末尾の無条件反復", "fn alpha(){while true{break;}}", "fn alpha(){loop{break;}}", True),
		("rust", "明示した単位型の関数末尾の無条件反復", "fn alpha()->(){while true{break;}}", "fn alpha()->(){loop{break;}}", True),
		("rust", "空文で隠した末尾の発散型の喪失", "fn alpha()->i32{loop{}}", "fn alpha()->i32{while true{};}", False),
		(
			"rust",
			"内側の反復だけの脱出値",
			"fn alpha(){while true{let count=loop{break 3;};beta(count);}}",
			"fn alpha(){loop{let count=loop{break 3;};beta(count);}}",
			True
		),
		(
			"rust",
			"内側から外側へ渡す脱出値",
			"fn alpha(){'a:loop{loop{break 'a 3;}} beta();}",
			"fn alpha(){'a:while true{loop{break 'a 3;}} beta();}",
			False
		),
		(
			"rust",
			"ラベル付ブロックだけの脱出値",
			"fn alpha(){while true{'a:{break 'a 3;};beta();}}",
			"fn alpha(){loop{'a:{break 'a 3;};beta();}}",
			True
		),
		(
			"rust",
			"同じラベルの内側の反復の脱出値",
			"fn alpha(){'a:while true{'a:loop{break 'a 3;};beta();}}",
			"fn alpha(){'a:loop{'a:loop{break 'a 3;};beta();}}",
			True
		),
		(
			"kotlin",
			"先行アノテーションの対象の変更",
			"fun alpha() {\n@Beta first()\nsecond()\n}\n",
			"fun alpha() {\nfirst()\n@Beta second()\nreturn\n}\n",
			False
		),
		(
			"java",
			"フィールドの初期化子のラムダの再代入",
			"class Box{static Object alpha=beta(count->{byte[] data=new byte[1];data=new byte[2];return data;});}",
			"class Box{static Object alpha=beta(count->{final byte[] data=new byte[1];data=new byte[2];return data;});}",
			False
		),
		("css", "カスタム値の要素の融合", ".alpha{--value:1 2;}", ".alpha{--value:12;}", False),
		(
			"java",
			"同じ束縛への再代入",
			"class Box{void alpha(){Object item=beta();item=beta();use(item);}}",
			"class Box{void alpha(){final Object item=beta();item=beta();use(item);}}",
			False
		),
		(
			"java",
			"拡張 for の見出と本体",
			"class Box{void alpha(Box[] items){for(Box item:items){if(item instanceof Box value)use(value);}}}",
			"class Box{void alpha(Box[] items){for(Box item:items)if(item instanceof Box value)use(value);return;}}",
			True
		),
		(
			"python",
			"加えた括弧の中の式の前へ移る独立コメント",
			"def alpha():\n\t# note\n\tbeta + count\n",
			"def alpha():\n\t(\n\t\t# note\n\t\tbeta +\n\t\tcount\n\t)\n",
			False
		),
		(
			"python",
			"加えた括弧の前に残る独立コメント",
			"def alpha():\n\t# note\n\tbeta + count\n",
			"def alpha():\n\t# note\n\t(\n\t\tbeta +\n\t\tcount\n\t)\n",
			True
		),
		(
			"java",
			"制御構文の本体から出ないパターン束縛",
			"class Box{void alpha(Object item){if(flag){if(!(item instanceof Box value))return;}use(item);}}",
			"class Box{void alpha(Object item){if(flag)if(!(item instanceof Box value))return;use(item);}}",
			True
		),
		(
			"java",
			"ブロックを除くと後の文へ伸びるパターン束縛",
			"class Box{void alpha(Object item){{if(!(item instanceof Box value))return;}use(value);}}",
			"class Box{void alpha(Object item){if(!(item instanceof Box value))return;use(value);}}",
			False
		),
		(
			"java",
			"型パターンの値を返す単一本体",
			"class Box{Object alpha(Object item){if(item instanceof Box value){return value instanceof Box other?other:null;}return null;}}",
			"class Box{Object alpha(Object item){if(item instanceof Box value)return value instanceof Box other?other:null;return null;}}",
			True
		),
		(
			"java",
			"Unicode の NUL の値",
			"class Box{String alpha(String item){return item+'\\u0000';}}",
			"class Box{String alpha(String item){return (item+'\\u0000');}}",
			True
		),
		(
			"java",
			"Unicode の NUL の変更",
			"class Box{String alpha(String item){return item+'\\u0000';}}",
			"class Box{String alpha(String item){return item+'x';}}",
			False
		),
		(
			"typescript",
			"捕捉した配列の再代入",
			"function alpha(){let items:number[]=[];return ()=>{items=[];};}",
			"function alpha(){const items:number[]=[];return ()=>{items=[];};}",
			False
		),
		(
			"php",
			"戻値の項目を失敗条件の項目の前へ寄せない候補（整形仕様 8.4.9 は其の表の種類の順に並べる）",
			"<?php\n/** @throws Error Failure\n * @return int Value\n */\nfunction alpha(){return 1;}",
			"<?php\n/**\n * @throws Error Failure\n * @return int Value\n */\nfunction alpha(){return 1;}",
			False
		),
		(
			"php",
			"戻値の項目を失敗条件の項目の前へ寄せる同期（整形仕様 8.4.9）",
			"<?php\n/** @throws Error Failure\n * @return int Value\n */\nfunction alpha(){return 1;}",
			"<?php\n/**\n * @return int Value\n * @throws Error Failure\n */\nfunction alpha(){return 1;}",
			True
		),
		(
			"php",
			"失敗条件の脱落",
			"<?php\n/** @throws Error Failure\n * @return int Value\n */\nfunction alpha(){return 1;}",
			"<?php\n/** @return int Value\n */\nfunction alpha(){return 1;}",
			False
		),
		(
			"c",
			"Doxygen の型仮引数の項目を仮引数の前へ寄せ，寄せの順に無いタグを原文の順で後へ置く同期（整形仕様 8.4.9）",
			"/**\n * 値を返す\n * @pre 前提\n * @tparam T 型\n * @post 後\n * @param a 値\n * @return 結果\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * 値を返す\n * @tparam T 型\n * @param a 値\n * @return 結果\n * @pre 前提\n * @post 後\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"Doxygen の型仮引数の項目を寄せの順に無いタグと原文の順で後へ残した候補（整形仕様 8.4.9 は型仮引数を仮引数の前へ寄せる）",
			"/**\n * 値を返す\n * @pre 前提\n * @tparam T 型\n * @post 後\n * @param a 値\n * @return 結果\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @pre 前提\n * @tparam T 型\n * @post 後\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"Doxygen の型仮引数の項目を寄せの順に無いタグの後へ移した候補（整形仕様 8.4.9 は型仮引数を仮引数の前へ寄せる）",
			"/**\n * 値を返す\n * @pre 前提\n * @tparam T 型\n * @post 後\n * @param a 値\n * @return 結果\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @pre 前提\n * @post 後\n * @tparam T 型\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"kotlin",
			"プロパティーの項目を表に挙げないタグの前へ寄せる同期（整形仕様 8.4.9）",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @since 1\n * @property name 名前\n */\nfun f(a: Int): Int {\n\treturn a\n}\n",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @property name 名前\n * @since 1\n */\nfun f(a: Int): Int {\n\treturn a\n}\n",
			True
		),
		(
			"kotlin",
			"プロパティーの項目を表に挙げないタグの後へ残した候補（整形仕様 8.4.9 は表の種類を先に置く）",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @since 1\n * @property name 名前\n */\nfun f(a: Int): Int {\n\treturn a\n}\n",
			"/**\n * 値を返す\n * @param a 値\n * @return 結果\n * @since 1\n * @property name 名前\n */\nfun f(a: Int): Int {\n\treturn a\n}\n",
			False
		),
		(
			"kotlin",
			"型仮引数の仮引数の項目をシグネチャの順に寄せ，表に挙げない `@template` を原文の順で後へ置く同期（整形仕様 8.4.9）",
			"/**\n * 型を持つ\n * @see Other\n * @param B 後の型\n * @return 結果\n * @param x 値\n * @param A 先の型\n * @template C 型\n */\nfun <A, B> g(x: A): B {\n\treturn x as B\n}\n",
			"/**\n * 型を持つ\n * @param A 先の型\n * @param B 後の型\n * @param x 値\n * @return 結果\n * @see Other\n * @template C 型\n */\nfun <A, B> g(x: A): B {\n\treturn x as B\n}\n",
			True
		),
		(
			"c",
			"統合する独立コメントの本文の `//`（行末コメントでない物の区切としない，整形仕様 8.4.4，8.5.5）",
			"// alpha // beta\nint g(int x) {\n\treturn x;\n}\n",
			"/**\n * alpha // beta\n * @param x\n * @return\n */\nint g(int x) {\n\treturn x;\n}\n",
			True
		),
		(
			"c",
			"統合する独立コメントの本文の `//` を除いて２行に分けた候補（整形仕様 8.4.4，8.5.5）",
			"// alpha // beta\nint g(int x) {\n\treturn x;\n}\n",
			"/**\n * alpha\n * beta\n * @param x\n * @return\n */\nint g(int x) {\n\treturn x;\n}\n",
			False
		),
		(
			"go",
			"`DoubleStarBlock` を行形式へ変える同期（整形仕様 4.2.3，5.3）",
			"package p\n\n/** doc */\nfunc f() {}\n",
			"package p\n\n// doc\nfunc f() {}\n",
			True
		),
		(
			"go",
			"`DoubleStarBlock` の２つ目の `*` を本文へ移した候補（整形仕様 4.2.3，5.3）",
			"package p\n\n/** doc */\nfunc f() {}\n",
			"package p\n\n// * doc\nfunc f() {}\n",
			False
		),
		(
			"kotlin",
			"表に挙げない `@template` を型仮引数として仮引数の前へ寄せた候補（整形仕様 8.4.9）",
			"/**\n * 型を持つ\n * @see Other\n * @param B 後の型\n * @return 結果\n * @param x 値\n * @param A 先の型\n * @template C 型\n */\nfun <A, B> g(x: A): B {\n\treturn x as B\n}\n",
			"/**\n * 型を持つ\n * @template C 型\n * @param A 先の型\n * @param B 後の型\n * @param x 値\n * @return 結果\n * @see Other\n */\nfun <A, B> g(x: A): B {\n\treturn x as B\n}\n",
			False
		),
		(
			"javascript",
			"値メンバーの説明の変更",
			"const box={/** @description First */ alpha:function(value){return value;}};",
			"const box={/** @description Second */ alpha:function(value){return value;}};",
			False
		),
		(
			"csharp",
			"未知の XML の属性の変更",
			"/// <exclude name=\"alpha\" />\nclass Box{}",
			"/** <exclude name=\"beta\" /> */\nclass Box{}",
			False
		),
		(
			"csharp",
			"XML のコード例の空白の変更",
			"/// <summary><code>a  b</code></summary>\nclass Box{}",
			"/** <summary><code>a b</code></summary> */\nclass Box{}",
			False
		),
		(
			"rust",
			"ジェネリック呼出の末尾値",
			"fn alpha(items:impl Iterator<Item=i32>)->Vec<i32>{items.collect::<Vec<i32>>()}",
			"fn alpha(items:impl Iterator<Item=i32>)->Vec<i32>{return items.collect::<Vec<i32>>();}",
			True
		),
		(
			"rust",
			"場所から借用する範囲の末尾値",
			"fn alpha(items:&[i32],start:usize,end:usize)->&[i32]{&items[start..end]}",
			"fn alpha(items:&[i32],start:usize,end:usize)->&[i32]{return &items[start..end];}",
			True
		),
		(
			"swift",
			"プロパティーの監視の途中の返戻",
			"class Box{var count=0{didSet{alpha();beta()}}}",
			"class Box{var count=0{didSet{alpha();return;beta()}}}",
			False
		),
		(
			"c",
			"case の対象の必須の空文",
			"void alpha(int count){switch(count){case 1:;}}",
			"void alpha(int count){switch(count){case 1:}}",
			False
		)
	]
)

SELF_CHECK_PAIRS.append(
	(
		"javascript",
		"値メンバーの空のメタデータの脱落",
		"const box={/** Summary\n * @private\n */alpha:function(){}};",
		"const box={/** Summary */alpha:function(){}};",
		False
	)
)

# 開始記号と本文，指示への所属，修飾子化で越えない有効範囲の独立した照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"swift",
			"指示の前の説明の順序の逆転",
			"// alpha\n// beta\n#if os(iOS)\nimport Gamma\n#endif\n",
			"// beta\n// alpha\n#if os(iOS)\nimport Gamma\n#endif\n",
			False
		),
		("ruby", "条件と同名でもブロックに閉じる導入", "if count\nitems.each do\ncount=1\nend\nend", "items.each do\ncount=1\nend if count", True),
		("ruby", "本体の外へ通じる名前の導入", "if alpha\nalpha=1\nend", "alpha=1 if alpha", False),
		("ruby", "条件自身の代入の保持", "if (alpha=1)\nbeta()\nend", "beta() if (alpha=1)", False),
		("css", "専用記法でない星の欠落", "/** alpha */\n.alpha{}", "/* alpha */\n.alpha{}", False),
		("scss", "専用記法でない星の欠落", "/** alpha */\n$alpha:1;", "// alpha\n$alpha:1;", False),
		("scss", "本文の星の欠落", "/** * alpha */\n$alpha:1;", "// alpha\n$alpha:1;", False)
	]
)

# fold 式の被演算子の括弧（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"fold 式の二項の被演算子の括弧",
			"template<class... T> auto f(T... x){return ((x + 1) + ...);}",
			"template<class... T> auto f(T... x){return (x + 1 + ...);}",
			False
		)
	]
)

# 右端が型の式の括弧（整形仕様 6.4：型で終わる `new` 式は直後の宣言子の記号を取り込む），左辺式だけを置ける継承元，負の演算子の直後の整数の括弧（整形仕様 6.2）
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "new 式の後の論理積の括弧", "bool f(bool b){return (new int) && b;}", "bool f(bool b){return new int && b;}", False),
		("csharp", "負の演算子の直後で型を変える括弧", "class C { long a = -(2147483648); }", "class C { long a = -2147483648; }", False)
	]
)

# 右端に型で終わる `new` 式を持つ単項・二項の式の括弧（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	[
		("cpp", "右端の new 式の前の単項の括弧", "bool f(bool b){return (*new int) && b;}", "bool f(bool b){return *new int && b;}", False),
		(
			"cpp",
			"右端の new 式の前の二項の括弧",
			"bool f(bool b, bool c){return (b + new int) && c;}",
			"bool f(bool b, bool c){return b + new int && c;}",
			False
		),
		(
			"cpp",
			"fold 式の右端の new 式の前の単項の括弧",
			"template<class... T> bool f(){return ((*new T) && ...);}",
			"template<class... T> bool f(){return (*new T && ...);}",
			False
		)
	]
)

# 型引数を受けない事が文法から確かな型の後の `<` だけを比較と読む（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"型の名前の new 式の後の比較の括弧",
			"template<class T> bool f(T *p){return (new T) < p;}",
			"template<class T> bool f(T *p){return new T < p;}",
			False
		)
	]
)

# 何処にも所属しない前のメンバーのドキュメント（関数の本体の中の独立行の `///<`，`//!<`）を，頭の `<` を除いた通常コメントとして読む正誤対（整形仕様 8.1）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for notation in ("///<", "//!<") for pair in (
		(
			"関数の本体の独立行の " + notation + " の本文の改変",
			"void alpha(void) {\n\tint b;\n\t" + notation + " own x\n\tint d;\n\tbeta(b, d);\n}\n",
			"void alpha(void) {\n\t// own y\n\tint b, d;\n\tbeta(b, d);\n}\n",
			False
		),
		(
			"型のメンバーの後の独立行の " + notation + " の後続のメンバーのドキュメントへの変更",
			"struct Box {\n\tint b;\n\t" + notation + " own x\n\tint d;\n};\n",
			"struct Box {\n\tint b;\n\t" + notation[:3] + " own x\n\tint d;\n};\n",
			False
		)
	)
)

# 型のメンバーの行末コメントの本文を，同じ配置枠の入力の本文から導けるかで照合する正誤対（整形仕様 2.1, 8.3, 8.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for notation in ("///<", "//!<", "//") for pair in (
		(
			"型のメンバーの行末の " + notation + " の本文の改変",
			"struct Box {\n\tint b; " + notation + " own x\n\tint d;\n};\n",
			"struct Box {\n\tint b; " + notation + " own y\n\tint d;\n};\n",
			False
		),
	)
)

# 文毎に分けた仮引数の前のメンバーのドキュメントの各記録が頭の `<` を継ぐかの正誤対（整形仕様 8.4，8.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for pair in (
		(
			"仮引数の /**< の文毎の分割で続きの記録が頭を失い後続の仮引数のドキュメントに為る形",
			"void alpha(int a /**< first word. next word. */, int b);\n",
			"void alpha(int a /**< first word */ /** next word */, int b);\n",
			False
		),
	)
)

# 型のメンバーの行末の前のメンバーのドキュメントを疑問・感嘆の記号で文毎に分けて積む形の正誤対（整形仕様 8.3，8.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for notation in ("///<", "//!<") for pair in (
		(
			"型のメンバーの行末の " + notation + " の疑問・感嘆の記号で分けた本文の改変",
			"struct Box {\n\tint b; " + notation + " own x? next y!\n\tint d;\n};\n",
			"struct Box {\n\tint b; " + notation + " own x? " + notation + " next z!\n\tint d;\n};\n",
			False
		),
	)
)

# 要素の後の行末コメントを其の要素の終わる行の行末へ積む正誤対（整形仕様 8.1, 8.3, 8.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang, head, first, second, tail, mark in (
		("c", "struct Box {\n", "\tint b;", "\tint d;", "};\n", "//"),
		("cpp", "struct Box {\n", "\tint b;", "\tint d;", "};\n", "//"),
		("cpp", "struct Box {\n", "\tint b;", "\tint d;", "};\n", "///<"),
		("csharp", "class Box {\n", "\tint b;", "\tint d;", "}\n", "//"),
		("java", "class Box {\n", "\tint b;", "\tint d;", "}\n", "//"),
		("go", "package alpha\n\ntype Box struct {\n", "\tb int", "\td int", "}\n", "//"),
		("rust", "fn alpha() {\n", "\tlet b = 1;", "\tbeta(b);", "}\n", "//"),
		("kotlin", "class Box {\n", "\tval b = 1", "\tval d = 2", "}\n", "//"),
		("swift", "struct Box {\n", "\tvar b = 1", "\tvar d = 2", "}\n", "//"),
		("javascript", "class Box {\n", "\tb = 1;", "\td = 2;", "}\n", "//"),
		("typescript", "class Box {\n", "\tb = 1;", "\td = 2;", "}\n", "//"),
		("php", "<?php\nclass Box {\n", "\tpublic $b = 1;", "\tpublic $d = 2;", "}\n", "//"),
		("python", "class Box:\n", "\tb = 1", "\td = 2", "", "#"),
		("ruby", "class Box\n", "\tB = 1", "\tD = 2", "end\n", "#")
	) for pair in (
		(
			"要素の行末の " + mark + " の２文目の欠落",
			head + first + " " + mark + " own x. next y.\n" + second + "\n" + tail,
			head + first + " " + mark + " own x\n" + second + "\n" + tail,
			False
		),
		(
			"要素の行末の " + mark + " の欠落",
			head + first + " " + mark + " own x. next y.\n" + second + "\n" + tail,
			head + first + "\n" + second + "\n" + tail,
			False
		),
		(
			"要素の行末の " + mark + " の次の要素の行末への移動",
			head + first + " " + mark + " own x. next y.\n" + second + "\n" + tail,
			head + first + "\n" + second + " " + mark + " own x " + mark + " next y\n" + tail,
			False
		)
	)
)

# 畳んだ本体の要素の説明を型の行の前の通常コメントと行末へ移す正誤対（整形仕様 8.2, 8.4, 8.5）
SELF_CHECK_PAIRS.extend(
	(
		(
			"rust",
			"畳んだ本体の要素の行末コメントの２文目の欠落",
			"struct A {\n\tb: i32, // B x. y.\n\tz: i32,\n}\n",
			"struct A { b: i32, z: i32 } // B x\n",
			False
		),
		("rust", "畳んだ本体の要素の行末コメントの欠落", "struct A {\n\tb: i32, // B x. y.\n\tz: i32,\n}\n", "struct A { b: i32, z: i32 }\n", False)
	)
)

# 前で折る参照の記号の直後の行末コメントを参照の前のトークンの末尾へ置く正誤対（整形仕様 8.1.1，行分割仕様 1.2）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang, head, sign, member, tail in (
		("cpp", "int x = alpha", ".", "beta;", "int y = gamma;"),
		("csharp", "x = alpha", "?.", "beta;", "y = gamma;"),
		("java", "class Box {\n\tint x = alpha", ".", "beta;", "\tint y = gamma;\n}"),
		("kotlin", "val x = alpha", "?.", "beta", "val y = gamma"),
		("swift", "let x = alpha", ".", "beta", "let y = gamma"),
		("php", "<?php\n$x = $alpha", "->", "beta;", "$y = $gamma;"),
		("typescript", "x = alpha", "?.", "beta;", "y = gamma;")
	) for pair in (
		(
			"参照の記号の直後の行末コメントの参照の前への移動",
			head + sign + " // m\n" + member + "\n" + tail + "\n",
			head + " // m\n" + sign + member + "\n" + tail + "\n",
			True
		),
		(
			"参照の記号の直後の行末コメントの参照の後の名前の行末への移動",
			head + sign + " // m\n" + member + "\n" + tail + "\n",
			head + "\n" + sign + member + " // m\n" + tail + "\n",
			False
		),
		(
			"参照の記号の直後の行末コメントの次の宣言の行末への移動",
			head + sign + " // m\n" + member + "\n" + tail + "\n",
			head + sign + member + "\n" + tail.replace("gamma;", "gamma; // m").replace("= gamma\n", "= gamma // m\n") +
			("" if ";" in tail else " // m") + "\n",
			False
		)
	)
)

# 直後でだけ折る参照の記号と，参照でない PHP の連結の記号の直後の行末コメントを其の記号の末尾に保つ正誤対（整形仕様 8.1.1，行分割仕様 1.2）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang, head, sign, member in (
		("go", "package a\n\nvar x = alpha", ".", "beta"),
		("kotlin", "val x = alpha", "::", "beta"),
		("php", "<?php\n$x = $alpha", " .", "$beta;")
	) for pair in (
		("直後で折る記号の行末コメントの保持", head + sign + " // m\n" + member + "\n", head + sign + " // m\n\t" + member + "\n", True),
		(
			"直後で折る記号の行末コメントの前の行への移動",
			head + sign + " // m\n" + member + "\n",
			head.replace("\n\nvar", " // m\n\nvar").replace("val", "// m\nval").replace("\n$x", " // m\n$x") + sign + "\n\t" + member +
			"\n",
			False
		)
	)
)

# Kotlin の区切だけの本体の前の独立コメントを制御構文の行の前へ置く正誤対（整形仕様 8.1.1，8.5.4）
SELF_CHECK_PAIRS.extend(
	("kotlin", *pair) for before, head in (("if(x) a()\n", "else"), ("", "while(x)")) for pair in (
		(head + " の区切だけの本体の前の独立コメントの行の前への移動", before + head + "\n// m\n;\nb()\n", before + "// m\n" + head + ";\nb()\n", True),
		(head + " の区切だけの本体の前の独立コメントの次の文の前への移動", before + head + "\n// m\n;\nb()\n", before + head + ";\n// m\nb()\n", False)
	)
)

# 前後の波括弧を外した文中コメントを文を終える区切の前へ置く正誤対（整形仕様 8.2，8.5.3）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("javascript", "typescript") for pair in (
		("外した波括弧の間の文中コメントの区切の前への移動", "while(a) { if(b) { c(); } /* m */ }\nd();\n", "while(a) if(b) c() /* m */;\nd();\n", True),
		("外した波括弧の間の文中コメントの呼出の括弧の中への移動", "while(a) { if(b) { c(); } /* m */ }\nd();\n", "while(a) if(b) c(/* m */);\nd();\n", False),
		("外した波括弧の間の文中コメントの次の文への移動", "while(a) { if(b) { c(); } /* m */ }\nd();\n", "while(a) if(b) c();\nd() /* m */;\n", False)
	)
)

# 閉波括弧で終わる文・宣言と，区切・閉じの間の文中コメントの正誤対（整形仕様 8.1.1，8.5.3）
SELF_CHECK_PAIRS.extend(
	(
		(
			"javascript",
			"最後の文の後の文中コメントを，其の文の直前に置く",
			"{ a(); if(b) { c(); d(); } /* m */ }\n",
			"{\n\ta();\n\t/* m */ if(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"最後の文の後の文中コメントを，前の文の直前へ移した候補",
			"{ a(); if(b) { c(); d(); } /* m */ }\n",
			"{\n\t/* m */ a();\n\tif(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"最後の文の後の文中コメントを，其の文の本体の中へ移した候補",
			"{ a(); if(b) { c(); d(); } /* m */ }\n",
			"{\n\ta();\n\tif(b) {\n\t\tc();\n\t\t/* m */ d();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"最後の文の後の空文の後の文中コメントを，其の文の直前に置く",
			"{ a(); if(b) { c(); d(); } ; /* m */ }\n",
			"{\n\ta();\n\t/* m */ if(b) {\n\t\tc();\n\t\td();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"内側と外側の閉じの前の文中コメントを，原文の順で内側の最後の文の区切の前に並べる（整形仕様 8.2，8.5.3）",
			"{ if(a) { b(); c(); /* d */ } /* e */ }\n",
			"{\n\tif(a) {\n\t\tb();\n\t\tc() /* d */ /* e */;\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"外側の閉じの前の文中コメントを，内側の閉じの前の物より前へ移した候補（整形仕様 8.2）",
			"{ if(a) { b(); c(); /* d */ } /* e */ }\n",
			"{\n\t/* e */ if(a) {\n\t\tb();\n\t\tc() /* d */;\n\t}\n}\n",
			False
		),
		(
			"rust",
			"ラベルの付いた文の後の文中コメントを，ラベルの後に置く（整形仕様 8.2）",
			"fn f() { 'a: loop { g(); break 'a; } /* h */ }\n",
			"/**\n *\n */\nfn f() {\n\t'a: /* h */ loop {\n\t\tg();\n\t\tbreak 'a;\n\t}\n\treturn;\n}\n",
			True
		),
		(
			"csharp",
			"型の宣言と其の区切の間の文中コメントを，型の宣言の直前に置く",
			"class A { int b; } /* m */ ;\nclass C { int d; }\n",
			"/* m */ class A {\n\tint b;\n}\n\nclass C {\n\tint d;\n}\n",
			True
		),
		(
			"csharp",
			"型の宣言と其の区切の間の文中コメントを，次の型の本体の中へ移した候補",
			"class A { int b; } /* m */ ;\nclass C { int d; }\n",
			"class A {\n\tint b;\n}\n\nclass C {\n\t/* m */ int d;\n}\n",
			False
		)
	)
)

# マクロの本文の行末コメントの記号の変更と，文字列の中のコメントの記号の正誤対（整形仕様 8.5.3，8.5.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for body in ("10", "\"/* n */ // t\"", "\"// t\"") for pair in (
		(
			"マクロの本文 " + body + " の行末コメントの行形式への変更",
			"#define L " + body + " /* own x */\nint a;\n",
			"#define L " + body + " // own x\nint a;\n",
			True
		),
		("マクロの本文 " + body + " の行末コメントの脱落", "#define L " + body + " /* own x */\nint a;\n", "#define L " + body + "\nint a;\n", False),
		(
			"マクロの本文 " + body + " の行末コメントの本文の改変",
			"#define L " + body + " /* own x */\nint a;\n",
			"#define L " + body + " // own z\nint a;\n",
			False
		),
		(
			"マクロの本文 " + body + " の行末コメントの次の行への移動",
			"#define L " + body + " /* own x */\nint a;\n",
			"#define L " + body + "\n// own x\nint a;\n",
			False
		),
		(
			"マクロの本文 " + body + " の行末コメントの次の宣言の行末への移動",
			"#define L " + body + " /* own x */\nint a;\n",
			"#define L " + body + "\nint a; // own x\n",
			False
		)
	)
)

# 後に空白の続かない前のメンバーの記号を本文の字とする正誤対（整形仕様 8.5.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for pair in (
		(
			"行末の後に空白の続かない ///< を本文の字として積んだ形",
			"struct Box {\n\tint a; // a! ///<\n};\n",
			"struct Box {\n\tint a; // a! // ///<\n};\n",
			True
		),
		("行末の後に空白の続かない ///< の脱落", "struct Box {\n\tint a; // a! ///<\n};\n", "struct Box {\n\tint a; // a!\n};\n", False)
	)
)

# クラスのフィールドのドキュメントの正誤対（整形仕様 8.4，8.5）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("javascript", "typescript") for pair in (
		(
			"フィールドのドキュメントの２文目の欠落",
			"class Box {\n\t/** own x. next y. */\n\tb = 1;\n\td = 2;\n}\n",
			"class Box {\n\t/**\n\t * own x\n\t */\n\tb = 1;\n\td = 2;\n}\n",
			False
		),
		(
			"フィールドのドキュメントの欠落",
			"class Box {\n\t/** own x. next y. */\n\tb = 1;\n\td = 2;\n}\n",
			"class Box {\n\tb = 1;\n\td = 2;\n}\n",
			False
		),
		(
			"フィールドのドキュメントの次のフィールドへの移動",
			"class Box {\n\t/** own x. next y. */\n\tb = 1;\n\td = 2;\n}\n",
			"class Box {\n\tb = 1;\n\t/**\n\t * own x\n\t * next y\n\t */\n\td = 2;\n}\n",
			False
		)
	)
)

# 言語が行境界と読まない字の後の行コメントの本文と，行コメントの後へ置ける囲みのコメントの正誤対（整形仕様 5.1, 8.5, 8.6）
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang, head, member, tail, original, kept, lost in (
		("go", "package alpha\n\ntype Box struct {\n", "\tb int", "\td int\n}\n", " // xa\u2028yb zc.", " // xa\u2028yb zc", " // xa"),
		("rust", "fn alpha() {\n", "\tlet b = 1;", "\tbeta(b);\n}\n", " // xa\u0085yb zc.", " // xa\u0085yb zc", " // xa"),
		("c", "struct Box {\n", "\tint b;", "\tint d;\n};\n", " // xa\vyb zc.", " // xa\vyb zc", " // xa"),
		("c", "struct Box {\n", "\tint b;", "\tint d;\n};\n", " /* foo. */ // bar.", " // foo // bar", " // bar")
	) for pair in
	(("要素の行末コメント" + repr(original) + "の一部の欠落", head + member + original + "\n" + tail, head + member + lost + "\n" + tail, False),)
)

# 空でないカスタムプロパティーの値の空白，Rust の末尾値の返戻と返戻の補完の可否，コメントの所属と本文の単位の正誤対（整形仕様 6.6，8.3，8.4，8.5，トークン間空白仕様 3.3）
SELF_CHECK_PAIRS.extend(
	[
		("css", "カスタム値の関数名と括弧の間の空白の除去", ".alpha{--beta:gamma (1);}", ".alpha{--beta:gamma(1);}", False),
		("css", "カスタム値の負の数の前の空白の除去", ".alpha{--beta:1px -2px;}", ".alpha{--beta:1px-2px;}", False),
		("css", "カスタム値の折返の値の変更", ".alpha{--beta:gamma(1,2);}", ".alpha {\n\t--beta: gamma(\n\t\t1,\n\t\t3\n\t);\n}\n", False),
		(
			"rust",
			"返戻条件 待機の結果",
			"async fn alpha(beta: &Beta, gamma: Gamma) -> Delta {\n\tbeta.run(gamma).await\n}\n",
			"async fn alpha(beta: &Beta, gamma: Gamma) -> Delta {\n\treturn beta.run(gamma).await;\n}\n",
			True
		),
		(
			"rust",
			"返戻条件 待機の結果の受手の一時値",
			"async fn alpha(beta: &Beta) -> usize {\n\tlet guard = Guard::new();\n\tbeta.run(&guard).await.len()\n}\n",
			"async fn alpha(beta: &Beta) -> usize {\n\tlet guard = Guard::new();\n\treturn beta.run(&guard).await.len();\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 待機の結果の比較",
			"async fn alpha(beta: &Beta) -> bool {\n\tlet guard = Guard::new();\n\tbeta.run(&guard).await == 1\n}\n",
			"async fn alpha(beta: &Beta) -> bool {\n\tlet guard = Guard::new();\n\treturn beta.run(&guard).await == 1;\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 待機の結果の分岐",
			"async fn alpha(beta: &Beta) -> Result<u8, Gamma> {\n\tOk(beta.run().await?)\n}\n",
			"async fn alpha(beta: &Beta) -> Result<u8, Gamma> {\n\treturn Ok(beta.run().await?);\n}\n",
			True
		),
		(
			"rust",
			"返戻条件 既存の場所の参照の受手",
			"fn alpha(beta: Beta) -> Gamma {\n\t(&beta).into()\n}\n",
			"fn alpha(beta: Beta) -> Gamma {\n\treturn (&beta).into();\n}\n",
			True
		),
		(
			"rust",
			"返戻条件 一時値の参照の受手",
			"fn alpha() -> Gamma {\n\tlet guard = Guard::new();\n\t(&make(&guard)).into()\n}\n",
			"fn alpha() -> Gamma {\n\tlet guard = Guard::new();\n\treturn (&make(&guard)).into();\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 既存の場所の参照の照合",
			"impl Alpha {\n\tfn beta(&self) -> u8 {\n\t\tif let Some(gamma) = &self.delta { gamma.count() } else { 0 }\n\t}\n}\n",
			"impl Alpha {\n\tfn beta(&self) -> u8 {\n\t\treturn if let Some(gamma) = &self.delta {\n\t\t\tgamma.count()\n\t\t} else {\n\t\t\t0\n\t\t};\n\t}\n}\n",
			True
		),
		(
			"rust",
			"返戻条件 一時値の参照の照合",
			"fn alpha() -> u8 {\n\tlet guard = Guard::new();\n\tif let Some(gamma) = &make(&guard) { gamma.count() } else { 0 }\n}\n",
			"fn alpha() -> u8 {\n\tlet guard = Guard::new();\n\treturn if let Some(gamma) = &make(&guard) { gamma.count() } else { 0 };\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 ブロックの文と末尾の値",
			"fn alpha() -> Beta {\n\tunsafe {\n\t\tlet gamma = delta();\n\t\tBeta { gamma }\n\t}\n}\n",
			"fn alpha() -> Beta {\n\treturn unsafe {\n\t\tlet gamma = delta();\n\t\tBeta { gamma }\n\t};\n}\n",
			True
		),
		(
			"rust",
			"返戻条件 ブロックの末尾の一時値",
			"fn alpha() -> usize {\n\tlet guard = Guard::new();\n\tunsafe {\n\t\tlet gamma = delta();\n\t\tguard.lock().unwrap().len()\n\t}\n}\n",
			"fn alpha() -> usize {\n\tlet guard = Guard::new();\n\treturn unsafe {\n\t\tlet gamma = delta();\n\t\tguard.lock().unwrap().len()\n\t};\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 一時値の参照の変換",
			"fn alpha() -> *const u8 {\n\tlet guard = Guard::new();\n\t&make(&guard) as *const u8\n}\n",
			"fn alpha() -> *const u8 {\n\tlet guard = Guard::new();\n\treturn &make(&guard) as *const u8;\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 遅延評価の左辺の一時値",
			"fn alpha(beta: bool) -> bool {\n\tlet guard = Guard::new();\n\tguard.lock().unwrap().is_empty() && beta\n}\n",
			"fn alpha(beta: bool) -> bool {\n\tlet guard = Guard::new();\n\treturn guard.lock().unwrap().is_empty() && beta;\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 添字の値の受手の一時値",
			"fn alpha(beta: [u8; 1]) -> u8 {\n\tlet guard = Guard::new();\n\tbeta[make(&guard).len()]\n}\n",
			"fn alpha(beta: [u8; 1]) -> u8 {\n\tlet guard = Guard::new();\n\treturn beta[make(&guard).len()];\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 添字の値の参照外しの一時値",
			"fn alpha(beta: [u8; 1]) -> u8 {\n\tlet guard = Guard::new();\n\tbeta[*make(&guard)]\n}\n",
			"fn alpha(beta: [u8; 1]) -> u8 {\n\tlet guard = Guard::new();\n\treturn beta[*make(&guard)];\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 反復の結果の受手",
			"fn alpha() -> usize {\n\tlet guard = Guard::new();\n\tloop {\n\t\tbreak 1;\n\t}.max(make(&guard).len())\n}\n",
			"fn alpha() -> usize {\n\tlet guard = Guard::new();\n\treturn loop {\n\t\tbreak 1;\n\t}.max(make(&guard).len());\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 定数のブロックの配列",
			"fn alpha() -> Beta {\n\tBeta { gamma: [const { Vec::new() }; 2] }\n}\n",
			"fn alpha() -> Beta {\n\treturn Beta { gamma: [const { Vec::new() }; 2] };\n}\n",
			True
		),
		(
			"rust",
			"返戻補完 登録済のマクロの実引数の未登録のマクロ",
			"fn alpha(beta: u8) {\n\tassert!(!opaque!(beta));\n\tgamma();\n}\n",
			"fn alpha(beta: u8) {\n\tassert!(!opaque!(beta));\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 登録済のマクロのネスト",
			"fn alpha() {\n\tlet beta = vec![vec![1]];\n\tgamma(beta);\n}\n",
			"fn alpha() {\n\tlet beta = vec![vec![1]];\n\tgamma(beta);\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"返戻補完 ネストした未登録のマクロ",
			"fn alpha() {\n\tlet beta = vec![opaque![1]];\n\tgamma(beta);\n}\n",
			"fn alpha() {\n\tlet beta = vec![opaque![1]];\n\tgamma(beta);\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 ネストした経路付のマクロ",
			"fn alpha() {\n\tlet beta = vec![delta::vec![1]];\n\tgamma(beta);\n}\n",
			"fn alpha() {\n\tlet beta = vec![delta::vec![1]];\n\tgamma(beta);\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 同名のマクロの定義に依る遮蔽",
			"macro_rules! print {\n\t($alpha:expr) => {\n\t\treturn\n\t};\n}\n\nfn beta() {\n\tassert!(!print!(1));\n\tgamma();\n}\n",
			"macro_rules! print {\n\t($alpha:expr) => {\n\t\treturn\n\t};\n}\n\nfn beta() {\n\tassert!(!print!(1));\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 取込に依る遮蔽",
			"use alpha::print;\n\nfn beta() {\n\tprint!(\"y\");\n\tgamma();\n}\n",
			"use alpha::print;\n\nfn beta() {\n\tprint!(\"y\");\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"空行で分かれた通常コメントの本文の変更",
			"use alpha::Beta;\n// gamma() {\n// delta;\n\n// }\nfn epsilon() {\n\tzeta();\n\treturn;\n}\n",
			"use alpha::Beta;\n\n/**\n * gamma(x) {\n * delta;\n * }\n */\nfn epsilon() {\n\tzeta();\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"空行で分かれた通常コメントの項目の本文の欠落",
			"int alpha;\n// Beta (gamma\n// delta\n\n// epsilon) zeta\n// @param x eta\n\n// theta\nint iota(int x) {\n\treturn x;\n}\n",
			"int alpha;\n\n/**\n * Beta (gamma\n * delta\n * epsilon) zeta\n * @param x eta\n * @return\n */\nint iota(int x) {\n\treturn x;\n}\n",
			False
		),
		(
			"rust",
			"２段に畳んだ本体のメンバーのドキュメントの改変",
			"/// Alpha\npub enum Alpha {\n\t/// Beta\n\tBeta {\n\t\t/// Gamma\n\t\tgamma: u8,\n\t},\n}\n",
			"/**\n * Alpha\n */\n// Beta\n// Delta\npub enum Alpha { Beta { gamma: u8 } }\n",
			False
		),
		(
			"rust",
			"２段に畳んだ本体のメンバーのドキュメントの脱落",
			"/// Alpha\npub enum Alpha {\n\t/// Beta\n\tBeta {\n\t\t/// Gamma\n\t\tgamma: u8,\n\t},\n}\n",
			"/**\n * Alpha\n */\n// Beta\npub enum Alpha { Beta { gamma: u8 } }\n",
			False
		),
		(
			"rust",
			"２段に畳んだ本体のメンバーのドキュメントの別の定義への移動",
			"/// Alpha\npub enum Alpha {\n\t/// Beta\n\tBeta {\n\t\t/// Gamma\n\t\tgamma: u8,\n\t},\n}\n\n/// Delta\npub enum Delta { Epsilon }\n",
			"/**\n * Alpha\n */\n// Beta\npub enum Alpha { Beta { gamma: u8 } }\n\n/**\n * Delta\n */\n// Gamma\npub enum Delta { Epsilon }\n",
			False
		),
		(
			"rust",
			"畳んだ構造体リテラルのコメントとマクロ呼出",
			"fn alpha(beta: &Beta) -> Gamma {\n\tlet delta = epsilon(beta)?;\n\tOk(Gamma {\n\t\tzeta: Eta {\n\t\t\ttheta: Some(format!(\"c-{delta}\")),\n\t\t\t// iota: kappa.clone(),\n\t\t\t..Default::default()\n\t\t},\n\t})\n}\n",
			"fn alpha(beta: &Beta) -> Gamma {\n\tlet delta = epsilon(beta)?;\n\t// iota: kappa.clone(),\n\tOk(Gamma { zeta: Eta { theta: Some(format!(\"c-{delta}\")), ..Default::default() } })\n}\n",
			True
		),
		(
			"rust",
			"マクロ呼出の文の直前のコメントの改変",
			"fn alpha() {\n\t// beta\n\tprintln!(\"x\");\n}\n",
			"fn alpha() {\n\t// gamma\n\tprintln!(\"x\");\n}\n",
			False
		),
		(
			"rust",
			"マクロ呼出の実引数の中のコメントの改変",
			"fn alpha(beta: u8) -> Option<String> {\n\tSome(format!(\n\t\t\"c-{beta}\", // gamma\n\t))\n}\n",
			"fn alpha(beta: u8) -> Option<String> {\n\tSome(format!(\n\t\t\"c-{beta}\", // delta\n\t))\n}\n",
			False
		),
		(
			"rust",
			"マクロのドキュメントのコード例の空白の除去",
			"/// Alpha\n///\n/// ```\n/// beta(1, 2);\n/// ```\n#[macro_export]\nmacro_rules! gamma {\n\t($delta:expr) => {\n\t\t$delta\n\t};\n}\n",
			"/**\n * Alpha\n * ```\n * beta(1,2);\n * ```\n */\n#[macro_export]\nmacro_rules! gamma {\n\t($delta:expr) => {\n\t\t$delta\n\t};\n}\n",
			False
		),
		(
			"rust",
			"マクロのドキュメントのコード例の値の変更",
			"/// Alpha\n///\n/// ```\n/// beta(1, 2);\n/// ```\n#[macro_export]\nmacro_rules! gamma {\n\t($delta:expr) => {\n\t\t$delta\n\t};\n}\n",
			"/**\n * Alpha\n * ```\n * beta(1, 3);\n * ```\n */\n#[macro_export]\nmacro_rules! gamma {\n\t($delta:expr) => {\n\t\t$delta\n\t};\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 基本型の名の未登録のマクロ",
			"fn alpha(beta: u8) {\n\tassert!(!str!(beta));\n\tgamma();\n}\n",
			"fn alpha(beta: u8) {\n\tassert!(!str!(beta));\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 文脈依存のキーワードの名の未登録のマクロ",
			"fn alpha(beta: u8) {\n\tassert!(default!(beta));\n\tgamma();\n}\n",
			"fn alpha(beta: u8) {\n\tassert!(default!(beta));\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 self の名の未登録のマクロ",
			"fn alpha(beta: u8) {\n\tassert!(self!(beta));\n\tgamma();\n}\n",
			"fn alpha(beta: u8) {\n\tassert!(self!(beta));\n\tgamma();\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"返戻補完 別のマクロの定義本文の中の同名の定義に依る遮蔽",
			"macro_rules! alpha {\n\t() => {\n\t\tmacro_rules! print {\n\t\t\t($beta:expr) => {\n\t\t\t\treturn\n\t\t\t};\n\t\t}\n\t};\n}\n\nalpha!();\n\nfn gamma() {\n\tprint!(\"y\");\n\tdelta();\n}\n",
			"macro_rules! alpha {\n\t() => {\n\t\tmacro_rules! print {\n\t\t\t($beta:expr) => {\n\t\t\t\treturn\n\t\t\t};\n\t\t}\n\t};\n}\n\nalpha!();\n\nfn gamma() {\n\tprint!(\"y\");\n\tdelta();\n\treturn;\n}\n",
			False
		),
		("css", "カスタム値の calc の加算の右の空白の除去", ".alpha{--beta:calc(1px + (2px));}", ".alpha{--beta:calc(1px +(2px));}", False),
		(
			"css",
			"カスタム値の calc の加算の左の空白の除去",
			".alpha{--beta:calc(var(--gamma) + 1px);}",
			".alpha{--beta:calc(var(--gamma)+ 1px);}",
			False
		),
		("css", "calc の減算の両側の空白の除去", ".alpha{width:calc((1px) - (2px));}", ".alpha{width:calc((1px)-(2px));}", False),
		("css", "calc の関数の後の減算の左の空白の除去", ".alpha{width:calc(min(1px, 2px) - 1px);}", ".alpha{width:calc(min(1px, 2px)- 1px);}", False),
		("scss", "calc の加算の右の空白の除去", ".alpha{width:calc(1px + var(--gamma));}", ".alpha{width:calc(1px +var(--gamma));}", False),
		("css", "カスタム値の min の加算の右の空白の除去", ".alpha{--beta:min(1px + (2px), 3px);}", ".alpha{--beta:min(1px +(2px), 3px);}", False),
		(
			"css",
			"カスタム値の clamp の加算の右の空白の除去",
			".alpha{--beta:clamp(1px, 2px + (1px), 3px);}",
			".alpha{--beta:clamp(1px, 2px +(1px), 3px);}",
			False
		),
		("css", "min の減算の左の空白の除去", ".alpha{width:min(var(--gamma) - 1px, 3px);}", ".alpha{width:min(var(--gamma)- 1px, 3px);}", False),
		(
			"scss",
			"clamp の加算の右の空白の除去",
			".alpha{width:clamp(1px, 2px + (1px), 3px);}",
			".alpha{width:clamp(1px, 2px +(1px), 3px);}",
			False
		),
		(
			"html",
			"埋込の CSS の min の加算の右の空白の除去",
			"<style>.alpha{width:min(1px + (2px), 3px);}</style>",
			"<style>.alpha{width:min(1px +(2px), 3px);}</style>",
			False
		)
	]
)

# 呼出先のパスの中の型と乗算を持つ末尾値の返戻，畳んだ構造体のメンバーの説明と本体の末尾のコメント，末尾カンマを除いた最後のフィールドの行末コメントの正誤対（整形仕様 6.6, 8.1, 8.2, 8.4, 8.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"rust",
			"返戻条件 限定パスの関連関数の一時値の参照",
			"fn alpha() -> Beta {\n\t<Gamma as Delta>::new(&beta())\n}\n",
			"fn alpha() -> Beta {\n\treturn <Gamma as Delta>::new(&beta());\n}\n",
			False
		),
		(
			"rust",
			"返戻条件 乗算の被演算子の参照外しの呼出",
			"fn alpha(count: u8) -> u8 {\n\t*beta() * count\n}\n",
			"fn alpha(count: u8) -> u8 {\n\treturn *beta() * count;\n}\n",
			False
		),
		(
			"rust",
			"畳んだ構造体のメンバーの説明と本体の末尾のコメント",
			"pub struct Alpha {\n\t/// beta\n\tpub gamma: Delta,\n\t// count\n}\n",
			"// beta\n// count\npub struct Alpha { pub gamma: Delta }\n",
			True
		),
		(
			"rust",
			"畳んだ構造体のメンバーの説明と本体の末尾のコメントの順の入替",
			"pub struct Alpha {\n\t/// beta\n\tpub gamma: Delta,\n\t// count\n}\n",
			"// count\n// beta\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"rust",
			"末尾カンマを除いた最後のフィールドと前のフィールドの行末コメントの入替",
			"struct Alpha {\n\tbeta: Gamma,\n\tdelta: (), // x\n\tcount: (), //y\n}\n",
			"struct Alpha {\n\tbeta: Gamma,\n\tdelta: (), // y\n\tcount: () // x\n}\n",
			False
		)
	]
)

# 条件の枝の中の取消・再定義の後の括弧（整形仕様 6.4），監視を持つプロパティーの説明（整形仕様 6.6，8.4），説明の本文の `//`（整形仕様 8.5），可変変数の名前の項目の寄せ（整形仕様 8.4）と，別の構文のコメントを説明の後へ移した出力（整形仕様 8.1，8.5）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"rust",
			"別の定義の前のコメントの畳んだメンバーの説明の後への移動",
			"// zeta\nfn omega() {}\npub struct Alpha {\n\t/// beta\n\tpub gamma: Delta,\n}\n",
			"fn omega() {}\n// beta\n// zeta\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"rust",
			"別の定義の前のコメントの畳んだメンバーの説明と本体の末尾のコメントの後への移動",
			"// zeta\nfn omega() {}\npub struct Alpha {\n\t/// beta\n\tpub gamma: Delta,\n\t// count\n}\n",
			"fn omega() {}\n// beta\n// count\n// zeta\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"rust",
			"別の定義の前のコメントの畳んだメンバーの説明と本体の末尾のコメントの間への移動",
			"// zeta\nfn omega() {}\npub struct Alpha {\n\t/// beta\n\tpub gamma: Delta,\n\t// count\n}\n",
			"fn omega() {}\n// beta\n// zeta\n// count\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"rust",
			"説明を持つ構造体の本体の末尾のコメントの説明の後への移動",
			"// zeta\nfn omega() {}\n/// alpha\npub struct Alpha {\n\tpub gamma: Delta,\n\t// count\n}\n",
			"// zeta\nfn omega() {}\n/// alpha\n// count\npub struct Alpha { pub gamma: Delta }\n",
			True
		),
		(
			"rust",
			"別の定義の前のコメントの説明を持つ構造体の説明の後への移動",
			"// zeta\nfn omega() {}\n/// alpha\npub struct Alpha {\n\tpub gamma: Delta,\n\t// count\n}\n",
			"fn omega() {}\n/// alpha\n// zeta\n// count\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"rust",
			"別の定義の前のコメントの説明を持つ本体の無い構造体の説明の後への移動",
			"// zeta\nfn omega() {}\n/// alpha\npub struct Alpha { pub gamma: Delta }\n",
			"fn omega() {}\n/// alpha\n// zeta\npub struct Alpha { pub gamma: Delta }\n",
			False
		),
		(
			"c",
			"条件の枝の中の演算子を持つ再定義の後の括弧",
			"#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT 2 || 1\n#endif\n#if BETA && (GAMMA > COUNT)\n#endif\n",
			"#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT 2 || 1\n#endif\n#if BETA && GAMMA > COUNT\n#endif\n",
			False
		),
		(
			"c",
			"条件の枝の中の空の再定義の後の括弧",
			"#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT\n#endif\n#if BETA && (GAMMA > COUNT)\n#endif\n",
			"#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT\n#endif\n#if BETA && GAMMA > COUNT\n#endif\n",
			False
		),
		(
			"c",
			"使用位置で演算子を持つ置換へ展開する別名の再定義の後の括弧",
			"#define DELTA 1 || 2\n#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT DELTA\n#endif\n#if BETA && (GAMMA > COUNT)\n#endif\n",
			"#define DELTA 1 || 2\n#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT DELTA\n#endif\n#if BETA && GAMMA > COUNT\n#endif\n",
			False
		),
		(
			"c",
			"演算子を持つ置換への別名の再定義の後の括弧",
			"#define SIZE(bits) (bits) || 8\n#define DELTA SIZE(16)\n#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT DELTA\n#endif\n#if BETA && (GAMMA > COUNT)\n#endif\n",
			"#define SIZE(bits) (bits) || 8\n#define DELTA SIZE(16)\n#define COUNT 1\n#if ALPHA\n#undef COUNT\n#define COUNT DELTA\n#endif\n#if BETA && GAMMA > COUNT\n#endif\n",
			False
		),
		(
			"swift",
			"監視を持つプロパティーの説明の別のプロパティーへの移動",
			"struct Alpha {\n\t/// The beta\n\tvar count: Box {\n\t\tdidSet { gamma() }\n\t}\n\tvar size: Box\n}\n",
			"struct Alpha {\n\tvar count: Box {\n\t\tdidSet {\n\t\t\tgamma()\n\t\t\treturn\n\t\t}\n\t}\n\t/**\n\t * The beta\n\t */\n\tvar size: Box\n}\n",
			False
		),
		(
			"csharp",
			"説明の本文の // の脱落",
			"class Alpha\n{\n\t/// Lines starting with // are ignored.\n\tvoid Beta() {}\n}\n",
			"class Alpha {\n\t/**\n\t * Lines starting with\n\t * are ignored\n\t */\n\tvoid Beta() {}\n}\n",
			False
		),
		(
			"csharp",
			"説明の本文の // の後の改変",
			"class Alpha\n{\n\t/// Lines starting with // are ignored.\n\tvoid Beta() {}\n}\n",
			"class Alpha {\n\t/**\n\t * Lines starting with // are kept\n\t */\n\tvoid Beta() {}\n}\n",
			False
		),
		(
			"php",
			"可変変数の名前の項目を同じ名前の仮引数の項目と読む寄せ",
			"<?php\n/**\n * @param int $$beta Box.\n * @param int $count Size.\n */\nfunction alpha($beta, $count) {\n\tgamma();\n}\n",
			"<?php\n\n/**\n *\n * @param int $$beta Box\n * @param int $count Size\n */\nfunction alpha($beta, $count) {\n\tgamma();\n\treturn;\n}\n",
			False
		)
	]
)

# 行末の空白の続かない `//` の本文（整形仕様 8.4.4，8.5.5），推論する戻値型と `eval` を持つ関数の返戻の補完（整形仕様 6.3，6.6.1），短い変数宣言の統合のフィールド名と統合したローカルの宣言の通常コメント（整形仕様 6.7，8.1.2），配置枠の外へ移った独立コメント（整形仕様 8.5.4），到達しない枝の中の定義の後の括弧（整形仕様 5.7.2），型引数の中の具体化（トークン間空白仕様 2.4），統合した通常コメントの項目と PHPDoc の仮引数名（整形仕様 8.4.4, 8.4.6, 8.4.7, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"csharp",
			"統合する通常コメントの行末の空白の続かない // の保持",
			"class Alpha {\n\tint count;\n\n\t// Beta //\n\tpublic Alpha(int size) {\n\t\tcount = size;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * <summary>Beta //</summary>\n\t * <param name=\"size\"></param>\n\t */\n\tpublic Alpha(int size) {\n\t\tcount = size;\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"統合する通常コメントの行末の空白の続かない // の脱落",
			"class Alpha {\n\tint count;\n\n\t// Beta //\n\tpublic Alpha(int size) {\n\t\tcount = size;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * <summary>Beta</summary>\n\t * <param name=\"size\"></param>\n\t */\n\tpublic Alpha(int size) {\n\t\tcount = size;\n\t\treturn;\n\t}\n}\n",
			False
		),
		("cpp", "void に推論する auto の返戻の補完", "auto alpha() {\n\tbeta();\n}\n", "auto alpha() {\n\tbeta();\n\treturn;\n}\n", True),
		(
			"cpp",
			"void に推論する decltype(auto) の返戻の補完",
			"decltype(auto) alpha() {\n\tbeta();\n}\n",
			"decltype(auto) alpha() {\n\tbeta();\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"ラムダだけが値を返す auto の返戻の補完",
			"auto alpha() {\n\tauto beta = [] { return 1; };\n\tbeta();\n}\n",
			"auto alpha() {\n\tauto beta = [] { return 1; };\n\tbeta();\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"後置の戻値型を持つ auto の返戻の補完",
			"auto alpha() -> int {\n\tbeta();\n}\n",
			"auto alpha() -> int {\n\tbeta();\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"値を返す auto の返戻の補完",
			"auto alpha(bool count) {\n\tif (count) return 1;\n\tbeta();\n}\n",
			"auto alpha(bool count) {\n\tif (count) return 1;\n\tbeta();\n\treturn;\n}\n",
			False
		),
		("cpp", "auto の参照の返戻の補完", "auto &alpha() {\n\tbeta();\n}\n", "auto &alpha() {\n\tbeta();\n\treturn;\n}\n", False),
		("cpp", "制約付の auto の返戻の補完", "Gamma auto alpha() {\n\tbeta();\n}\n", "Gamma auto alpha() {\n\tbeta();\n\treturn;\n}\n", False),
		(
			"javascript",
			"eval の名前を含む関数の返戻の補完",
			"function alpha() {\n\tbeta = eval;\n}\n",
			"function alpha() {\n\tbeta = eval;\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"直接の eval を含む関数の返戻の補完",
			"function alpha() {\n\tlet count = 1;\n\teval(\"count = 2\");\n\tbeta(count);\n}\n",
			"function alpha() {\n\tlet count = 1;\n\teval(\"count = 2\");\n\tbeta(count);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"直接の eval を含む関数の const",
			"function alpha() {\n\tlet count = 1;\n\teval(\"count = 2\");\n\tbeta(count);\n}\n",
			"function alpha() {\n\tconst count = 1;\n\teval(\"count = 2\");\n\tbeta(count);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"エスケープ識別子を含む関数の返戻の補完",
			"function alpha() {\n\tlet count = 1;\n\tbeta(co\\u0075nt);\n}\n",
			"function alpha() {\n\tlet count = 1;\n\tbeta(co\\u0075nt);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"エスケープ識別子を含む関数の const",
			"function alpha() {\n\tlet count = 1;\n\tbeta(co\\u0075nt);\n}\n",
			"function alpha() {\n\tconst count = 1;\n\tbeta(co\\u0075nt);\n\treturn;\n}\n",
			False
		),
		(
			"go",
			"先行の束縛と同じ名前のフィールドを読む短い変数宣言の統合",
			"package main\n\nfunc alpha(box Box) {\n\tcount := 1\n\tbeta, size := 2, box.beta\n\tgamma(count, beta, size)\n}\n",
			"package main\n\nfunc alpha(box Box) {\n\tcount, beta, size := 1, 2, box.beta\n\tgamma(count, beta, size)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"呼出が変え得る要素の読取と呼出の統合",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount := box[0]\n\tbeta := gamma(box)\n\tdelta(count, beta)\n}\n",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount, beta := box[0], gamma(box)\n\tdelta(count, beta)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"呼出で変わらない仮引数の読取と呼出の統合",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount := gamma(box)\n\tbeta := size\n\tdelta(count, beta)\n}\n",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount, beta := gamma(box), size\n\tdelta(count, beta)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"呼出と生文字列の統合",
			"package main\n\nfunc alpha() {\n\tcount := gamma()\n\tbeta := `one`\n\tdelta(count, beta)\n}\n",
			"package main\n\nfunc alpha() {\n\tcount, beta := gamma(), `one`\n\tdelta(count, beta)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"クロージャーが変える変数の読取と呼出の統合",
			"package main\n\nfunc alpha(box []int, size int) {\n\tbeta := func() { size++ }\n\tcount := size\n\tomega := gamma(beta)\n\tdelta(count, omega)\n}\n",
			"package main\n\nfunc alpha(box []int, size int) {\n\tbeta := func() { size++ }\n\tcount, omega := size, gamma(beta)\n\tdelta(count, omega)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"要素の読取と呼出を並べる宣言の分割",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount, beta := box[0], gamma(box)\n\tdelta(count, beta)\n}\n",
			"package main\n\nfunc alpha(box []int, size int) {\n\tcount := box[0]\n\tbeta := gamma(box)\n\tdelta(count, beta)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"先行の束縛を参照する短い変数宣言の統合",
			"package main\n\nfunc alpha(box Box) {\n\tcount := 1\n\tbeta, size := 2, count\n\tgamma(count, beta, size)\n}\n",
			"package main\n\nfunc alpha(box Box) {\n\tcount, beta, size := 1, 2, count\n\tgamma(count, beta, size)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"先行の束縛のフィールドを読む短い変数宣言の統合",
			"package main\n\nfunc alpha(box Box) {\n\tcount := box\n\tbeta, size := 2, count.beta\n\tgamma(count, beta, size)\n}\n",
			"package main\n\nfunc alpha(box Box) {\n\tcount, beta, size := box, 2, count.beta\n\tgamma(count, beta, size)\n\treturn\n}\n",
			False
		),
		(
			"javascript",
			"波括弧の除去で配置枠の外の後続境界の行の前へ移った独立コメント",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\t// nothing to do here\n\t\t\tif(count) {} else size(count);\n\t\t}\n\t};\n}\n",
			True
		),
		(
			"javascript",
			"配置枠の外へ移った独立コメントの本文の改変",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\t// nothing to do\n\t\t\tif(count) {} else size(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"配置枠の外へ移った独立コメントの別のメンバーの説明への移動",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\t// nothing to do here\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\tif(count) {} else size(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"配置枠の外へ移った独立コメントの原文の順と違う位置への移動",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\t// nothing to do here\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\tif(count) {} else size(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"配置枠の外へ移った独立コメントの複製",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\t// nothing to do here\n\t\t\t// nothing to do here\n\t\t\tif(count) {} else size(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"typescript",
			"統合したローカルの宣言の通常コメントにしたドキュメントの記法",
			"const alpha = (box: string) => {\n\t/**\n\t * beta size\n\t * @type {Object}\n\t */\n\tvar count: any = { gamma: 7 };\n\n\t/**\n\t * delta pattern\n\t * @type {RegExp}\n\t */\n\tvar size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			"const alpha = (box: string) => {\n\t// beta size\n\t// @type {Object}\n\t// delta pattern\n\t// @type {RegExp}\n\tvar count: any = { gamma: 7 }, size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			True
		),
		(
			"typescript",
			"統合したローカルの宣言の通常コメントの順の入替",
			"const alpha = (box: string) => {\n\t/**\n\t * beta size\n\t * @type {Object}\n\t */\n\tvar count: any = { gamma: 7 };\n\n\t/**\n\t * delta pattern\n\t * @type {RegExp}\n\t */\n\tvar size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			"const alpha = (box: string) => {\n\t// delta pattern\n\t// @type {RegExp}\n\t// beta size\n\t// @type {Object}\n\tvar count: any = { gamma: 7 }, size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			False
		),
		(
			"typescript",
			"統合したローカルの宣言の通常コメントの論理行の脱落",
			"const alpha = (box: string) => {\n\t/**\n\t * beta size\n\t * @type {Object}\n\t */\n\tvar count: any = { gamma: 7 };\n\n\t/**\n\t * delta pattern\n\t * @type {RegExp}\n\t */\n\tvar size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			"const alpha = (box: string) => {\n\t// beta size\n\t// @type {Object}\n\t// @type {RegExp}\n\tvar count: any = { gamma: 7 }, size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			False
		),
		(
			"typescript",
			"統合したローカルの宣言の通常コメントの本文の改変",
			"const alpha = (box: string) => {\n\t/**\n\t * beta size\n\t * @type {Object}\n\t */\n\tvar count: any = { gamma: 7 };\n\n\t/**\n\t * delta pattern\n\t * @type {RegExp}\n\t */\n\tvar size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			"const alpha = (box: string) => {\n\t// beta size\n\t// @type {Object}\n\t// delta\n\t// @type {RegExp}\n\tvar count: any = { gamma: 7 }, size = /a/g;\n\tepsilon(box, count, size);\n};\n",
			False
		),
		(
			"c",
			"到達しない枝の中の定義の後の同じ枝の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 16\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 16\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			True
		),
		(
			"c",
			"到達しない枝の中の演算子を持つ置換の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 8 << 1\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 8 << 1\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"別の到達しない枝の定義の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 16\n#endif\n#ifdef DELTA\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 16\n#endif\n#ifdef DELTA\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"到達しない枝の中の取消の後の演算子を持つ再定義の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 16\n#undef BETA\n#define BETA 8 << 1\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 16\n#undef BETA\n#define BETA 8 << 1\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"cpp",
			"型引数の中の式と読んだ具体化の閉じの密着",
			"void alpha() {\n\tns::beta<count, ns::gamma<delta<double> > > size(box);\n}\n",
			"void alpha() {\n\tns::beta<count, ns::gamma<delta<double>>> size(box);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"型引数の中の具体化の型引数の改変",
			"void alpha() {\n\tns::beta<count, ns::gamma<delta<double> > > size(box);\n}\n",
			"void alpha() {\n\tns::beta<count, ns::gamma<delta<float>>> size(box);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"型引数の中の具体化の名前の改変",
			"void alpha() {\n\tns::beta<count, ns::gamma<delta<double> > > size(box);\n}\n",
			"void alpha() {\n\tns::beta<count, ns::gamma<epsilon<double>>> size(box);\n\treturn;\n}\n",
			False
		),
		(
			"java",
			"統合した通常コメントの表に挙げないタグを仮引数・戻値の項目の前へ置いた候補（整形仕様 8.4.9）",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t *\n\t * @beta:gamma\n\t * delta\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"java",
			"統合した通常コメントのタグの後の行の説明への移動",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * delta\n\t *\n\t * @beta:gamma\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"java",
			"統合した通常コメントのタグの後の行の脱落",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t *\n\t * @beta:gamma\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"java",
			"統合した通常コメントの原文の順の入替",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t *\n\t * delta\n\t * @beta:gamma\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"php",
			"PHPDoc の $ の無い語を持つ仮引数の項目の保持と項目の追加",
			"<?php\n/**\n * Alpha box\n * @param int beta gamma\n * @param mixed delta size\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n}\n",
			"<?php\n\n/**\n * Alpha box\n * @param $beta\n * @param $mixed\n * @param $delta\n * @param int beta gamma\n * @param mixed delta size\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n\treturn;\n}\n",
			True
		),
		(
			"php",
			"PHPDoc の $ の無い語を仮引数名と読む寄せ",
			"<?php\n/**\n * Alpha box\n * @param int beta gamma\n * @param mixed delta size\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n}\n",
			"<?php\n\n/**\n * Alpha box\n * @param $beta\n * @param mixed delta size\n * @param $delta\n * @param int beta gamma\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n\treturn;\n}\n",
			False
		),
		(
			"php",
			"PHPDoc の $ の無い語を持つ仮引数の項目の脱落",
			"<?php\n/**\n * Alpha box\n * @param int beta gamma\n * @param mixed delta size\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n}\n",
			"<?php\n\n/**\n * Alpha box\n * @param $beta\n * @param $mixed\n * @param $delta\n * @param int beta gamma\n */\nfunction alpha($beta = 1, $mixed = 2, $delta = 3) {\n\tepsilon();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"波括弧の除去で後続のコード行の前へ移った枝の中の独立コメント",
			"function alpha(count) {\n\tif (count) {\n\t\t// beta\n\t\tgamma();\n\t} else if (count > 1) {\n\t\t// delta\n\t\tsize();\n\t} else {\n\t\t// epsilon\n\t\tbox(count);\n\t}\n}\n",
			"function alpha(count) {\n\t// beta\n\tif(count) gamma();\n\t// delta\n\telse if(count > 1) size();\n\t// epsilon\n\telse box(count);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"枝の中から移した独立コメントの原文の順の入替",
			"function alpha(count) {\n\tif (count) {\n\t\t// beta\n\t\tgamma();\n\t} else if (count > 1) {\n\t\t// delta\n\t\tsize();\n\t} else {\n\t\t// epsilon\n\t\tbox(count);\n\t}\n}\n",
			"function alpha(count) {\n\t// beta\n\tif(count) gamma();\n\t// epsilon\n\telse if(count > 1) size();\n\t// delta\n\telse box(count);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"統合したローカルの宣言の通常コメントにした C++ のドキュメントの記法",
			"void alpha() {\n\t/**\n\t * beta size\n\t * @todo gamma\n\t */\n\tint count = 1;\n\n\t/**\n\t * delta pattern\n\t * @todo epsilon\n\t */\n\tint size = 2;\n\tzeta(count, size);\n}\n",
			"void alpha() {\n\t// beta size\n\t// @todo gamma\n\t// delta pattern\n\t// @todo epsilon\n\tint count = 1, size = 2;\n\tzeta(count, size);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"統合したローカルの宣言の通常コメントにした C++ のドキュメントの記法の順の入替",
			"void alpha() {\n\t/**\n\t * beta size\n\t * @todo gamma\n\t */\n\tint count = 1;\n\n\t/**\n\t * delta pattern\n\t * @todo epsilon\n\t */\n\tint size = 2;\n\tzeta(count, size);\n}\n",
			"void alpha() {\n\t// delta pattern\n\t// @todo epsilon\n\t// beta size\n\t// @todo gamma\n\tint count = 1, size = 2;\n\tzeta(count, size);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"到達しない枝の定義の同じ指示の別の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#ifdef ALPHA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#ifdef ALPHA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		)
	]
)

# 呼出・受信と其れ等で変わり得る値の読取の組は，統合・分割の何方でも順を保ち，変わらない値の組は統合を許す
SELF_CHECK_PAIRS.extend(
	(
		"go",
		"宣言の評価順：" + label,
		"package main\n" + head + source + tail,
		"package main\n" + head + candidate + tail,
		is_kept
	) for label, declarations, prologue, first, second, is_kept in (
		("型引数を明示した呼出", "func f[T any](p *int) int { *p = 2; return 2 }\nvar x = 1", "", "x", "f[int](&x)", False),
		("同名の別の変数のアドレスの取得", "", "x := 1; { x := 2; _ = &x };", "x", "f()", True),
		("再代入を挟む同じ変数のアドレスの取得", "", "x := 1; p := &x; x, y := 2, 3; g(p, y);", "x", "f()", False),
		("内側の同名の変数とファイルの変数の読取", "var x = 1", "{ x := 2; g(x) };", "x", "f()", False),
		("添字の式の内側の呼出", "var x = 1", "", "x", "[]int{f()}[0]", False),
		("マップのキーの読取", "var x = 1", "", "map[int]int{x: 1}", "f()", False),
		("構造体のフィールドの名前", "type T struct{ A int }", "x := 1;", "T{A: x}", "f()", True),
		("クロージャーの中の同名の別の変数", "", "x := 1; c := func() { x := 3; g(x) }; c();", "x", "f()", True),
		("クロージャーの捕捉", "", "x := 1; c := func() { x = 3 }; c();", "x", "f()", False),
		("内容を読む型の変換", "", "x := []byte(\"a\");", "string(x)", "f()", False),
		("定数のキー", "const K = 1", "", "map[int]int{K: 1}", "f()", True),
		("先に在る定数の後の変数のアドレスの取得", "", "const k = 2; x := 1; g(k);", "x", "f(&x)", False),
		("仮引数への本体での再代入", "", "func(x int) { p := &x; x, y := 2, 3; g(p, y);", "x", "f()", False),
		("型の分岐の別名への節での再代入", "", "switch x := v.(type) { case int: p := &x; x, y := 2, 3; g(p, y);", "x", "f()", False),
		("型の分岐の別の節の別名のアドレスの取得", "", "switch x := v.(type) { case string: g(&x); case int:", "x", "f()", True),
		("型の分岐の初期化でのアドレスの取得", "", "x := 1; switch p := &x; y := v.(type) { case int: g(p, y);", "x", "f()", False),
		("型の分岐の初期化で導入した変数", "", "switch x := 1; y := v.(type) { case int: g(y);", "x", "f()", True),
		("ファイルの変数の初期値の関数の中の同名の定数", "var c = func() { const x = 1; g(x) }\nvar x = 1", "", "x", "f()", False),
		("一括宣言の別の初期値の関数の中の同名の定数", "", "var (d = func() { const x = 1; g(x) }; x = 1); p := &x; g(d, p);", "x", "f()", False),
		("型の分岐の初期化の関数の型の仮引数の名前", "var x = 1", "switch c := (func(x int))(nil); y := v.(type) { case int: g(c, y);", "x", "f()", False),
		("ローカルのジェネリック型の仮引数の名前", "", "x := 1; type C[x any] struct{}; g(C[int]{});", "x", "f()", True),
		("ローカルの定数の読取", "", "const x = 1;", "x", "f()", True),
		("入力のマップの型の未解決のキーの読取", "type T map[int]int", "", "T{x: 1}", "f()", False),
		("別の型の名前を挟むマップの型の未解決のキーの読取", "type S map[int]int\ntype T S", "", "T{x: 1}", "f()", False),
		("型を省いた要素のマップの未解決のキーの読取", "", "", "[]map[int]int{{x: 1}}", "f()", False),
		("宣言の無い型の未解決のキーの読取", "", "", "T{x: 1}", "f()", False),
		("型を省いた要素のフィールドの名前", "type T struct{ A int }", "", "[]*T{{A: 1}}", "f()", True),
		("ファイルの変数と同名のフィールドの名前", "type T struct{ x int }\nvar x = 1", "", "T{x: 1}", "f()", True),
		("入力のジェネリック関数の呼出", "func k[T any](v T) T { return v }", "x := 1;", "k[int](x)", "f()", True),
		("宣言の無い名前の型引数を明示した呼出", "", "x := 1;", "k[int](x)", "f()", False),
		("捨てる名前へ代入するアドレスの取得", "", "x := 1; _ = &x;", "x", "f()", True),
		("他の値と並べて捨てるアドレスの取得", "", "x := 1; p, _ := 2, 3; p, _ = 4, &x; g(p);", "x", "f()", True),
		("他の値を捨てる代入でのアドレスの取得", "", "x := 1; p := &x; _, p = 4, &x; g(p);", "x", "f()", False),
		("読むだけのクロージャーの捕捉", "", "x := 1; c := func() int { return x }; c();", "x", "f()", True),
		("クロージャーの捕捉での増分", "", "x := 1; c := func() { x++ }; c();", "x", "f()", False),
		("クロージャーの中の反復の節での代入", "", "x := 1; c := func() { for x = range 3 { } }; c();", "x", "f()", False)
	) for head, tail in (
		(
			declarations + "\nfunc main() { " + prologue + "\n",
			"\nh(a, b)\n" + "}" * (1 + prologue.count("{") - prologue.count("}")) + "\n"
		),
	) for apart, joined in ((f"a := {first}\nb := {second}", f"a, b := {first}, {second}"),) for source, candidate in
	((apart, joined), (joined, apart))
)

# 条件分岐の別の腕の定義（整形仕様 5.7.2），通常コメントの本文・種別・順と独立コメントの配置（整形仕様 8.1.2, 8.5.4, 8.6），纏めたドキュメントの説明と仮引数・戻値の項目の位置（整形仕様 8.4.4, 8.4.6, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"go",
			"宣言の評価順：型の中の関数での定数の読取",
			"package main\nconst x = 1\nfunc main() { type T [unsafe.Sizeof(func() {\na := x\nb := f()\nh(a, b)\n})]int }\n",
			"package main\nconst x = 1\nfunc main() { type T [unsafe.Sizeof(func() {\na, b := x, f()\nh(a, b)\n})]int }\n",
			True
		),
		(
			"go",
			"宣言の評価順：型の中の関数でのマップのキーの読取",
			"package main\nvar x = 1\nfunc main() { type T [unsafe.Sizeof(func() {\na := map[int]int{x: 1}\nb := f()\nh(a, b)\n})]int }\n",
			"package main\nvar x = 1\nfunc main() { type T [unsafe.Sizeof(func() {\na, b := map[int]int{x: 1}, f()\nh(a, b)\n})]int }\n",
			False
		),
		(
			"c",
			"到達する #if の腕の定義の同じ指示の #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#if OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#if OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"#elif の腕の定義の #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#ifdef ALPHA\n#elif defined(OMEGA)\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#ifdef ALPHA\n#elif defined(OMEGA)\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"インクルードの後の #ifdef の腕の定義の #else の腕の使用の隣の括弧の除去",
			"#include <x.h>\n#define BETA 8 << 1\n#ifdef OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#include <x.h>\n#define BETA 8 << 1\n#ifdef OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"#if の腕の定義の同じ腕の使用の隣の括弧の除去",
			"#if OMEGA\n#define BETA 16\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#if OMEGA\n#define BETA 16\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			True
		),
		(
			"c",
			"到達しない枝の中の取消の後の同じ腕の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#undef BETA\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#undef BETA\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			True
		),
		(
			"javascript",
			"波括弧の除去で後続境界の行の前へ移った独立コメントと別のメンバーの関数",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t},\n\n\t\tzeta: function (count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\t// nothing to do here\n\t\t\tif(count) {} else size(count);\n\t\t},\n\t\tzeta: function(count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			True
		),
		(
			"javascript",
			"波括弧の除去で移る独立コメントの後続境界の行の後への配置",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t},\n\n\t\tzeta: function (count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\tif(count) {} else size(count);\n\t\t\t// nothing to do here\n\t\t},\n\t\tzeta: function(count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"波括弧の除去で移る独立コメントの別のメンバーの関数の本体への配置",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t},\n\n\t\tzeta: function (count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\tif(count) {} else size(count);\n\t\t},\n\t\tzeta: function(count) {\n\t\t\t// nothing to do here\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"波括弧の除去で移る独立コメントのドキュメントの記法への変更",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\n\t\tdelta: function (count) {\n\t\t\tif (count) {\n\t\t\t\t// nothing to do here\n\t\t\t} else {\n\t\t\t\tsize(count);\n\t\t\t}\n\t\t},\n\n\t\tzeta: function (count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			"function alpha() {\n\treturn {\n\t\t// first member\n\t\tbeta: gamma(),\n\t\tdelta: function(count) {\n\t\t\t/** nothing to do here */\n\t\t\tif(count) {} else size(count);\n\t\t},\n\t\tzeta: function(count) {\n\t\t\tsize(count);\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"関数の本体の中の独立コメントの保持",
			"function alpha(count) {\n\tbeta();\n\t// gamma\n\tdelta(count);\n}\n",
			"function alpha(count) {\n\tbeta();\n\t// gamma\n\tdelta(count);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"関数の本体の中の独立コメントの本文の改変",
			"function alpha(count) {\n\tbeta();\n\t// gamma\n\tdelta(count);\n}\n",
			"function alpha(count) {\n\tbeta();\n\t// epsilon\n\tdelta(count);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"関数の本体の中の独立コメントの脱落",
			"function alpha(count) {\n\tbeta();\n\t// gamma\n\tdelta(count);\n}\n",
			"function alpha(count) {\n\tbeta();\n\tdelta(count);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"関数の本体の中の独立コメントの後続の文の後への移動",
			"function alpha(count) {\n\tbeta();\n\t// gamma\n\tdelta(count);\n}\n",
			"function alpha(count) {\n\tbeta();\n\tdelta(count);\n\t// gamma\n\treturn;\n}\n",
			False
		),
		("c", "最上位の独立コメントの本文の改変", "// alpha\nint beta;\n", "// gamma\nint beta;\n", False),
		(
			"javascript",
			"枝の中から移した独立コメントの本文の改変",
			"function alpha(count) {\n\tif (count) {\n\t\t// beta\n\t\tgamma();\n\t} else if (count > 1) {\n\t\t// delta\n\t\tsize();\n\t} else {\n\t\t// epsilon\n\t\tbox(count);\n\t}\n}\n",
			"function alpha(count) {\n\t// beta\n\tif(count) gamma();\n\t// delta\n\telse if(count > 1) size();\n\t// zeta\n\telse box(count);\n\treturn;\n}\n",
			False
		),
		(
			"java",
			"統合した通常コメントの表に挙げないタグと続く行を仮引数・戻値の項目の後へ置く同期（整形仕様 8.4.9）",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t *\n\t * @param box\n\t * @return\n\t * @beta:gamma\n\t * delta\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			True
		),
		(
			"java",
			"統合した通常コメントの仮引数・戻値の項目の間への配置",
			"class Alpha {\n\tint count;\n\n\t// @beta:gamma\n\t/* delta */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t *\n\t * @param box\n\t * @beta:gamma\n\t * delta\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"java",
			"統合した単独の通常コメントの後の仮引数・戻値の項目",
			"class Alpha {\n\tint count;\n\n\t// epsilon\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * epsilon\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			True
		),
		(
			"java",
			"表に挙げないタグの後へ仮引数・戻値の項目を補完した候補（整形仕様 8.4.9 は表に挙げない種類を表の種類の後へ置く）",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * Sum.\n\t * @beta gamma\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * Sum\n\t * @beta gamma\n\t * @param box\n\t * @return\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			False
		),
		(
			"java",
			"表に挙げないタグの前へ仮引数・戻値の項目を補完する同期（整形仕様 8.4.9）",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * Sum.\n\t * @beta gamma\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			"class Alpha {\n\tint count;\n\n\t/**\n\t * Sum\n\t * @param box\n\t * @return\n\t * @beta gamma\n\t */\n\tpublic int size(int box) {\n\t\treturn box;\n\t}\n}\n",
			True
		),
		(
			"c",
			"纏めたドキュメントのグループを示す命令の前へ概要を移した候補（整形仕様 8.4.4, 8.4.6）",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/**\n * @brief Gamma box\n * @{\n * @brief Delta size\n * @addtogroup Alpha\n * @{\n * @defgroup Beta\n */\nvoid epsilon(void) {\n\tzeta();\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"グループの命令と関数の説明を別々に保つ",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			True
		),
		(
			"c",
			"纏めたドキュメントの説明の順の入替",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/**\n * @addtogroup Alpha\n * @{\n * @defgroup Beta\n * @brief Delta size\n * @brief Gamma box\n * @{\n */\nvoid epsilon(void) {\n\tzeta();\n\treturn;\n}\n",
			False
		),
		(
			"java",
			"統合したローカルの宣言の通常コメントにした Java のドキュメントの記法",
			"class Box {\n\tvoid alpha() {\n\t\t/**\n\t\t * beta size\n\t\t * @todo gamma\n\t\t */\n\t\tint count = 1;\n\n\t\t/**\n\t\t * delta pattern\n\t\t * @todo epsilon\n\t\t */\n\t\tint size = 2;\n\t\tzeta(count, size);\n\t}\n}\n",
			"class Box {\n\tvoid alpha() {\n\t\t// beta size\n\t\t// @todo gamma\n\t\t// delta pattern\n\t\t// @todo epsilon\n\t\tint count = 1, size = 2;\n\t\tzeta(count, size);\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"統合したローカルの宣言の通常コメントにした Java のドキュメントの記法の順の入替",
			"class Box {\n\tvoid alpha() {\n\t\t/**\n\t\t * beta size\n\t\t * @todo gamma\n\t\t */\n\t\tint count = 1;\n\n\t\t/**\n\t\t * delta pattern\n\t\t * @todo epsilon\n\t\t */\n\t\tint size = 2;\n\t\tzeta(count, size);\n\t}\n}\n",
			"class Box {\n\tvoid alpha() {\n\t\t// delta pattern\n\t\t// @todo epsilon\n\t\t// beta size\n\t\t// @todo gamma\n\t\tint count = 1, size = 2;\n\t\tzeta(count, size);\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"統合したローカルの宣言の通常コメントにした C# のドキュメントの記法",
			"class Box {\n\tvoid alpha() {\n\t\t/**\n\t\t * beta size\n\t\t * @todo gamma\n\t\t */\n\t\tint count = 1;\n\n\t\t/**\n\t\t * delta pattern\n\t\t * @todo epsilon\n\t\t */\n\t\tint size = 2;\n\t\tzeta(count, size);\n\t}\n}\n",
			"class Box {\n\tvoid alpha() {\n\t\t// beta size\n\t\t// @todo gamma\n\t\t// delta pattern\n\t\t// @todo epsilon\n\t\tint count = 1, size = 2;\n\t\tzeta(count, size);\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"統合したローカルの宣言の通常コメントにした C# のドキュメントの記法の順の入替",
			"class Box {\n\tvoid alpha() {\n\t\t/**\n\t\t * beta size\n\t\t * @todo gamma\n\t\t */\n\t\tint count = 1;\n\n\t\t/**\n\t\t * delta pattern\n\t\t * @todo epsilon\n\t\t */\n\t\tint size = 2;\n\t\tzeta(count, size);\n\t}\n}\n",
			"class Box {\n\tvoid alpha() {\n\t\t// delta pattern\n\t\t// @todo epsilon\n\t\t// beta size\n\t\t// @todo gamma\n\t\tint count = 1, size = 2;\n\t\tzeta(count, size);\n\t\treturn;\n\t}\n}\n",
			False
		)
	]
)

# 到達しない枝の取消・定義の後のインクルードとネストした条件，別の腕の定義（整形仕様 5.7.2），通常コメントの脱落・移動・記号・種別（整形仕様 8.1.2, 8.3, 8.5.4, 8.6），仮引数・戻値の項目の順と C# の要素（整形仕様 8.4.9），埋込ドキュメントの終わりの行（Ruby の `=end`）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"到達しない腕の取消の後のインクルードの後の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#undef BETA\n#include <x.h>\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#undef BETA\n#include <x.h>\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"到達しない腕の取消の後のネストした条件の演算子を持つ定義の後の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#undef BETA\n#if X\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#undef BETA\n#if X\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"到達しない腕の定義の後のネストした条件の再定義の後の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 16\n#if X\n#undef BETA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 16\n#if X\n#undef BETA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"到達しない腕の定義の後のインクルードの後の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 16\n#include <x.h>\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#ifdef ALPHA\n#define BETA 16\n#include <x.h>\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"定義の無い名前の #ifndef の腕の定義と到達しない #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#ifndef OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#ifndef OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"#if 1 の腕の定義と到達しない #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#if 1\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#if 1\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"定義の後のインクルードの後の使用の隣の括弧の除去",
			"#define BETA 16\n#include <x.h>\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n",
			"#define BETA 16\n#include <x.h>\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n",
			False
		),
		(
			"c",
			"取消の後のインクルードの後の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#undef BETA\n#include <x.h>\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n",
			"#define BETA 8 << 1\n#undef BETA\n#include <x.h>\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n",
			False
		),
		(
			"c",
			"値の決まらない条件の枝だけで定義した名前の使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n",
			"#ifdef ALPHA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n",
			False
		),
		(
			"c",
			"到達しない別の腕だけで定義した名前の使用の隣の括弧の除去",
			"#if 1\n#else\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n",
			"#if 1\n#else\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n",
			True
		),
		("c", "最上位の独立コメントの脱落", "// alpha\nint beta;\n", "int beta;\n", False),
		("java", "フィールドの前の独立コメントの脱落", "class Alpha {\n\t// beta note\n\tint gamma;\n}\n", "class Alpha {\n\tint gamma;\n}\n", False),
		(
			"javascript",
			"オブジェクトのメンバーの間の独立コメントの脱落",
			"const alpha = {\n\tbeta: 1,\n\t// gamma\n\tdelta: 2\n};\n",
			"const alpha = {\n\tbeta: 1,\n\tdelta: 2\n};\n",
			False
		),
		(
			"javascript",
			"値の前の文中コメントの脱落",
			"function alpha() {\n\tbeta(/* gamma */ 1);\n}\n",
			"function alpha() {\n\tbeta(1);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"値の前の文中コメントの保持",
			"function alpha() {\n\tbeta(/* gamma */ 1);\n}\n",
			"function alpha() {\n\tbeta(/* gamma */ 1);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"独立コメントの前の文の前への移動",
			"function alpha() {\n\tbeta();\n\t// gamma\n\tdelta();\n}\n",
			"function alpha() {\n\t// gamma\n\tbeta();\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"独立コメントの返戻の後への移動",
			"function alpha() {\n\t// gamma\n\treturn 1;\n}\n",
			"function alpha() {\n\treturn 1;\n\t// gamma\n}\n",
			False
		),
		(
			"javascript",
			"独立コメントの脱出の後への移動",
			"function alpha(count) {\n\tswitch (count) {\n\t\tcase 1:\n\t\t\t// gamma\n\t\t\tbreak;\n\t}\n}\n",
			"function alpha(count) {\n\tswitch(count) {\n\t\tcase 1:\n\t\t\tbreak;\n\t\t\t// gamma\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"独立コメントの関数の定義の前への移動",
			"function alpha() {\n\t// gamma\n\tbeta();\n}\n",
			"// gamma\nfunction alpha() {\n\tbeta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"独立コメントの最上位の別の文の前への移動",
			"function alpha() {\n\t// gamma\n\tbeta();\n}\ndelta();\n",
			"function alpha() {\n\tbeta();\n\treturn;\n}\n// gamma\ndelta();\n",
			False
		),
		(
			"javascript",
			"独立コメントのネストしたブロックの中への移動",
			"function alpha() {\n\t// gamma\n\tif (beta) {\n\t\tdelta();\n\t}\n}\n",
			"function alpha() {\n\tif(beta) {\n\t\t// gamma\n\t\tdelta();\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"独立コメントの記号の改変",
			"function alpha() {\n\t// beta < gamma\n\tdelta();\n}\n",
			"function alpha() {\n\t// beta > gamma\n\tdelta();\n\treturn;\n}\n",
			False
		),
		("c", "最上位の文の前でない独立コメントのドキュメントへの変更", "// beta\nint gamma;\n", "/** beta */\nint gamma;\n", False),
		(
			"kotlin",
			"文字列を持つ関数の独立コメントの入替",
			"fun alpha() {\n\tbeta(\"x\")\n\t// gamma\n\t// delta\n\tepsilon()\n}\n",
			"fun alpha() {\n\tbeta(\"x\")\n\t// delta\n\t// gamma\n\tepsilon()\n\treturn\n}\n",
			False
		),
		(
			"kotlin",
			"文字列を持つ関数の独立コメントの後続の文の後への移動",
			"fun alpha() {\n\tbeta(\"x\")\n\t// gamma\n\t// delta\n\tepsilon()\n}\n",
			"fun alpha() {\n\tbeta(\"x\")\n\tepsilon()\n\t// gamma\n\t// delta\n\treturn\n}\n",
			False
		),
		(
			"kotlin",
			"文字列を持つ関数の独立コメントへの字の追加",
			"fun alpha() {\n\tbeta(\"x\")\n\t// gamma\n\t// delta\n\tepsilon()\n}\n",
			"fun alpha() {\n\tbeta(\"x\")\n\t// gamma omega\n\t// delta\n\tepsilon()\n\treturn\n}\n",
			False
		),
		(
			"java",
			"戻値の項目の仮引数の項目の前への補完",
			"class Alpha {\n\t/**\n\t * Sum.\n\t * @param beta first\n\t */\n\tint gamma(int beta, int delta) {\n\t\treturn beta;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * Sum\n\t * @return\n\t * @param beta first\n\t * @param delta\n\t */\n\tint gamma(int beta, int delta) {\n\t\treturn beta;\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"C# の仮引数・戻値の要素の他の要素の前への補完",
			"class Alpha {\n\t/// <summary>Sum.</summary>\n\t/// <remarks>Note.</remarks>\n\tint Beta(int gamma) {\n\t\treturn gamma;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * <summary>Sum</summary>\n\t * <param name=\"gamma\"></param>\n\t * <returns></returns>\n\t * <remarks>Note</remarks>\n\t */\n\tint Beta(int gamma) {\n\t\treturn gamma;\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"C# の仮引数・戻値の要素の末尾への補完",
			"class Alpha {\n\t/// <summary>Sum.</summary>\n\t/// <remarks>Note.</remarks>\n\tint Beta(int gamma) {\n\t\treturn gamma;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * <summary>Sum</summary>\n\t * <remarks>Note</remarks>\n\t * <param name=\"gamma\"></param>\n\t * <returns></returns>\n\t */\n\tint Beta(int gamma) {\n\t\treturn gamma;\n\t}\n}\n",
			True
		),
		(
			"ruby",
			"埋込ドキュメントの終わりでない =ending の行の保持",
			"x = 1\n=begin\nalpha\n=ending beta\n=end\ny = 2\n",
			"x = 1\n# alpha\n# =ending beta\ny = 2\n",
			True
		),
		(
			"ruby",
			"埋込ドキュメントの終わりでない =ending の行の改変",
			"x = 1\n=begin\nalpha\n=ending beta\n=end\ny = 2\n",
			"x = 1\n# alpha\n# =ending delta\ny = 2\n",
			False
		),
		("ruby", "埋込ドキュメントの終わりでない =ending の行の脱落", "x = 1\n=begin\nalpha\n=ending beta\n=end\ny = 2\n", "x = 1\n# alpha\ny = 2\n", False)
	]
)

# 後続の文と其の名前の照合，宣言の統合と空文の除去で減り得る文の数（整形仕様 6.7，8.5.4），除き得る文中コメントの状況（整形仕様 8.6），文字列の中の字と数の中の点・カンマ（整形仕様 8.3）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"同じ語で始まる次の文の後への独立コメントの移動",
			"function alpha() {\n\t// gamma\n\tbeta(1);\n\tbeta(2);\n}\n",
			"function alpha() {\n\tbeta(1);\n\t// gamma\n\tbeta(2);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"同じ語で始まる前の文の前への独立コメントの移動",
			"function alpha() {\n\tbeta(1);\n\t// gamma\n\tbeta(2);\n}\n",
			"function alpha() {\n\t// gamma\n\tbeta(1);\n\tbeta(2);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"統合しない同じ型の宣言の後への独立コメントの移動",
			"void alpha(void) {\n\t// gamma\n\tint a = f();\n\tg(a);\n\tint b = f();\n\tg(b);\n}\n",
			"void alpha(void) {\n\tint a = f();\n\tg(a);\n\t// gamma\n\tint b = f();\n\tg(b);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"同じ反復の文の後への独立コメントの移動",
			"function alpha(x) {\n\t// gamma\n\twhile (x) {\n\t\tbeta();\n\t}\n\twhile (x) {\n\t\tbeta();\n\t}\n}\n",
			"function alpha(x) {\n\twhile(x) beta();\n\t// gamma\n\twhile(x) beta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"宣言の統合で統合した宣言の前へ移る独立コメント",
			"function alpha() {\n\tlet a = 1;\n\t// gamma\n\tlet b = 2;\n\tbeta(a, b);\n}\n",
			"function alpha() {\n\t// gamma\n\tlet a = 1, b = 2;\n\tbeta(a, b);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"宣言の統合を名目にした別の文の前への独立コメントの移動",
			"function alpha() {\n\tlet a = 1;\n\tzeta();\n\t// gamma\n\tlet b = 2;\n\tbeta(a, b);\n}\n",
			"function alpha() {\n\t// gamma\n\tlet a = 1;\n\tzeta();\n\tlet b = 2;\n\tbeta(a, b);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"カンマの前の文中コメントの脱落",
			"function alpha() {\n\tbeta(1 /* note */, 2);\n}\n",
			"function alpha() {\n\tbeta(1, 2);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"セミコロンの前の文中コメントの脱落",
			"function alpha() {\n\tlet a = 1 /* note */;\n\tbeta(a);\n}\n",
			"function alpha() {\n\tconst a = 1;\n\tbeta(a);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"閉じ括弧の前の文中コメントの脱落",
			"function alpha() {\n\tbeta(1 /* note */);\n}\n",
			"function alpha() {\n\tbeta(1);\n\treturn;\n}\n",
			False
		),
		("php", "PHP の開タグの次の行の独立コメントの脱落", "<?php\n// note\n$a = 1;\necho $a;\n", "<?php\n\n$a = 1;\necho $a;\n", False),
		("php", "PHP の閉タグの前の行の独立コメントの脱落", "<?php\n$a = 1;\necho $a;\n// note\n?>\n", "<?php\n\n$a = 1;\necho $a;\n?>\n", False),
		(
			"c",
			"冗長な括弧の除去の後の文中コメントの保持",
			"int alpha(int b) {\n\treturn (b /* note */);\n}\n",
			"int alpha(int b) {\n\treturn b /* note */;\n}\n",
			True
		),
		(
			"javascript",
			"句点と読点だけの違い",
			"function alpha() {\n\t// beta, gamma.\n\tdelta();\n}\n",
			"function alpha() {\n\t// beta\uff0cgamma\n\tdelta();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"数の区切のカンマの脱落",
			"function alpha() {\n\t// limit 1,000 items\n\tdelta();\n}\n",
			"function alpha() {\n\t// limit 1000 items\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"小数点の脱落",
			"function alpha() {\n\t// ratio 1.5 max\n\tdelta();\n}\n",
			"function alpha() {\n\t// ratio 15 max\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"python",
			"Python の文字列の中の囲みと同じ本文のコメントの脱落",
			"def alpha():\n\t# gamma\n\tdelta(\"/* gamma */\")\n",
			"def alpha():\n\tdelta(\"/* gamma */\")\n\treturn\n",
			False
		),
		(
			"javascript",
			"文字列の URL と同じ原文のコメントの脱落",
			"function alpha() {\n\t// alpha.example/beta\");\n\tdelta(\"https://alpha.example/beta\");\n}\n",
			"function alpha() {\n\tdelta(\"https://alpha.example/beta\");\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"文字列の URL と同じ字のコメントの脱落",
			"function alpha() {\n\t// alpha example beta\n\tdelta(\"https://alpha.example/beta\");\n}\n",
			"function alpha() {\n\tdelta(\"https://alpha.example/beta\");\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文字列の中の囲みと同じ本文のコメントの脱落",
			"void alpha(void) {\n\t// gamma\n\tdelta(\"/* gamma */\");\n}\n",
			"void alpha(void) {\n\tdelta(\"/* gamma */\");\n\treturn;\n}\n",
			False
		)
	]
)

# 製品の揃えの範囲（C，C++ の Doxygen のタグ，Swift の一覧の語，Rust の見出，Kotlin，JS の大文字の綴り）と Doxygen の対のコマンドの終わりの無いドキュメント（整形仕様 8.4.8，8.5.2）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"C++ の関数の宣言の \\returns・\\param の揃え",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			"/**\n * 説明\n * @return 戻値\n * @param a 先\n */\nint g(int a);\n",
			True
		),
		(
			"cpp",
			"C++ の関数の宣言の \\returns・\\param を揃えない候補",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			False
		),
		(
			"c",
			"C の関数の宣言の \\returns・\\param の揃え",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			"/**\n * 説明\n * @return 戻値\n * @param a 先\n */\nint g(int a);\n",
			True
		),
		(
			"c",
			"C の関数の宣言の \\returns・\\param を揃えない候補",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			"/**\n * 説明\n * \\returns 戻値\n * \\param a 先\n */\nint g(int a);\n",
			False
		),
		(
			"swift",
			"Swift の一覧の語 returns の揃え",
			"protocol P {\n\t/**\n\t * 説明\n\t * - returns: 戻値\n\t */\n\tfunc f() -> Int\n}\n",
			"protocol P {\n\t/**\n\t * 説明\n\t * - Returns: 戻値\n\t */\n\tfunc f() -> Int\n}\n",
			True
		),
		(
			"swift",
			"Swift の一覧の語 returns を揃えない候補",
			"protocol P {\n\t/**\n\t * 説明\n\t * - returns: 戻値\n\t */\n\tfunc f() -> Int\n}\n",
			"protocol P {\n\t/**\n\t * 説明\n\t * - returns: 戻値\n\t */\n\tfunc f() -> Int\n}\n",
			False
		),
		(
			"rust",
			"Rust の見出 returns の揃え",
			"trait T {\n\t/**\n\t * 説明\n\t * # returns\n\t * 戻値\n\t */\n\tfn f() -> i32;\n}\n",
			"trait T {\n\t/**\n\t * 説明\n\t * # Returns\n\t * 戻値\n\t */\n\tfn f() -> i32;\n}\n",
			True
		),
		(
			"rust",
			"Rust の見出 returns を揃えない候補",
			"trait T {\n\t/**\n\t * 説明\n\t * # returns\n\t * 戻値\n\t */\n\tfn f() -> i32;\n}\n",
			"trait T {\n\t/**\n\t * 説明\n\t * # returns\n\t * 戻値\n\t */\n\tfn f() -> i32;\n}\n",
			False
		),
		(
			"kotlin",
			"Kotlin の宣言の @Param の揃え",
			"interface I {\n\t/**\n\t * 説明\n\t * @Param a 値\n\t */\n\tfun f(a: Int)\n}\n",
			"interface I {\n\t/**\n\t * 説明\n\t * @param a 値\n\t */\n\tfun f(a: Int)\n}\n",
			True
		),
		(
			"kotlin",
			"Kotlin の宣言の @Param を揃えない候補",
			"interface I {\n\t/**\n\t * 説明\n\t * @Param a 値\n\t */\n\tfun f(a: Int)\n}\n",
			"interface I {\n\t/**\n\t * 説明\n\t * @Param a 値\n\t */\n\tfun f(a: Int)\n}\n",
			False
		),
		(
			"javascript",
			"JS の大文字の綴の揃え",
			"/**\n * 説明\n * @RETURNS 戻値\n * @Arg a 先\n */\nfunction f(a) {\n\treturn a;\n}\n",
			"/**\n * 説明\n * @param a 先\n * @return 戻値\n */\nfunction f(a) {\n\treturn a;\n}\n",
			True
		),
		(
			"javascript",
			"JS の大文字の綴を揃えない候補",
			"/**\n * 説明\n * @RETURNS 戻値\n * @Arg a 先\n */\nfunction f(a) {\n\treturn a;\n}\n",
			"/**\n * 説明\n * @RETURNS 戻値\n * @Arg a 先\n */\nfunction f(a) {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"Doxygen の対のコマンドの終わりの無いドキュメントを纏めない宣言",
			"/** 前 \\code x */\n/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\nint g(int a, int b);\n",
			"/** 前 \\code x */\n/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\nint g(int a, int b);\n",
			True
		),
		(
			"cpp",
			"Doxygen の対のコマンドの終わりの無いドキュメントを数えて寄せた宣言",
			"/** 前 \\code x */\n/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\nint g(int a, int b);\n",
			"/** 前 \\code x */\n/**\n * 説明\n * @param a 先\n * @param b 後\n * @return 戻値\n */\nint g(int a, int b);\n",
			False
		),
		(
			"javascript",
			"else の前の独立コメントを其の直前に保つ",
			"function alpha(x) {\n\tif (x) {\n\t\tbeta();\n\t}\n\t// 注記\n\telse {\n\t\tgamma();\n\t}\n}\n",
			"function alpha(x) {\n\tif(x) beta();\n\t// 注記\n\telse gamma();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"else の前の独立コメントを if の文の前へ移した候補",
			"function alpha(x) {\n\tif (x) {\n\t\tbeta();\n\t}\n\t// 注記\n\telse {\n\t\tgamma();\n\t}\n}\n",
			"function alpha(x) {\n\t// 注記\n\tif(x) beta();\n\telse gamma();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"else if の連鎖の後の else の前の独立コメントを前の else の前へ移した候補",
			"function alpha(a, c) {\n\tif (a) {\n\t\tbeta();\n\t}\n\t// 一\n\telse if (c) {\n\t\tgamma();\n\t}\n\t// 二\n\telse {\n\t\tdelta();\n\t}\n}\n",
			"function alpha(a, c) {\n\tif(a) beta();\n\t// 一\n\t// 二\n\telse if(c) gamma();\n\telse delta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"catch の前の独立コメントを catch の行の直前に置く",
			"function alpha() {\n\ttry {\n\t\tdelta();\n\t}\n\t// 注記\n\tcatch (e) {\n\t\tzeta(e);\n\t}\n}\n",
			"function alpha() {\n\ttry {\n\t\tdelta();\n\t// 注記\n\t} catch(e) {\n\t\tzeta(e);\n\t}\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"catch の前の独立コメントを try の文の前へ移した候補",
			"function alpha() {\n\ttry {\n\t\tdelta();\n\t}\n\t// 注記\n\tcatch (e) {\n\t\tzeta(e);\n\t}\n}\n",
			"function alpha() {\n\t// 注記\n\ttry {\n\t\tdelta();\n\t} catch(e) {\n\t\tzeta(e);\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"case の前の独立コメントを其の直前に保つ",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch (x) {\n\t// 一\n\tcase 1:\n\t\ta = 2;\n\t\tbreak;\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch(x) {\n\t// 一\n\tcase 1:\n\t\ta = 2;\n\t\tbreak;\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			True
		),
		(
			"c",
			"case の前の独立コメントをラベルの後へ移した候補",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch (x) {\n\t// 一\n\tcase 1:\n\t\ta = 2;\n\t\tbreak;\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch(x) {\n\tcase 1:\n\t\t// 一\n\t\ta = 2;\n\t\tbreak;\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			False
		),
		(
			"c",
			"case の前の独立コメントを次の case の前へ移した候補",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch (x) {\n\t// 一\n\tcase 1:\n\t\ta = 2;\n\t\tbreak;\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			"void alpha(int x) {\n\tint a = 0;\n\tswitch(x) {\n\tcase 1:\n\t\ta = 2;\n\t\tbreak;\n\t// 一\n\tcase 2:\n\t\ta = 3;\n\t\tbreak;\n\t}\n\tbeta(a);\n}\n",
			False
		),
		(
			"python",
			"except の前の独立コメントを try の文の前へ移した候補",
			"def alpha():\n\ttry:\n\t\tbeta()\n\t# 注記\n\texcept ValueError:\n\t\tgamma()\n",
			"def alpha():\n\t# 注記\n\ttry:\n\t\tbeta()\n\texcept ValueError:\n\t\tgamma()\n",
			False
		),
		(
			"javascript",
			"不変指定で分かれ統合しない宣言の間の独立コメントを保つ",
			"function alpha() {\n\tlet a = 1;\n\t// 間\n\tlet b = 2;\n\tb = 3;\n\tbeta(a, b);\n}\n",
			"function alpha() {\n\tconst a = 1;\n\t// 間\n\tlet b = 2;\n\tb = 3;\n\tbeta(a, b);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"不変指定で分かれ統合しない宣言の間の独立コメントを前の宣言の前へ移した候補",
			"function alpha() {\n\tlet a = 1;\n\t// 間\n\tlet b = 2;\n\tb = 3;\n\tbeta(a, b);\n}\n",
			"function alpha() {\n\t// 間\n\tconst a = 1;\n\tlet b = 2;\n\tb = 3;\n\tbeta(a, b);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"統合した宣言の前へ移した宣言の間の独立コメント",
			"int alpha(void) {\n\tint a = 1;\n\t/* 間 */\n\tint b = 2;\n\treturn a + b;\n}\n",
			"int alpha(void) {\n\t// 間\n\tint a = 1, b = 2;\n\treturn a + b;\n}\n",
			True
		),
		(
			"cpp",
			"通常コメントへ変えたローカルの文のドキュメントのタグの綴を保つ",
			"int f(int a) {\n\t/**\n\t * Inner.\n\t * \\returns value\n\t */\n\tint b = a;\n\treturn b;\n}\n",
			"int f(int a) {\n\t// Inner\n\t// \\returns value\n\tint b = a;\n\treturn b;\n}\n",
			True
		),
		(
			"cpp",
			"通常コメントへ変えたローカルの文のドキュメントのタグの綴を揃えた候補",
			"int f(int a) {\n\t/**\n\t * Inner.\n\t * \\returns value\n\t */\n\tint b = a;\n\treturn b;\n}\n",
			"int f(int a) {\n\t// Inner\n\t// @return value\n\tint b = a;\n\treturn b;\n}\n",
			False
		),
		(
			"javascript",
			"ブロックの終わりの catch の行の前の独立コメントを try の文の前へ移した候補",
			"function alpha() {\n\ttry {\n\t\tdelta();\n\t// 注記\n\t} catch(e) {\n\t\tzeta(e);\n\t}\n\treturn;\n}\n",
			"function alpha() {\n\t// 注記\n\ttry {\n\t\tdelta();\n\t} catch(e) {\n\t\tzeta(e);\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"go",
			"Go のブロックの終わりの else の行の前の独立コメントを if の文の前へ移した候補",
			"package main\n\nfunc alpha(x bool) {\n\tif x {\n\t\tbeta()\n\t\t// 注記\n\t} else {\n\t\tgamma()\n\t}\n}\n",
			"package main\n\nfunc alpha(x bool) {\n\t// 注記\n\tif x {\n\t\tbeta()\n\t} else {\n\t\tgamma()\n\t}\n}\n",
			False
		),
		(
			"rust",
			"Rust のブロックの終わりの else の行の前の独立コメントを if の式の前へ移した候補",
			"fn alpha(x: bool) {\n\tif x {\n\t\tbeta();\n\t\t// 注記\n\t} else {\n\t\tgamma();\n\t}\n}\n",
			"fn alpha(x: bool) {\n\t// 注記\n\tif x {\n\t\tbeta();\n\t} else {\n\t\tgamma();\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"Kotlin のブロックの終わりの catch の行の前の独立コメントを try の前へ移した候補",
			"fun alpha() {\n\ttry {\n\t\tbeta()\n\t\t// 注記\n\t} catch (e: Exception) {\n\t\tgamma()\n\t}\n}\n",
			"fun alpha() {\n\t// 注記\n\ttry {\n\t\tbeta()\n\t} catch (e: Exception) {\n\t\tgamma()\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"後続の宣言の名前を値に持つ前の宣言の前へ移した統合しない宣言の間の独立コメント",
			"function alpha() {\n\tlet f = () => b;\n\t// 間\n\tlet b = 2;\n\tb = 3;\n\tf();\n}\n",
			"function alpha() {\n\t// 間\n\tconst f = () => b;\n\tlet b = 2;\n\tb = 3;\n\tf();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"後続のコード行が条件の括弧の中の行でも其の行の前に置いた独立コメント",
			"function alpha(a, b, c) {\n\tif (a) {\n\t\t// 一\n\t} else if (b && c) {\n\t\t// 二\n\t} else {\n\t\tgamma();\n\t}\n}\n",
			"function alpha(a, b, c) {\n\t// 一\n\tif(a) {} else if(\n\t\tb && c\n\t// 二\n\t) {} else {\n\t\tgamma();\n\t}\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"後続のコード行が条件の括弧の中の行の独立コメントを其の行の後へ移した候補",
			"function alpha(a, b, c) {\n\tif (a) {\n\t\t// 一\n\t} else if (b && c) {\n\t\t// 二\n\t} else {\n\t\tgamma();\n\t}\n}\n",
			"function alpha(a, b, c) {\n\t// 一\n\tif(a) {} else if(\n\t\tb && c\n\t) {} else {\n\t\t// 二\n\t\tgamma();\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"後続のコード行が条件の括弧の中の行の独立コメントを if の文の前へ移した候補",
			"function alpha(a, b, c) {\n\tif (a) {\n\t\t// 一\n\t} else if (b && c) {\n\t\t// 二\n\t} else {\n\t\tgamma();\n\t}\n}\n",
			"function alpha(a, b, c) {\n\t// 一\n\t// 二\n\tif(a) {} else if(\n\t\tb && c\n\t) {} else {\n\t\tgamma();\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"条件の括弧の中の後続のコード行 b) の前に置いた独立コメント",
			"function alpha(a, b) {\n\tif (a &&\n\t\t// 注記\n\t\tb) beta();\n}\n",
			"function alpha(a, b) {\n\tif(a &&\n\t// 注記\n\tb) beta();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"条件の括弧の中の後続のコード行 b) の前の独立コメントを if の文の前へ移した候補",
			"function alpha(a, b) {\n\tif (a &&\n\t\t// 注記\n\t\tb) beta();\n}\n",
			"function alpha(a, b) {\n\t// 注記\n\tif(a &&\n\tb) beta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"ネストしたブロックの終わりの独立コメントを閉じ括弧の行の前に置く",
			"function alpha(y) {\n\twhile (y) {\n\t\tgamma();\n\t\tdelta();\n\t\t// 終わり\n\t}\n\tzeta();\n}\n",
			"function alpha(y) {\n\twhile(y) {\n\t\tgamma();\n\t\tdelta();\n\t// 終わり\n\t}\n\tzeta();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"ネストしたブロックの終わりの独立コメントを同じブロックの前の文の前へ移した候補",
			"function alpha(y) {\n\twhile (y) {\n\t\tgamma();\n\t\tdelta();\n\t\t// 終わり\n\t}\n\tzeta();\n}\n",
			"function alpha(y) {\n\twhile(y) {\n\t\tgamma();\n\t\t// 終わり\n\t\tdelta();\n\t}\n\tzeta();\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"本体の最後のネストしたブロックの終わりの独立コメントを閉じ括弧の行の前に置く",
			"void alpha(int y) {\n\tif (y) {\n\t\tgamma();\n\t\tdelta();\n\t\t/* 終わり */\n\t}\n}\n",
			"void alpha(int y) {\n\tif(y) {\n\t\tgamma();\n\t\tdelta();\n\t// 終わり\n\t}\n}\n",
			True
		),
		(
			"c",
			"本体の最後のネストしたブロックの終わりの独立コメントを同じブロックの前の文の前へ移した候補",
			"void alpha(int y) {\n\tif (y) {\n\t\tgamma();\n\t\tdelta();\n\t\t/* 終わり */\n\t}\n}\n",
			"void alpha(int y) {\n\tif(y) {\n\t\tgamma();\n\t\t// 終わり\n\t\tdelta();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"文の区切の読み直しが除く行の独立コメントを保つ",
			"async function beta() {return await\nawait\n// 本文\ncount();}\n",
			"async function beta() {\n\t// 本文\n\treturn await await count();\n}\n",
			True
		),
		(
			"javascript",
			"文の区切の読み直しが除く行の独立コメントの脱落",
			"async function beta() {return await\nawait\n// 本文\ncount();}\n",
			"async function beta() {\n\treturn await await count();\n}\n",
			False
		),
		(
			"ruby",
			"範囲の続きの行の独立コメントを保つ",
			"def v(o, p)\n  (o * p)..\n    # 注記\n    ((o + 1) * p - 1)\nend\n",
			"def v(o, p)\n\t# 注記\n\treturn o * p..(o + 1) * p - 1\nend\n",
			True
		),
		(
			"ruby",
			"範囲の続きの行の独立コメントの脱落",
			"def v(o, p)\n  (o * p)..\n    # 注記\n    ((o + 1) * p - 1)\nend\n",
			"def v(o, p)\n\treturn o * p..(o + 1) * p - 1\nend\n",
			False
		),
		(
			"java",
			"Unicode のエスケープの改行で終わる行コメントを保つ",
			"class A {\n\tvoid f() {\n\t\tint x = 1;\n\t\t// 戻す \\u000d x = 5;\n\t\tg(x);\n\t\t// 終わり\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tint x = 1;\n\t\t// 戻す\n\t\tx = 5;\n\t\tg(x);\n\t\t// 終わり\n\t}\n}\n",
			True
		),
		(
			"java",
			"Unicode のエスケープの改行で終わる行コメントの脱落",
			"class A {\n\tvoid f() {\n\t\tint x = 1;\n\t\t// 戻す \\u000d x = 5;\n\t\tg(x);\n\t\t// 終わり\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tint x = 1;\n\t\tx = 5;\n\t\tg(x);\n\t\t// 終わり\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"値のメンバーの関数のネストした if の空の枝のコメントを後続のコード行の前に置く",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\tif (a) {\n\t\t\tbeta();\n\t\t} else if (b) {\n\t\t\tif (c) {\n\t\t\t\t// 一\n\t\t\t} else if (a && c) {\n\t\t\t\t// 二\n\t\t\t} else {\n\t\t\t\tgamma();\n\t\t\t}\n\t\t}\n\t}\n};\n",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\tif(a) beta();\n\t\telse if(b) {\n\t\t\t// 一\n\t\t\tif(c) {} else if(\n\t\t\t\ta && c\n\t\t\t// 二\n\t\t\t) {} else gamma();\n\t\t}\n\t}\n};\n",
			True
		),
		(
			"javascript",
			"値のメンバーの関数の空の枝のコメントを其の if の行の前へ移した候補",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\tif (a) {\n\t\t\tbeta();\n\t\t} else if (b) {\n\t\t\tif (c) {\n\t\t\t\t// 一\n\t\t\t} else if (a && c) {\n\t\t\t\t// 二\n\t\t\t} else {\n\t\t\t\tgamma();\n\t\t\t}\n\t\t}\n\t}\n};\n",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\tif(a) beta();\n\t\telse if(b) {\n\t\t\t// 一\n\t\t\t// 二\n\t\t\tif(c) {} else if(\n\t\t\t\ta && c\n\t\t\t) {} else gamma();\n\t\t}\n\t}\n};\n",
			False
		),
		(
			"javascript",
			"値のメンバーの関数の空の枝のコメントを外の if の前へ移した候補",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\tif (a) {\n\t\t\tbeta();\n\t\t} else if (b) {\n\t\t\tif (c) {\n\t\t\t\t// 一\n\t\t\t} else if (a && c) {\n\t\t\t\t// 二\n\t\t\t} else {\n\t\t\t\tgamma();\n\t\t\t}\n\t\t}\n\t}\n};\n",
			"var m = {\n\ttoken: function(a, b, c) {\n\t\t// 一\n\t\tif(a) beta();\n\t\telse if(b) {\n\t\t\tif(c) {} else if(\n\t\t\t\ta && c\n\t\t\t// 二\n\t\t\t) {} else gamma();\n\t\t}\n\t}\n};\n",
			False
		),
		(
			"javascript",
			"値のメンバーの関数のネストした if の空の枝のコメントを閉じ括弧の在る後続のコード行の前に置く",
			"function mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function (stream, state) {\n\t\t\tif (stream.sol()) {\n\t\t\t}\n\t\t\tif (curPunc == ctx.type) {\n\t\t\t\tif (curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {\n\t\t\t\t\t// 何もしない\n\t\t\t\t} else if (curKeyword == \"task\" && ctx && ctx.type == \"statement\") {\n\t\t\t\t\t// 同じ\n\t\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"/**\n *\n * @return\n */\nfunction mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function(stream, state) {\n\t\t\tif(stream.sol()) {}\n\t\t\t// 何もしない\n\t\t\tif(curPunc == ctx.type) if(curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {} else if(\n\t\t\t\tcurKeyword == \"task\" && ctx && ctx.type == \"statement\"\n\t\t\t) {\n\t\t\t\t// 同じ\n\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t}\n\t\t}\n\t};\n}\n",
			True
		),
		(
			"javascript",
			"値のメンバーの関数のネストした if の空の枝のコメントを前の文の前へ移した候補",
			"function mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function (stream, state) {\n\t\t\tif (stream.sol()) {\n\t\t\t}\n\t\t\tif (curPunc == ctx.type) {\n\t\t\t\tif (curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {\n\t\t\t\t\t// 何もしない\n\t\t\t\t} else if (curKeyword == \"task\" && ctx && ctx.type == \"statement\") {\n\t\t\t\t\t// 同じ\n\t\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"/**\n *\n * @return\n */\nfunction mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function(stream, state) {\n\t\t\t// 何もしない\n\t\t\tif(stream.sol()) {}\n\t\t\tif(curPunc == ctx.type) if(curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {} else if(\n\t\t\t\tcurKeyword == \"task\" && ctx && ctx.type == \"statement\"\n\t\t\t) {\n\t\t\t\t// 同じ\n\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t}\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"値のメンバーの関数のネストした if の空の枝のコメントを次の枝の中へ移した候補",
			"function mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function (stream, state) {\n\t\t\tif (stream.sol()) {\n\t\t\t}\n\t\t\tif (curPunc == ctx.type) {\n\t\t\t\tif (curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {\n\t\t\t\t\t// 何もしない\n\t\t\t\t} else if (curKeyword == \"task\" && ctx && ctx.type == \"statement\") {\n\t\t\t\t\t// 同じ\n\t\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t};\n}\n",
			"/**\n *\n * @return\n */\nfunction mode() {\n\treturn {\n\t\t// 再字下げの正規表現\n\t\ttoken: function(stream, state) {\n\t\t\tif(stream.sol()) {}\n\t\t\tif(curPunc == ctx.type) if(curKeyword == \"function\" && ctx && (ctx.type == \"statement\" || ctx.type == \"endgroup\")) {} else if(\n\t\t\t\tcurKeyword == \"task\" && ctx && ctx.type == \"statement\"\n\t\t\t) {\n\t\t\t\t// 何もしない\n\t\t\t\t// 同じ\n\t\t\t\tvar close = openClose[curKeyword];\n\t\t\t}\n\t\t}\n\t};\n}\n",
			False
		),
		(
			"javascript",
			"波括弧の除去で閉じ括弧の数が変わる時のネストした if の空の枝のコメントを後続境界の行の前に置く",
			"function alpha(a, b, c) {\n\tzeta();\n\tif (a) {\n\t\tif (b) {\n\t\t\t// 内側\n\t\t}\n\t} else if (c) {\n\t\t// 次\n\t} else {\n\t\tgamma();\n\t}\n\tdelta();\n}\n",
			"function alpha(a, b, c) {\n\tzeta();\n\tif(a) {\n\t\t// 内側\n\t\tif(b) {}\n\t// 次\n\t} else if(c) {} else gamma();\n\tdelta();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"波括弧の除去で閉じ括弧の数が変わる時のネストした if の空の枝のコメントを後続境界の行の後へ移した候補",
			"function alpha(a, b, c) {\n\tzeta();\n\tif (a) {\n\t\tif (b) {\n\t\t\t// 内側\n\t\t}\n\t} else if (c) {\n\t\t// 次\n\t} else {\n\t\tgamma();\n\t}\n\tdelta();\n}\n",
			"function alpha(a, b, c) {\n\tzeta();\n\tif(a) {\n\t\tif(b) {}\n\t\t// 内側\n\t// 次\n\t} else if(c) {} else gamma();\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが失うコメントを，同じ字を含む別のコメントと共に保つ",
			"async function a() {\n\t// note more\n\tconst v = await\n\t// note\n\tb();\n\treturn v;\n}\n",
			"async function a() {\n\t// note more\n\t// note\n\tconst v = await b();\n\treturn v;\n}\n",
			True
		),
		(
			"javascript",
			"読み直しが失うコメントの脱落（別のコメントが其の字を含む）",
			"async function a() {\n\t// note more\n\tconst v = await\n\t// note\n\tb();\n\treturn v;\n}\n",
			"async function a() {\n\t// note more\n\tconst v = await b();\n\treturn v;\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが失うコメントの脱落（前の２つのコメントの境目に其の字が在る）",
			"async function a() {\n\t// no\n\t// te\n\tconst v = await\n\t// note\n\tb();\n\treturn v;\n}\n",
			"async function a() {\n\t// no\n\t// te\n\tconst v = await b();\n\treturn v;\n}\n",
			False
		),
		(
			"javascript",
			"他の箇所の波括弧の除去と付加で閉じ括弧の番目がずれる時のネストした空の枝のコメントを後続境界の行の前に置く",
			"function alpha(a, b, c) {\n\tif (a) {\n\t\tbeta();\n\t}\n\tif (b) {\n\t\tif (c) {\n\t\t\t// 内側\n\t\t}\n\t} else {\n\t\tgamma();\n\t\teta();\n\t}\n\tif (c) kappaLongFunctionName(argumentNumberOne, argumentNumberTwo, argumentNumberThree, argumentNumberFour, argumentNumberFive, six);\n\tdelta();\n}\n",
			"function alpha(a, b, c) {\n\tif(a) beta();\n\tif(b) {\n\t\t// 内側\n\t\tif(c) {}\n\t} else {\n\t\tgamma();\n\t\teta();\n\t}\n\tif(c) {\n\t\tkappaLongFunctionName(argumentNumberOne, argumentNumberTwo, argumentNumberThree, argumentNumberFour, argumentNumberFive, six);\n\t}\n\tdelta();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"他の箇所の波括弧の除去と付加で閉じ括弧の番目がずれる時のネストした空の枝のコメントを後続境界の行の後へ移した候補",
			"function alpha(a, b, c) {\n\tif (a) {\n\t\tbeta();\n\t}\n\tif (b) {\n\t\tif (c) {\n\t\t\t// 内側\n\t\t}\n\t} else {\n\t\tgamma();\n\t\teta();\n\t}\n\tif (c) kappaLongFunctionName(argumentNumberOne, argumentNumberTwo, argumentNumberThree, argumentNumberFour, argumentNumberFive, six);\n\tdelta();\n}\n",
			"function alpha(a, b, c) {\n\tif(a) beta();\n\tif(b) {\n\t\tif(c) {}\n\t\t// 内側\n\t} else {\n\t\tgamma();\n\t\teta();\n\t}\n\tif(c) {\n\t\tkappaLongFunctionName(argumentNumberOne, argumentNumberTwo, argumentNumberThree, argumentNumberFour, argumentNumberFive, six);\n\t}\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"宣言の統合の後のネストした空の枝のコメントを後続境界の行の前に置く",
			"void alpha(int a, int c, long n) {\n\tint p;\n\tint q;\n\tif (a) {\n\t\tif (n == sizeof(int)) {\n\t\t\t// 内側\n\t\t}\n\t} else if (c) {\n\t\t// 次\n\t} else {\n\t\tgamma();\n\t}\n\tdelta();\n}\n",
			"void alpha(int a, int c, long n) {\n\tint p, q;\n\tif(a) {\n\t\t// 内側\n\t\tif(n == sizeof(int)) {}\n\t// 次\n\t} else if(c) {} else gamma();\n\tdelta();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"宣言の統合の後のネストした空の枝のコメントを後続境界の行の後へ移した候補",
			"void alpha(int a, int c, long n) {\n\tint p;\n\tint q;\n\tif (a) {\n\t\tif (n == sizeof(int)) {\n\t\t\t// 内側\n\t\t}\n\t} else if (c) {\n\t\t// 次\n\t} else {\n\t\tgamma();\n\t}\n\tdelta();\n}\n",
			"void alpha(int a, int c, long n) {\n\tint p, q;\n\tif(a) {\n\t\tif(n == sizeof(int)) {}\n\t// 内側\n\t// 次\n\t} else if(c) {} else gamma();\n\tdelta();\n\treturn;\n}\n",
			False
		),
		(
			"java",
			"Java の宣言の統合の後のネストした空の枝のコメントを後続境界の行の前に置く",
			"class A {\n\tvoid alpha(boolean a, boolean c, Object o) {\n\t\tInteger p;\n\t\tInteger q;\n\t\tif (a) {\n\t\t\tif (o instanceof Integer) {\n\t\t\t\t// 内側\n\t\t\t}\n\t\t} else if (c) {\n\t\t\t// 次\n\t\t} else {\n\t\t\tgamma();\n\t\t}\n\t\tdelta();\n\t}\n}\n",
			"class A {\n\tvoid alpha(boolean a, boolean c, Object o) {\n\t\tInteger p, q;\n\t\tif(a) {\n\t\t\t// 内側\n\t\t\tif(o instanceof Integer) {}\n\t\t// 次\n\t\t} else if(c) {} else gamma();\n\t\tdelta();\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"Java の宣言の統合の後のネストした空の枝のコメントを後続境界の行の後へ移した候補",
			"class A {\n\tvoid alpha(boolean a, boolean c, Object o) {\n\t\tInteger p;\n\t\tInteger q;\n\t\tif (a) {\n\t\t\tif (o instanceof Integer) {\n\t\t\t\t// 内側\n\t\t\t}\n\t\t} else if (c) {\n\t\t\t// 次\n\t\t} else {\n\t\t\tgamma();\n\t\t}\n\t\tdelta();\n\t}\n}\n",
			"class A {\n\tvoid alpha(boolean a, boolean c, Object o) {\n\t\tInteger p, q;\n\t\tif(a) {\n\t\t\tif(o instanceof Integer) {}\n\t\t// 内側\n\t\t// 次\n\t\t} else if(c) {} else gamma();\n\t\tdelta();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが失うコメントと前のコメントを文毎に分けた物を保つ",
			"async function a() {\n\t// no. te.\n\tconst v = await\n\t// note\n\tb();\n\treturn v;\n}\n",
			"async function a() {\n\t// no\n\t// te\n\t// note\n\tconst v = await b();\n\treturn v;\n}\n",
			True
		),
		(
			"javascript",
			"読み直しが失うコメントの脱落（前のコメントを文毎に分けた物が其の本文を繋げた形で在る）",
			"async function a() {\n\t// no. te.\n\tconst v = await\n\t// note\n\tb();\n\treturn v;\n}\n",
			"async function a() {\n\t// no\n\t// te\n\tconst v = await b();\n\treturn v;\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが失うコメントと其の前後のコメントを保つ",
			"async function a() {\n\t// al\n\tconst v = await\n\t// pha\n\tb();\n\t// alpha\n\treturn v;\n}\n",
			"async function a() {\n\t// al\n\t// pha\n\tconst v = await b();\n\t// alpha\n\treturn v;\n}\n",
			True
		),
		(
			"javascript",
			"読み直しが失うコメントの脱落（前のコメントと繋げた本文が別のコメントに在る）",
			"async function a() {\n\t// al\n\tconst v = await\n\t// pha\n\tb();\n\t// alpha\n\treturn v;\n}\n",
			"async function a() {\n\t// al\n\tconst v = await b();\n\t// alpha\n\treturn v;\n}\n",
			False
		),
		(
			"cpp",
			"誤りの在る定義のドキュメントの綴を保ち，別の定義の綴を揃える",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n/**\n * Beta\n * @return second\n */\nint beta() { return 1; }\n",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n\n/**\n * Beta\n * @return second\n */\nint beta() {\n\treturn 1;\n}\n",
			True,
			True
		),
		(
			"cpp",
			"誤りの在る定義のドキュメントの綴を別の定義の綴と入れ替えた候補",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n/**\n * Beta\n * @return second\n */\nint beta() { return 1; }\n",
			"/**\n * Alpha\n * @return first\n */\nint alpha(int a) { return a + ; }\n\n/**\n * Beta\n * \\returns second\n */\nint beta() {\n\treturn 1;\n}\n",
			False,
			True
		),
		(
			"javascript",
			"別の else の波括弧を除いた時の空の else の本体のコメントを其の閉じの行の前に置く",
			"function alpha(a, b) {\n\tif (a) {\n\t\tbeta();\n\t} else {\n\t\t// nothing\n\t}\n\tif (b) {\n\t\tgamma();\n\t} else {\n\t\treturn;\n\t}\n\tdelta();\n}\n",
			"function alpha(a, b) {\n\tif(a) beta();\n\t// nothing\n\telse {}\n\tif(b) gamma();\n\telse return;\n\tdelta();\n}\n",
			True
		),
		(
			"javascript",
			"別の else の波括弧を除いた時の空の else の本体のコメントを其の閉じの行の後へ移す",
			"function alpha(a, b) {\n\tif (a) {\n\t\tbeta();\n\t} else {\n\t\t// nothing\n\t}\n\tif (b) {\n\t\tgamma();\n\t} else {\n\t\treturn;\n\t}\n\tdelta();\n}\n",
			"function alpha(a, b) {\n\tif(a) beta();\n\telse {}\n\t// nothing\n\tif(b) gamma();\n\telse return;\n\tdelta();\n}\n",
			False
		),
		(
			"javascript",
			"同じ形の if の波括弧の除去と付加の間の空の本体のコメントを其の閉じの行の前に置く",
			"function alpha(b) {\n\tif (b) {\n\t\treturn;\n\t}\n\tif (b) {\n\t\t// target\n\t}\n\tif (b) return \"x\";\n\tdelta();\n}\n",
			"function alpha(b) {\n\tif(b) return;\n\t// target\n\tif(b) {}\n\tif(b) {\n\t\treturn \"x\";\n\t}\n\tdelta();\n}\n",
			True
		),
		(
			"javascript",
			"同じ形の if の波括弧の除去と付加の間の空の本体のコメントを次の if の前へ移す",
			"function alpha(b) {\n\tif (b) {\n\t\treturn;\n\t}\n\tif (b) {\n\t\t// target\n\t}\n\tif (b) return \"x\";\n\tdelta();\n}\n",
			"function alpha(b) {\n\tif(b) return;\n\tif(b) {}\n\t// target\n\tif(b) {\n\t\treturn \"x\";\n\t}\n\tdelta();\n}\n",
			False
		),
		(
			"c",
			"見出の空の反復を条件反復へ揃えた本体のコメントを其の閉じの行の前に置く",
			"void alpha(int a) {\n\tfor (;;) {\n\t\t// spin\n\t}\n\tdelta();\n}\n",
			"void alpha(int a) {\n\t// spin\n\twhile(true) {}\n\tdelta();\n}\n",
			True
		),
		(
			"c",
			"見出の空の反復を条件反復へ揃えた本体のコメントを其の閉じの行の後へ移す",
			"void alpha(int a) {\n\tfor (;;) {\n\t\t// spin\n\t}\n\tdelta();\n}\n",
			"void alpha(int a) {\n\twhile(true) {}\n\t// spin\n\tdelta();\n}\n",
			False
		),
		(
			"c",
			"宣言の統合と別の if の波括弧の除去の後の空の本体のコメントを其の閉じの行の前に置く",
			"void alpha(int b) {\n\tint p;\n\tint q;\n\tif (b) {\n\t\t// first\n\t}\n\tif (b) {\n\t\treturn;\n\t}\n\tgamma();\n}\n",
			"void alpha(int b) {\n\tint p, q;\n\t// first\n\tif(b) {}\n\tif(b) return;\n\tgamma();\n}\n",
			True
		),
		(
			"c",
			"宣言の統合と別の if の波括弧の除去の後の空の本体のコメントを其の閉じの行の後へ移す",
			"void alpha(int b) {\n\tint p;\n\tint q;\n\tif (b) {\n\t\t// first\n\t}\n\tif (b) {\n\t\treturn;\n\t}\n\tgamma();\n}\n",
			"void alpha(int b) {\n\tint p, q;\n\tif(b) {}\n\t// first\n\tif(b) return;\n\tgamma();\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが失うコメントを文区切で分け，後に同じ本文のコメントが在る",
			"async function a() {\n\tconst v = await\n\t// pha\n\t// no. te.\n\tb();\n\t// no\n\treturn v;\n}\n",
			"async function a() {\n\t// pha\n\t// no\n\t// te\n\tconst v = await b();\n\t// no\n\treturn v;\n}\n",
			True
		),
		(
			"javascript",
			"読み直しが失うコメントを文区切で分けた一部の脱落",
			"async function a() {\n\tconst v = await\n\t// pha\n\t// no. te.\n\tb();\n\t// no\n\treturn v;\n}\n",
			"async function a() {\n\t// pha\n\t// no\n\tconst v = await b();\n\t// no\n\treturn v;\n}\n",
			False
		),
		(
			"cpp",
			"誤りの在る多重定義のドキュメントの綴を保つ",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n/**\n * Beta\n * @return second\n */\nint alpha(long a) { return a; }\n",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n\n/**\n * Beta\n * @return second\n */\nint alpha(long a) {\n\treturn a;\n}\n",
			True,
			True
		),
		(
			"cpp",
			"誤りの在る多重定義のドキュメントの綴を別の多重定義の綴と入れ替えた候補",
			"/**\n * Alpha\n * \\returns first\n */\nint alpha(int a) { return a + ; }\n/**\n * Beta\n * @return second\n */\nint alpha(long a) { return a; }\n",
			"/**\n * Alpha\n * @return first\n */\nint alpha(int a) { return a + ; }\n\n/**\n * Beta\n * \\returns second\n */\nint alpha(long a) {\n\treturn a;\n}\n",
			False,
			True
		),
		(
			"cpp",
			"字のエスケープの後の語を持つドキュメントを纏めて同期した候補",
			"int g;\n\n/*! \\\\code alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/**\n * \\\\code alpha\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"字のエスケープの後の語を持つドキュメントを読めない物として同期しない",
			"int g;\n\n/*! \\\\code alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * \\\\code alpha\n */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"語の中の `@code` でコード例を始め，終了の無いドキュメントを纏めて同期した候補（Doxygen 1.18.0 はメールアドレスの中の `@code` をコマンドと読む）",
			"int g;\n\n/*! mail user@code.org */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/**\n * mail user@code.org\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"語の中の `@code` でコード例を始め，終了の無いドキュメントを読めない物として同期しない（Doxygen 1.18.0 はメールアドレスの中の `@code` をコマンドと読む）",
			"int g;\n\n/*! mail user@code.org */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * mail user@code.org\n */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"後の記録で閉じる括弧の中の積んだ記号を区切としない通常コメントの統合",
			"int g;\n\n// (alpha\n// beta // gamma\n// )\nvoid f() {}\n",
			"int g;\n\n/**\n * (alpha\n * beta // gamma\n * )\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"後の記録で閉じる括弧の中の積んだ記号を区切とした通常コメントの統合",
			"int g;\n\n// (alpha\n// beta // gamma\n// )\nvoid f() {}\n",
			"int g;\n\n/**\n * (alpha\n * beta\n * gamma\n * )\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"終了の無い対のコマンドを持つ定義のドキュメントを纏めない",
			"int g;\n\n/*! \\link alpha */\n/** Beta */\nvoid A() {}\n",
			"int g;\n\n/*!\n * \\link alpha\n */\n/**\n * Beta\n */\nvoid A() {}\n",
			True
		),
		(
			"cpp",
			"終了の無い対のコマンドを持つ定義のドキュメントを纏めた候補",
			"int g;\n\n/*! \\link alpha */\n/** Beta */\nvoid A() {}\n",
			"int g;\n\n/**\n * \\link alpha\n * Beta\n */\nvoid A() {}\n",
			False
		),
		(
			"java",
			"フィールドの２つのドキュメントを纏めない",
			"class A {\n\t/** Before count */\n\t/** Count */\n\tstatic final int COUNT = 1;\n}\n",
			"class A {\n\t/**\n\t * Before count\n\t */\n\t/**\n\t * Count\n\t */\n\tstatic final int COUNT = 1;\n}\n",
			True
		),
		(
			"java",
			"フィールドの２つのドキュメントを纏めた候補",
			"class A {\n\t/** Before count */\n\t/** Count */\n\tstatic final int COUNT = 1;\n}\n",
			"class A {\n\t/**\n\t * Before count\n\t * Count\n\t */\n\tstatic final int COUNT = 1;\n}\n",
			False
		),
		(
			"cpp",
			"読めないドキュメントへ仮引数の項目を加えない",
			"int g;\n\n/** \\htmlonly alpha */\nvoid R(int a) {}\n",
			"int g;\n\n/**\n * \\htmlonly alpha\n */\nvoid R(int a) {}\n",
			True
		),
		(
			"cpp",
			"読めないドキュメントへ仮引数の項目を加えた候補",
			"int g;\n\n/** \\htmlonly alpha */\nvoid R(int a) {}\n",
			"int g;\n\n/**\n * \\htmlonly alpha\n * @param a\n */\nvoid R(int a) {}\n",
			False
		),
		(
			"cpp",
			"統合すると読めなく為る通常コメントを統合しない",
			"int g;\n\n// \\code alpha\nvoid T() {}\n",
			"int g;\n\n// \\code alpha\n/**\n *\n */\nvoid T() {}\n",
			True
		),
		(
			"cpp",
			"統合すると読めなく為る通常コメントを統合した候補",
			"int g;\n\n// \\code alpha\nvoid T() {}\n",
			"int g;\n\n/**\n * \\code alpha\n */\nvoid T() {}\n",
			False
		),
		(
			"javascript",
			"ファイルの終わりのコメントを保つ",
			"function f() {\n\tg();\n}\nh();\n// end\n",
			"function f() {\n\tg();\n}\nh();\n// end\n",
			True
		),
		(
			"javascript",
			"ファイルの終わりのコメントをコードの前へ移す",
			"function f() {\n\tg();\n}\nh();\n// end\n",
			"function f() {\n\tg();\n}\n// end\nh();\n",
			False
		),
		(
			"javascript",
			"本体の終わりのコメントを保つ",
			"function f() {\n\tg();\n\t// c\n}\n/** Calculate */\nfunction h() {}\n",
			"function f() {\n\tg();\n\t// c\n}\n/**\n * Calculate\n */\nfunction h() {}\n",
			True
		),
		(
			"javascript",
			"本体の終わりのコメントの脱落（次の定義のドキュメントが其の本文を含む）",
			"function f() {\n\tg();\n\t// c\n}\n/** Calculate */\nfunction h() {}\n",
			"function f() {\n\tg();\n}\n/**\n * Calculate\n */\nfunction h() {}\n",
			False
		),
		(
			"cpp",
			"読めないドキュメントを持つ定義の別のドキュメントの綴を保つ",
			"int g;\n\n/*! \\link alpha */\n/**\n * Beta\n * \\returns value\n */\nint A() { return 1; }\n",
			"int g;\n\n/*!\n * \\link alpha\n */\n/**\n * Beta\n * \\returns value\n */\nint A() {\n\treturn 1;\n}\n",
			True
		),
		(
			"cpp",
			"読めないドキュメントを持つ定義の別のドキュメントの綴を揃える",
			"int g;\n\n/*! \\link alpha */\n/**\n * Beta\n * \\returns value\n */\nint A() { return 1; }\n",
			"int g;\n\n/*!\n * \\link alpha\n */\n/**\n * Beta\n * @return value\n */\nint A() {\n\treturn 1;\n}\n",
			False
		),
		(
			"javascript",
			"波括弧を除いた本体の終わりのコメントを，消えた閉じの後続のコード行（else）の前に置く（整形仕様 8.5.4）",
			"function f(a) {\n\tif (a) {\n\t\tx();\n\t\t// c\n\t} else return 1;\n\th();\n}\n",
			"function f(a) {\n\tif(a) x();\n\t// c\n\telse {\n\t\treturn 1;\n\t}\n\th();\n}\n",
			True
		),
		(
			"javascript",
			"波括弧を除いた本体の終わりのコメントを，波括弧を加えた別の本体の閉じの前へ移した候補",
			"function f(a) {\n\tif (a) {\n\t\tx();\n\t\t// c\n\t} else return 1;\n\th();\n}\n",
			"function f(a) {\n\tif(a) x();\n\telse {\n\t\treturn 1;\n\t// c\n\t}\n\th();\n}\n",
			False
		),
		(
			"c",
			"波括弧を除いた本体の終わりのコメントを，消えた閉じの後続のコード行（else）の前に置く（整形仕様 8.5.4）",
			"void f(int a) {\n\tif (a) {\n\t\tx();\n\t\t// c\n\t} else y();\n\th();\n}\n",
			"void f(int a) {\n\tif(a) x();\n\t// c\n\telse {\n\t\ty();\n\t}\n\th();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"波括弧を除いた本体の終わりのコメントを，波括弧を加えた別の本体の閉じの前へ移した候補",
			"void f(int a) {\n\tif (a) {\n\t\tx();\n\t\t// c\n\t} else y();\n\th();\n}\n",
			"void f(int a) {\n\tif(a) x();\n\telse {\n\t\ty();\n\t// c\n\t}\n\th();\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"本文の同じ多重定義で，正常な定義を同期し，エラーを持つ定義の記法を保つ（整形仕様 8.4.8）",
			"/**\n * Alpha\n * \\returns same\n */\nint alpha(long a) { return a; }\n/**\n * Alpha\n * @return same\n */\nint alpha(int a) { return a + ; }\n",
			"/**\n * Alpha\n * @param a\n * @return same\n */\nint alpha(long a) {\n\treturn a;\n}\n\n/**\n * Alpha\n * @return same\n */\nint alpha(int a) { return a + ; }\n",
			True,
			True
		),
		(
			"cpp",
			"本文の同じ多重定義の綴を入れ替えた候補",
			"/**\n * Alpha\n * \\returns same\n */\nint alpha(long a) { return a; }\n/**\n * Alpha\n * @return same\n */\nint alpha(int a) { return a + ; }\n",
			"/**\n * Alpha\n * @return same\n */\nint alpha(long a) {\n\treturn a;\n}\n\n/**\n * Alpha\n * \\returns same\n */\nint alpha(int a) { return a + ; }\n",
			False,
			True
		),
		(
			"cpp",
			"行頭のインラインのコマンド (`\\ref`) を含む上のドキュメントの保持",
			"int g;\n\n/*! \\ref Alpha is used */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/*! \\ref Alpha is used */\n/** Beta */\nvoid Xi() {}\n",
			True
		),
		(
			"cpp",
			"行頭のインラインのコマンド (`\\ref`) を項目の始まりと読み，後の説明を前へ移した候補",
			"int g;\n\n/*! \\ref Alpha is used */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * Beta\n * \\ref Alpha is used\n */\nvoid Xi() {}\n",
			False
		),
		(
			"cpp",
			"行頭のインラインのコマンド (`\\p`) を含む上のドキュメントの保持",
			"int g;\n\n/*! \\p value is used */\n/** Beta */\nvoid Omicron() {}\n",
			"int g;\n\n/*! \\p value is used */\n/** Beta */\nvoid Omicron() {}\n",
			True
		),
		(
			"cpp",
			"行頭のインラインのコマンド (`\\p`) を項目の始まりと読み，後の説明を前へ移した候補",
			"int g;\n\n/*! \\p value is used */\n/** Beta */\nvoid Omicron() {}\n",
			"int g;\n\n/**\n * Beta\n * \\p value is used\n */\nvoid Omicron() {}\n",
			False
		),
		(
			"cpp",
			"説明の本文を示す `\\details` を含む上のドキュメントの保持",
			"int g;\n\n/*! \\details more */\n/** Beta */\nvoid Delta() {}\n",
			"int g;\n\n/*! \\details more */\n/** Beta */\nvoid Delta() {}\n",
			True
		),
		(
			"cpp",
			"説明の本文を示す `\\details` を項目の始まりと読み，後の説明を前へ移した候補",
			"int g;\n\n/*! \\details more */\n/** Beta */\nvoid Delta() {}\n",
			"int g;\n\n/**\n * Beta\n * \\details more\n */\nvoid Delta() {}\n",
			False
		),
		(
			"cpp",
			"地の文だけのドキュメントを纏めて同期した候補（整形仕様 8.4.6）",
			"int g;\n\n/*! plain alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/**\n * plain alpha\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"地の文だけのドキュメントを纏めず，項目だけを寄せる",
			"int g;\n\n/*! plain alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * plain alpha\n */\n/**\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"字のエスケープの後の語を持つドキュメントを纏めず，項目だけを寄せる",
			"int g;\n\n/*! \\\\code alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * \\\\code alpha\n */\n/**\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"文中のコメントの本文の字を並べ替えた候補（整形仕様 8.3, 8.5.3）",
			"void alpha() {\n beta(/* note */ 1);\n gamma(2);\n}\n",
			"void alpha() {\n\tbeta(/* tone */ 1);\n\tgamma(2);\n}\n",
			False
		),
		(
			"cpp",
			"行末のコメントの本文の字を並べ替えた候補（整形仕様 8.3, 8.5.3）",
			"void alpha() {\n beta(); // note\n gamma(2);\n}\n",
			"void alpha() {\n\tbeta(); // tone\n\tgamma(2);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントを保つ（整形仕様 8.5.3）",
			"void alpha() {\n beta(/* note */ 1);\n gamma(2);\n}\n",
			"void alpha() {\n\tbeta(/* note */ 1);\n\tgamma(2);\n}\n",
			True
		),
		(
			"cpp",
			"文中のコメントを別の文の実引数へ移した候補（整形仕様 8.1.1, 8.5.3）",
			"void alpha() {\n beta(/* note */ 1);\n gamma(2);\n}\n",
			"void alpha() {\n\tbeta(1);\n\tgamma(/* note */ 2);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントを文の区切の後の行末へ移した候補（整形仕様 8.5.3）",
			"void alpha() {\n beta(/* note */ 1);\n gamma(2);\n}\n",
			"void alpha() {\n\tbeta(1); // note\n\tgamma(2);\n}\n",
			False
		),
		(
			"java",
			"文中のコメントを別の文の実引数へ移した候補（整形仕様 8.1.1, 8.5.3）",
			"class Box {\n void alpha() {\n  beta(/* note */ 1);\n  gamma(2);\n }\n}\n",
			"class Box {\n\tvoid alpha() {\n\t\tbeta(1);\n\t\tgamma(/* note */ 2);\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"行末のコメントの文毎の論理行を積む（整形仕様 8.5.5）",
			"void alpha() {\n beta(); /* a. b. */\n}\n",
			"void alpha() {\n\tbeta(); // a // b\n}\n",
			True
		),
		(
			"cpp",
			"戻値の項目を失敗条件の項目の前へ寄せない候補（整形仕様 8.4.9）",
			"/**\n * Alpha\n * @throws Error Failure\n * @return Result\n */\nint alpha() { return 1; }\n",
			"/**\n * Alpha\n * @throws Error Failure\n * @return Result\n */\nint alpha() {\n\treturn 1;\n}\n",
			False
		),
		(
			"cpp",
			"戻値の項目を失敗条件の項目の前へ寄せる同期（整形仕様 8.4.9）",
			"/**\n * Alpha\n * @throws Error Failure\n * @return Result\n */\nint alpha() { return 1; }\n",
			"/**\n * Alpha\n * @return Result\n * @throws Error Failure\n */\nint alpha() {\n\treturn 1;\n}\n",
			True
		),
		(
			"python",
			"後続のコード行の無いコメントを，補った返戻の後の所有領域の末尾に置く（整形仕様 8.5.4）",
			"def alpha(a):\n\tdelta(a)\n\t# end\n",
			"def alpha(a):\n\tdelta(a)\n\treturn\n# end\n",
			True
		),
		(
			"python",
			"後続のコード行の無いコメントを，補った返戻の前へ移した候補",
			"def alpha(a):\n\tdelta(a)\n\t# end\n",
			"def alpha(a):\n\tdelta(a)\n\t# end\n\treturn\n",
			False
		),
		(
			"c",
			"本体の終わりのコメントを，補った返戻の前へ移した候補（言語に依らない同じ規則）",
			"void alpha(int a) {\n\tdelta(a);\n\t// end\n}\n",
			"void alpha(int a) {\n\tdelta(a);\n\t// end\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"読み直しが除く行のコメントを，返戻の文の前に置く（整形仕様 8.5.4）",
			"async function beta(){return await\nawait\n// text\ncount();}\n",
			"/**\n *\n * @return\n */\nasync function beta() {\n\t// text\n\treturn await await count();\n}\n",
			True
		),
		(
			"javascript",
			"読み直しが除く行のコメントを，関数の後へ移した候補",
			"async function beta(){return await\nawait\n// text\ncount();}\n",
			"/**\n *\n * @return\n */\nasync function beta() {\n\treturn await await count();\n}\n// text\n",
			False
		),
		(
			"ruby",
			"読み直しが除く行のコメントを，後続境界のトークンの在る行の前に置く（整形仕様 8.5.4）",
			"def v(o, p)\n  (o * p)..\n    # note\n    ((o + 1) * p - 1)\nend\n",
			"#\n# @param o\n# @param p\n# @return\ndef v(o, p)\n\t# note\n\treturn o * p..(o + 1) * p - 1\nend\n",
			True
		),
		(
			"ruby",
			"読み直しが除く行のコメントを，定義の後へ移した候補",
			"def v(o, p)\n  (o * p)..\n    # note\n    ((o + 1) * p - 1)\nend\n",
			"#\n# @param o\n# @param p\n# @return\ndef v(o, p)\n\treturn o * p..(o + 1) * p - 1\nend\n# note\n",
			False
		),
		(
			"html",
			"外来内容（svg）の中の `title` の中の要素のタグの空白を詰める（HTML の構文解析は統合点の外の外来内容の `title` の中を要素として読む）",
			"<svg><title><tspan  class=\"a\"  >x</tspan></title></svg>\n",
			"<svg><title><tspan class=\"a\">x</tspan></title></svg>\n",
			True
		),
		(
			"html",
			"外来内容（svg）の中の `title` の中の本文を変えた候補",
			"<svg><title><tspan>x</tspan></title></svg>\n",
			"<svg><title><tspan>y</tspan></title></svg>\n",
			False
		),
		("html", "HTML の `title` の中身（文字として読む）のタグの空白を詰めた候補", "<title><b  >x</b></title>\n", "<title><b>x</b></title>\n", False),
		(
			"html",
			"外来内容の統合点 (`foreignObject`) の中の HTML の `title` の中身のタグの空白を詰めた候補",
			"<svg><foreignObject><title><b  >x</b></title></foreignObject></svg>\n",
			"<svg><foreignObject><title><b>x</b></title></foreignObject></svg>\n",
			False
		),
		(
			"cpp",
			"コードの範囲（逆引用符の間）の `\\code` を読まずに同期する（Doxygen 1.18.0 はコードの範囲でコマンドを読まない）",
			"/**\n * Use `\\code` here\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Use `\\code` here\n * @param a Pa\n * @param b Pb\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"コードの範囲（逆引用符の間）の `\\code` を終了の無い対のコマンドと読み，同期しない候補",
			"/**\n * Use `\\code` here\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Use `\\code` here\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"コード例（囲みの記号の間）の `\\code` を読まずに同期する（Doxygen 1.18.0 の出力はコード例の本文とする）",
			"/**\n * Alpha\n * ```\n * \\code\n * ```\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha\n * ```\n * \\code\n * ```\n * @param a Pa\n * @param b Pb\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"コード例（囲みの記号の間）の `\\code` を終了の無い対のコマンドと読み，同期しない候補",
			"/**\n * Alpha\n * ```\n * \\code\n * ```\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha\n * ```\n * \\code\n * ```\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"コード例の中の `\\\\endcode` の `\\endcode` を終了と読み同期する（Doxygen 1.18.0 は逐語の範囲で字のエスケープを読まない）",
			"/**\n * Alpha \\code x \\\\endcode beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha \\code x \\\\endcode beta\n * @param a Pa\n * @param b Pb\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"コード例の中の `\\\\endcode` を字のエスケープと読み，同期しない候補",
			"/**\n * Alpha \\code x \\\\endcode beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha \\code x \\\\endcode beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"リンクの中の `\\\\endlink` を字のエスケープと読み，終了の無いリンクを持つ定義を同期しない（Doxygen 1.18.0 の読み）",
			"/**\n * Alpha \\link Beta x \\\\endlink beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha \\link Beta x \\\\endlink beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"リンクの中の `\\\\endlink` を終了と読み同期した候補",
			"/**\n * Alpha \\link Beta x \\\\endlink beta\n * @param b Pb\n * @param a Pa\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Alpha \\link Beta x \\\\endlink beta\n * @param a Pa\n * @param b Pb\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"除いた冗長な括弧の内側の文中のコメントを保つ（整形仕様 6.4, 8.5.3）",
			"void a() {\n\tint x = (/* note */ 1);\n\tc(x);\n}\n",
			"void a() {\n\tint x = /* note */ 1;\n\tc(x);\n}\n",
			True
		),
		(
			"cpp",
			"除いた冗長な括弧の内側の文中のコメントの本文の字を並べ替えた候補",
			"void a() {\n\tint x = (/* note */ 1);\n\tc(x);\n}\n",
			"void a() {\n\tint x = /* tone */ 1;\n\tc(x);\n}\n",
			False
		)
	]
)

# 対応を持てない部分を最小の構文に限る照合，候補のエラーの影響の範囲，文中のコメントの前後のトークン，Doxygen のインラインのコマンドの実測，ドキュメントの記法の保持，通常コメントとして扱うドキュメントの位置，外来内容を抜ける規則，エラーを持つ定義の対応，同じ行で閉じるコード例の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"python",
			"読みにくい式の外の独立コメントを，揃えた構文の後続境界の行の前に保つ（整形仕様 8.5.4）",
			"a = (b  # note\n          )  \\\n    << (c\n    \\\n)\n\ndef f(p):\n\t# 変換結果の返戻\n\treturn g(key = p)\n",
			"a = b << c # note\n\ndef f(p):\n\t# 変換結果の返戻\n\treturn g(key=p)\n",
			True
		),
		(
			"python",
			"読みにくい式の外の独立コメントをファイルの先頭へ移した候補",
			"a = (b  # note\n          )  \\\n    << (c\n    \\\n)\n\ndef f(p):\n\t# 変換結果の返戻\n\treturn g(key = p)\n",
			"# 変換結果の返戻\na = b << c # note\n\ndef f(p):\n\treturn g(key=p)\n",
			False
		),
		(
			"c",
			"候補のエラーの外の独立コメントを後続境界の行の前に保つ（整形仕様 5.4, 8.5.4）",
			"int a;\n// keep\nint b;\n#/*\n*/\n",
			"int a;\n// keep\nint b;\n\n#\n",
			True
		),
		("c", "候補のエラーの外の独立コメントを前の宣言の前へ移した候補", "int a;\n// keep\nint b;\n#/*\n*/\n", "// keep\nint a;\nint b;\n\n#\n", False),
		(
			"cpp",
			"同じ本文の文中のコメントを其々の前後のトークンの間に保つ（整形仕様 8.1.1, 8.5.3）",
			"void f() {\n\tbeta(/* note */ 1);\n\tgamma(/* note */ 2);\n\tdelta(3);\n}\n",
			"void f() {\n\tbeta(/* note */ 1);\n\tgamma(/* note */ 2);\n\tdelta(3);\n}\n",
			True
		),
		(
			"cpp",
			"同じ本文の文中のコメントの一方を別の文の実引数へ移した候補",
			"void f() {\n\tbeta(/* note */ 1);\n\tgamma(/* note */ 2);\n\tdelta(3);\n}\n",
			"void f() {\n\tbeta(/* note */ 1);\n\tgamma(2);\n\tdelta(/* note */ 3);\n}\n",
			False
		),
		(
			"cpp",
			"同じ本文の文中のコメントの両方を別の文の実引数へ移した候補",
			"void f() {\n\tbeta(/* note */ 1);\n\tgamma(/* note */ 2);\n\tdelta(3);\n}\n",
			"void f() {\n\tbeta(1);\n\tgamma(2);\n\tdelta(/* note */ /* note */ 3);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントを文の前の独立行へ移した候補",
			"void f() {\n\tbeta(/* one */ 1);\n\tgamma(/* two */ 2);\n}\n",
			"void f() {\n\t/* one */\n\tbeta(1);\n\tgamma(/* two */ 2);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントを後の実引数の前へ移した候補",
			"void f() {\n\tbeta(/* note */ 1, 2);\n}\n",
			"void f() {\n\tbeta(1, /* note */ 2);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントを実引数の閉じの後へ移した候補",
			"void f() {\n\tbeta(/* note */ 1, 2);\n}\n",
			"void f() {\n\tbeta(1, 2) /* note */;\n}\n",
			False
		),
		(
			"javascript",
			"同じ本文の文中のコメントの一方を別の文の実引数へ移した候補",
			"function f() {\n\tbeta(/* note */ 1);\n\tgamma(/* note */ 2);\n\tdelta(3);\n}\n",
			"function f() {\n\tbeta(/* note */ 1);\n\tgamma(2);\n\tdelta(/* note */ 3);\n}\n",
			False
		),
		(
			"cpp",
			"行頭の `\\include` を含む上のドキュメントの保持",
			"int g;\n\n/*! \\include ex.c */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/*! \\include ex.c */\n/** Beta */\nvoid Xi() {}\n",
			True
		),
		(
			"cpp",
			"行頭の `\\include` の前へ後のドキュメントの説明を移した候補",
			"int g;\n\n/*! \\include ex.c */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * Beta\n * \\include ex.c\n */\nvoid Xi() {}\n",
			False
		),
		(
			"cpp",
			"行頭の `\\snippet` を含む上のドキュメントの保持",
			"int g;\n\n/*! \\snippet ex.c tag */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/*! \\snippet ex.c tag */\n/** Beta */\nvoid Xi() {}\n",
			True
		),
		(
			"cpp",
			"行頭の `\\snippet` の前へ後のドキュメントの説明を移した候補",
			"int g;\n\n/*! \\snippet ex.c tag */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * Beta\n * \\snippet ex.c tag\n */\nvoid Xi() {}\n",
			False
		),
		(
			"c",
			"最上位の宣言のドキュメントの記法を保つ（整形仕様 8.1.2, 8.6）",
			"int g;\n/** plain alpha */\nint h;\n",
			"int g;\n/**\n * plain alpha\n */\nint h;\n",
			True
		),
		("c", "最上位の宣言のドキュメントを通常コメントへ変えた候補", "int g;\n/** plain alpha */\nint h;\n", "int g;\n/* plain alpha */\nint h;\n", False),
		(
			"cpp",
			"定義のドキュメントを通常コメントへ変え纏めを避けた候補",
			"int g;\n\n/*! plain alpha */\n/*! gamma text */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/* plain alpha */\n/* gamma text */\n/**\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"javascript",
			"分けた宣言の前の独立コメントを，最初の宣言の行の前に保つ（整形仕様 8.5.4）",
			"// 始まり\nvar a = 1, b = f();\nuse(a, b);\n",
			"// 始まり\nvar a = 1;\nvar b = f();\n\nuse(a, b);\n",
			True
		),
		(
			"javascript",
			"分けた宣言の前の独立コメントを，２つ目の宣言の行の前へ移した候補（整形仕様 8.5.4）",
			"// 始まり\nvar a = 1, b = f();\nuse(a, b);\n",
			"var a = 1;\n// 始まり\nvar b = f();\n\nuse(a, b);\n",
			False
		),
		(
			"javascript",
			"分けた宣言の前の独立コメントを，宣言の後の文の行の前へ移した候補（整形仕様 8.5.4）",
			"// 始まり\nvar a = 1, b = f();\nuse(a, b);\n",
			"var a = 1;\nvar b = f();\n\n// 始まり\nuse(a, b);\n",
			False
		),
		(
			"javascript",
			"括弧の範囲の変わる即時呼出の前の独立コメントを，呼出の行の前に保つ（整形仕様 8.5.4）",
			"f();\n// 始まり\n(function() {\n\tg();\n}());\n",
			"f();\n// 始まり\n(function() {\n\tg();\n})();\n",
			True
		),
		(
			"javascript",
			"括弧の範囲の変わる即時呼出の前の独立コメントを，関数の本体へ移した候補（整形仕様 8.5.4）",
			"f();\n// 始まり\n(function() {\n\tg();\n}());\n",
			"f();\n(function() {\n\t// 始まり\n\tg();\n})();\n",
			False
		),
		(
			"javascript",
			"括弧の範囲の変わる即時呼出の前の独立コメントを，前の文の行の前へ移した候補（整形仕様 8.5.4）",
			"f();\n// 始まり\n(function() {\n\tg();\n}());\n",
			"// 始まり\nf();\n(function() {\n\tg();\n})();\n",
			False
		),
		(
			"javascript",
			"通常の文のドキュメントの記法を通常コメントとして後続境界の行の前に置く（整形仕様 8.1.2, 8.5.4）",
			"// Para\n/**\n    a  =  b\n\nTail\n */\nf();\n\nfunction f(a) {\n  g(a);\n}\n",
			"// Para\n// a = b\n// Tail\nf();\n\nfunction f(a) {\n\tg(a);\n}\n",
			True
		),
		(
			"javascript",
			"通常コメントへ変えたドキュメントの行を関数の本体へ移した候補",
			"// Para\n/**\n    a  =  b\n\nTail\n */\nf();\n\nfunction f(a) {\n  g(a);\n}\n",
			"// Para\n// a = b\nf();\n\nfunction f(a) {\n\tg(a);\n\t// Tail\n}\n",
			False
		),
		(
			"javascript",
			"通常コメントへ変えたドキュメントの行を後続境界の行の行末へ移した候補",
			"// Para\n/**\n    a  =  b\n\nTail\n */\nf();\n\nfunction f(a) {\n  g(a);\n}\n",
			"// Para\n// a = b\nf(); // Tail\n\nfunction f(a) {\n\tg(a);\n}\n",
			False
		),
		(
			"html",
			"属性の無い `font` は外来内容を抜けず，SVG の `title` の中のタグの空白を詰める（HTML の構文解析の外来内容を抜ける規則）",
			"<svg><font><title><i  >y</i></title></font></svg>",
			"<svg><font><title><i>y</i></title></font></svg>",
			True
		),
		(
			"html",
			"属性を持つ `font` で外来内容を抜けた後の HTML の `title` の中身の空白を詰めた候補",
			"<svg><font color=\"red\"><title><i  >y</i></title></font></svg>",
			"<svg><font color=\"red\"><title><i>y</i></title></font></svg>",
			False
		),
		(
			"html",
			"外来内容を抜ける `p` の後の兄弟の HTML の `title` の中身の空白を詰めた候補",
			"<svg><p></p><title><i  >y</i></title></svg>",
			"<svg><p></p><title><i>y</i></title></svg>",
			False
		),
		(
			"html",
			"外来内容を抜ける `b` の中の `textarea` の値の空白を詰めた候補",
			"<svg><b><textarea><i  x>y</i></textarea></b></svg>",
			"<svg><b><textarea><i x>y</i></textarea></b></svg>",
			False
		),
		(
			"c",
			"保護本文の照合が組にしたエラーを持つ定義のドキュメントの記法を保つ（整形仕様 5.4, 8.4.8）",
			"#/* First.\n Extra */\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) { return a + ; }\n/**\n * Beta\n * @param b y\n * @param a x\n */\nint beta(int a, int b) { return a + ; }\n",
			"# // First // Extra\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) {\n\treturn a + ;\n}\n\n/**\n * Beta\n * @param b y\n * @param a x\n */\nint beta(int a, int b) {\n\treturn a + ;\n}\n",
			True,
			True
		),
		(
			"c",
			"エラーを持つ２つの定義のドキュメントの説明を入れ替えた候補",
			"#/* First.\n Extra */\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) { return a + ; }\n/**\n * Beta\n * @param b y\n * @param a x\n */\nint beta(int a, int b) { return a + ; }\n",
			"# // First // Extra\n\n/**\n * Beta\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) {\n\treturn a + ;\n}\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint beta(int a, int b) {\n\treturn a + ;\n}\n",
			False,
			True
		),
		(
			"c",
			"エラーを持つ定義のドキュメントの項目を寄せた候補",
			"#/* First.\n Extra */\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) { return a + ; }\n/**\n * Beta\n * @param b y\n * @param a x\n */\nint beta(int a, int b) { return a + ; }\n",
			"# // First // Extra\n\n/**\n * Alpha\n * @param b y\n * @param a x\n */\nint alpha(int a, int b) {\n\treturn a + ;\n}\n\n/**\n * Beta\n * @param a x\n * @param b y\n */\nint beta(int a, int b) {\n\treturn a + ;\n}\n",
			False,
			True
		),
		(
			"cpp",
			"同じ行で閉じる `\\code x \\endcode` の後の項目を寄せる（Doxygen 1.18.0 の読み，整形仕様 8.4.8, 8.4.9）",
			"/**\n * Lead\n * \\code x \\endcode\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Lead\n * \\code x \\endcode\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"同じ行で閉じる `\\code x \\endcode` の後の項目をコード例と読み寄せない候補",
			"/**\n * Lead\n * \\code x \\endcode\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"/**\n * Lead\n * \\code x \\endcode\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"宣言の初期化子の文中のコメントを後の実引数の前へ移した候補",
			"void f() {\n\tint x = beta(/* note */ 1, 2);\n\tc(x);\n}\n",
			"void f() {\n\tint x = beta(1, /* note */ 2);\n\tc(x);\n}\n",
			False
		),
		(
			"cpp",
			"両側のトークンに接した文中のコメントを後の実引数の前へ移した候補",
			"void f() {\n\tbeta(/*note*/1, 2);\n}\n",
			"void f() {\n\tbeta(1, /*note*/ 2);\n}\n",
			False
		),
		(
			"cpp",
			"除いた冗長な括弧の内側の文中のコメントを後の文へ移した候補",
			"void f() {\n\tint x = (/* note */ 1);\n\tc(x);\n}\n",
			"void f() {\n\tint x = 1;\n\tc(/* note */ x);\n}\n",
			False
		),
		(
			"cpp",
			"文中のコメントの本文に字を加えて閉じの後へ移した候補",
			"void f() {\n\tint x = f(/* c */ 1);\n\tg(x);\n}\n",
			"void f() {\n\tint x = f(1) /* check */;\n\tg(x);\n}\n",
			False
		),
		("cpp", "行末のコメントを後の文の行末へ移した候補", "void f() {\n\ta(); // one\n\tb();\n}\n", "void f() {\n\ta();\n\tb(); // one\n}\n", False),
		(
			"c",
			"行連結した指示の中の種別を保てないコメントを，後のトークンの在る指示の行の前の独立行に置く（整形仕様 8.5.4, 8.6）",
			"#define Y 1 \\\n/* c */ \\\n+ 2\nint z = Y;\n",
			"// c\n#define Y 1 + 2\nint z = Y;\n",
			True
		),
		(
			"c",
			"行連結した指示の中のコメントを指示の後へ移した候補",
			"#define Y 1 \\\n/* c */ \\\n+ 2\nint z = Y;\n",
			"#define Y 1 + 2\n// c\nint z = Y;\n",
			False
		),
		(
			"c",
			"行連結した指示の中のコメントをファイルの末尾へ移した候補",
			"#define Y 1 \\\n/* c */ \\\n+ 2\nint z = Y;\n",
			"#define Y 1 + 2\nint z = Y;\n// c\n",
			False
		),
		(
			"swift",
			"入力のパーサーが演算子と読む独立行のコメントを後続境界の行の前に保つ（整形仕様 8.5.4）",
			"func g() {\n\tlet y = 2\n\tbump()\n\t///* doc\n\tprint(y)\n}\n",
			"func g() {\n\tlet y = 2\n\tbump()\n\t// * doc\n\tprint(y)\n}\n",
			True
		),
		(
			"swift",
			"入力のパーサーが演算子と読む独立行のコメントを前の文の前へ移した候補",
			"func g() {\n\tlet y = 2\n\tbump()\n\t///* doc\n\tprint(y)\n}\n",
			"func g() {\n\tlet y = 2\n\t// * doc\n\tbump()\n\tprint(y)\n}\n",
			False
		),
		(
			"swift",
			"入力のパーサーが演算子と読む独立行のコメントを後の文の後へ移した候補",
			"func g() {\n\tlet y = 2\n\tbump()\n\t///* doc\n\tprint(y)\n}\n",
			"func g() {\n\tlet y = 2\n\tbump()\n\tprint(y)\n\t// * doc\n}\n",
			False
		),
		(
			"kotlin",
			"クラスのメンバーの宣言（文法の `anonymousInitializer`）の `init` に付いたドキュメントの記法を保つ（整形仕様 8.1.2, 8.5.2）",
			"class A {\n\tvar x = 0\n\n\t/** doc */\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			"class A {\n\tvar x = 0\n\n\t/**\n\t * doc\n\t */\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"クラスのメンバーの宣言の `init` に付いたドキュメントを通常コメントへ変えた候補",
			"class A {\n\tvar x = 0\n\n\t/** doc */\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			"class A {\n\tvar x = 0\n\n\t// doc\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"型の本体の中のコードのブロックに付いたドキュメントを通常コメントへ変えて前のメンバーの前へ移した候補",
			"class A {\n\tvar x = 0\n\n\t/** doc */\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			"class A {\n\t// doc\n\tvar x = 0\n\n\tinit {\n\t\tx = 1\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"中置関数の名前の後で改行した候補（Kotlin の文法の infixFunctionCall は名前の後の改行を許す）",
			"fun f() {\n\tval x = alpha or (beta and gamma)\n\tuse(x)\n}\n",
			"fun f() {\n\tval x = alpha or\n\t(beta and gamma)\n\tuse(x)\n}\n",
			True
		),
		(
			"kotlin",
			"中置関数の名前を落とし被演算子の後で改行した候補（改行の後の括弧は別の文）",
			"fun f() {\n\tval x = alpha or (beta and gamma)\n\tuse(x)\n}\n",
			"fun f() {\n\tval x = alpha\n\t(beta and gamma)\n\tuse(x)\n}\n",
			False
		),
		(
			"kotlin",
			"クラスの名前と主コンストラクターの間の改行を除いた候補（Kotlin の文法の classDeclaration は名前の後の改行を許す）",
			"class A {\n\tinner class W\n\t\t(x: Int) : B() {\n\t\tfun f() {}\n\t}\n}\n",
			"class A {\n\tinner class W(x: Int) : B() {\n\t\tfun f() {}\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"`finally` の本体の末尾の後置の増減を前置へ変えた候補（`finally` の値は捨てる）",
			"fun f() {\n\ttry {\n\t\ta()\n\t} finally {\n\t\tn++\n\t}\n}\n",
			"fun f() {\n\ttry {\n\t\ta()\n\t} finally {\n\t\t++n\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"値を捨てる `try` の本体の末尾の後置の増減を前置へ変えた候補",
			"fun f() {\n\ttry {\n\t\tn++\n\t} finally {\n\t\ta()\n\t}\n}\n",
			"fun f() {\n\ttry {\n\t\t++n\n\t} finally {\n\t\ta()\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"値を使う `try` の本体の末尾の後置の増減を前置へ変えた候補",
			"fun f() {\n\tval v = try {\n\t\tn++\n\t} finally {\n\t\ta()\n\t}\n\tuse(v)\n}\n",
			"fun f() {\n\tval v = try {\n\t\t++n\n\t} finally {\n\t\ta()\n\t}\n\tuse(v)\n}\n",
			False
		),
		(
			"java",
			"関数の本体の中のブロックに付いたドキュメントを通常コメントへ変える（整形仕様 8.1.2 の通常の文）",
			"class A {\n\tvoid f() {\n\t\t/** doc */\n\t\t{\n\t\t\tx();\n\t\t}\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\t// doc\n\t\t{\n\t\t\tx();\n\t\t}\n\t}\n}\n",
			True
		),
		(
			"cpp",
			"for の見出の文中のコメントを本体の文の実引数へ移した候補",
			"void f(int n) {\n\tfor (int i = 0; i < n /* c */; i++) {\n\t\ta();\n\t\tb();\n\t}\n}\n",
			"void f(int n) {\n\tfor (int i = 0; i < n; i++) {\n\t\ta(/* c */);\n\t\tb();\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"条件の行末のコメントを本体の文の行末へ移した候補",
			"void f(int a, int b) {\n\tif (a // c\n\t\t&& b) {\n\t\tx();\n\t\ty();\n\t}\n}\n",
			"void f(int a, int b) {\n\tif (a && b) {\n\t\tx();\n\t\ty(); // c\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"除いた波括弧の前の文中のコメントを本体の文の実引数へ移した候補",
			"void f(int a) {\n\tif (a) /* c */ { x(1); }\n}\n",
			"void f(int a) {\n\tif (a) x(/* c */ 1);\n}\n",
			False
		),
		(
			"go",
			"統合し得る宣言の型の中のコメントを最初の宣言の別の仮引数へ移した候補",
			"package p\n\nfunc f() {\n\tvar alpha func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tvar beta func(veryLongFirstParameter /* 型の説明 */ int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n}\n",
			"package p\n\nfunc f() {\n\tvar alpha func(veryLongFirstParameter int, veryLongSecondParameter /* 型の説明 */ int)\n\tvar beta func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"統合し得る宣言の型の中のコメントを最初の宣言の同じ位置へ置く（型の頭のコメントを複製しない，整形仕様 6.7, 8.2）",
			"package p\n\nfunc f() {\n\tvar alpha func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tvar beta func(veryLongFirstParameter /* 型の説明 */ int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n}\n",
			"package p\n\nfunc f() {\n\tvar alpha func(veryLongFirstParameter /* 型の説明 */ int, veryLongSecondParameter int)\n\tvar beta func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n\treturn\n}\n",
			True
		),
		(
			"typescript",
			"統合した宣言の間の文中のコメントを，統合した宣言の中の宣言子の前に置く（整形仕様 6.7, 8.2）",
			"function f(): void {\n\tlet x = read(); /* first */ let y = read();\n\tuse(x, y);\n}\n",
			"function f(): void {\n\tlet x = read(), /* first */ y = read();\n\tuse(x, y);\n}\n",
			True
		),
		(
			"typescript",
			"統合した宣言の間の文中のコメントを後の文の実引数へ移した候補",
			"function f(): void {\n\tlet x = read(); /* first */ let y = read();\n\tuse(x, y);\n}\n",
			"function f(): void {\n\tlet x = read(), y = read();\n\tuse(/* first */ x, y);\n}\n",
			False
		),
		("c", "最上位の宣言（統合の対象でない宣言，整形仕様 6.7）の宣言子の前の文中のコメントを前の宣言へ移した候補", "int x;\nint /* t */ y;\n", "int /* t */ x;\nint y;\n", False),
		(
			"java",
			"クラスのメンバーの宣言の宣言子の前の文中のコメントを前のメンバーへ移した候補",
			"class K {\n\tint a;\n\tint /* t */ b;\n}\n",
			"class K {\n\tint /* t */ a;\n\tint b;\n}\n",
			False
		),
		(
			"go",
			"最上位の宣言の型の中のコメントを前の宣言の同じ位置へ移した候補",
			"package m\n\nvar a func(x int)\nvar b func(x /* t */ int)\n",
			"package m\n\nvar a func(x /* t */ int)\nvar b func(x int)\n",
			False
		),
		("javascript", "最上位の宣言の宣言子の前の文中のコメントを前の宣言へ移した候補", "let a;\nlet /* t */ b;\n", "let /* t */ a;\nlet b;\n", False),
		(
			"c",
			"統合した宣言の後の宣言子の前の文中のコメントを前の宣言子の初期化子の中へ移した候補",
			"int t(int n) {\n\tint a = 0;\n\tint /* type */ b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint a = /* type */ 0, b = 1;\n\treturn a + b;\n}\n",
			False
		),
		(
			"c",
			"統合した宣言の後の宣言子の前の文中のコメントを前の宣言子の初期化子と区切の間へ移した候補（分割された宣言子自身のコメント，整形仕様 8.2）",
			"int t(int n) {\n\tint a = 0;\n\tint /* type */ b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint a = 0 /* type */, b = 1;\n\treturn a + b;\n}\n",
			False
		),
		(
			"c",
			"統合した宣言の後の宣言子の前の文中のコメントを，其の宣言子の直前に置く（整形仕様 6.7, 8.2）",
			"int t(int n) {\n\tint a = 0;\n\tint /* type */ b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint a = 0, /* type */ b = 1;\n\treturn a + b;\n}\n",
			True
		),
		(
			"c",
			"統合で区切の消えた宣言の文中のコメントを，統合した宣言の前後の宣言子の境界に置く（整形仕様 6.7, 8.2）",
			"int t(int n) {\n\tint a = 0 /* x */;\n\tint b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint a = 0 /* x */, b = 1;\n\treturn a + b;\n}\n",
			True
		),
		(
			"c",
			"統合で区切の消えた宣言の文中のコメントを統合した宣言の始まりへ移した候補",
			"int t(int n) {\n\tint a = 0 /* x */;\n\tint b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint /* x */ a = 0, b = 1;\n\treturn a + b;\n}\n",
			False
		),
		(
			"c",
			"統合した宣言の行末コメントを，統合した宣言の行の行末に置く（整形仕様 6.7, 8.5.3）",
			"int t(int n) {\n\tint a = 0; // first\n\tint b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) {\n\tint a = 0, b = 1; // first\n\treturn a + b;\n}\n",
			True
		),
		(
			"c",
			"統合した宣言の行末コメントを関数の見出の行の行末へ移した候補",
			"int t(int n) {\n\tint a = 0; // first\n\tint b = 1;\n\treturn a + b;\n}\n",
			"int t(int n) { // first\n\tint a = 0, b = 1;\n\treturn a + b;\n}\n",
			False
		),
		(
			"javascript",
			"統合しない宣言の宣言子の前の文中のコメントを前の宣言の初期化子の中へ移した候補",
			"function t(n) {\n\tlet a = 0;\n\tlet /* type */ b = 1;\n\tg(a, b);\n}\n",
			"function t(n) {\n\tlet a = /* type */ 0;\n\tconst b = 1;\n\tg(a, b);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"宣言子の前の文中のコメントを関数の見出の行へ移した候補",
			"function t(n) {\n\tlet a = 0;\n\tlet /* type */ b = 1;\n\tg(a, b);\n}\n",
			"function t(n) { /* type */\n\tlet a = 0;\n\tconst b = 1;\n\tg(a, b);\n\treturn;\n}\n",
			False
		),
		("swift", "字に接した文中のコメントを後の実引数へ移した候補", "f(a/* k */, b, c)\n", "f(a, b, c/* k */)\n", False),
		("swift", "空白の在る文中のコメントを後の実引数へ移した候補", "f(a /* k */, b, c)\n", "f(a, b, c /* k */)\n", False),
		("swift", "字に接した実引数の後の文中のコメントを関数名の後へ移した候補", "let v = g(a/* k */, b)\n", "let v = g/* k */(a, b)\n", False),
		("swift", "字に接した文中のコメントを前後のトークンの間に半角スペースと共に置く（整形仕様 8.5.3）", "f(a/* k */, b, c)\n", "f(a /* k */, b, c)\n", True),
		(
			"swift",
			"空白を除いた範囲の演算子の前のコメントを，演算子の読みを変えない文の始まりに置く（整形仕様 8.5.3, 8.6）",
			"let c2 = a /* c */ ..< b\n",
			"let c2 = /* c */ a..<b\n",
			True
		),
		(
			"css",
			"字に接した値の後の文中のコメントを後の値の後へ移した候補",
			"a {\n\tmargin: 1px/* k */ 2px 3px;\n}\n",
			"a {\n\tmargin: 1px 2px 3px/* k */;\n}\n",
			False
		),
		(
			"css",
			"トークンの境界を成す文中のコメント（整形仕様 5.3.3）を後のトークンの直前に置く（整形仕様 8.5.3）",
			"a {\n\td: a /* c */-b;\n}\n",
			"a {\n\td: a /* c */ -b;\n}\n",
			True
		),
		("css", "文中のコメントを，原文の順で後に在る位置の宣言の終わりへ移した候補（整形仕様 8.5.3）", "a {\n\td: a /* c */-b;\n}\n", "a {\n\td: a -b /* c */;\n}\n", False),
		(
			"python",
			"関数の本体の最初の独立コメントを前の関数の前へ移した候補（見出の中の物でない，整形仕様 8.4.1, 8.4.3）",
			"def f(p):\n\t# alpha\n\treturn p\n\ndef h(q):\n\t# zzz\n\treturn q\n",
			"# zzz\ndef f(p):\n\t# alpha\n\treturn p\n\ndef h(q):\n\treturn q\n",
			False
		),
		(
			"rust",
			"定義の行形式のドキュメント `///` を通常コメントへ変えた候補",
			"struct A;\n\n/// thing\nfn b() {}\n",
			"struct A;\n\n// thing\nfn b() {}\n",
			False
		),
		(
			"rust",
			"定義の行形式のドキュメント `///` を採用形式へ揃える（整形仕様 8.5.2）",
			"struct A;\n\n/// thing\nfn b() {}\n",
			"struct A;\n\n/**\n * thing\n */\nfn b() {}\n",
			True
		),
		(
			"rust",
			"文に付いた行形式のドキュメントの記法を通常コメントとして後続境界の行の前に置く（整形仕様 8.1.2, 8.5.4）",
			"fn b() {\n\t/// inner thing\n\tlet x = 1;\n\tg(x);\n}\n",
			"fn b() {\n\t// inner thing\n\tlet x = 1;\n\tg(x);\n}\n",
			True
		),
		(
			"rust",
			"文に付いた行形式のドキュメントを通常コメントへ変えて後の文の後へ移した候補",
			"fn b() {\n\t/// inner thing\n\tlet x = 1;\n\tg(x);\n}\n",
			"fn b() {\n\tlet x = 1;\n\tg(x);\n\t// inner thing\n}\n",
			False
		),
		(
			"swift",
			"入力のパーサーが閉包を本体と読む if の本体の独立コメントを，後続境界の行の前に置く（整形仕様 8.5.4）",
			"if xs.contains { $0 > 0 } {\n// k0\nf()\n}\n",
			"if (\n\txs.contains {\n\t\t$0 > 0\n\t}\n) {\n\t// k0\n\tf()\n}\n",
			True
		),
		(
			"swift",
			"入力のパーサーが閉包を本体と読む if の本体の独立コメントを if の前へ移した候補",
			"if xs.contains { $0 > 0 } {\n// k0\nf()\n}\n",
			"// k0\nif (\n\txs.contains {\n\t\t$0 > 0\n\t}\n) {\n\tf()\n}\n",
			False
		),
		(
			"swift",
			"入力のパーサーが閉包を本体と読む if の本体の独立コメントを条件の閉包の中へ移した候補",
			"if xs.contains { $0 > 0 } {\n// k0\nf()\n}\n",
			"if (\n\txs.contains {\n\t\t// k0\n\t\t$0 > 0\n\t}\n) {\n\tf()\n}\n",
			False
		),
		(
			"javascript",
			"宣言種別を変えた宣言の種別と宣言子の間の文中のコメントを，種別と宣言子の間に置く（整形仕様 8.2, 8.6）",
			"function t(n) {\n\tlet a = 0;\n\tlet /* type */ b = 1;\n\tg(a, b);\n}\n",
			"function t(n) {\n\tlet a = 0;\n\tconst /* type */ b = 1;\n\tg(a, b);\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"宣言種別を変えた宣言の種別と宣言子の間の文中のコメントを初期化子の中へ移した候補",
			"function t(n) {\n\tlet a = 0;\n\tlet /* type */ b = 1;\n\tg(a, b);\n}\n",
			"function t(n) {\n\tlet a = 0;\n\tconst b = /* type */ 1;\n\tg(a, b);\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"宣言種別を変えた宣言の文中のコメントを前の行の行末（行末の種別）へ移した候補",
			"function t(n) {\n\tlet a = 0;\n\tlet /* type */ b = 1;\n\tg(a, b);\n}\n",
			"function t(n) {\n\tlet a = 0; /* type */\n\tconst b = 1;\n\tg(a, b);\n\treturn;\n}\n",
			False
		),
		(
			"css",
			"トークンの境界を成す文中のコメントを，其の境界に置く（整形仕様 5.3.3, 8.5.3）",
			"a {\n\tmargin: 1px/* c */-2px;\n}\n",
			"a {\n\tmargin: 1px/* c */-2px;\n}\n",
			True
		),
		(
			"css",
			"トークンの境界を成す文中のコメントを，原文の順で後に在る区切の前へ移した候補（整形仕様 8.5.3）",
			"a {\n\tmargin: 1px/* c */-2px;\n}\n",
			"a {\n\tmargin: 1px/**/-2px /* c */;\n}\n",
			False
		),
		(
			"css",
			"トークンの境界を成す文中のコメントを，構文の始まり・終わり・区切の前でない宣言の名前の後へ移した候補",
			"a {\n\tmargin: 1px/* c */-2px;\n}\n",
			"a {\n\tmargin /* c */: 1px/**/-2px;\n}\n",
			False
		)
	]
)

# 値の加減算の空白の読み，入力のパーサーがコードの字として読んだコメント，本体の要素の行末コメントの対応の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"css",
			"加減算の被演算子と演算子の間の文中のコメントを，元の隙間に置く（整形仕様 8.5.3）",
			".glued { s: calc(1px /* a */ +(2px) /* b */ +(3px)); }\n",
			".glued {\n\ts: calc(1px /* a */ +(2px) /* b */ +(3px));\n}\n",
			True
		),
		(
			"css",
			"加減算の被演算子と演算子の間の文中のコメントを，元の隙間に置ける時に括弧の中へ移した候補",
			".glued { s: calc(1px /* a */ +(2px) /* b */ +(3px)); }\n",
			".glued {\n\ts: calc(1px +(2px /* a */) /* b */ +(3px));\n}\n",
			False
		),
		(
			"css",
			"加減算の被演算子と演算子の間の文中のコメントを，元の隙間に置ける時に関数の前へ移した候補",
			".glued { s: calc(1px /* a */ +(2px) /* b */ +(3px)); }\n",
			".glued {\n\ts: /* a */ calc(1px +(2px) /* b */ +(3px));\n}\n",
			False
		),
		(
			"css",
			"被演算子に接した文中のコメントを，元の隙間へ空白と共に置く（整形仕様 8.5.3）",
			"a { width: calc(1px/* k */ + 2px); }\n",
			"a {\n\twidth: calc(1px /* k */ + 2px);\n}\n",
			True
		),
		(
			"css",
			"被演算子に接した文中のコメントを，元の隙間に置ける時に関数の後へ移した候補",
			"a { width: calc(1px/* k */ + 2px); }\n",
			"a {\n\twidth: calc(1px + 2px) /* k */;\n}\n",
			False
		),
		(
			"css",
			"calc の減算の右の空白を区切記法へ替えた候補（整形仕様 5.3.3）",
			"a {\n\twidth: calc(1px - 2px);\n}\n",
			"a {\n\twidth: calc(1px -/**/2px);\n}\n",
			False
		),
		(
			"css",
			"calc の区切記法に接した減算の両側へ空白を足した候補（整形仕様 5.3.3）",
			"a {\n\twidth: calc(1px -/**/2px);\n}\n",
			"a {\n\twidth: calc(1px - /**/2px);\n}\n",
			False
		),
		("css", "calc の区切記法に接した減算を保つ", "a {\n\twidth: calc(1px -/**/2px);\n}\n", "a {\n\twidth: calc(1px -/**/2px);\n}\n", True),
		("scss", "前に空白の在る符号の後へ空白を足した候補（整形仕様 5.3.3）", "$a: 1 -2;\n", "$a: 1 - 2;\n", False),
		# Dart Sass は，直後に数の密着しない `-` を，前の空白に依らず減算と読む
		("scss", "後にコメントの密着する減算の両側の空白を揃える（整形仕様 5.3.3）", "$a: 1 -/* d */2;\n", "$a: 1 - /* d */2;\n", True),
		("scss", "前に空白の無い減算の両側の空白を揃える（整形仕様 5.3.3）", ".a { z: 1- 2; }\n", ".a {\n\tz: 1 - 2;\n}\n", True),
		("scss", "空白の無い加算の両側へ空白を置く（整形仕様 5.3.3）", ".b { t: $a+$b; }\n", ".b {\n\tt: $a + $b;\n}\n", True),
		# Sass の計算の中は，演算子に接するコメントの端を空白と数える（Dart Sass の `_checkWhitespaceAroundCalculationOperator`）
		(
			"scss",
			"計算の中の演算子の後に接する中身の無いコメントを空白へ（整形仕様 5.3.3）",
			".a {\n\tq: calc($a +/**/$b);\n}\n",
			".a {\n\tq: calc($a + $b);\n}\n",
			True
		),
		(
			"scss",
			"計算の中の演算子の前に接する中身の無いコメントを空白へ（整形仕様 5.3.3）",
			".a {\n\tp: calc($a/**/+ $b);\n}\n",
			".a {\n\tp: calc($a + $b);\n}\n",
			True
		),
		(
			"scss",
			"計算の中の減算の後に接する中身の無いコメントを空白へ（整形仕様 5.3.3）",
			".a {\n\tr: calc(5px -/**/2px);\n}\n",
			".a {\n\tr: calc(5px - 2px);\n}\n",
			True
		),
		(
			"scss",
			"計算の中の演算子の後に接する中身の無いコメントを除いて被演算子へ繋げた候補（整形仕様 5.3.3）",
			".a {\n\tq: calc($a +/**/$b);\n}\n",
			".a {\n\tq: calc($a +$b);\n}\n",
			False
		),
		(
			"swift",
			"範囲演算子に接した文中のコメントを，挿入を別の構文と読む隙間の代わりに文の始まりへ置く（整形仕様 8.5.3, 8.6）",
			"let c3 = a ..</* z */3\nlet b = 3\n",
			"let c3 = /* z */ a..<3\nlet b = 3\n",
			True
		),
		("swift", "範囲演算子に接した文中のコメントを除いた候補", "let c3 = a ..</* z */3\nlet b = 3\n", "let c3 = a..<3\nlet b = 3\n", False),
		("swift", "範囲演算子に接した文中のコメントを次の文へ移した候補", "let c3 = a ..</* z */3\nlet b = 3\n", "let c3 = a..<3\nlet b = /* z */ 3\n", False),
		("swift", "範囲演算子に接した文中のコメントを前の独立行へ移した候補", "let c3 = a ..</* z */3\nlet b = 3\n", "/* z */\nlet c3 = a..<3\nlet b = 3\n", False),
		(
			"swift",
			"加算の演算子に接した文中のコメントを，元の隙間へ空白と共に置く（整形仕様 8.5.3）",
			"let s = y +/* b */1\nlet t = s\n",
			"let s = y + /* b */ 1\nlet t = s\n",
			True
		),
		("swift", "加算の演算子に接した文中のコメントを除いた候補", "let s = y +/* b */1\nlet t = s\n", "let s = y + 1\nlet t = s\n", False),
		("swift", "加算の演算子に接した文中のコメントを次の文の行末へ移した候補", "let s = y +/* b */1\nlet t = s\n", "let s = y + 1\nlet t = s /* b */\n", False),
		(
			"kotlin",
			"波括弧を除いた本体の要素の行末のコメントを，其の要素の行末に保つ（末尾の返戻を補った関数，整形仕様 6.5, 6.6, 8.5.3）",
			"fun f(c: Int) {\n\tif (c > 1) {\n\t\t//d\n\t\treturn  // r\n\t}\n\tg()\n}\n",
			"fun f(c: Int) {\n\t// d\n\tif(c > 1) return // r\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"kotlin",
			"波括弧を除いた本体の要素の行末のコメントを，補った末尾の返戻の行末へ移した候補",
			"fun f(c: Int) {\n\tif (c > 1) {\n\t\treturn  // r\n\t}\n\tg()\n}\n",
			"fun f(c: Int) {\n\tif(c > 1) return\n\tg()\n\treturn // r\n}\n",
			False
		),
		(
			"kotlin",
			"独立した囲みのコメントの本文の空白の後の `//` を，独立した行形式の本文として保つ（積んだ記号は行末コメントの段落の規定，整形仕様 8.5.2, 8.5.5）",
			"class T {\n\t/*fun p() {\n\t\tg() // c\n\t}*/\n}\n",
			"// fun p() {\n// g() // c\n// }\nclass T {}\n",
			True
		),
		(
			"kotlin",
			"独立した１行の囲みのコメントの本文の空白の後の `//` を，独立した行形式の本文として保つ（整形仕様 8.5.2, 8.5.5）",
			"class T {\n\t/*g() // c*/\n}\n",
			"// g() // c\nclass T {}\n",
			True
		),
		(
			"c",
			"独立した囲みのコメントの本文の空白の後の `//` を，論理行の区切と読んで別の行へ分けた候補（独立コメントの ` // ` は本文，整形仕様 8.5.5）",
			"void f(void) {\n\t/* g() // c */\n\tx();\n}\n",
			"void f(void) {\n\t// g()\n\t// c\n\tx();\n\treturn;\n}\n",
			False
		),
		(
			"kotlin",
			"行末の囲みのコメントの本文の空白の後の `//` を，行形式の積んだ記号（論理行の区切）として読む（整形仕様 8.5.5）",
			"fun f() {\n\tg() /* a // b */\n}\n",
			"fun f() {\n\tg() // a // b\n\treturn\n}\n",
			True
		),
		(
			"java",
			"最後の文の行末コメントを其の文の行末に保ち，補った末尾の返戻を続ける（整形仕様 6.6, 8.5.3）",
			"class A {\n\tvoid m() {\n\t\tx(); // c2\n\t}\n}\n",
			"class A {\n\tvoid m() {\n\t\tx(); // c2\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"最後の文の行末コメントを補った末尾の返戻の行末へ移した候補（補った返戻はアンカーの対応先でない，整形仕様 6.6, 8.5.3）",
			"class A {\n\tvoid m() {\n\t\tx(); // c2\n\t}\n}\n",
			"class A {\n\tvoid m() {\n\t\tx();\n\t\treturn; // c2\n\t}\n}\n",
			False
		),
		(
			"c",
			"最後の文の行末コメントを補った末尾の返戻の行末へ移した候補（整形仕様 6.6, 8.5.3）",
			"void f(void) {\n\tHalt(); // only\n}\n",
			"void f(void) {\n\tHalt();\n\treturn; // only\n}\n",
			False
		),
		(
			"c",
			"文の後のドキュメントの記法から変えた行末の通常コメントを，次の文の行末へ移した候補（整形仕様 8.1.2, 8.5.3）",
			"void f(void) {\n\tint d = 0;\n\td = 1; /**< E x. n. */\n\tuse(d);\n}\n",
			"void f(void) {\n\tint d = 0;\n\td = 1;\n\tuse(d); // E x // n\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の後のドキュメントの記法から変えた行末の通常コメントを，前の文の行末へ移した候補（整形仕様 8.1.2, 8.5.3）",
			"void f(void) {\n\tint d = 0;\n\td = 1; /**< E x. n. */\n\tuse(d);\n}\n",
			"void f(void) {\n\tint d = 0; // E x // n\n\td = 1;\n\tuse(d);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"文の後のドキュメントの記法から変えた行末の通常コメントを，関数の見出の行末へ移した候補（整形仕様 8.1.2, 8.5.3）",
			"int f() {\n\tB(); /** First. Second. */\n\treturn 1;\n}\n",
			"int f() { // First // Second\n\tB();\n\treturn 1;\n}\n",
			False
		),
		(
			"cpp",
			"文の後のドキュメントの記法から変えた行末の通常コメントを，入力に在る次の返戻の行末へ移した候補（整形仕様 8.1.2, 8.5.3）",
			"int f() {\n\tB(); /** First. Second. */\n\treturn 1;\n}\n",
			"int f() {\n\tB();\n\treturn 1; // First // Second\n}\n",
			False
		),
		(
			"java",
			"分割した宣言の行末コメントを，最後の宣言子の宣言の行末に置く（整形仕様 6.7, 8.2）",
			"class A {\n\tvoid m() {\n\t\tint q = 2, r = 3; // c4\n\t}\n}\n",
			"class A {\n\tvoid m() {\n\t\tint q = 2;\n\t\tint r = 3; // c4\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"分割した宣言の行末コメントを，最初の宣言子の宣言の行末へ移した候補（整形仕様 6.7, 8.2）",
			"class A {\n\tvoid m() {\n\t\tint q = 2, r = 3; // c4\n\t}\n}\n",
			"class A {\n\tvoid m() {\n\t\tint q = 2; // c4\n\t\tint r = 3;\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"除いた空の宣言の後の行末コメントを，前の閉じの行末に置く（整形仕様 8.2）",
			"namespace a {\nvoid f() {}\n}; // namespace a\n\nint x;\n",
			"namespace a {\nvoid f() {}\n} // namespace a\n\nint x;\n",
			True
		),
		(
			"cpp",
			"除いた空の宣言の後の行末コメントを，次の宣言の行末へ移した候補（整形仕様 8.2, 8.5.3）",
			"namespace a {\nvoid f() {}\n}; // namespace a\n\nint x;\n",
			"namespace a {\nvoid f() {}\n}\n\nint x; // namespace a\n",
			False
		),
		(
			"swift",
			"行形式の記号に `*` が接して入力のパーサーが演算子と読む行末コメントを，被演算子の後の行末に置く（整形仕様 8.1.1, 8.5.3）",
			"let y = 1\nlet z = y +//* c\n\t1\nlet w = 1\n",
			"let y = 1\nlet z = y + 1 // * c\nlet w = 1\n",
			True
		),
		(
			"swift",
			"行形式の記号に `*` が接して入力のパーサーが演算子と読む行末コメントを除いた候補",
			"let y = 1\nlet z = y +//* c\n\t1\nlet w = 1\n",
			"let y = 1\nlet z = y + 1\nlet w = 1\n",
			False
		),
		(
			"swift",
			"行形式の記号に `*` が接して入力のパーサーが演算子と読む行末コメントを，次の文の行末へ移した候補",
			"let y = 1\nlet z = y +//* c\n\t1\nlet w = 1\n",
			"let y = 1\nlet z = y + 1\nlet w = 1 // * c\n",
			False
		),
		(
			"swift",
			"行形式の記号に `*` が接して入力のパーサーが演算子と読む行末コメントを，前の文の行末へ移した候補",
			"let y = 1\nlet z = y +//* c\n\t1\nlet w = 1\n",
			"let y = 1 // * c\nlet z = y + 1\nlet w = 1\n",
			False
		),
		(
			"swift",
			"演算子に接したネストしたブロックコメントを，元の隙間へ空白と共に置く（整形仕様 8.5.3）",
			"let s = y +/* p /* n */ q */1\nlet t = s\n",
			"let s = y + /* p /* n */ q */ 1\nlet t = s\n",
			True
		),
		("swift", "演算子に接したネストしたブロックコメントを除いた候補", "let s = y +/* p /* n */ q */1\nlet t = s\n", "let s = y + 1\nlet t = s\n", False),
		(
			"c",
			"前処理の指示の行末コメントを其の指示の行末に保つ（整形仕様 8.1.1, 8.5.3）",
			"#define X 1 // keep\nint y = X;\n",
			"#define X 1 // keep\n\nint y = X;\n",
			True
		),
		(
			"c",
			"前処理の指示の行末コメントを次のコードの行末へ移した候補（整形仕様 8.1.1, 8.5.3）",
			"#define X 1 // keep\nint y = X;\n",
			"#define X 1\n\nint y = X; // keep\n",
			False
		),
		(
			"c",
			"条件の指示の行末コメントを対の終わりの指示の行末へ移した候補（整形仕様 8.1.1, 8.5.3）",
			"#if A // tail\nint a;\n#endif\n",
			"#if A\n\nint a;\n\n#endif // tail\n",
			False
		),
		(
			"c",
			"波括弧を除いた本体の閉じの後の行末コメントを，其の構文の末尾（本体の文の行末）に置く（整形仕様 6.5, 8.1.1）",
			"void f(int a) {\n\tif (a) {\n\t\tg();\n\t} // c\n\telse {\n\t\th();\n\t\ti();\n\t}\n}\n",
			"void f(int a) {\n\tif(a) g(); // c\n\telse {\n\t\th();\n\t\ti();\n\t}\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"波括弧を除いた本体の閉じの後の行末コメントを，続く節の見出の行末へ移した候補（整形仕様 8.1.1, 8.5.3）",
			"void f(int a) {\n\tif (a) {\n\t\tg();\n\t} // c\n\telse {\n\t\th();\n\t\ti();\n\t}\n}\n",
			"void f(int a) {\n\tif(a) g();\n\telse { // c\n\t\th();\n\t\ti();\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"go",
			"行末を複数行の生文字列の中に置けない行末コメントを，其の文字列の終わる行の行末に置く（整形仕様 8.5.4, 8.6）",
			"package p\n\nvar s = // note\n\t`a\nb`\n\nvar t = 1\n",
			"package p\n\nvar s = `a\nb` // note\n\nvar t = 1\n",
			True
		),
		(
			"go",
			"行末を複数行の生文字列の中に置けない行末コメントを，次の宣言の行末へ移した候補（整形仕様 8.5.3, 8.6）",
			"package p\n\nvar s = // note\n\t`a\nb`\n\nvar t = 1\n",
			"package p\n\nvar s = `a\nb`\n\nvar t = 1 // note\n",
			False
		),
		(
			"javascript",
			"分割した宣言の頭の後の行末コメントを，最初の宣言子の宣言の行末に置く（整形仕様 6.7, 8.2）",
			"let // e\nv = 1, w = 2;\nv++;\nw++;\n",
			"let v = 1; // e\nlet w = 2;\n\n++v;\n++w;\n",
			True
		),
		(
			"javascript",
			"分割した宣言の頭の後の行末コメントを，次の宣言子の宣言の行末へ移した候補（整形仕様 6.7, 8.2）",
			"let // e\nv = 1, w = 2;\nv++;\nw++;\n",
			"let v = 1;\nlet w = 2; // e\n\n++v;\n++w;\n",
			False
		),
		(
			"javascript",
			"行末を複数行の囲みのコメントの中に置けない行末コメントを，其のコメントの終わる行の行末に置く（整形仕様 8.5.3, 8.6）",
			"class A {\n\tstatic // s\n\ty = 1 /* c\n\t *\n\t * d */ + 2\n}\nf(A)\n",
			"class A {\n\tstatic y = 1 /* c\n\t * d */ + 2; // s\n}\n\nf(A);\n",
			True
		),
		(
			"javascript",
			"行末コメントを後の文中の囲みのコメントの中へ入れた候補（積んだ記号は行末コメントの段落の規定で，文中の囲みの ` // ` は本文，整形仕様 8.5.3, 8.5.5）",
			"class A {\n\tstatic // s\n\ty = 1 /* c\n\t *\n\t * d */ + 2\n}\nf(A)\n",
			"class A {\n\tstatic y = 1 /* c // s\n\t * d */ + 2;\n}\n\nf(A);\n",
			False
		),
		(
			"kotlin",
			"同期するドキュメントの在る型の見出の中の文中コメント（終端の後に同じ行のコードが続く物）を文中に保つ（独立コメントだけを統合する，整形仕様 8.1.1, 8.4.5）",
			"/**\n * 木\n * @param K 鍵\n */\nclass T<K> : B<K>\n/* a // b */ {\n\tval r: Int = 0\n}\n",
			"/**\n * 木\n * @param K 鍵\n */\nclass T<K> : B<K> /* a // b */ {\n\tval r: Int = 0\n}\n",
			True
		),
		(
			"kotlin",
			"同期するドキュメントの在る型の見出の中の文中コメントを除いた候補（整形仕様 8.6）",
			"/**\n * 木\n * @param K 鍵\n */\nclass T<K> : B<K>\n/* a // b */ {\n\tval r: Int = 0\n}\n",
			"/**\n * 木\n * @param K 鍵\n */\nclass T<K> : B<K> {\n\tval r: Int = 0\n}\n",
			False
		),
		(
			"kotlin",
			"本体の末尾の独立コメントを，閉じの行の深さで閉じの前に置く（独立した行のコメントの錨は後続の文，整形仕様 8.5.4）",
			"class T {\n\tprivate var root: Int = 0\n\n\t// --- Cloning ---\n\t/*\n\tfun clone(): Any {\n\t\tval c = 1 // Basic shallow clone\n\t\treturn c\n\t}\n\t*/\n\n\t// --- Serialization ---\n}\n",
			"class T {\n\tprivate var root: Int = 0\n// --- Cloning ---\n// fun clone(): Any {\n// val c = 1 // Basic shallow clone\n// return c\n// }\n// --- Serialization ---\n}\n",
			True
		),
		(
			"kotlin",
			"本体の末尾の独立コメントを，型の前へ移した候補（整形仕様 8.5.4）",
			"class T {\n\tprivate var root: Int = 0\n\n\t// --- Cloning ---\n\t/*\n\tfun clone(): Any {\n\t\tval c = 1 // Basic shallow clone\n\t\treturn c\n\t}\n\t*/\n\n\t// --- Serialization ---\n}\n",
			"// --- Serialization ---\nclass T {\n\tprivate var root: Int = 0\n// --- Cloning ---\n// fun clone(): Any {\n// val c = 1 // Basic shallow clone\n// return c\n// }\n}\n",
			False
		),
		(
			"kotlin",
			"本体の中だけの独立コメントを，閉じ括弧で始まる後続のコード行の前に置く（独立した行のコメントの錨は後続の文，整形仕様 8.2, 8.5.4）",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int,\n) : B() {\n\t// c\n}\n",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int\n// c\n) : B() {}\n",
			True
		),
		(
			"kotlin",
			"本体の中だけの独立コメントを，後続のコード行でないクラスの前へ移した候補（整形仕様 8.2, 8.5.4）",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int,\n) : B() {\n\t// c\n}\n",
			"// c\nopen class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int\n) : B() {}\n",
			False
		),
		(
			"kotlin",
			"本体の中だけの独立コメントを，仮引数の間へ移した候補（整形仕様 8.2, 8.5.4）",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int,\n) : B() {\n\t// c\n}\n",
			"open class T(\n\tcorePoolSize: Int,\n\t// c\n\tmaximumPoolSize: Int\n) : B() {}\n",
			False
		),
		(
			"kotlin",
			"本体の中だけの独立コメントを，クラスの後へ移した候補（整形仕様 8.2, 8.5.4）",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int,\n) : B() {\n\t// c\n}\n",
			"open class T(\n\tcorePoolSize: Int,\n\tmaximumPoolSize: Int\n) : B() {}\n// c\n",
			False
		),
		(
			"java",
			"メンバーでない静的初期化子（JLS 8.2）に付いたドキュメントの記法を通常コメントとして扱う（整形仕様 8.1.2）",
			"class A {\n\t/** doc */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			"class A {\n\t// doc\n\tstatic {\n\t\tx();\n\t}\n}\n",
			True
		),
		(
			"java",
			"メンバーでない静的初期化子に付いたドキュメントの記法を除いた候補",
			"class A {\n\t/** doc */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			"class A {\n\tstatic {\n\t\tx();\n\t}\n}\n",
			False
		),
		(
			"java",
			"メンバーでない静的初期化子に付いたドキュメントの記法を本体の中へ移した候補",
			"class A {\n\t/** doc */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			"class A {\n\tstatic {\n\t\t// doc\n\t\tx();\n\t}\n}\n",
			False
		),
		(
			"java",
			"メンバーでない実体の初期化子（JLS 8.2）に付いたドキュメントの記法を通常コメントとして扱う（整形仕様 8.1.2）",
			"class A {\n\t/** doc */\n\t{\n\t\tx();\n\t}\n}\n",
			"class A {\n\t// doc\n\t{\n\t\tx();\n\t}\n}\n",
			True
		),
		(
			"java",
			"メンバーでない実体の初期化子に付いたドキュメントの記法を除いた候補",
			"class A {\n\t/** doc */\n\t{\n\t\tx();\n\t}\n}\n",
			"class A {\n\t{\n\t\tx();\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"文法がメンバーとする静的ブロックに付いたドキュメントの記法を保つ（整形仕様 8.1.2, 8.5.2）",
			"class A {\n\t/** doc */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			"class A {\n\t/**\n\t * doc\n\t */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			True
		),
		(
			"javascript",
			"文法がメンバーとする静的ブロックに付いたドキュメントを通常コメントへ変えた候補",
			"class A {\n\t/** doc */\n\tstatic {\n\t\tx();\n\t}\n}\n",
			"class A {\n\t// doc\n\tstatic {\n\t\tx();\n\t}\n}\n",
			False
		),
		(
			"c",
			"同じ行の前にコメントだけが在る行形式のコメント（独立コメント）の ` // ` を本文として保つ（整形仕様 8.1.1, 8.5.5）",
			"void f(void) {\n\t/* a */ // b // c\n\tx();\n}\n",
			"/**\n *\n */\nvoid f() {\n\t// a\n\t// b // c\n\tx();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"同じ行の前にコメントだけが在る独立した行形式のコメントを，本文の ` // ` で２行へ分けた候補（整形仕様 8.1.1, 8.5.5）",
			"void f(void) {\n\t/* a */ // b // c\n\tx();\n}\n",
			"/**\n *\n */\nvoid f() {\n\t// a\n\t// b\n\t// c\n\tx();\n\treturn;\n}\n",
			False
		),
		(
			"kotlin",
			"同じ行の前にコメントだけが在る行形式のコメント（独立コメント）の ` // ` を本文として保つ（整形仕様 8.1.1, 8.5.5）",
			"fun f() {\n\t/* a */ // b // c\n\tx()\n}\n",
			"/**\n *\n */\nfun f() {\n\t// a\n\t// b // c\n\tx()\n\treturn\n}\n",
			True
		),
		(
			"kotlin",
			"同じ行の前にコメントだけが在る独立した行形式のコメントを，本文の ` // ` で２行へ分けた候補（整形仕様 8.1.1, 8.5.5）",
			"fun f() {\n\t/* a */ // b // c\n\tx()\n}\n",
			"/**\n *\n */\nfun f() {\n\t// a\n\t// b\n\t// c\n\tx()\n\treturn\n}\n",
			False
		),
		("c", "前処理の指示の行末コメントを同じ指示の行末に保つ（整形仕様 8.5.3）", "#define A 1 // note\nint x;\n", "#define A 1 // note\n\nint x;\n", True),
		(
			"c",
			"前処理の指示の行末コメントを指示の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"#define A 1 // note\nint x;\n",
			"// note\n#define A 1\n\nint x;\n",
			False
		),
		(
			"c",
			"行連結した前処理の指示の行末コメントを指示の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"#define A(x) \\\n\t(x) // c\nint y;\n",
			"// c\n#define A(x) (x)\n\nint y;\n",
			False
		),
		(
			"c",
			"行連結した前処理の指示の文中コメントを指示の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"#define A(x) \\\n\t(x) /* c */ \\\n\t+ 1\nint y;\n",
			"/* c */\n#define A(x) (x) + 1\n\nint y;\n",
			False
		),
		("c", "演算子の後の行末コメントを，アンカーに対応するコードの在る行の行末へ置く（整形仕様 8.1.1, 8.5.3）", "int z = y + // c\n\t1;\n", "int z = y + 1; // c\n", True),
		("c", "演算子の後の行末コメントを文中の囲みへ変えた候補（種別の変更，整形仕様 8.2, 8.5.3, 8.6）", "int z = y + // c\n\t1;\n", "int z = y + /* c */ 1;\n", False),
		(
			"c",
			"文の後の行末コメントを，次の文の前の文中の囲みへ変えた候補（種別の変更，整形仕様 8.2, 8.5.3, 8.6）",
			"int z = 1; // c\nint w = 2;\n",
			"int z = 1; /* c */ int w = 2;\n",
			False
		),
		(
			"swift",
			"パーサーが演算子と読む `//*` の後の行末コメントを文中の囲みへ変えた候補（種別の変更，整形仕様 8.2, 8.5.3, 8.6）",
			"let y = 1\nlet z = y +//* c\n\t1\nlet w = 1\n",
			"let y = 1\nlet z = y + /* * c */ 1\nlet w = 1\n",
			False
		),
		(
			"kotlin",
			"見出の中の文中コメントを同じトークンの境界に保つ（整形仕様 8.1.1, 8.5.3）",
			"class A : B /* c */ {\n\tval x = 1\n}\n",
			"class A : B /* c */ {\n\tval x = 1\n}\n",
			True
		),
		(
			"kotlin",
			"見出の中の文中コメントを独立行へ置き，`{` を次の行へ移した候補（種別の変更，整形仕様 8.2, 8.5.3, 8.6）",
			"class A : B /* c */ {\n\tval x = 1\n}\n",
			"class A : B\n/* c */\n{\n\tval x = 1\n}\n",
			False
		),
		(
			"c",
			"ネストした `if` の最も内側の行末コメントを其の文の行末に保つ（整形仕様 8.5.3）",
			"void f(int a) {\n\tif (a > 0) {\n\t\tif (a > 1) {\n\t\t\tg(); // c\n\t\t}\n\t}\n}\n",
			"/**\n *\n * @param a\n */\nvoid f(int a) {\n\tif (a > 0) {\n\t\tif (a > 1) {\n\t\t\tg(); // c\n\t\t}\n\t}\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"ネストした `if` の最も内側の独立コメントを外側の `if` の本体へ移した候補（整形仕様 8.2, 8.5.4）",
			"void f(int a) {\n\tif (a > 0) {\n\t\tif (a > 1) {\n\t\t\t// c\n\t\t\tg();\n\t\t}\n\t\th();\n\t}\n}\n",
			"/**\n *\n * @param a\n */\nvoid f(int a) {\n\tif (a > 0) {\n\t\tif (a > 1) {\n\t\t\tg();\n\t\t}\n\t\t// c\n\t\th();\n\t}\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"前の行から続く囲みの終わりの後の行形式のコメント（独立コメント）の ` // ` を本文として保つ（整形仕様 8.1.1, 8.5.5）",
			"void f(void) {\n\t/* a\n\t b */ // c // d\n\tx();\n}\n",
			"/**\n *\n */\nvoid f() {\n\t// a\n\t// b\n\t// c // d\n\tx();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"前の行から続く囲みの終わりの後の独立した行形式のコメントを，本文の ` // ` で２行へ分けた候補（整形仕様 8.1.1, 8.5.5）",
			"void f(void) {\n\t/* a\n\t b */ // c // d\n\tx();\n}\n",
			"/**\n *\n */\nvoid f() {\n\t// a\n\t// b\n\t// c\n\t// d\n\tx();\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の区切の後の文中コメントを，次の文の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"void f(void) {\n\tx(); /* c */ y();\n}\n",
			"/**\n *\n */\nvoid f() {\n\tx();\n\t// c\n\ty();\n\treturn;\n}\n",
			False
		),
		(
			"swift",
			"文の区切の後の文中コメントを，次の文の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"func f() {\n\tvar x = 1; /* c */ x = 2\n\tprint(x)\n}\n",
			"/**\n *\n */\nfunc f() {\n\tvar x = 1\n\t// c\n\tx = 2\n\tprint(x)\n\treturn\n}\n",
			False
		),
		# 区切の後の文中コメントの後に別のコメントが在る物
		(
			"c",
			"文の区切の後に続く２つの文中コメントを，次の文の前に保つ（整形仕様 8.1.1, 8.5.3）",
			"void f(void) {\n\tx(); /* c */ /* d */ y();\n}\n",
			"/**\n *\n */\nvoid f() {\n\tx();\n\t/* c */ /* d */ y();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"文の区切の後の文中コメントを，後に別の文中コメントが在る儘，次の文の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"void f(void) {\n\tx(); /* c */ /* d */ y();\n}\n",
			"/**\n *\n */\nvoid f() {\n\tx();\n\t// c\n\t/* d */ y();\n\treturn;\n}\n",
			False
		),
		(
			"swift",
			"文の区切の後の文中コメントを，後に別の文中コメントが在る儘，次の文の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"func f() {\n\tvar x = 1; /* c */ /* d */ x = 2\n\tprint(x)\n}\n",
			"/**\n *\n */\nfunc f() {\n\tvar x = 1\n\t// c\n\t/* d */ x = 2\n\tprint(x)\n\treturn\n}\n",
			False
		),
		# 連結した指示の継続行の始まりの文中コメント
		(
			"c",
			"連結した指示の継続行の始まりの文中コメントを，指示の同じトークンの境界に保つ（整形仕様 8.5.3）",
			"#define A(x) \\\n\t/* c */ (x) + 1\nint y;\n",
			"#define A(x) /* c */ (x) + 1\n\nint y;\n",
			True
		),
		(
			"c",
			"連結した指示の継続行の始まりの文中コメントを，指示の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"#define A(x) \\\n\t/* c */ (x) + 1\nint y;\n",
			"/* c */\n#define A(x) (x) + 1\n\nint y;\n",
			False
		),
		(
			"c",
			"連結した指示の途中の継続行の始まりの文中コメントを，指示の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"#define A(x) \\\n\t(x) + \\\n\t/* c */ 1\nint y;\n",
			"/* c */\n#define A(x) (x) + 1\n\nint y;\n",
			False
		),
		(
			"c",
			"連結した指示の物理行で独立のコメントを，独立行の種別を保って指示の前の行へ置く（整形仕様 8.5.4, 8.6）",
			"#define Y 1 \\\n/* c */ \\\n+ 2\nint y;\n",
			"// c\n#define Y 1 + 2\n\nint y;\n",
			True
		),
		# 後のトークンが消えた文中コメント
		(
			"c",
			"括弧の閉じの前の文中コメントを，括弧を除いた後の区切の前に置く（整形仕様 8.5.3, 8.6）",
			"void f(int a) {\n\tint x;\n\tx = (a /* c */);\n\tg(x);\n}\n",
			"/**\n *\n * @param a\n */\nvoid f(int a) {\n\tint x;\n\tx = a /* c */;\n\tg(x);\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"括弧の閉じの前の文中コメントを，括弧を除いた文の前の独立行へ移した候補（種別の変更，整形仕様 8.5.3, 8.6）",
			"void f(int a) {\n\tint x;\n\tx = (a /* c */);\n\tg(x);\n}\n",
			"/**\n *\n * @param a\n */\nvoid f(int a) {\n\tint x;\n\t// c\n\tx = a;\n\tg(x);\n\treturn;\n}\n",
			False
		),
		# 同じ隙間の文中コメントの順
		(
			"c",
			"実引数の間の同じ隙間の２つの文中コメントを原文の順に保つ（整形仕様 8.2, 8.5.5）",
			"int x = g(a, /* c */ /* d */ b);\n",
			"int x = g(a, /* c */ /* d */ b);\n",
			True
		),
		(
			"c",
			"実引数の間の同じ隙間の２つの文中コメントの順を入れ替えた候補（整形仕様 8.2, 8.6）",
			"int x = g(a, /* c */ /* d */ b);\n",
			"int x = g(a, /* d */ /* c */ b);\n",
			False
		),
		(
			"kotlin",
			"文の区切の後の同じ隙間の２つの文中コメントの順を入れ替えた候補（整形仕様 8.2, 8.6）",
			"fun f() {\n\tval x = 1; /* c */ /* d */ g(x)\n}\n",
			"/**\n *\n */\nfun f() {\n\tval x = 1\n\t/* d */ /* c */ g(x)\n\treturn\n}\n",
			False
		),
		# PHP の閉タグは PHP の木の事実
		("c", "本文に `?>` を持つ文中コメントを除いた候補（PHP でない言語の `?>` は本文，整形仕様 8.6）", "int x = g(a, /* x ?> y */ b);\n", "int x = g(a, b);\n", False),
		(
			"csharp",
			"`?>` の前の文中コメントを除いた候補（PHP でない言語の `?` `>` はコード，整形仕様 8.1.1, 8.6）",
			"List<int /* c */?> x = null;\n",
			"List<int?> x = null;\n",
			False
		),
		(
			"csharp",
			"`?>` の前の文中コメントを同じトークンの境界に保つ（整形仕様 8.5.3）",
			"List<int /* c */?> x = null;\n",
			"List<int /* c */ ?> x = null;\n",
			True
		),
		(
			"php",
			"閉タグの前の行末コメントを，同じ行に閉タグの在る行末に保つ（整形仕様 8.1.1, 8.6 の PHP の地の文）",
			"<?php\nf(); // c ?>\ntext\n",
			"<?php\nf(); // c ?>\ntext\n",
			True
		),
		# 文中コメントを文の外へ移した物は処理系に依らず拒む
		(
			"swift",
			"実引数の間の文中コメントを，次の文の前へ移した候補（文の外は同じ構文の中でない，整形仕様 8.5.3, 8.6）",
			"let z = g(a, /* c */ b)\nprint(z)\n",
			"let z = g(a, b)\n/* c */ print(z)\n",
			False
		),
		(
			"swift",
			"実引数の間の文中コメントを同じトークンの境界に保つ（整形仕様 8.5.3）",
			"let z = g(a, /* c */ b)\nprint(z)\n",
			"let z = g(a, /* c */ b)\nprint(z)\n",
			True
		),
		# 行連結のバックスラッシュはトークンでも区切でもない
		(
			"c",
			"行連結の前の文中コメントを，連結の後の次の文の前の同じ境界に保つ（整形仕様 5.2, 8.1.1, 8.5.3）",
			"void f(void) {\n\tx(); /* c */ \\\n\ty();\n}\n",
			"void f(void) {\n\tx();\n\t/* c */ y();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"行連結の前の文中コメントを独立行へ移した候補（行連結は区切でなく種別の変更，整形仕様 5.2, 8.5.3, 8.6）",
			"void f(void) {\n\tx(); /* c */ \\\n\ty();\n}\n",
			"void f(void) {\n\tx();\n\t// c\n\ty();\n\treturn;\n}\n",
			False
		),
		# 行コメントの後に積むと本文の一部がコードとして読まれる行末コメントだけを除ける
		(
			"php",
			"波括弧の除去で行コメントの後に積む，本文を `?>` が終える行末コメントを除く（整形仕様 8.5.5, 8.6 の行コメントの後の複数行コメント）",
			"<?php\nif ($a) {\n\techo \"A\"; # a\n} /* x ?> y */\necho \"B\";\n",
			"<?php\n\nif($a) echo \"A\"; // a\n\necho \"B\";\n",
			True
		),
		(
			"php",
			"波括弧を保ち行コメントの後に積まない，本文に `?>` を持つ行末コメントを除いた候補（整形仕様 8.6）",
			"<?php\nif ($a) {\n\techo \"A\"; # a\n} /* x ?> y */\necho \"B\";\n",
			"<?php\n\nif($a) {\n\techo \"A\"; // a\n}\n\necho \"B\";\n",
			False
		),
		(
			"php",
			"行の結合で行コメントの後に積む，本文を `?>` が終える行末コメントを除く（整形仕様 8.5.5, 8.6）",
			"<p><?php echo max(1, // a\n2); /* x ?> y */ ?></p>\n",
			"<p><?php echo max(1, 2); // a ?></p>\n",
			True
		),
		(
			"php",
			"前に行コメントの無い，本文に `?>` を持つ行末コメントを除いた候補（囲形式で残る，整形仕様 8.5.2, 8.6）",
			"<?php\nfunction f() {\n\tg(); /* x ?> y */\n\th();\n}\n",
			"<?php\n\nfunction f() {\n\tg();\n\th();\n\treturn;\n}\n",
			False
		),
		(
			"php",
			"行コメントの後に積める行末コメントを除いた候補（整形仕様 8.5.5, 8.6）",
			"<?php\nif ($a) {\n\techo \"A\"; # a\n} /* b */\necho \"B\";\n",
			"<?php\n\nif($a) echo \"A\"; // a\n\necho \"B\";\n",
			False
		),
		(
			"php",
			"行コメントの後に積める行末コメントを積む（整形仕様 8.5.5）",
			"<?php\nif ($a) {\n\techo \"A\"; # a\n} /* b */\necho \"B\";\n",
			"<?php\n\nif($a) echo \"A\"; // a // b\n\necho \"B\";\n",
			True
		),
		(
			"c",
			"論理行毎に行コメントの後に積める複数行の囲みの行末コメントを除いた候補（整形仕様 8.5.5, 8.6）",
			"void f(int a) {\n\tif (a) {\n\t\tg(); // a\n\t} /* b\n\tc */\n}\n",
			"void f(int a) {\n\tif(a) g(); // a\n\treturn;\n}\n",
			False
		),
		(
			"php",
			"終えた文と閉タグの間の行末コメントを除いた候補（比較用の読み直しが閉タグの前に空文を作らない，整形仕様 8.1.1, 8.6 の PHP の地の文）",
			"<?php\nfunction f() {\n\tg(); /* c */ ?>\n<p>t</p>\n<?php\n}\n",
			"<?php\n\nfunction f() {\n\tg();\n\t?>\n<p>t</p>\n<?php return;\n}\n",
			False
		),
		(
			"php",
			"区切の無い閉タグの前の行末コメントを除いた候補（整形仕様 8.6 の PHP の地の文）",
			"<?php\ng() /* c */ ?>\n<p>t</p>\n",
			"<?php\n\ng();\n?>\n<p>t</p>\n",
			False
		),
		# 定義の続かないドキュメントは通常コメントで，後続のコード行（閉括弧）の深さに置く
		(
			"kotlin",
			"本体の末尾の定義の続かない KDoc を，閉じ括弧の前の通常コメントにする（整形仕様 8.1.2, 8.4.3, 8.5.4）",
			"class A {\n\tfun f() {}\n\n\t/**\n\t * Tries.\n\t */\n}\n",
			"class A {\n\tfun f() {}\n// Tries\n}\n",
			True
		),
		(
			"kotlin",
			"本体の末尾の定義の続かない KDoc を閉じ括弧の後へ移した候補（整形仕様 8.5.4）",
			"class A {\n\tfun f() {}\n\n\t/**\n\t * Tries.\n\t */\n}\n",
			"class A {\n\tfun f() {}\n}\n// Tries\n",
			False
		),
		(
			"kotlin",
			"メンバーの続く KDoc を通常コメントへ変えた候補（整形仕様 8.1.2, 8.4.3）",
			"class A {\n\t/**\n\t * Tries.\n\t */\n\tfun g() {}\n}\n",
			"class A {\n\t// Tries\n\tfun g() {}\n}\n",
			False
		),
		# 独立コメントの ` // ` は本文
		(
			"kotlin",
			"定義の前の囲みの独立コメントを行形式にし，本文の ` // ` を保つ（整形仕様 8.5.2, 8.5.5）",
			"/**\n * Doc.\n */\n/*fun purge() {\n    tryTerminate() // In case\n}*/\nval poolSize: Int = 1\n",
			"/**\n * Doc\n */\n// fun purge() {\n// tryTerminate() // In case\n// }\nval poolSize: Int = 1\n",
			True
		),
		(
			"kotlin",
			"定義の前の囲みの独立コメントの本文の ` // ` の後を除いた候補（整形仕様 8.3）",
			"/**\n * Doc.\n */\n/*fun purge() {\n    tryTerminate() // In case\n}*/\nval poolSize: Int = 1\n",
			"/**\n * Doc\n */\n// fun purge() {\n// tryTerminate()\n// }\nval poolSize: Int = 1\n",
			False
		),
		# 文の外の区切の後の文中コメント
		(
			"go",
			"除いた区切の後の文中コメントを，区切が終えた文の直前へ置く（整形仕様 8.5.3）",
			"package a\n\nfunc e() { gamma(); zeta = 1; /* eta */ }\n",
			"package a\n\nfunc e() {\n\tgamma()\n\t/* eta */ zeta = 1\n\treturn\n}\n",
			True
		),
		(
			"go",
			"除いた区切の後の文中コメントを，前の別の文へ移した候補",
			"package a\n\nfunc e() { gamma(); zeta = 1; /* eta */ }\n",
			"package a\n\nfunc e() {\n\t/* eta */ gamma()\n\tzeta = 1\n\treturn\n}\n",
			False
		),
		(
			"go",
			"除いた区切の後の，次の文の前の文中コメントを前の文の前へ移した候補（整形仕様 8.1.1）",
			"package a\n\nfunc e() { gamma(); /* eta */ zeta = 1 }\n",
			"package a\n\nfunc e() {\n\t/* eta */ gamma()\n\tzeta = 1\n\treturn\n}\n",
			False
		),
		# ECMAScript の文・メンバーを終えない改行の間の行末コメントと，括弧の中で続けた行末コメント
		(
			"javascript",
			"`let` の後の改行の間の行末コメントを宣言の行末へ置く（整形仕様 5.2, 8.5.3）",
			"function f() { let // a\nx = 1 /* b */ }\n",
			"function f() {\n\tconst x = 1 /* b */; // a\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"`let` の後の改行の間の行末コメントを次の文の行末へ移した候補",
			"function f() { let // a\nx = 1 /* b */ }\n",
			"function f() {\n\tconst x = 1 /* b */;\n\treturn; // a\n}\n",
			False
		),
		(
			"javascript",
			"`static` の後の改行の間の行末コメントをメンバーの行末へ置く（整形仕様 5.2, 8.5.3）",
			"class E { static // a\nx = 1 /* b */ }\n",
			"class E {\n\tstatic x = 1 /* b */; // a\n}\n",
			True
		),
		(
			"javascript",
			"`static` の後の改行の間の行末コメントを本体の閉じの行末へ移した候補",
			"class E { static // a\nx = 1 /* b */ }\n",
			"class E {\n\tstatic x = 1 /* b */;\n} // a\n",
			False
		),
		(
			"javascript",
			"`async` の関数の `await` の後の改行の間の行末コメントを文の行末へ置く（整形仕様 5.2, 8.5.3）",
			"async function f() { let // a\ny = 1; await // b\nx /* c */ }\n",
			"async function f() {\n\tconst y = 1; // a\n\tawait x /* c */; // b\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"`async` の関数の `await` の後の改行の間の行末コメントを除いた候補",
			"async function f() { let // a\ny = 1; await // b\nx /* c */ }\n",
			"async function f() {\n\tconst y = 1; // a\n\tawait x /* c */;\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"公開の指定子の並びの後の改行の除去と，読込元の後の `with` 文（整形仕様 5.2）",
			"export { b }\nfrom \"n\";\nexport { h } from \"s\"\nwith(i) j();\n",
			"export { b } from \"n\";\nexport { h } from \"s\";\n\nwith(i) j();\n",
			True
		),
		(
			"javascript",
			"読込元の後の `with` 文を除いた候補",
			"export { b }\nfrom \"n\";\nexport { h } from \"s\"\nwith(i) j();\n",
			"export { b } from \"n\";\nexport { h } from \"s\";\n\nj();\n",
			False
		),
		(
			"javascript",
			"括弧・クォートの中で始まる行末コメントの記号を本文の字として続ける（整形仕様 8.5.5，規約 12.6）",
			"f(a, // '{ b. c\nd // }' e. f\n);\n",
			"f(a, d); // '{b c //}' e // f\n",
			True
		),
		("javascript", "括弧・クォートの中で続けた行末コメントの本文の語を除いた候補", "f(a, // '{ b. c\nd // }' e. f\n);\n", "f(a, d); // '{b //}' e // f\n", False),
		# 上位型の委譲の式の最上位に続く波括弧は宣言の本体
		(
			"kotlin",
			"上位型の委譲の式を包む括弧の除去と，続く宣言の本体（規約 9.3，整形仕様 6.4.3）",
			"class A(b: C) : Box by (b + d) {\nfun f() = 1\ncompanion object : Box by (b + d) { fun g() = 2 }\n}\n",
			"class A(b: C) : Box by b + d {\n\tfun f() = 1\n\n\tcompanion object : Box by b + d {\n\t\tfun g() = 2\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"上位型の委譲の式の末尾のラムダを宣言の本体へ変えた候補",
			"class A(b: C) : Box by (b + d { 1 })\n",
			"class A(b: C) : Box by b + d {\n\t1\n}\n",
			False
		),
		(
			"kotlin",
			"上位型の委譲の式の後の本体の値を変えた候補",
			"class A(b: C) : Box by (b + d) {\nfun f() = 1\n}\n",
			"class A(b: C) : Box by b + d {\n\tfun f() = 2\n}\n",
			False
		),
		(
			"kotlin",
			"上位型の委譲の式の被演算子を変えた候補",
			"class A(b: C) : Box by (b + d) {\nfun f() = 1\n}\n",
			"class A(b: C) : Box by b + c {\n\tfun f() = 1\n}\n",
			False
		),
		# 代入先の受手の冗長な括弧
		("kotlin", "代入先全体を包むメンバー参照の括弧の除去（規約 9.3，整形仕様 6.4.3）", "fun f(p: P) {\n\t(p.r) = 3\n}\n", "fun f(p: P) {\n\tp.r = 3\n}\n", True),
		(
			"kotlin",
			"代入先の受手を包むメンバー参照の括弧の除去（規約 9.3，整形仕様 6.4.3）",
			"fun f(a: A) {\n\t(a.b).c = 1\n}\n",
			"fun f(a: A) {\n\ta.b.c = 1\n}\n",
			True
		),
		(
			"kotlin",
			"代入先の受手を包む添字の括弧の除去（規約 9.3，整形仕様 6.4.3）",
			"fun f(a: Array<A>) {\n\t(a[0]).c = 1\n}\n",
			"fun f(a: Array<A>) {\n\ta[0].c = 1\n}\n",
			True
		),
		(
			"kotlin",
			"代入先全体を包む添字の括弧の除去（規約 9.3，整形仕様 6.4.3）",
			"fun f(a: IntArray) {\n\t(a[0]) = 1\n}\n",
			"fun f(a: IntArray) {\n\ta[0] = 1\n}\n",
			True
		),
		(
			"kotlin",
			"代入先の受手を包む非 null の表明の括弧の除去（規約 9.3，整形仕様 6.4.3）",
			"fun f(a: A?) {\n\t(a!!).b = 1\n}\n",
			"fun f(a: A?) {\n\ta!!.b = 1\n}\n",
			True
		),
		("kotlin", "代入先の受手を包む括弧と共に非 null の表明を除いた候補", "fun f(a: A?) {\n\t(a!!).b = 1\n}\n", "fun f(a: A?) {\n\ta.b = 1\n}\n", False),
		("kotlin", "代入先の括弧を除き受手と接尾辞の順を変えた候補", "fun f(a: A) {\n\t(a.b).c = 1\n}\n", "fun f(a: A) {\n\ta.c.b = 1\n}\n", False),
		(
			"kotlin",
			"代入先の型変換の受手の括弧を除いた候補（結合が変わる，整形仕様 6.4.3）",
			"fun f(a: Any) {\n\t(a as T).c = 1\n}\n",
			"fun f(a: Any) {\n\ta as T.c = 1\n}\n",
			False
		),
		# ドキュメントの継続行の `*` は処理系の読みで除く
		(
			"kotlin",
			"`*` で始まらない継続行の混ざる KDoc の継続行の `*` を行毎に除いて読む（整形仕様 1.3 の KDoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A\n",
			"/**\n * First line\n * <dl>\n * </dl> *\n * Second line\n */\nclass A\n",
			True
		),
		(
			"kotlin",
			"`*` で始まらない継続行の混ざる KDoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の KDoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A\n",
			False
		),
		(
			"c",
			"`*` で始まらない継続行の混ざる Doxygen の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の Doxygen，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nint a;\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nint a;\n",
			False
		),
		(
			"csharp",
			"`*` で始まらない継続行の混ざる C# の XML の囲みの継続行の `*` を本文として保つ（整形仕様 1.3 の C# の XML）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			True
		),
		(
			"cpp",
			"`*` で始まらない継続行の混ざる Doxygen の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の Doxygen，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nint a;\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nint a;\n",
			False
		),
		(
			"h",
			"`.h` の `*` で始まらない継続行の混ざる Doxygen の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の Doxygen，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nint a;\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nint a;\n",
			False
		),
		(
			"java",
			"`*` で始まらない継続行の混ざる Javadoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の Javadoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		(
			"javascript",
			"`*` で始まらない継続行の混ざる JSDoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の JSDoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		(
			"typescript",
			"`*` で始まらない継続行の混ざる TypeScript の JSDoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の JSDoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		(
			"tsx",
			"`*` で始まらない継続行の混ざる TSX の JSDoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の JSDoc，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		(
			"php",
			"`*` で始まらない継続行の混ざる PHPDoc の継続行の `*` を本文として二重にした候補（整形仕様 1.3 の PHPDoc，8.5.2）",
			"<?php\n/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"<?php\n/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		(
			"swift",
			"`*` で始まらない継続行の混ざる Swift のドキュメントの継続行の `*` を本文として二重にした候補（整形仕様 1.3 の Swift のドキュメント用マークアップ，8.5.2）",
			"/**\n * First line.\n * <dl>\n</dl> *\n * Second line.\n */\nclass A {}\n",
			"/**\n * * First line\n * * <dl>\n * </dl> *\n * * Second line\n */\nclass A {}\n",
			False
		),
		# 古典スクリプトの文法で読めずモジュールの文法で読める入力と `import.meta` を持つ入力はモジュールで，最上位の束縛は共有されない（整形仕様 3.1，6.3）
		("javascript", "関数の外の `await 0` を持つモジュールの最上位の `let` を `const` へ（規約 6.4）", "let r = await 0;\n", "const r = await 0;\n", True),
		(
			"javascript",
			"`import.meta` を持つモジュールの最上位の `let` を `const` へ（規約 6.4）",
			"let u = import.meta.url;\n",
			"const u = import.meta.url;\n",
			True
		),
		(
			"typescript",
			"関数の外の `await 0` を持つモジュールの最上位の型注釈付の `let` を `const` へ（規約 6.4）",
			"let r: number = await 0;\n",
			"const r: number = await 0;\n",
			True
		),
		(
			"javascript",
			"反復の見出の `await` を持つモジュールの最上位の `let` を `const` へ（規約 6.4）",
			"for await (const x of y) {\n}\nlet a = 1;\nuse(a);\n",
			"for await (const x of y) {\n}\nconst a = 1;\nuse(a);\n",
			True
		),
		(
			"javascript",
			"`await` の名前の除算と読める古典スクリプトの最上位の `let` を `const` にした候補",
			"let r = await /x/g;\n",
			"const r = await /x/g;\n",
			False
		),
		(
			"javascript",
			"`await` の名前の呼出と読める古典スクリプトの最上位の `let` を `const` にした候補",
			"let r = await (b);\nuse(r);\n",
			"const r = await (b);\nuse(r);\n",
			False
		),
		(
			"javascript",
			"非同期でない関数の中に `await` の名前を持つ古典スクリプトの最上位の `let` を `const` にした候補",
			"function f() {\n\tawait(1);\n}\nlet r = await 0;\n",
			"function f() {\n\tawait(1);\n}\nconst r = await 0;\n",
			False
		),
		# コメントを除くとトークンが繋がる境界（中身の無いコメントを用いない）
		("css", "数値と識別子の間の中身の無いコメントを空白へ（整形仕様 5.3.3）", "a {\n\tmargin: 0/**/auto;\n}\n", "a {\n\tmargin: 0 auto;\n}\n", True),
		("css", "数値と識別子の間の中身の無いコメントを除いて単位へ繋げた候補（整形仕様 5.3.3）", "a {\n\tmargin: 0/**/auto;\n}\n", "a {\n\tmargin: 0auto;\n}\n", False),
		(
			"css",
			"数値と識別子の間の文中コメントを境界に保つ（整形仕様 5.3.3, 8.5.3）",
			"a {\n\tmargin: 0/* c */auto;\n}\n",
			"a {\n\tmargin: 0/* c */auto;\n}\n",
			True
		),
		(
			"css",
			"数値と識別子の間の文中コメントを宣言の末尾へ移し数値と識別子を繋げた候補（整形仕様 5.3.3）",
			"a {\n\tmargin: 0/* c */auto;\n}\n",
			"a {\n\tmargin: 0auto /* c */;\n}\n",
			False
		),
		(
			"c",
			"三連字を翻訳して読み直す木でも，定義の前の囲みの独立コメントを行形式にし本文の ` // ` を保つ（整形仕様 8.3.3, 8.5.2, 8.5.5）",
			"/**\n * Doc.\n */\n/*int purge() {\n    tryTerminate(); // In case\n}*/\nint pool_size = 1;\nconst char *t = \"??=\";\n",
			"/**\n * Doc\n */\n// int purge() {\n// tryTerminate(); // In case\n// }\nint pool_size = 1;\nconst char *t = \"??=\";\n",
			True
		),
		(
			"c",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			True
		),
		(
			"c",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			False
		),
		(
			"c",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			False
		),
		(
			"cpp",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @tparam\n * 別の型の続き\n * @param count 引数の値\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			True
		),
		(
			"cpp",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * @tparam\n * 別の型の続き\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			False
		),
		(
			"cpp",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @tparam\n * 型の続き\n * @param[in]\n * 方向の続き\n * @param\n * 値の続き\n * \\tparam\n * 別の型の続き\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			False
		),
		(
			"java",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param\n\t * 型の続き\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @param\n\t * 型の続き\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			True
		),
		(
			"java",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param\n\t * 型の続き\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @return 返す値\n\t * @param\n\t * 型の続き\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			False
		),
		(
			"java",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param\n\t * 型の続き\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param count 引数の値\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			True
		),
		(
			"javascript",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			False
		),
		(
			"javascript",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			False
		),
		(
			"typescript",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param count 引数の値\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			True
		),
		(
			"typescript",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			False
		),
		(
			"typescript",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @template\n * 型の続き\n * @param {number}\n * 方向の続き\n * @param\n * 値の続き\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			False
		),
		(
			"php",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"<?php\n\n/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @param\n * 型の続き\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			True
		),
		(
			"php",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"<?php\n\n/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @return int 返す値\n * @param\n * 型の続き\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			False
		),
		(
			"php",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"<?php\n\n/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			False
		),
		(
			"kotlin",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 型の続き\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			True
		),
		(
			"kotlin",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n * 型の続き\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			False
		),
		(
			"kotlin",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param\n * 型の続き\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			False
		),
		(
			"ruby",
			"名前を読めない仮引数・型仮引数の項目を続きの行と共に其の種類の位置の名前の有る項目の後へ置く同期（整形仕様 8.4.2, 8.4.9）",
			"# 項目を保つ\n# @param\n# 型の続き\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @param\n# 型の続き\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			True
		),
		(
			"ruby",
			"名前を読めない仮引数・型仮引数の項目を表の種類の後へ置いた候補（整形仕様 8.4.9 は其の種類の位置に置く）",
			"# 項目を保つ\n# @param\n# 型の続き\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @return [Integer] 返す値\n# @param\n# 型の続き\ndef alpha(count)\n\treturn count\nend\n",
			False
		),
		(
			"ruby",
			"名前を読めない仮引数・型仮引数の項目と続きの行を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"# 項目を保つ\n# @param\n# 型の続き\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			False
		),
		(
			"c",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			True
		),
		(
			"c",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			False
		),
		(
			"cpp",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			True
		),
		(
			"cpp",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			False
		),
		(
			"java",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @return 返す値\n\t * @param\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @param\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			True
		),
		(
			"java",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @return 返す値\n\t * @param\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			True
		),
		(
			"javascript",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			False
		),
		(
			"typescript",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			True
		),
		(
			"typescript",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			False
		),
		(
			"php",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @return int 返す値\n * @param\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @param\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			True
		),
		(
			"php",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @return int 返す値\n * @param\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			False
		),
		(
			"kotlin",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			True
		),
		(
			"kotlin",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n * @param\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			False
		),
		(
			"ruby",
			"説明の無い裸の仮引数の項目を其の種類の位置の名前の有る項目の後へ寄せる同期（整形仕様 8.4.2, 8.4.9）",
			"# 項目を保つ\n# @param count 引数の値\n# @return [Integer] 返す値\n# @param\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @param\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			True
		),
		(
			"ruby",
			"説明の無い裸の仮引数の項目を除いた候補（整形仕様 8.4.2 はシグネチャに対応しない既存の項目を除かない）",
			"# 項目を保つ\n# @param count 引数の値\n# @return [Integer] 返す値\n# @param\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			False
		),
		(
			"c",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			True
		),
		(
			"c",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param nosuch 無い名前\n * @param\n * 値の続き\n * @return 返す値\n */\nint alpha(int count) {\n\treturn count;\n}\n",
			False
		),
		(
			"cpp",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			True
		),
		(
			"cpp",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param nosuch 無い名前\n * @param\n * 値の続き\n * @return 返す値\n */\ntemplate<typename T> T alpha(T count) {\n\treturn count;\n}\n",
			False
		),
		(
			"java",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param\n\t * 値の続き\n\t * @param nosuch 無い名前\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @param\n\t * 値の続き\n\t * @param nosuch 無い名前\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			True
		),
		(
			"java",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param\n\t * 値の続き\n\t * @param nosuch 無い名前\n\t * @param count 引数の値\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			"class Alpha {\n\t/**\n\t * 項目を保つ\n\t * @param count 引数の値\n\t * @param nosuch 無い名前\n\t * @param\n\t * 値の続き\n\t * @return 返す値\n\t */\n\tint alpha(int count) {\n\t\treturn count;\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			True
		),
		(
			"javascript",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param nosuch 無い名前\n * @param\n * 値の続き\n * @return 返す値\n */\nfunction alpha(count) {\n\treturn count;\n}\n",
			False
		),
		(
			"typescript",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			True
		),
		(
			"typescript",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param nosuch 無い名前\n * @param\n * 値の続き\n * @return 返す値\n */\nfunction alpha(count: number): number {\n\treturn count;\n}\n",
			False
		),
		(
			"php",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"<?php\n\n/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param int $nosuch 無い名前\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @param\n * 値の続き\n * @param int $nosuch 無い名前\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			True
		),
		(
			"php",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"<?php\n\n/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param int $nosuch 無い名前\n * @param int $count 引数の値\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			"<?php\n\n/**\n * 項目を保つ\n * @param int $count 引数の値\n * @param int $nosuch 無い名前\n * @param\n * 値の続き\n * @return int 返す値\n */\nfunction alpha(int $count): int {\n\treturn $count;\n}\n",
			False
		),
		(
			"kotlin",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			True
		),
		(
			"kotlin",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"/**\n * 項目を保つ\n * @param\n * 値の続き\n * @param nosuch 無い名前\n * @param count 引数の値\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			"/**\n * 項目を保つ\n * @param count 引数の値\n * @param nosuch 無い名前\n * @param\n * 値の続き\n * @return 返す値\n */\nfun alpha(count: Int): Int {\n\treturn count\n}\n",
			False
		),
		(
			"ruby",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と原文の順で置く同期（整形仕様 8.4.2, 8.4.9）",
			"# 項目を保つ\n# @param\n# 値の続き\n# @param nosuch 無い名前\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @param\n# 値の続き\n# @param nosuch 無い名前\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			True
		),
		(
			"ruby",
			"名前を読めない仮引数の項目をシグネチャに対応しない名前の有る項目と入替えた候補（整形仕様 8.4.9 は対応しない物を其の後に置き別の群に分けない）",
			"# 項目を保つ\n# @param\n# 値の続き\n# @param nosuch 無い名前\n# @param count 引数の値\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			"# 項目を保つ\n# @param count 引数の値\n# @param nosuch 無い名前\n# @param\n# 値の続き\n# @return [Integer] 返す値\ndef alpha(count)\n\treturn count\nend\n",
			False
		),
		(
			"csharp",
			"項目を始めない最上位の <code> を説明の中の位置に保ち，項目だけを寄せる同期（整形仕様 8.4.4, 8.4.9）",
			"class CodeFirst {\n\t/**\n\t * <code>x();</code>\n\t * <summary>読む</summary>\n\t * <returns>出力</returns>\n\t * <param name=\"x\">入力</param>\n\t */\n\tint Read(int x) {\n\t\treturn x;\n\t}\n}\n",
			"class CodeFirst {\n\t/**\n\t * <code>x();</code>\n\t * <summary>読む</summary>\n\t * <param name=\"x\">入力</param>\n\t * <returns>出力</returns>\n\t */\n\tint Read(int x) {\n\t\treturn x;\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"項目を始めない最上位の <code> を項目と見て表の種類の後へ動かした候補（整形仕様 8.4.4 のブロックの要素でない）",
			"class CodeFirst {\n\t/**\n\t * <code>x();</code>\n\t * <summary>読む</summary>\n\t * <returns>出力</returns>\n\t * <param name=\"x\">入力</param>\n\t */\n\tint Read(int x) {\n\t\treturn x;\n\t}\n}\n",
			"class CodeFirst {\n\t/**\n\t * <summary>読む</summary>\n\t * <param name=\"x\">入力</param>\n\t * <returns>出力</returns>\n\t * <code>x();</code>\n\t */\n\tint Read(int x) {\n\t\treturn x;\n\t}\n}\n",
			False
		)
	]
)

# ディレクティブ記法・`#!`・行の頭の `*`・列挙番号・項目の種類の順・除いた括弧の中のコメント・PHP の１行のタグの読取を，今の条文へ揃えた正誤対（整形仕様 4.2.3, 7.2.2, 8.2, 8.3, 8.4, 8.5, 8.6）
SELF_CHECK_PAIRS.extend(
	[
		(
			"typescript",
			"見出のディレクティブ記法を記号を含めて説明へ加える統合（整形仕様 8.4.4）",
			"/** 加算 */\nfunction f(\n\t/// <reference path=\"x\" />\n\ta: number\n): number {\n\treturn a;\n}\n",
			"/**\n * 加算\n * /// <reference path=\"x\" />\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			True
		),
		(
			"typescript",
			"統合したディレクティブ記法の記号の脱落（整形仕様 8.4.4 は字を変えずに加える）",
			"/** 加算 */\nfunction f(\n\t/// <reference path=\"x\" />\n\ta: number\n): number {\n\treturn a;\n}\n",
			"/**\n * 加算\n * <reference path=\"x\" />\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			False
		),
		(
			"typescript",
			"統合したディレクティブ記法と説明の順の入替（整形仕様 8.4.4）",
			"/** 加算 */\nfunction f(\n\t/// <reference path=\"x\" />\n\ta: number\n): number {\n\treturn a;\n}\n",
			"/**\n * /// <reference path=\"x\" />\n * 加算\n * @param a\n * @return\n */\nfunction f(a: number): number {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"統合しない位置のディレクティブ記法の記号を通常コメントの記号へ変えた候補（整形仕様 8.5.2）",
			"//go:build\tlinux\n#include <cstdio>\n",
			"// go:build linux\n#include <cstdio>\n",
			False
		),
		(
			"cpp",
			"定義の直前のディレクティブ記法の記号を含む統合（整形仕様 8.4.4）",
			"int marker;\n//go:build Description\nint f(int a) { return a; }\n",
			"int marker;\n\n/**\n * //go:build Description\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"定義の直前のディレクティブ記法の記号の脱落（整形仕様 8.4.4）",
			"int marker;\n//go:build Description\nint f(int a) { return a; }\n",
			"int marker;\n\n/**\n * go:build Description\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"定義の直前のディレクティブ記法の記号の後の頭の区切子の除去（整形仕様 8.3.2, 8.4.4）",
			"//go:build ? alpha\nint f(int a) { return a; }\n",
			"/**\n * //go:build alpha\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"定義の直前のディレクティブ記法の区切子の後の本文の脱落（整形仕様 8.4.4）",
			"//go:build ? alpha\nint f(int a) { return a; }\n",
			"/**\n * //go:build\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"メンバーの行末のドキュメントの説明項目の頭の区切子の除去（整形仕様 8.1.2, 8.3.2）",
			"struct A {\n\tint read; /**< 標高を読む。\n\t * @return : 標高\n\t */\n};\n",
			"struct A {\n\tint read; /**< 標高を読む\n\t * @return 標高\n\t */\n};\n",
			True
		),
		(
			"cpp",
			"メンバーの行末のドキュメントの説明項目の説明の脱落（整形仕様 8.1.2）",
			"struct A {\n\tint read; /**< 標高を読む。\n\t * @return : 標高\n\t */\n};\n",
			"struct A {\n\tint read; /**< 標高を読む\n\t * @return\n\t */\n};\n",
			False
		),
		(
			"cpp",
			"メンバーの行末のドキュメントの説明項目のタグの変更（整形仕様 8.4.4）",
			"struct A {\n\tint read; /**< 標高を読む。\n\t * @return : 標高\n\t */\n};\n",
			"struct A {\n\tint read; /**< 標高を読む\n\t * @see 標高\n\t */\n};\n",
			False
		),
		(
			"cpp",
			"メンバーの行末の通常コメントのタグの後の区切子の除去（整形仕様 8.3.3 は通常コメントのタグを読まない）",
			"struct A {\n\tint read; // @return : 標高\n};\n",
			"struct A {\n\tint read; // @return 標高\n};\n",
			False
		),
		(
			"javascript",
			"ファイルの先頭の `#!` の記録の保持（整形仕様 4.2.3, 8.5.2）",
			"#!/usr/bin/env node\n/** Doc */\nfunction f() {}\n",
			"#! /usr/bin/env node\n/**\n * Doc\n */\nfunction f() {}\n",
			True
		),
		(
			"javascript",
			"ファイルの先頭の `#!` を定義の説明へ移し，記号を落とした候補（整形仕様 8.5.2）",
			"#!/usr/bin/env node\n/** Doc */\nfunction f() {}\n",
			"/**\n * /usr/bin/env node\n * Doc\n */\nfunction f() {}\n",
			False
		),
		(
			"rust",
			"ファイルの先頭の定義の直前の `#!` の記号を含む統合（整形仕様 4.2.3, 8.4.4）",
			"#!/usr/bin/env rust-script\nfn f() {}\n",
			"/**\n * #!\n * /usr/bin/env rust-script\n */\nfn f() {}\n",
			True
		),
		(
			"rust",
			"ファイルの先頭の定義の直前の `#!` の記号の脱落（整形仕様 8.4.4 は字を変えずに加える）",
			"#!/usr/bin/env rust-script\nfn f() {}\n",
			"/**\n * /usr/bin/env rust-script\n */\nfn f() {}\n",
			False
		),
		(
			"typescript",
			"ファイルの最初のコードより前の，定義の直前の通常コメントの統合（整形仕様 8.4.4）",
			"// 著作権\nfunction f(): void {}\n",
			"/**\n * 著作権\n */\nfunction f(): void {}\n",
			True
		),
		(
			"typescript",
			"ファイルの最初のコードより前の，定義の直前の通常コメントの脱落（整形仕様 8.4.4）",
			"// 著作権\nfunction f(): void {}\n",
			"/**\n *\n */\nfunction f(): void {}\n",
			False
		),
		(
			"java",
			"Javadoc が行の頭から全て除く `*` の並びの揃え（整形仕様 1.3, 8.4.6）",
			"class A {\n\t/**\n\t ** Beta gamma.\n\t ** @param a Delta\n\t ** @return Eta\n\t **/\n\tint f(int a) {\n\t\treturn a;\n\t}\n}\n",
			"class A {\n\t/**\n\t * Beta gamma\n\t * @param a Delta\n\t * @return Eta\n\t */\n\tint f(int a) {\n\t\treturn a;\n\t}\n}\n",
			True
		),
		(
			"java",
			"行の頭の `*` の並びの後の説明の脱落（整形仕様 8.4.6）",
			"class A {\n\t/**\n\t ** Beta gamma.\n\t ** @param a Delta\n\t ** @return Eta\n\t **/\n\tint f(int a) {\n\t\treturn a;\n\t}\n}\n",
			"class A {\n\t/**\n\t * Beta gamma\n\t * @param a\n\t * @return Eta\n\t */\n\tint f(int a) {\n\t\treturn a;\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"JSDoc が１つだけ除く行の頭の `*` の，続く本文の `*` の保持（整形仕様 1.3, 8.4.6）",
			"/**\n * Alpha\n ** gamma\n * @param a Delta\n */\nfunction f(a) {}\n",
			"/**\n * Alpha\n * * gamma\n * @param a Delta\n */\nfunction f(a) {}\n",
			True
		),
		(
			"javascript",
			"JSDoc が本文とする `*` の脱落（整形仕様 1.3, 8.4.6）",
			"/**\n * Alpha\n ** gamma\n * @param a Delta\n */\nfunction f(a) {}\n",
			"/**\n * Alpha\n * gamma\n * @param a Delta\n */\nfunction f(a) {}\n",
			False
		),
		(
			"c",
			"入力の論理行の頭の項目の説明の列挙番号の点の保持（整形仕様 8.3.2, 8.3.4）",
			"/**\n * Beta.\n * @param value 1. First choice. Second sentence.\n */\nvoid beta(int value) {}\n",
			"/**\n * Beta\n * @param value 1. First choice\n * Second sentence\n */\nvoid beta(int value) {}\n",
			True
		),
		(
			"c",
			"入力の論理行の頭の項目の説明の列挙番号の点で分けた候補（整形仕様 8.3.2 の列挙番号）",
			"/**\n * Beta.\n * @param value 1. First choice. Second sentence.\n */\nvoid beta(int value) {}\n",
			"/**\n * Beta\n * @param value 1\n * First choice\n * Second sentence\n */\nvoid beta(int value) {}\n",
			False
		),
		(
			"c",
			"文区切で行の頭に来た項目の説明の数字の後の句点の文区切（整形仕様 8.3.4）",
			"/** Doc. @param v 1. First. */\nvoid f(int v) {}\n",
			"/**\n * Doc\n * @param v 1\n * First\n */\nvoid f(int v) {}\n",
			True
		),
		(
			"c",
			"文区切で行の頭に来た項目の説明の数字の後の句点を列挙番号として残した候補（整形仕様 8.3.4）",
			"/** Doc. @param v 1. First. */\nvoid f(int v) {}\n",
			"/**\n * Doc\n * @param v 1. First\n */\nvoid f(int v) {}\n",
			False
		),
		(
			"cpp",
			"未知のコマンドを含む上のドキュメントの保持",
			"/** First\n * @custom Hint\n */\n/** Second */\nvoid f() {}\n",
			"/** First\n * @custom Hint\n */\n/** Second */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"Doxygen が知らないコマンドの行を項目と見て説明の後へ動かした候補（整形仕様 8.4.4, 8.4.8）",
			"/** First\n * @custom Hint\n */\n/** Second */\nvoid f() {}\n",
			"/**\n * First\n * Second\n * @custom Hint\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"節を始める Doxygen のコマンドの行を説明の前に残した候補（整形仕様 8.4.4）",
			"/*! \\note alpha */\n/** Beta */\nvoid f() {}\n",
			"/*!\n * \\note alpha\n * Beta\n */\nvoid f() {}\n",
			False
		),
		(
			"java",
			"Javadoc が読まない `\\` で始まる綴を説明の本文とする同期（整形仕様 8.4.1）",
			"class A {\n\t/**\n\t * @param b Beta\n\t */\n\t// \\param Ghost\n\tvoid f(int b) {}\n}\n",
			"class A {\n\t/**\n\t * \\param Ghost\n\t * @param b Beta\n\t */\n\tvoid f(int b) {}\n}\n",
			True
		),
		(
			"java",
			"Javadoc が読まない `\\` で始まる綴を項目と見て仮引数の後へ置いた候補（整形仕様 8.4.1）",
			"class A {\n\t/**\n\t * \\param Ghost\n\t * @param b Beta\n\t */\n\tvoid f(int b) {}\n}\n",
			"class A {\n\t/**\n\t * @param b Beta\n\t * \\param Ghost\n\t */\n\tvoid f(int b) {}\n}\n",
			False
		),
		(
			"rust",
			"規約 11.4 の表の種類の順への Rust の見出の寄せ（整形仕様 8.4.9）",
			"/**\n * 保つ\n *\n * # Panics\n * 壊れる\n *\n * # Errors\n * 失敗する\n *\n * # Returns\n * 戻す\n *\n * # Arguments\n * * `a` - 値\n */\nfn f(a: i32) -> i32 {\n\treturn a;\n}\n",
			"/**\n * 保つ\n * # Arguments\n * * `a` - 値\n * # Returns\n * 戻す\n * # Panics\n * 壊れる\n * # Errors\n * 失敗する\n */\nfn f(a: i32) -> i32 {\n\treturn a;\n}\n",
			True
		),
		(
			"rust",
			"失敗の条件の見出を戻値の見出の前に残した候補（整形仕様 8.4.9）",
			"/**\n * 保つ\n *\n * # Arguments\n * * `a` - 値\n *\n * # Panics\n * 壊れる\n *\n * # Returns\n * 戻す\n */\nfn f(a: i32) -> i32 {\n\treturn a;\n}\n",
			"/**\n * 保つ\n * # Arguments\n * * `a` - 値\n * # Panics\n * 壊れる\n * # Returns\n * 戻す\n */\nfn f(a: i32) -> i32 {\n\treturn a;\n}\n",
			False
		),
		(
			"rust",
			"同じ種類の `# Panics` と `# Errors` の原文の順の入替（整形仕様 8.4.9）",
			"/**\n * 保つ\n *\n * # Arguments\n * * `a` - 値\n *\n * # Panics\n * 壊れる\n *\n * # Errors\n * 失敗する\n */\nfn f(a: i32) {}\n",
			"/**\n * 保つ\n * # Arguments\n * * `a` - 値\n * # Errors\n * 失敗する\n * # Panics\n * 壊れる\n */\nfn f(a: i32) {}\n",
			False
		),
		(
			"swift",
			"規約 11.4 の表の種類の順への Swift の項目の寄せ（整形仕様 8.4.9）",
			"/**\n * 保つ\n * - Throws: 失敗\n * - Returns: 戻す\n * - Parameter a: 値\n */\nfunc f(a: Int) throws -> Int {\n\treturn a\n}\n",
			"/**\n * 保つ\n * - Parameter a: 値\n * - Returns: 戻す\n * - Throws: 失敗\n */\nfunc f(a: Int) throws -> Int {\n\treturn a\n}\n",
			True
		),
		(
			"swift",
			"失敗の条件の項目を戻値の項目の前に残した候補（整形仕様 8.4.9）",
			"/**\n * 保つ\n * - Throws: 失敗\n * - Returns: 戻す\n * - Parameter a: 値\n */\nfunc f(a: Int) throws -> Int {\n\treturn a\n}\n",
			"/**\n * 保つ\n * - Parameter a: 値\n * - Throws: 失敗\n * - Returns: 戻す\n */\nfunc f(a: Int) throws -> Int {\n\treturn a\n}\n",
			False
		),
		(
			"ruby",
			"規約 11.4 の表の種類の順への YARD の項目の寄せ（整形仕様 8.4.9）",
			"# 保つ\n# @see g\n# @raise [E] 失敗\n# @return [Integer] 戻す\n# @param a 値\ndef f(a)\n  return a\nend\n",
			"# 保つ\n# @param a 値\n# @return [Integer] 戻す\n# @raise [E] 失敗\n# @see g\ndef f(a)\n\treturn a\nend\n",
			True
		),
		(
			"ruby",
			"失敗の条件の項目を戻値の項目の前に残した YARD の候補（整形仕様 8.4.9）",
			"# 保つ\n# @see g\n# @raise [E] 失敗\n# @return [Integer] 戻す\n# @param a 値\ndef f(a)\n  return a\nend\n",
			"# 保つ\n# @param a 値\n# @raise [E] 失敗\n# @return [Integer] 戻す\n# @see g\ndef f(a)\n\treturn a\nend\n",
			False
		),
		(
			"c",
			"対象のグループを示す命令の次の行の説明を同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @ingroup pbuf\n * Skip some bytes.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @ingroup pbuf\n * Skip some bytes\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"対象のグループを示す命令の次の行の説明を戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @ingroup pbuf\n * Skip some bytes.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @param a in\n * @return the\n * @ingroup pbuf\n * Skip some bytes\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"対象のグループを示す命令だけを戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @ingroup pbuf\n * Skip some bytes.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * Skip some bytes\n * @param a in\n * @return the\n * @ingroup pbuf\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"対象の属性を示す命令の次の行の説明の脱落（整形仕様 8.4.4）",
			"/**\n * @ingroup pbuf\n * Skip some bytes.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @ingroup pbuf\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"引数が語１つの命令と引数の無い命令の次の行の説明を同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @relates Queue\n * @callgraph\n * Push an item.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @relates Queue\n * @callgraph\n * Push an item\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"引数が語１つの命令と引数の無い命令の次の行の説明を戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @relates Queue\n * @callgraph\n * Push an item.\n * @param a in\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @param a in\n * @return the\n * @relates Queue\n * @callgraph\n * Push an item\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"対象のグループを示す命令の後の概要のタグを同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @ingroup pbuf\n * @brief Pop an item.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @ingroup pbuf\n * @brief Pop an item\n * @param a\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"戻値の項目の後の対象のグループを示す命令を順の無い項目として最後に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * Pop an item.\n * @return the\n * @ingroup pbuf\n * @note slow\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * Pop an item\n * @param a\n * @return the\n * @note slow\n * @ingroup pbuf\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"標準の文を加えるインラインの命令の次の行の説明を同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @overload\n * Shift all.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @overload\n * Shift all\n * @param a\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"標準の文を加えるインラインの命令の次の行の説明を戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @overload\n * Shift all.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @param a\n * @return the\n * @overload\n * Shift all\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"グループを示す命令の次の行の文を其の命令と共に戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @addtogroup pbuf\n * Group text.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @param a\n * @return the\n * @addtogroup pbuf\n * Group text\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"グループを示す命令の次の行の文を同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @addtogroup pbuf\n * Group text.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @addtogroup pbuf\n * Group text\n * @param a\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"関数を示す命令の次の行の説明を同じ順で先頭に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @fn int f(int a)\n * Skip some bytes.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * @fn int f(int a)\n * Skip some bytes\n * @param a\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"c",
			"関数を示す命令と次の行の説明を戻値の項目の後へ移した候補（整形仕様 8.4.4, 8.4.9）",
			"/**\n * @fn int f(int a)\n * Skip some bytes.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n *\n * @param a\n * @return the\n * @fn int f(int a)\n * Skip some bytes\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"説明の間の関数を示す命令を除いた候補（整形仕様 8.4.4）",
			"/**\n * Skip some bytes.\n * @fn int f(int a)\n * Slow path.\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * Skip some bytes\n * Slow path\n * @param a\n * @return the\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"c",
			"戻値の項目の後の関数を示す命令を順の無い項目として最後に置く並び（整形仕様 8.4.4, 8.4.9）",
			"/**\n * Skip some bytes.\n * @return the\n * @fn int f(int a)\n * @note slow\n */\nint f(int a) {\n\treturn a;\n}\n",
			"/**\n * Skip some bytes\n * @param a\n * @return the\n * @note slow\n * @fn int f(int a)\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		("javascript", "括弧の中の積んだ記号の後の空白の除去（整形仕様 8.5.5）", "f(a, d); // '{b c // }' e // f\n", "f(a, d); // '{b c //}' e // f\n", True),
		("javascript", "全角の括弧の中で同じ行へ積む行末コメントの，記号の後の空白の除去（整形仕様 8.5.5）", "f(a, // （ b\nd // ） e\n);\n", "f(a, d); // （b //）e\n", True),
		("cpp", "括弧の中に改行を持つ行末の囲みの，行形式への変換（整形仕様 8.5.5）", "int a; /* （甲，\n乙） b (\n\tc) */\n", "int a; // （甲，// 乙） b (// c)\n", True),
		("cpp", "括弧の中に改行を持つ行末の囲みの，行形式への変換での本文の改変", "int a; /* （甲，\n乙） b (\n\tc) */\n", "int a; // （甲，// 乙） b (// d)\n", False),
		("cpp", "括弧の中に改行を持つ行末の囲みの，行形式への変換での本文の脱落", "int a; /* （甲，\n乙） b (\n\tc) */\n", "int a; // （甲，// 乙） b ()\n", False),
		(
			"cpp",
			"括弧の中に改行を持つ行末の囲みの後の，メンバーのドキュメントの記号の変更",
			"struct A {\n\tint B; /* （甲\n乙） */ //!< 丙\n};\n",
			"struct A {\n\tint B; // （甲 // 乙） // 丙\n};\n",
			False
		),
		(
			"csharp",
			"文脈依存の語の仮引数の括弧の除去（整形仕様 6.4）",
			"Func<int, int> a = (from) => from + 1;\n",
			"Func<int, int> a = from => from + 1;\n",
			True
		),
		("csharp", "文脈依存の語の仮引数の名前の変更", "Func<int, int> a = (from) => from + 1;\n", "Func<int, int> a = type => from + 1;\n", False),
		(
			"javascript",
			"括弧の中で同じ行へ積む行末の囲みの，記号の後の空白の除去（整形仕様 8.5.5）",
			"f(a, /* '{ b */\nd /* }' e */\n);\n",
			"f(a, d); // '{b //}' e\n",
			True
		),
		("python", "括弧の中で同じ行へ積む `#` の行末コメントの，記号の後の空白の除去（整形仕様 8.5.5）", "f(a, # '{ b\n  d # }' e\n)\n", "f(a, d) # '{b #}' e\n", True),
		(
			"c",
			"括弧の中で同じ行へ積む前のメンバーのドキュメントの，記号の後の空白の除去（整形仕様 8.5.5）",
			"enum E {\n\tA, ///< '{ b\n\tB ///< }' e\n};\n",
			"enum E { A, B }; // '{b //}' e\n",
			True
		),
		(
			"javascript",
			"括弧の中で同じ行へ積む行末コメントの閉括弧の脱落（整形仕様 8.5.5）",
			"f(a, // '{ b. c\nd // }' e. f\n);\n",
			"f(a, d); // '{b c //' e // f\n",
			False
		),
		(
			"c",
			"除く波括弧の行末コメントと，本体の独立コメントの前後の入替（整形仕様 8.2，8.5.4）",
			"void f(int a) {\n\tif(a) { // b\n\t\t// c\n\t\t// d\n\t\tg();\n\t}\n}\n",
			"void f(int a) {\n\t// c\n\t// d\n\tif(a) g(); // b\n}\n",
			True
		),
		(
			"c",
			"除く波括弧の中の独立コメント同士の入替（整形仕様 8.2，8.5.4）",
			"void f(int a) {\n\tif(a) { // b\n\t\t// c\n\t\t// d\n\t\tg();\n\t}\n}\n",
			"void f(int a) {\n\t// d\n\t// c\n\tif(a) g(); // b\n}\n",
			False
		),
		(
			"c",
			"文中のコメントを挟む行末コメントを積む（整形仕様 8.2，8.5.5）",
			"int a[]={\n1, // b\n/* c */ 2 // d\n};\n",
			"int a[] = { 1, /* c */ 2 }; // b // d\n",
			True
		),
		("c", "行末コメントの後の文中のコメントの脱落（整形仕様 8.6）", "int a[]={\n1, // b\n/* c */ 2 // d\n};\n", "int a[] = { 1, 2 }; // b // d\n", False),
		(
			"c",
			"文中のコメントを挟む行末コメントを逆の順に積む（整形仕様 8.2，8.5.5）",
			"int a[]={\n1, // b\n/* c */ 2 // d\n};\n",
			"int a[] = { 1, /* c */ 2 }; // d // b\n",
			False
		),
		("javascript", "クォートの中の，対応の無い閉括弧の前の積んだ記号（整形仕様 8.5.5）", "b();\n; // )'\n; // )'\n", "b(); // )' // )'\n", True),
		("javascript", "クォートの中の，対応の無い閉括弧の前の積んだ記号の後の脱落（整形仕様 8.5.5）", "b();\n; // )'\n; // )'\n", "b(); // )' // '\n", False),
		("javascript", "対応の無い閉括弧の前の積んだ記号の後の空白の除去（整形仕様 8.5.5）", "f(a, // b\nd // } e\n);\n", "f(a, d); // b //} e\n", False),
		("javascript", "括弧の中の記号の新設（整形仕様 8.5.5）", "f(a, d); // '{b c}' e\n", "f(a, d); // '{b c //}' e\n", False),
		("javascript", "括弧の中の記号の消失（整形仕様 8.5.5）", "f(a, d); // '{b c //}' e\n", "f(a, d); // '{b c}' e\n", False),
		(
			"javascript",
			"折り返す要素の本文の中の行末コメントの，要素の終わる行の行末への移動（整形仕様 8.6）",
			"const a = <div>\n{b // c\n}\n\t<p>e</p>\n</div>;\n",
			"const a = <div>\n\t{b}\n\t<p>e</p>\n</div>; // c\n",
			True
		),
		(
			"javascript",
			"折り返す要素の本文の中の行末コメントの，後の文の行末への移動（整形仕様 8.6）",
			"const a = <div>\n{b // c\n}\n\t<p>e</p>\n</div>;\nd();\n",
			"const a = <div>\n\t{b}\n\t<p>e</p>\n</div>;\n\nd(); // c\n",
			False
		),
		(
			"javascript",
			"折り返す要素の式の中のコードの行末コメントの，要素の終わる行の行末への移動（整形仕様 8.5.3）",
			"const a = <div>\n{() => {\n\tb(); // c\n\td();\n}}\n\t<p>e</p>\n</div>;\n",
			"const a = <div>\n\t{() => {\n\t\tb();\n\t\td();\n\t}}\n\t<p>e</p>\n</div>; // c\n",
			False
		),
		(
			"go",
			"括弧の中で同じ行へ積むディレクティブの記号の後の空白の除去（整形仕様 8.5.5）",
			"package p\n\nvar x = g(a, // '{ b\n\td, //go:noinline }' e\n)\n",
			"package p\n\nvar x = g(a, d) // '{b //go:noinline}' e\n",
			True
		),
		(
			"go",
			"括弧の中で同じ行へ積むディレクティブの囲みの，記号の後の空白の除去（整形仕様 8.5.5）",
			"package p\n\nvar x = g(a, // '{ b\n\td, /*line }' e:1 */\n)\n",
			"package p\n\nvar x = g(a, d) // '{b /*line}' e:1 */\n",
			True
		),
		(
			"go",
			"同じ行へ積むディレクティブの囲み（整形仕様 8.5.5）",
			"package p\n\nvar x = g(a, // b\n\td, /*line e:1 */\n)\n",
			"package p\n\nvar x = g(a, d) // b /*line e:1 */\n",
			True
		),
		(
			"go",
			"同じ行へ積むディレクティブの囲みの本文の脱落（整形仕様 8.5.5）",
			"package p\n\nvar x = g(a, // '{ b\n\td, /*line }' e:1 */\n)\n",
			"package p\n\nvar x = g(a, d) // '{b /*line}' */\n",
			False
		),
		(
			"go",
			"対応の無い閉括弧の前のディレクティブの記号の後の空白の除去（整形仕様 8.5.5）",
			"package p\n\nvar x = g(a, // b\n\td, //go:noinline } e\n)\n",
			"package p\n\nvar x = g(a, d) // b //go:noinline} e\n",
			False
		),
		(
			"c",
			"グループの記号だけを閉じないドキュメントの後の通常コメントの統合（整形仕様 8.4.4, 8.4.8）",
			"/**\n * @defgroup Alpha\n * @{\n */\n/* Gamma. */\nvoid beta(void) {}\n",
			"/**\n * @defgroup Alpha\n * @{\n * Gamma\n */\nvoid beta() {}\n",
			True
		),
		(
			"c",
			"グループの記号だけを閉じないドキュメントの後の通常コメントを説明の先頭へ加えた候補（整形仕様 8.4.4）",
			"/**\n * @defgroup Alpha\n * @{\n */\n/* Gamma. */\nvoid beta(void) {}\n",
			"/**\n * Gamma\n * @defgroup Alpha\n * @{\n */\nvoid beta() {}\n",
			False
		),
		(
			"c",
			"グループの記号だけを閉じないドキュメントの後の通常コメントの脱落（整形仕様 8.4.4, 8.4.8）",
			"/**\n * @defgroup Alpha\n * @{\n */\n/* Gamma. */\nvoid beta(void) {}\n",
			"/**\n * @defgroup Alpha\n * @{\n */\nvoid beta() {}\n",
			False
		),
		(
			"c",
			"除いた括弧の開きの直後の行末コメントを括弧の内側の行の行末へ置く移動（整形仕様 8.2）",
			"void f(int a, int b) { (// k\na, b); }\n",
			"/**\n *\n * @param a\n * @param b\n */\nvoid f(int a, int b) {\n\ta, b; // k\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"除いた括弧の内側の行末コメントを本体の開きの行へ移した候補（整形仕様 8.2）",
			"void f(int a, int b) { (// k\na, b); }\n",
			"/**\n *\n * @param a\n * @param b\n */\nvoid f(int a, int b) { // k\n\ta, b;\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"除いた括弧の内側の行末コメントを後の文へ移した候補（整形仕様 8.2）",
			"void f(int a, int b) { (// k\na, b); a; }\n",
			"/**\n *\n * @param a\n * @param b\n */\nvoid f(int a, int b) {\n\ta, b;\n\ta; // k\n\treturn;\n}\n",
			False
		),
		("php", "中のコードが開始タグの行だけに在るタグの独立コメントの除去（整形仕様 7.2.2, 8.6）", "<?php\n// alpha\necho 1; ?>\n", "<?php echo 1; ?>\n", True),
		(
			"php",
			"コードの行を中に持つタグの独立コメントの脱落（整形仕様 8.6 の条件を満たす位置の在る物）",
			"<?php\n// alpha\necho 1;\necho 2;\n",
			"<?php\necho 1;\necho 2;\n",
			False
		),
		(
			"php",
			"１行のタグの後の，コードの行を中に持つタグの独立コメントの脱落（整形仕様 8.6）",
			"<?php echo 0; ?>\n<b>x</b>\n<?php\n// alpha\necho 1;\necho 2;\n",
			"<?php echo 0; ?>\n<b>x</b>\n<?php\necho 1;\necho 2;\n",
			False
		),
		(
			"c",
			"入力の論理行の頭の項目の列挙番号の点を保ち，文区切で行の頭に来た項目の数字の後で分ける文区切（整形仕様 8.3.4）",
			"/** @param a 1. First. @param b 2. Second. */\nvoid f(int a, int b) {}\n",
			"/**\n *\n * @param a 1. First\n * @param b 2\n * Second\n */\nvoid f(int a, int b) {}\n",
			True
		),
		(
			"c",
			"入力の論理行の頭の項目の列挙番号の点でも分けた候補（整形仕様 8.3.4）",
			"/** @param a 1. First. @param b 2. Second. */\nvoid f(int a, int b) {}\n",
			"/**\n *\n * @param a 1\n * First\n * @param b 2\n * Second\n */\nvoid f(int a, int b) {}\n",
			False
		),
		(
			"c",
			"文区切で行の頭に来た項目の数字の後の点も列挙番号として残した候補（整形仕様 8.3.4）",
			"/** @param a 1. First. @param b 2. Second. */\nvoid f(int a, int b) {}\n",
			"/**\n *\n * @param a 1. First\n * @param b 2. Second\n */\nvoid f(int a, int b) {}\n",
			False
		),
		(
			"c",
			"閉じない波括弧の字と間の通常コメントの位置の保持",
			"/** Alpha { */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			"/** Alpha { */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			True
		),
		(
			"c",
			"纏めるドキュメントの間の通常コメントを説明の中へ入れた候補（整形仕様 8.4.6）",
			"/** Alpha { */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			"/**\n * Alpha {\n * Gamma\n * Beta\n */\nvoid f() {}\n",
			False
		),
		(
			"c",
			"読めないドキュメントの後の通常コメントを元の位置に保つ（整形仕様 8.4.6, 8.4.8）",
			"/** \\code alpha */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			"/**\n * \\code alpha\n */\n// Gamma\n/**\n * Beta\n */\nvoid f() {}\n",
			True
		),
		(
			"c",
			"読めないドキュメントの後の通常コメントを其の前へ移した候補（整形仕様 8.4.6, 8.4.8）",
			"/** \\code alpha */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			"// Gamma\n/**\n * \\code alpha\n */\n/**\n * Beta\n */\nvoid f() {}\n",
			False
		),
		(
			"java",
			"半角の語の間の全角の疑問符・感嘆符を半角と空白へ揃える正規化（整形仕様 8.3.2，規約 12.5, 12.6）",
			"class A {\n\t/** Alpha {@link B Read？Return！Next} */\n\tint a;\n}\n",
			"class A {\n\t/**\n\t * Alpha {@link B Read? Return! Next}\n\t */\n\tint a;\n}\n",
			True
		),
		(
			"java",
			"区切子としない半角の疑問符の後への空白の追加（整形仕様 8.3.2 は直後の字との密着を保つ）",
			"class A {\n\t/** Alpha {@link B Read?Return} */\n\tint a;\n}\n",
			"class A {\n\t/**\n\t * Alpha {@link B Read? Return}\n\t */\n\tint a;\n}\n",
			False
		),
		(
			"java",
			"半角の語の間の全角の疑問符の脱落（整形仕様 8.3.4 は記号を保持する）",
			"class A {\n\t/** Alpha {@link B Read？Return！Next} */\n\tint a;\n}\n",
			"class A {\n\t/**\n\t * Alpha {@link B Read Return! Next}\n\t */\n\tint a;\n}\n",
			False
		),
		(
			"java",
			"区切子としない半角の感嘆符の前の空白の保持（整形仕様 8.3.2）",
			"class A {\n\t/** Read !beta */\n\tint a;\n}\n",
			"class A {\n\t/**\n\t * Read !beta\n\t */\n\tint a;\n}\n",
			True
		),
		(
			"java",
			"区切子としない半角の感嘆符の前の空白の除去（整形仕様 8.3.2 は入力の儘とする）",
			"class A {\n\t/** Read !beta */\n\tint a;\n}\n",
			"class A {\n\t/**\n\t * Read!beta\n\t */\n\tint a;\n}\n",
			False
		),
		(
			"java",
			"定数にしたアノテーション付の変数の前の独立コメントの位置の保持（整形仕様 6.4, 8.2）",
			"class A {\n\tvoid f() {\n\t\tif(p) {\n\t\t\tg();\n\t\t}\n\t\tif(q) {\n\t\t\tg();\n\t\t}\n\t\t// users\n\t\t@B(\"x\")\n\t\tC a = h();\n\t\tk(a);\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tif(p) g();\n\t\tif(q) g();\n\t\t// users\n\t\t@B(\"x\") final C a = h();\n\t\tk(a);\n\t}\n}\n",
			True
		),
		(
			"java",
			"定数にしたアノテーション付の変数の前の独立コメントの前の文への移動（整形仕様 8.2 は後続境界の行の前に置く）",
			"class A {\n\tvoid f() {\n\t\tif(p) {\n\t\t\tg();\n\t\t}\n\t\tif(q) {\n\t\t\tg();\n\t\t}\n\t\t// users\n\t\t@B(\"x\")\n\t\tC a = h();\n\t\tk(a);\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tif(p) g();\n\t\t// users\n\t\tif(q) g();\n\t\t@B(\"x\") final C a = h();\n\t\tk(a);\n\t}\n}\n",
			False
		),
		(
			"java",
			"定数にしたアノテーション付の変数の前の独立コメントの次の文への移動（整形仕様 8.2 は後続境界の行の前に置く）",
			"class A {\n\tvoid f() {\n\t\tif(p) {\n\t\t\tg();\n\t\t}\n\t\tif(q) {\n\t\t\tg();\n\t\t}\n\t\t// users\n\t\t@B(\"x\")\n\t\tC a = h();\n\t\tk(a);\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tif(p) g();\n\t\tif(q) g();\n\t\t@B(\"x\") final C a = h();\n\t\t// users\n\t\tk(a);\n\t}\n}\n",
			False
		),
		(
			"java",
			"定数にした変数のアノテーションの脱落",
			"class A {\n\tvoid f() {\n\t\tif(p) {\n\t\t\tg();\n\t\t}\n\t\tif(q) {\n\t\t\tg();\n\t\t}\n\t\t// users\n\t\t@B(\"x\")\n\t\tC a = h();\n\t\tk(a);\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tif(p) g();\n\t\tif(q) g();\n\t\t// users\n\t\tfinal C a = h();\n\t\tk(a);\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"全角の字を含む一区切の半角の感嘆符を全角へ揃える正規化（整形仕様 8.3.2，規約 12.5, 12.6）",
			"/** 日本語 ABC '!Finish here' */\nfunction f() {}\n",
			"/**\n * 日本語 ABC '！Finish here'\n */\nfunction f() {}\n",
			True
		),
		(
			"javascript",
			"半角の字だけの一区切の感嘆符を全角へ変えた候補（整形仕様 8.3.2 は区切子としない）",
			"/** ABC '!Finish here' */\nfunction f() {}\n",
			"/**\n * ABC '！Finish here'\n */\nfunction f() {}\n",
			False
		),
		(
			"javascript",
			"全角の字を含む一区切の半角の感嘆符の脱落（整形仕様 8.3.4 は記号を保持する）",
			"/** 日本語 ABC '!Finish here' */\nfunction f() {}\n",
			"/**\n * 日本語 ABC 'Finish here'\n */\nfunction f() {}\n",
			False
		),
		(
			"rust",
			"前置の属性の前の通常コメントのドキュメントへの統合（整形仕様 8.4.3, 8.4.4）",
			"// Alpha\n#[test]\nfn f() {}\n",
			"/**\n * Alpha\n */\n#[test]\nfn f() {}\n",
			True
		),
		(
			"rust",
			"関数でない項目の前置の属性の前の通常コメントのドキュメントへの変更（整形仕様 8.4.4 は定義の前だけを統合する）",
			"// Alpha\n#[test]\nstruct S;\n",
			"/**\n * Alpha\n */\n#[test]\nstruct S;\n",
			False
		),
		(
			"rust",
			"前置の属性の後の行形式のドキュメントの，属性の前への移動（整形仕様 8.4.6）",
			"#[a]\n/// Alpha\nfn f() {}\n",
			"/**\n * Alpha\n */\n#[a]\nfn f() {}\n",
			True
		),
		("rust", "前置の属性の後の通常コメントのドキュメントへの統合（整形仕様 8.4.5）", "#[a]\n// Alpha\nfn f() {}\n", "/**\n * Alpha\n */\n#[a]\nfn f() {}\n", True),
		(
			"rust",
			"前置の属性の後の通常コメントの，前の項目のドキュメントへの変更（整形仕様 8.4.5）",
			"#[b]\nstruct S;\n\n#[a]\n// Alpha\nfn f() {}\n",
			"/**\n * Alpha\n */\n#[b]\nstruct S;\n\n/**\n *\n */\n#[a]\nfn f() {}\n",
			False
		),
		("rust", "前置の属性の前の通常コメントの脱落（整形仕様 8.6）", "// Alpha\n#[test]\nfn f() {}\n", "/**\n *\n */\n#[test]\nfn f() {}\n", False),
		(
			"typescript",
			"装飾子の前の通常コメントのドキュメントへの統合（整形仕様 8.4.3, 8.4.4）",
			"class A {\n\t// Alpha\n\t@B()\n\tf(): void {}\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t */\n\t@B()\n\tf(): void {}\n}\n",
			True
		),
		(
			"typescript",
			"装飾子を持つフィールドの前の通常コメントのドキュメントへの変更（整形仕様 8.4.4 は定義の前だけを統合する）",
			"class A {\n\t// Alpha\n\t@B()\n\ta: number = 1;\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t */\n\t@B() a: number = 1;\n}\n",
			False
		),
		(
			"javascript",
			"項目の綴を揃えたドキュメントの後の，本体の中の文のドキュメント記法の通常コメントへの変更（整形仕様 8.1.2, 8.3.4, 8.5.2）",
			"/**\n * Alpha\n * @returns Beta\n */\nfunction f() {\n\t/**\n\t * Gamma\n\t * Delta\n\t */\n\tg();\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return Beta\n */\nfunction f() {\n\t// Gamma\n\t// Delta\n\tg();\n\treturn h();\n}\n",
			True
		),
		(
			"javascript",
			"本体の中の文のドキュメント記法を通常コメントへ変える時の論理行の脱落",
			"/**\n * Alpha\n * @returns Beta\n */\nfunction f() {\n\t/**\n\t * Gamma\n\t * Delta\n\t */\n\tg();\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return Beta\n */\nfunction f() {\n\t// Gamma\n\tg();\n\treturn h();\n}\n",
			False
		),
		(
			"javascript",
			"本体の中の文のドキュメント記法を通常コメントへ変える時の論理行の順の入替",
			"/**\n * Alpha\n * @returns Beta\n */\nfunction f() {\n\t/**\n\t * Gamma\n\t * Delta\n\t */\n\tg();\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return Beta\n */\nfunction f() {\n\t// Delta\n\t// Gamma\n\tg();\n\treturn h();\n}\n",
			False
		),
		(
			"javascript",
			"ドキュメントへ統合したコメントと同じ本文の独立コメントの保持（整形仕様 8.2, 8.4.4）",
			"// x\nfunction b(p) {}\n\nfunction c(q) {\n\t// x\n\tg(q);\n\t// x\n\th(q);\n\t// w\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			"/**\n * x\n * @param p\n */\nfunction b(p) {}\n\n/**\n *\n * @param q\n */\nfunction c(q) {\n\t// x\n\tg(q);\n\t// x\n\th(q);\n\t// w\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			True
		),
		(
			"javascript",
			"ドキュメントへ統合したコメントと同じ本文の独立コメントの間のコメントの脱落（整形仕様 8.6）",
			"// x\nfunction b(p) {}\n\nfunction c(q) {\n\t// x\n\tg(q);\n\t// x\n\th(q);\n\t// w\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			"/**\n * x\n * @param p\n */\nfunction b(p) {}\n\n/**\n *\n * @param q\n */\nfunction c(q) {\n\t// x\n\tg(q);\n\t// x\n\th(q);\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			False
		),
		(
			"javascript",
			"ドキュメントへ統合したコメントと同じ本文の独立コメントの脱落（整形仕様 8.6）",
			"// x\nfunction b(p) {}\n\nfunction c(q) {\n\t// x\n\tg(q);\n\t// x\n\th(q);\n\t// w\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			"/**\n * x\n * @param p\n */\nfunction b(p) {}\n\n/**\n *\n * @param q\n */\nfunction c(q) {\n\t// x\n\tg(q);\n\th(q);\n\t// w\n\tk(q);\n\t// x\n\tm(q);\n}\n",
			False
		),
		(
			"javascript",
			"通常コメントへ変えるドキュメント記法の説明の無い項目の保持（整形仕様 8.1.2）",
			"function f() {\n\t/**\n\t * Alpha\n\t * @param b\n\t * @see Beta\n\t */\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			"function f() {\n\t// Alpha\n\t// @param b\n\t// @see Beta\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			True
		),
		(
			"javascript",
			"通常コメントへ変えるドキュメント記法の説明の無い項目の名前の変更（整形仕様 8.1.2 は通常コメントとして字を保つ）",
			"function f() {\n\t/**\n\t * Alpha\n\t * @param b\n\t * @see Beta\n\t */\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			"function f() {\n\t// Alpha\n\t// @param c\n\t// @see Beta\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			False
		),
		(
			"javascript",
			"通常コメントへ変えるドキュメント記法の説明の無い項目の脱落（整形仕様 8.1.2 は通常コメントとして字を保つ）",
			"function f() {\n\t/**\n\t * Alpha\n\t * @param b\n\t * @see Beta\n\t */\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			"function f() {\n\t// Alpha\n\t// @see Beta\n\tconst g = (b) => b;\n\tg(1);\n}\n",
			False
		),
		(
			"php",
			"行内タグの外の閉じない波括弧を持つドキュメントの項目の補完（整形仕様 8.4.8 は `{@` の対応だけを読む）",
			"<?php\n/**\n * Alpha\n * @Request({\"a\": 1)\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			"<?php\n/**\n * Alpha\n * @param $b\n * @return\n * @Request({\"a\": 1)\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			True
		),
		(
			"php",
			"閉じない行内タグを持つドキュメントの項目の補完（整形仕様 8.4.8 は同期を止める）",
			"<?php\n/**\n * Alpha\n * @Request({@link B)\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			"<?php\n/**\n * Alpha\n * @param $b\n * @return\n * @Request({@link B)\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			False
		),
		(
			"php",
			"行内タグにネストした波括弧の閉じないドキュメントの項目の補完（整形仕様 8.4.8 は同期を止める）",
			"<?php\n/**\n * Alpha\n * @Request({@link {B})\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			"<?php\n/**\n * Alpha\n * @param $b\n * @return\n * @Request({@link {B})\n */\nfunction f($b) {\n\treturn g($b);\n}\n",
			False
		),
		(
			"javascript",
			"項目を補完しただけのドキュメントの後の定義の前の通常コメントの統合（整形仕様 8.4.4）",
			"function a(p) {}\n// x\nfunction b(q) {}\n// y\ng();\n",
			"/**\n *\n * @param p\n */\nfunction a(p) {}\n/**\n * x\n * @param q\n */\nfunction b(q) {}\n// y\ng();\n",
			True
		),
		(
			"javascript",
			"項目を補完しただけのドキュメントの後の定義の前の通常コメントの脱落（整形仕様 8.6）",
			"function a(p) {}\n// x\nfunction b(q) {}\n// y\ng();\n",
			"/**\n *\n * @param p\n */\nfunction a(p) {}\n/**\n *\n * @param q\n */\nfunction b(q) {}\n// y\ng();\n",
			False
		),
		(
			"javascript",
			"定義の前の通常コメントの別の定義のドキュメントへの統合（整形仕様 8.4.4 は直後の定義へ統合する）",
			"function a(p) {}\n// x\nfunction b(q) {}\n// y\ng();\n",
			"/**\n * x\n * @param p\n */\nfunction a(p) {}\n/**\n *\n * @param q\n */\nfunction b(q) {}\n// y\ng();\n",
			False
		),
		(
			"javascript",
			"項目の綴を揃えたドキュメントの説明と同じ本文の独立コメントの保持（整形仕様 8.2, 8.5.2）",
			"/**\n * Alpha\n * @returns x\n */\nfunction f(a) {\n\t// x\n\tif(a) return g();\n\t// y\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return x\n */\nfunction f(a) {\n\t// x\n\tif(a) return g();\n\t// y\n\treturn h();\n}\n",
			True
		),
		(
			"javascript",
			"項目の綴を揃えたドキュメントの説明と同じ本文の独立コメントの次の文への移動（整形仕様 8.2 は後続境界の行の前に置く）",
			"/**\n * Alpha\n * @returns x\n */\nfunction f(a) {\n\t// x\n\tif(a) return g();\n\t// y\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return x\n */\nfunction f(a) {\n\tif(a) return g();\n\t// x\n\t// y\n\treturn h();\n}\n",
			False
		),
		(
			"javascript",
			"項目の綴を揃えたドキュメントの説明と同じ本文の独立コメントの脱落（整形仕様 8.6）",
			"/**\n * Alpha\n * @returns x\n */\nfunction f(a) {\n\t// x\n\tif(a) return g();\n\t// y\n\treturn h();\n}\n",
			"/**\n * Alpha\n * @return x\n */\nfunction f(a) {\n\tif(a) return g();\n\t// y\n\treturn h();\n}\n",
			False
		),
		(
			"javascript",
			"項目を補完しただけのドキュメントの後の，畳む空の本体のコメントの定義のドキュメントへの統合（整形仕様 8.4.3, 8.4.5）",
			"function a(p) {}\n\nfunction b(q) {\n\t// x\n}\n",
			"/**\n *\n * @param p\n */\nfunction a(p) {}\n\n/**\n * x\n * @param q\n */\nfunction b(q) {}\n",
			True
		),
		(
			"javascript",
			"畳む空の本体のコメントの脱落（整形仕様 8.6）",
			"function a(p) {}\n\nfunction b(q) {\n\t// x\n}\n",
			"/**\n *\n * @param p\n */\nfunction a(p) {}\n\n/**\n *\n * @param q\n */\nfunction b(q) {}\n",
			False
		),
		(
			"javascript",
			"畳む空の本体のコメントの別の定義のドキュメントへの統合（整形仕様 8.4.5 は其の定義へ統合する）",
			"function a(p) {}\n\nfunction b(q) {\n\t// x\n}\n",
			"/**\n * x\n * @param p\n */\nfunction a(p) {}\n\n/**\n *\n * @param q\n */\nfunction b(q) {}\n",
			False
		),
		(
			"rust",
			"標準のモジュールの取込の後の標準の印字マクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use std::env;\n\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n}\n",
			"use std::env;\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"取り込んだ同名のマクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use a::println;\n\nfn f() {\n\tprintln!(\"A\");\n}\n",
			"use a::println;\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"A\");\n\treturn;\n}\n",
			False
		),
		(
			"rust",
			"取り込んだ同名のマクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use a::println::{self, b};\n\nfn f() {\n\tprintln!(\"A\");\n}\n",
			"use a::println::{ b, self };\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"A\");\n\treturn;\n}\n",
			False
		),
		(
			"swift",
			"項目の記法を `@` で始めない形式の説明の `@todo`（整形仕様 8.4.1）",
			"class A {\n\t// @todo Alpha beta\n\tfunc f() {}\n}\n",
			"class A {\n\t/**\n\t * @todo Alpha beta\n\t */\n\tfunc f() {}\n}\n",
			True
		),
		(
			"swift",
			"項目の記法を `@` で始めない形式の説明の `@todo` の本文の改変（整形仕様 8.4.1）",
			"class A {\n\t// @todo Alpha beta\n\tfunc f() {}\n}\n",
			"class A {\n\t/**\n\t * @todo Alpha gamma\n\t */\n\tfunc f() {}\n}\n",
			False
		),
		(
			"rust",
			"項目の記法を `@` で始めない形式の説明の `@todo`（整形仕様 8.4.1）",
			"impl A {\n\t// @todo Alpha beta\n\tfn f() {}\n}\n",
			"impl A {\n\t/**\n\t * @todo Alpha beta\n\t */\n\tfn f() {}\n}\n",
			True
		),
		(
			"rust",
			"項目の記法を `@` で始めない形式の説明の `@todo` の本文の改変（整形仕様 8.4.1）",
			"impl A {\n\t// @todo Alpha beta\n\tfn f() {}\n}\n",
			"impl A {\n\t/**\n\t * @todo Alpha gamma\n\t */\n\tfn f() {}\n}\n",
			False
		),
		(
			"php",
			"型だけの戻値の項目（整形仕様 8.4.2）",
			"<?php\n\n/**\n * Alpha\n *\n * @return array<int, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			"<?php\n\n/**\n * Alpha\n * @return array<int, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			True
		),
		(
			"php",
			"型だけの戻値の項目の，型の `?` の脱落（整形仕様 8.4.2）",
			"<?php\n\n/**\n * Alpha\n *\n * @return array<int, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			"<?php\n\n/**\n * Alpha\n * @return array<int, string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			False
		),
		(
			"php",
			"型だけの戻値の項目の，型の改変（整形仕様 8.4.2）",
			"<?php\n\n/**\n * Alpha\n *\n * @return array<int, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			"<?php\n\n/**\n * Alpha\n * @return array<bool, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			False
		),
		(
			"php",
			"型だけの戻値の項目の，型の脱落（整形仕様 8.4.2）",
			"<?php\n\n/**\n * Alpha\n *\n * @return array<int, ?string>\n */\nfunction f(): array {\n\treturn g();\n}\n",
			"<?php\n\n/**\n * Alpha\n * @return\n */\nfunction f(): array {\n\treturn g();\n}\n",
			False
		),
		(
			"javascript",
			"型だけの戻値の項目（整形仕様 8.4.2）",
			"/**\n * Alpha.\n * @returns {number}\n */\nfunction f() {\n\treturn 1;\n}\n",
			"/**\n * Alpha\n * @return {number}\n */\nfunction f() {\n\treturn 1;\n}\n",
			True
		),
		(
			"javascript",
			"型だけの戻値の項目の，型の改変（整形仕様 8.4.2）",
			"/**\n * Alpha.\n * @returns {number}\n */\nfunction f() {\n\treturn 1;\n}\n",
			"/**\n * Alpha\n * @return {string}\n */\nfunction f() {\n\treturn 1;\n}\n",
			False
		),
		("ruby", "クラスの本体の最初の文の前の独立コメント（整形仕様 8.5.4）", "class A\n  # Alpha.\n  b\nend\n", "class A\n\t# Alpha\n\tb\nend\n", True),
		("ruby", "クラスの本体の最初の文の前の独立コメントの本文の改変（整形仕様 8.5.4）", "class A\n  # Alpha.\n  b\nend\n", "class A\n\t# Beta\n\tb\nend\n", False),
		("ruby", "クラスの本体の最初の文の前の独立コメントの脱落（整形仕様 8.6）", "class A\n  # Alpha.\n  b\nend\n", "class A\n\tb\nend\n", False),
		(
			"ruby",
			"クラスの本体の最初のメソッドの前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A\n  # Alpha.\n  def f\n    b\n  end\nend\n",
			"class A\n\t# Alpha\n\t# @return\n\tdef f\n\t\treturn b\n\tend\nend\n",
			True
		),
		(
			"ruby",
			"クラスの本体の最初のメソッドの前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A\n  # Alpha.\n  def f\n    b\n  end\nend\n",
			"class A\n\t# Beta\n\t# @return\n\tdef f\n\t\treturn b\n\tend\nend\n",
			False
		),
		("python", "クラスの本体の最初の文の前の独立コメント（整形仕様 8.5.4）", "class A:\n    # Alpha.\n    b = 1\n", "class A:\n\t# Alpha\n\tb = 1\n", True),
		(
			"python",
			"クラスの本体の最初の文の前の独立コメントの本文の改変（整形仕様 8.5.4）",
			"class A:\n    # Alpha.\n    b = 1\n",
			"class A:\n\t# Beta\n\tb = 1\n",
			False
		),
		("python", "クラスの本体の最初の文の前の独立コメントの脱落（整形仕様 8.6）", "class A:\n    # Alpha.\n    b = 1\n", "class A:\n\tb = 1\n", False),
		(
			"python",
			"関数の定義の前の独立コメント（整形仕様 8.4.4）",
			"a = 1\n# Alpha.\ndef f():\n    return 1\n",
			"a = 1\n\n# Alpha\ndef f():\n\treturn 1\n",
			True
		),
		(
			"python",
			"関数の定義の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"a = 1\n# Alpha.\ndef f():\n    return 1\n",
			"a = 1\n\n# Beta\ndef f():\n\treturn 1\n",
			False
		),
		(
			"python",
			"関数の定義の前の独立コメントの脱落（整形仕様 8.6）",
			"a = 1\n# Alpha.\ndef f():\n    return 1\n",
			"a = 1\n\ndef f():\n\treturn 1\n",
			False
		),
		(
			"csharp",
			"演算子の定義の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			"class A {\n\t/**\n\t * <summary>Alpha.</summary>\n\t * <param name=\"a\"></param>\n\t * <param name=\"b\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			True
		),
		(
			"csharp",
			"演算子の定義の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			"class A {\n\t/**\n\t * <summary>Beta.</summary>\n\t * <param name=\"a\"></param>\n\t * <param name=\"b\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			False
		),
		(
			"csharp",
			"演算子の定義の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			"class A {\n\t/**\n\t * <summary></summary>\n\t * <param name=\"a\"></param>\n\t * <param name=\"b\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static A operator +(A a, A b) => a;\n}\n",
			False
		),
		(
			"csharp",
			"変換演算子の定義の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			"class A {\n\t/**\n\t * <summary>Alpha.</summary>\n\t * <param name=\"a\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			True
		),
		(
			"csharp",
			"変換演算子の定義の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			"class A {\n\t/**\n\t * <summary>Beta.</summary>\n\t * <param name=\"a\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			False
		),
		(
			"csharp",
			"変換演算子の定義の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			"class A {\n\t/**\n\t * <summary></summary>\n\t * <param name=\"a\"></param>\n\t * <returns></returns>\n\t */\n\tpublic static implicit operator int(A a) => 1;\n}\n",
			False
		),
		(
			"csharp",
			"デストラクターの前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\t~A() { B(); }\n}\n",
			"class A {\n\t/**\n\t * <summary>Alpha.</summary>\n\t */\n\t~A() {\n\t\tB();\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"デストラクターの前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\t~A() { B(); }\n}\n",
			"class A {\n\t/**\n\t * <summary>Beta.</summary>\n\t */\n\t~A() {\n\t\tB();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"デストラクターの前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\t~A() { B(); }\n}\n",
			"class A {\n\t/**\n\t * <summary></summary>\n\t */\n\t~A() {\n\t\tB();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"java",
			"コンパクトコンストラクターの前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"record A(int x) {\n\t// Alpha.\n\tA { b(); }\n}\n",
			"record A(int x) {\n\t/**\n\t * Alpha\n\t * @param x\n\t */\n\tA {\n\t\tb();\n\t}\n}\n",
			True
		),
		(
			"java",
			"コンパクトコンストラクターの前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"record A(int x) {\n\t// Alpha.\n\tA { b(); }\n}\n",
			"record A(int x) {\n\t/**\n\t * Beta\n\t * @param x\n\t */\n\tA {\n\t\tb();\n\t}\n}\n",
			False
		),
		(
			"java",
			"コンパクトコンストラクターの前の独立コメントの脱落（整形仕様 8.6）",
			"record A(int x) {\n\t// Alpha.\n\tA { b(); }\n}\n",
			"record A(int x) {\n\t/**\n\t *\n\t * @param x\n\t */\n\tA {\n\t\tb();\n\t}\n}\n",
			False
		),
		(
			"java",
			"コンパクトコンストラクターの本体への返戻の補完の拒否（整形仕様 6.6.1）",
			"record A(int x) {\n\tA {\n\t\tb();\n\t}\n}\n",
			"record A(int x) {\n\t/**\n\t *\n\t * @param x\n\t */\n\tA {\n\t\tb();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"副構築子の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tconstructor(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"副構築子の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tconstructor(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t * Beta\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"副構築子の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\tconstructor(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t *\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"swift",
			"初期化子の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tinit(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t * - Parameter a:\n\t */\n\tinit(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			True
		),
		(
			"swift",
			"初期化子の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tinit(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t * Beta\n\t * - Parameter a:\n\t */\n\tinit(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"swift",
			"初期化子の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\tinit(a: Int) { b() }\n}\n",
			"class A {\n\t/**\n\t *\n\t * - Parameter a:\n\t */\n\tinit(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"swift",
			"終期化子の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tdeinit { b() }\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t */\n\tdeinit {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			True
		),
		(
			"swift",
			"終期化子の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"class A {\n\t// Alpha.\n\tdeinit { b() }\n}\n",
			"class A {\n\t/**\n\t * Beta\n\t */\n\tdeinit {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"swift",
			"終期化子の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\t// Alpha.\n\tdeinit { b() }\n}\n",
			"class A {\n\t/**\n\t *\n\t */\n\tdeinit {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"javascript",
			"生成器の関数の定義の前の独立コメントのドキュメントへの統合（整形仕様 8.4.4）",
			"// Alpha.\nfunction* f() {\n\tyield 1;\n}\n",
			"/**\n * Alpha\n * @return\n */\nfunction* f() {\n\tyield 1;\n}\n",
			True
		),
		(
			"javascript",
			"生成器の関数の定義の前の独立コメントの本文の改変（整形仕様 8.4.4）",
			"// Alpha.\nfunction* f() {\n\tyield 1;\n}\n",
			"/**\n * Beta\n * @return\n */\nfunction* f() {\n\tyield 1;\n}\n",
			False
		),
		(
			"javascript",
			"生成器の関数の定義の前の独立コメントの脱落（整形仕様 8.6）",
			"// Alpha.\nfunction* f() {\n\tyield 1;\n}\n",
			"/**\n *\n * @return\n */\nfunction* f() {\n\tyield 1;\n}\n",
			False
		),
		(
			"kotlin",
			"アクセサーの前の独立コメント（整形仕様 8.5.4）",
			"class A {\n\tvar a: Int = 1\n\t\t// Alpha.\n\t\tset(value) { field = value }\n}\n",
			"class A {\n\tvar a: Int = 1\n\t// Alpha\n\tset(value) {\n\t\tfield = value\n\t\treturn\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"アクセサーの前の独立コメントの本文の改変（整形仕様 8.5.4）",
			"class A {\n\tvar a: Int = 1\n\t\t// Alpha.\n\t\tset(value) { field = value }\n}\n",
			"class A {\n\tvar a: Int = 1\n\t// Beta\n\tset(value) {\n\t\tfield = value\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"アクセサーの前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\tvar a: Int = 1\n\t\t// Alpha.\n\t\tset(value) { field = value }\n}\n",
			"class A {\n\tvar a: Int = 1\n\t\n\tset(value) {\n\t\tfield = value\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"swift",
			"監視子の前の独立コメント（整形仕様 8.5.4）",
			"class A {\n\tvar a: Int = 1 {\n\t\t// Alpha.\n\t\tdidSet { b() }\n\t}\n}\n",
			"class A {\n\tvar a: Int = 1 {\n\t\t// Alpha\n\t\tdidSet {\n\t\t\tb()\n\t\t\treturn\n\t\t}\n\t}\n}\n",
			True
		),
		(
			"swift",
			"監視子の前の独立コメントの本文の改変（整形仕様 8.5.4）",
			"class A {\n\tvar a: Int = 1 {\n\t\t// Alpha.\n\t\tdidSet { b() }\n\t}\n}\n",
			"class A {\n\tvar a: Int = 1 {\n\t\t// Beta\n\t\tdidSet {\n\t\t\tb()\n\t\t\treturn\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"swift",
			"監視子の前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\tvar a: Int = 1 {\n\t\t// Alpha.\n\t\tdidSet { b() }\n\t}\n}\n",
			"class A {\n\tvar a: Int = 1 {\n\t\t\n\t\tdidSet {\n\t\t\tb()\n\t\t\treturn\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"アクセサーの前の独立コメント（整形仕様 8.5.4）",
			"class A {\n\tint B {\n\t\t// Alpha.\n\t\tget { return 1; }\n\t}\n}\n",
			"class A {\n\tint B {\n\t\t// Alpha\n\t\tget {\n\t\t\treturn 1;\n\t\t}\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"アクセサーの前の独立コメントの本文の改変（整形仕様 8.5.4）",
			"class A {\n\tint B {\n\t\t// Alpha.\n\t\tget { return 1; }\n\t}\n}\n",
			"class A {\n\tint B {\n\t\t// Beta\n\t\tget {\n\t\t\treturn 1;\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"アクセサーの前の独立コメントの脱落（整形仕様 8.6）",
			"class A {\n\tint B {\n\t\t// Alpha.\n\t\tget { return 1; }\n\t}\n}\n",
			"class A {\n\tint B {\n\t\t\n\t\tget {\n\t\t\treturn 1;\n\t\t}\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"副構築子の本体の独立コメント（整形仕様 8.5.4）",
			"class A {\n\tconstructor(a: Int) {\n\t\t// Alpha.\n\t\tb()\n\t}\n}\n",
			"class A {\n\t/**\n\t *\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\t// Alpha\n\t\tb()\n\t\treturn\n\t}\n}\n",
			True
		),
		(
			"kotlin",
			"副構築子の本体の独立コメントの，構築子のドキュメントへの変更（整形仕様 8.4.4）",
			"class A {\n\tconstructor(a: Int) {\n\t\t// Alpha.\n\t\tb()\n\t}\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"副構築子の本体の独立コメントの本文の改変（整形仕様 8.5.4）",
			"class A {\n\tconstructor(a: Int) {\n\t\t// Alpha.\n\t\tb()\n\t}\n}\n",
			"class A {\n\t/**\n\t *\n\t * @param a\n\t */\n\tconstructor(a: Int) {\n\t\t// Beta\n\t\tb()\n\t\treturn\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"名前空間の中のマクロの定義の前のドキュメントのタグの統一（整形仕様 8.1.2，8.5.2）",
			"namespace a {\n/** \\param b Alpha. */\n#define C(b) 1\n}\n",
			"namespace a {\n\t/**\n\t * @param b Alpha\n\t */\n\t#define C(b) 1\n}\n",
			True
		),
		(
			"cpp",
			"名前空間の中のマクロの定義の前のドキュメントの本文の改変（整形仕様 8.1.2）",
			"namespace a {\n/** \\param b Alpha. */\n#define C(b) 1\n}\n",
			"namespace a {\n\t/**\n\t * @param b Beta\n\t */\n\t#define C(b) 1\n}\n",
			False
		),
		(
			"cpp",
			"連結指定の中のマクロの定義の前のドキュメントのタグの統一（整形仕様 8.1.2，8.5.2）",
			"extern \"C\" {\n/** \\param b Alpha. */\n#define C(b) 1\n}\n",
			"extern \"C\" {\n\t/**\n\t * @param b Alpha\n\t */\n\t#define C(b) 1\n}\n",
			True
		),
		(
			"cpp",
			"連結指定の中のマクロの定義の前のドキュメントの本文の改変（整形仕様 8.1.2）",
			"extern \"C\" {\n/** \\param b Alpha. */\n#define C(b) 1\n}\n",
			"extern \"C\" {\n\t/**\n\t * @param b Beta\n\t */\n\t#define C(b) 1\n}\n",
			False
		),
		(
			"cpp",
			"アクセス指定子の前のドキュメントの通常コメントへの変更（整形仕様 8.1.2）",
			"class A {\n\tint a;\n\t/** Alpha. */\npublic:\n\tint b;\n};\n",
			"class A {\n\tint a;\n\n// Alpha\npublic:\n\n\tint b;\n};\n",
			True
		),
		(
			"cpp",
			"アクセス指定子の前のドキュメントの本文の改変（整形仕様 8.1.2）",
			"class A {\n\tint a;\n\t/** Alpha. */\npublic:\n\tint b;\n};\n",
			"class A {\n\tint a;\n\n// Beta\npublic:\n\n\tint b;\n};\n",
			False
		),
		(
			"cpp",
			"アクセス指定子の前のドキュメントの脱落（整形仕様 8.6）",
			"class A {\n\tint a;\n\t/** Alpha. */\npublic:\n\tint b;\n};\n",
			"class A {\n\tint a;\n\npublic:\n\n\tint b;\n};\n",
			False
		),
		(
			"cpp",
			"アクセス指定子の前のドキュメントの，メンバーのドキュメントへの変更（整形仕様 8.1.2，8.5.4）",
			"class A {\n\tint a;\n\t/** Alpha. */\npublic:\n\tint b;\n};\n",
			"class A {\n\tint a;\n\npublic:\n\n\t/**\n\t * Alpha\n\t */\n\tint b;\n};\n",
			False
		),
		(
			"rust",
			"行のドキュメントのコード例の中の，空白の続く数の区切（整形仕様 8.3.4）",
			"/// Alpha.\n///\n/// ```\n/// a(&[1, 2]);\n/// ```\npub struct A(u8);\n",
			"/**\n * Alpha\n * ```\n * a(&[1, 2]);\n * ```\n */\npub struct A(u8);\n",
			True
		),
		(
			"rust",
			"行のドキュメントのコード例の中の，数の区切の脱落（整形仕様 8.3.4）",
			"/// Alpha.\n///\n/// ```\n/// a(&[1, 2]);\n/// ```\npub struct A(u8);\n",
			"/**\n * Alpha\n * ```\n * a(&[1 2]);\n * ```\n */\npub struct A(u8);\n",
			False
		),
		(
			"swift",
			"仮引数の組を持つドキュメントの後の，文区切で分けた独立コメント（整形仕様 8.3.2，8.4.2）",
			"/// Alpha.\n/// - Parameters:\n///   - a: Beta.\n///   - b: Gamma.\nfunc f(a: Int, b: Int) {\n\t// Delta. Epsilon\n\t// zeta.\n\tg()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Beta\n * - Parameter b: Gamma\n */\nfunc f(a: Int, b: Int) {\n\t// Delta\n\t// Epsilon\n\t// zeta\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"仮引数の組を持つドキュメントの後の，文区切で分けた独立コメントの脱落（整形仕様 8.6）",
			"/// Alpha.\n/// - Parameters:\n///   - a: Beta.\n///   - b: Gamma.\nfunc f(a: Int, b: Int) {\n\t// Delta. Epsilon\n\t// zeta.\n\tg()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Beta\n * - Parameter b: Gamma\n */\nfunc f(a: Int, b: Int) {\n\t// Delta\n\t// zeta\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"仮引数の組を持つドキュメントの後の，文区切で分けた独立コメントの入替（整形仕様 8.2）",
			"/// Alpha.\n/// - Parameters:\n///   - a: Beta.\n///   - b: Gamma.\nfunc f(a: Int, b: Int) {\n\t// Delta. Epsilon\n\t// zeta.\n\tg()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Beta\n * - Parameter b: Gamma\n */\nfunc f(a: Int, b: Int) {\n\t// Epsilon\n\t// Delta\n\t// zeta\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"宣言の統合を含むラムダの中の関数の前の独立コメントのドキュメントへの統合（整形仕様 6.7，8.4.4）",
			"func f() {\n\tlet a = b {\n\t\tlet c = 1\n\t\tlet d = 2\n\t\t// Alpha.\n\t\tfunc g() {\n\t\t\th()\n\t\t}\n\t}\n}\n",
			"/**\n *\n */\nfunc f() {\n\tlet a = b {\n\t\tlet c = 1, d = 2\n\t\t/**\n\t\t * Alpha\n\t\t */\n\t\tfunc g() {\n\t\t\th()\n\t\t\treturn\n\t\t}\n\t}\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"宣言の統合を含むラムダの中の関数の前の独立コメントの本文の改変（整形仕様 6.7，8.4.4）",
			"func f() {\n\tlet a = b {\n\t\tlet c = 1\n\t\tlet d = 2\n\t\t// Alpha.\n\t\tfunc g() {\n\t\t\th()\n\t\t}\n\t}\n}\n",
			"/**\n *\n */\nfunc f() {\n\tlet a = b {\n\t\tlet c = 1, d = 2\n\t\t/**\n\t\t * Beta\n\t\t */\n\t\tfunc g() {\n\t\t\th()\n\t\t\treturn\n\t\t}\n\t}\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"宣言の統合を含むラムダの中の関数の前の独立コメントの，外側の関数のドキュメントへの変更（整形仕様 8.4.4）",
			"func f() {\n\tlet a = b {\n\t\tlet c = 1\n\t\tlet d = 2\n\t\t// Alpha.\n\t\tfunc g() {\n\t\t\th()\n\t\t}\n\t}\n}\n",
			"/**\n * Alpha\n */\nfunc f() {\n\tlet a = b {\n\t\tlet c = 1, d = 2\n\t\t/**\n\t\t *\n\t\t */\n\t\tfunc g() {\n\t\t\th()\n\t\t\treturn\n\t\t}\n\t}\n\treturn\n}\n",
			False
		),
		(
			"c",
			"関数の本体の先頭の独立コメント（整形仕様 8.4.5）",
			"void f(int a) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n *\n * @param a\n */\nvoid f(int a) {\n\t// Alpha\n\tb();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"関数の本体の先頭の独立コメントの，其の関数のドキュメントへの変更（整形仕様 8.4.5）",
			"void f(int a) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n * Alpha\n * @param a\n */\nvoid f(int a) {\n\tb();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"関数の本体の先頭の独立コメント（整形仕様 8.4.5）",
			"function f(a) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n *\n * @param a\n */\nfunction f(a) {\n\t// Alpha\n\tb();\n\treturn;\n}\n",
			True
		),
		(
			"javascript",
			"関数の本体の先頭の独立コメントの，其の関数のドキュメントへの変更（整形仕様 8.4.5）",
			"function f(a) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n * Alpha\n * @param a\n */\nfunction f(a) {\n\tb();\n\treturn;\n}\n",
			False
		),
		(
			"swift",
			"関数の本体の先頭の独立コメント（整形仕様 8.4.5）",
			"func f(a: Int) {\n\t// Alpha.\n\tb()\n}\n",
			"/**\n *\n * - Parameter a:\n */\nfunc f(a: Int) {\n\t// Alpha\n\tb()\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"関数の本体の先頭の独立コメントの，其の関数のドキュメントへの変更（整形仕様 8.4.5）",
			"func f(a: Int) {\n\t// Alpha.\n\tb()\n}\n",
			"/**\n * Alpha\n * - Parameter a:\n */\nfunc f(a: Int) {\n\tb()\n\treturn\n}\n",
			False
		),
		(
			"rust",
			"関数の本体の先頭の独立コメント（整形仕様 8.4.5）",
			"fn f(a: u8) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n *\n */\nfn f(a: u8) {\n\t// Alpha\n\tb();\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"関数の本体の先頭の独立コメントの，其の関数のドキュメントへの変更（整形仕様 8.4.5）",
			"fn f(a: u8) {\n\t// Alpha.\n\tb();\n}\n",
			"/**\n * Alpha\n */\nfn f(a: u8) {\n\tb();\n\treturn;\n}\n",
			False
		),
		(
			"javascript",
			"見出の中の無名関数の本体の独立コメントのドキュメントへの統合（整形仕様 8.4.5）",
			"function f(a = () => {\n\t// Alpha.\n\tb();\n}) {\n\tc();\n}\n",
			"/**\n * Alpha\n * @param a\n */\nfunction f(\n\ta = () => {\n\t\tb();\n\t}\n) {\n\tc();\n\treturn;\n}\n",
			True
		),
		(
			"swift",
			"`*` の一覧の語で始まる項目の，仮引数の項目の後への寄せ（整形仕様 8.4.9）",
			"/// Alpha.\n/// * Important: Beta.\n/// - Parameter a: Gamma.\nfunc f(a: Int) {\n\tb()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Gamma\n * * Important: Beta\n */\nfunc f(a: Int) {\n\tb()\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"`*` の一覧の語で始まる項目の脱落（整形仕様 8.4.6）",
			"/// Alpha.\n/// * Important: Beta.\n/// - Parameter a: Gamma.\nfunc f(a: Int) {\n\tb()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Gamma\n */\nfunc f(a: Int) {\n\tb()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"`*` の一覧の語で始まる項目と仮引数の項目の説明の入替（整形仕様 8.4.6）",
			"/// Alpha.\n/// * Important: Beta.\n/// - Parameter a: Gamma.\nfunc f(a: Int) {\n\tb()\n}\n",
			"/**\n * Alpha\n * - Parameter a: Beta\n * * Important: Gamma\n */\nfunc f(a: Int) {\n\tb()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"行形式のドキュメントの，閉じたコード例で終わる項目の後への寄せ（整形仕様 8.4.9）",
			"/// Alpha.\n/// - Important: Beta.\n/// - Throws: Gamma.\n/// ```\n/// let a = 1\n/// ```\nfunc f() throws {}\n",
			"/**\n * Alpha\n * - Throws: Gamma\n * ```\n * let a = 1\n * ```\n * - Important: Beta\n */\nfunc f() throws {}\n",
			True
		),
		(
			"swift",
			"行形式のドキュメントの，閉じたコード例で終わる項目の後への寄せの脱落（整形仕様 8.4.9）",
			"/// Alpha.\n/// - Important: Beta.\n/// - Throws: Gamma.\n/// ```\n/// let a = 1\n/// ```\nfunc f() throws {}\n",
			"/**\n * Alpha\n * - Important: Beta\n * - Throws: Gamma\n * ```\n * let a = 1\n * ```\n */\nfunc f() throws {}\n",
			False
		),
		(
			"swift",
			"行形式のドキュメントの，開いた儘のコード例で終わる項目の位置（整形仕様 8.4.6）",
			"/// Alpha.\n/// - Important: Beta.\n/// - Throws: Gamma.\n/// ```\n/// let a = 1\nfunc f() throws {}\n",
			"/**\n * Alpha\n * - Important: Beta\n * - Throws: Gamma\n * ```\n * let a = 1\n */\nfunc f() throws {}\n",
			True
		),
		(
			"swift",
			"行形式のドキュメントの，開いた儘のコード例の中への項目の移動（整形仕様 8.4.6）",
			"/// Alpha.\n/// - Important: Beta.\n/// - Throws: Gamma.\n/// ```\n/// let a = 1\nfunc f() throws {}\n",
			"/**\n * Alpha\n * - Throws: Gamma\n * ```\n * let a = 1\n * - Important: Beta\n */\nfunc f() throws {}\n",
			False
		),
		(
			"go",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）",
			"package a\n\n// Alpha.\n// @param b Beta.\n// @param a Gamma.\nfunc f(a, b int) {\n\tg()\n}\n",
			"package a\n\n// Alpha\n// @param b Beta\n// @param a Gamma\nfunc f(a, b int) {\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"go",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）の入替の拒否",
			"package a\n\n// Alpha.\n// @param b Beta.\n// @param a Gamma.\nfunc f(a, b int) {\n\tg()\n}\n",
			"package a\n\n// Alpha\n// @param a Gamma\n// @param b Beta\nfunc f(a, b int) {\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"rust",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）",
			"/// Alpha.\n/// @param b Beta.\n/// @param a Gamma.\nfn f(a: i32, b: i32) {\n\tg();\n}\n",
			"/**\n * Alpha\n * @param b Beta\n * @param a Gamma\n */\nfn f(a: i32, b: i32) {\n\tg();\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）の入替の拒否",
			"/// Alpha.\n/// @param b Beta.\n/// @param a Gamma.\nfn f(a: i32, b: i32) {\n\tg();\n}\n",
			"/**\n * Alpha\n * @param a Gamma\n * @param b Beta\n */\nfn f(a: i32, b: i32) {\n\tg();\n\treturn;\n}\n",
			False
		),
		(
			"swift",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）",
			"/// Alpha.\n/// @param b Beta.\n/// @param a Gamma.\nfunc f(a: Int, b: Int) {\n\tg()\n}\n",
			"/**\n * Alpha\n * @param b Beta\n * @param a Gamma\n * - Parameter a:\n * - Parameter b:\n */\nfunc f(a: Int, b: Int) {\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"項目の記法を `@` で始めない形式の説明の `@param` の行の順（整形仕様 8.4.1）の入替の拒否",
			"/// Alpha.\n/// @param b Beta.\n/// @param a Gamma.\nfunc f(a: Int, b: Int) {\n\tg()\n}\n",
			"/**\n * Alpha\n * @param a Gamma\n * @param b Beta\n * - Parameter a:\n * - Parameter b:\n */\nfunc f(a: Int, b: Int) {\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"`*` の一覧の仮引数の組のシグネチャの順への並替（整形仕様 8.4.9）",
			"/// Alpha.\n/// * Parameters:\n///   * b: Beta.\n///   * a: Gamma.\n/// * Returns: Delta.\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * - Parameter a: Gamma\n * - Parameter b: Beta\n * * Returns: Delta\n */\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			True
		),
		(
			"swift",
			"`*` の一覧の仮引数の組のシグネチャの順への並替（整形仕様 8.4.9）の説明の入替の拒否",
			"/// Alpha.\n/// * Parameters:\n///   * b: Beta.\n///   * a: Gamma.\n/// * Returns: Delta.\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * - Parameter a: Beta\n * - Parameter b: Gamma\n * * Returns: Delta\n */\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"swift",
			"インデントの無い `*` の一覧の仮引数の組を終える `* Returns:`（整形仕様 8.4.1）",
			"/// Alpha.\n/// * Parameters:\n/// * b: Beta.\n/// * a: Gamma.\n/// * Returns: Delta.\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * - Parameter a: Gamma\n * - Parameter b: Beta\n * * Returns: Delta\n */\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			True
		),
		(
			"swift",
			"インデントの無い `*` の一覧の仮引数の組を終える `* Returns:`（整形仕様 8.4.1）の仮引数の項目への変更の拒否",
			"/// Alpha.\n/// * Parameters:\n/// * b: Beta.\n/// * a: Gamma.\n/// * Returns: Delta.\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * - Parameter a: Gamma\n * - Parameter b: Beta\n * - Parameter Returns: Delta\n */\nfunc f(a: Int, b: Int) -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"swift",
			"`*` の一覧の戻値の項目の，失敗条件の項目の前への寄せ（整形仕様 8.4.9）",
			"/// Alpha.\n/// * Throws: Beta.\n/// * Returns: Gamma.\nfunc f() throws -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * * Returns: Gamma\n * * Throws: Beta\n */\nfunc f() throws -> Int {\n\treturn 1\n}\n",
			True
		),
		(
			"swift",
			"`*` の一覧の戻値の項目の，失敗条件の項目の前への寄せ（整形仕様 8.4.9）の説明の入替の拒否",
			"/// Alpha.\n/// * Throws: Beta.\n/// * Returns: Gamma.\nfunc f() throws -> Int {\n\treturn 1\n}\n",
			"/**\n * Alpha\n * * Returns: Beta\n * * Throws: Gamma\n */\nfunc f() throws -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"swift",
			"`*` の一覧の失敗条件の項目の寄せ（整形仕様 8.4.9）",
			"/// Alpha.\n/// * Important: Beta.\n/// * Throws: Gamma.\nfunc f() throws {}\n",
			"/**\n * Alpha\n * * Throws: Gamma\n * * Important: Beta\n */\nfunc f() throws {}\n",
			True
		),
		(
			"swift",
			"`*` の一覧の失敗条件の項目の寄せ（整形仕様 8.4.9）の説明の入替の拒否",
			"/// Alpha.\n/// * Important: Beta.\n/// * Throws: Gamma.\nfunc f() throws {}\n",
			"/**\n * Alpha\n * * Throws: Beta\n * * Important: Gamma\n */\nfunc f() throws {}\n",
			False
		),
		(
			"csharp",
			"名前空間の中の指示の前のドキュメント（整形仕様 8.1.2）",
			"namespace A {\n\t/** <summary>Alpha.</summary> */\n\t#pragma warning disable\n\tclass B { }\n}\n",
			"namespace A {\n\t/**\n\t * <summary>Alpha.</summary>\n\t */\n\t#pragma warning disable\n\n\tclass B {}\n}\n",
			True
		),
		(
			"csharp",
			"名前空間の中の指示の前のドキュメント（整形仕様 8.1.2）の通常コメントへの変更の拒否",
			"namespace A {\n\t/** <summary>Alpha.</summary> */\n\t#pragma warning disable\n\tclass B { }\n}\n",
			"namespace A {\n\t// <summary>Alpha.</summary>\n\t#pragma warning disable\n\n\tclass B {}\n}\n",
			False
		),
		("kotlin", "変数の値のラムダの本体の独立コメント（整形仕様 8.4.5）", "val a = {\n\t// Alpha.\n\tb()\n}\n", "val a = {\n\t// Alpha\n\tb()\n}\n", True),
		(
			"kotlin",
			"変数の値のラムダの本体の独立コメント（整形仕様 8.4.5）の変数のドキュメントへの変更の拒否",
			"val a = {\n\t// Alpha.\n\tb()\n}\n",
			"/**\n * Alpha\n */\nval a = {\n\tb()\n}\n",
			False
		),
		(
			"javascript",
			"変数の値の無名関数の本体の独立コメント（整形仕様 8.4.5）",
			"const a = () => {\n\t// Alpha.\n\tb();\n};\n",
			"const a = () => {\n\t// Alpha\n\tb();\n};\n",
			True
		),
		(
			"javascript",
			"変数の値の無名関数の本体の独立コメント（整形仕様 8.4.5）の変数のドキュメントへの変更の拒否",
			"const a = () => {\n\t// Alpha.\n\tb();\n};\n",
			"/**\n * Alpha\n */\nconst a = () => {\n\tb();\n};\n",
			False
		),
		(
			"rust",
			"標準のモジュールの取込 `use std::{env, fs};` の後の標準の印字マクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use std::{env, fs};\n\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n}\n",
			"use std::{ env, fs };\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"標準のモジュールの取込 `use std::env::{self, args};` の後の標準の印字マクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use std::env::{self, args};\n\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n}\n",
			"use std::env::{ args, self };\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"{}\", env!(\"A\"));\n\treturn;\n}\n",
			True
		),
		(
			"rust",
			"標準の別のパスから取り込んだ同名のマクロの呼出への返戻の補完（整形仕様 6.6.1）",
			"use std::a::println;\n\nfn f() {\n\tprintln!(\"A\");\n}\n",
			"use std::a::println;\n\n/**\n *\n */\nfn f() {\n\tprintln!(\"A\");\n\treturn;\n}\n",
			False
		),
		(
			"typescript",
			"後の宣言子の中の独立コメント（整形仕様 8.5.4）",
			"let a = 1, b = new\n\t// Alpha.\n\tT();\n",
			"let a = 1;\n// Alpha\nlet b = new T;\n",
			True
		),
		(
			"typescript",
			"後の宣言子の中の独立コメントの，前の宣言の前への移動の拒否（整形仕様 8.5.4）",
			"let a = 1, b = new\n\t// Alpha.\n\tT();\n",
			"// Alpha\nlet a = 1;\nlet b = new T;\n",
			False
		),
		(
			"typescript",
			"後の宣言子の中の独立コメントの脱落（整形仕様 8.6）",
			"let a = 1, b = new\n\t// Alpha.\n\tT();\n",
			"let a = 1;\nlet b = new T;\n",
			False
		),
		("typescript", "最初の宣言子の中の独立コメント（整形仕様 8.5.4）", "let a = new\n\t// Alpha.\n\tT();\n", "// Alpha\nlet a = new T;\n", True),
		("python", "囲みの中の `#` の `a { # }`（整形仕様 8.3，8.5.5）", "b() # a { # }\n", "b() # a {#}\n", True),
		("python", "囲みの中の `#` の `a { # }` の脱落（整形仕様 8.5.5）", "b() # a { # }\n", "b() # a {}\n", False),
		("python", "囲みの中の `#` の `（（甲） # 乙）`（整形仕様 8.3，8.5.5）", "b() # （（甲） # 乙）\n", "b() # （（甲）# 乙）\n", True),
		("python", "囲みの中の `#` の `（（甲） # 乙）` の脱落（整形仕様 8.5.5）", "b() # （（甲） # 乙）\n", "b() # （（甲）乙）\n", False),
		("python", "囲みの中の `#` の `(# a)`（整形仕様 8.3，8.5.5）", "b() # (# a)\n", "b() # (# a)\n", True),
		("python", "囲みの中の `#` の `(# a)` の脱落（整形仕様 8.5.5）", "b() # (# a)\n", "b() # (a)\n", False),
		("python", "囲みの中の `#` の `{a # b}`（整形仕様 8.3，8.5.5）", "b() # {a # b}\n", "b() # {a # b}\n", True),
		("python", "囲みの中の `#` の `{a # b}` の脱落（整形仕様 8.5.5）", "b() # {a # b}\n", "b() # {a b}\n", False),
		("c", "囲みの中の `//` の `a { // }`（整形仕様 8.3，8.5.5）", "b(); // a { // }\n", "b(); // a {//}\n", True),
		("c", "囲みの中の `//` の `a { // }` の脱落（整形仕様 8.5.5）", "b(); // a { // }\n", "b(); // a {}\n", False),
		("c", "囲みの中の `//` の `（（甲） // 乙）`（整形仕様 8.3，8.5.5）", "b(); // （（甲） // 乙）\n", "b(); // （（甲）// 乙）\n", True),
		("c", "囲みの中の `//` の `（（甲） // 乙）` の脱落（整形仕様 8.5.5）", "b(); // （（甲） // 乙）\n", "b(); // （（甲）乙）\n", False),
		("c", "囲みの中の `//` の `(// a)`（整形仕様 8.3，8.5.5）", "b(); // (// a)\n", "b(); // (// a)\n", True),
		("c", "囲みの中の `//` の `(// a)` の脱落（整形仕様 8.5.5）", "b(); // (// a)\n", "b(); // (a)\n", False),
		("c", "囲みの中の `//` の `{a // b}`（整形仕様 8.3，8.5.5）", "b(); // {a // b}\n", "b(); // {a // b}\n", True),
		("c", "囲みの中の `//` の `{a // b}` の脱落（整形仕様 8.5.5）", "b(); // {a // b}\n", "b(); // {a b}\n", False),
		(
			"typescript",
			"行末コメントの続く前置の属性の後の独立コメントのドキュメントへの統合（整形仕様 8.4.5）",
			"class A {\n\t@b // c\n\t// Alpha.\n\tf() {}\n}\n",
			"class A {\n\t/**\n\t * Alpha\n\t */\n\t@b // c\n\tf() {}\n}\n",
			True
		),
		(
			"typescript",
			"行末コメントの続く前置の属性の後の独立コメントの本文の改変（整形仕様 8.4.5）",
			"class A {\n\t@b // c\n\t// Alpha.\n\tf() {}\n}\n",
			"class A {\n\t/**\n\t * Beta\n\t */\n\t@b // c\n\tf() {}\n}\n",
			False
		),
		("python", "独立コメントの本文の `#`（整形仕様 8.5.5）", "# a # c\nb()\n", "# a # c\nb()\n", True),
		("python", "独立コメントの本文の `#` の脱落（整形仕様 8.5.5）", "# a # c\nb()\n", "# a c\nb()\n", False),
		("c", "独立コメントの本文の `//`（整形仕様 8.5.5）", "// a // c\nint b;\n", "// a // c\nint b;\n", True),
		("c", "独立コメントの本文の `//` の脱落（整形仕様 8.5.5）", "// a // c\nint b;\n", "// a c\nint b;\n", False),
		("python", "積んだ記号でない `#` の脱落：`a #c`（整形仕様 8.5.5）", "b() # a #c\n", "b() # a c\n", False),
		("python", "積んだ記号でない `#` の脱落：`a# c`（整形仕様 8.5.5）", "b() # a# c\n", "b() # a c\n", False),
		("python", "積んだ記号でない `#` の脱落：`a #`（整形仕様 8.5.5）", "b() # a #\n", "b() # a\n", False),
		(
			"rust",
			"末尾の値の `async move { b(); c() }` への返戻の補完（整形仕様 6.6.1）",
			"fn f() -> A {\n\tasync move { b(); c() }\n}\n",
			"/**\n *\n */\nfn f() -> A {\n\treturn async move { b(); c() };\n}\n",
			True
		),
		(
			"rust",
			"末尾の値の `async move { b(); c() }` の `async` の脱落（整形仕様 6.6.1）",
			"fn f() -> A {\n\tasync move { b(); c() }\n}\n",
			"/**\n *\n */\nfn f() -> A {\n\treturn unsafe move { b(); c() };\n}\n",
			False
		),
		(
			"rust",
			"末尾の値の `g(async { b().await })` への返戻の補完（整形仕様 6.6.1）",
			"fn f() -> A {\n\tg(async { b().await })\n}\n",
			"/**\n *\n */\nfn f() -> A {\n\treturn g(async { b().await });\n}\n",
			True
		),
		(
			"rust",
			"末尾の値の `g(async { b().await })` の `async` の脱落（整形仕様 6.6.1）",
			"fn f() -> A {\n\tg(async { b().await })\n}\n",
			"/**\n *\n */\nfn f() -> A {\n\treturn g(unsafe { b().await });\n}\n",
			False
		),
		(
			"php",
			"説明項目の引数の終わり：`?string`（整形仕様 8.3.2，8.4.1）",
			"<?php\n\n/**\n * @used-by Foo::baz(int, ?string) : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @used-by Foo::baz(int, ?string) 甲\n */\nclass A {}\n",
			True
		),
		(
			"php",
			"説明項目の引数の終わり：`?string` の改変",
			"<?php\n\n/**\n * @used-by Foo::baz(int, ?string) : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @used-by Foo::baz(int, string) 甲\n */\nclass A {}\n",
			False
		),
		(
			"php",
			"説明項目の引数の終わり：`?string`（整形仕様 8.3.2，8.4.1）",
			"<?php\n\n/**\n * @param array<int, ?string> : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @param array<int, ?string> 甲\n */\nclass A {}\n",
			True
		),
		(
			"php",
			"説明項目の引数の終わり：`?string` の改変",
			"<?php\n\n/**\n * @param array<int, ?string> : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @param array<int, string> 甲\n */\nclass A {}\n",
			False
		),
		(
			"php",
			"説明項目の引数の終わり：`?string`（整形仕様 8.3.2，8.4.1）",
			"<?php\n\n/**\n * @see foo(int, ?string)\n */\nclass A {}\n",
			"<?php\n\n/**\n * @see foo(int, ?string)\n */\nclass A {}\n",
			True
		),
		(
			"php",
			"説明項目の引数の終わり：`?string` の改変",
			"<?php\n\n/**\n * @see foo(int, ?string)\n */\nclass A {}\n",
			"<?php\n\n/**\n * @see foo(int, string)\n */\nclass A {}\n",
			False
		),
		(
			"php",
			"説明項目の引数の終わり：`a<b`（整形仕様 8.3.2，8.4.1）",
			"<?php\n\n/**\n * @see a<b : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @see a<b 甲\n */\nclass A {}\n",
			True
		),
		(
			"php",
			"説明項目の引数の終わり：`a<b` の改変",
			"<?php\n\n/**\n * @see a<b : 甲\n */\nclass A {}\n",
			"<?php\n\n/**\n * @see a b 甲\n */\nclass A {}\n",
			False
		),
		(
			"php",
			"説明項目の引数の終わり：`foo():`（整形仕様 8.3.2，8.4.1）",
			"<?php\n\n/**\n * @return foo(): 甲を返す。次の文。\n */\nclass A {}\n",
			"<?php\n\n/**\n * @return foo(): 甲を返す\n * 次の文\n */\nclass A {}\n",
			True
		),
		(
			"php",
			"説明項目の引数の終わり：`foo():` の改変",
			"<?php\n\n/**\n * @return foo(): 甲を返す。次の文。\n */\nclass A {}\n",
			"<?php\n\n/**\n * @return foo() 甲を返す\n * 次の文\n */\nclass A {}\n",
			False
		),
		(
			"c",
			"説明項目の引数の終わり：`::Foo`（整形仕様 8.3.2，8.4.1）",
			"/**\n * @throws std::map<int, ::Foo> : 甲\n */\nint a;\n",
			"/**\n * @throws std::map<int, ::Foo> 甲\n */\nint a;\n",
			True
		),
		(
			"c",
			"説明項目の引数の終わり：`::Foo` の改変",
			"/**\n * @throws std::map<int, ::Foo> : 甲\n */\nint a;\n",
			"/**\n * @throws std::map<int, Foo> 甲\n */\nint a;\n",
			False
		),
		(
			"c",
			"説明項目の引数の終わり：`map<int,`（整形仕様 8.3.2，8.4.1）",
			"/**\n * @throws std::map<int, : 甲\n */\nint a;\n",
			"/**\n * @throws std::map<int, 甲\n */\nint a;\n",
			True
		),
		(
			"c",
			"説明項目の引数の終わり：`map<int,` の改変",
			"/**\n * @throws std::map<int, : 甲\n */\nint a;\n",
			"/**\n * @throws std::map<char, 甲\n */\nint a;\n",
			False
		)
	]
)

# Ruby の本体・節の空文の除去（整形仕様 6.2 の空の文，7.2.1）と，除く空文の行の行末コメントの位置（整形仕様 8.5.3，8.6）の照合
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "空文だけのブロックの本体の除去", "alpha do\n;\nend", "alpha do\nend", True),
		("ruby", "空文だけの関数・クラスの本体の除去", "class Alpha\n;\nend\ndef beta\n;\nend", "class Alpha\nend\ndef beta\nend", True),
		(
			"ruby",
			"節の頭の空文の除去",
			"case alpha\nwhen beta\n;\ngamma\nelse\n;\ndelta\nend",
			"case alpha\nwhen beta\ngamma\nelse\ndelta\nend",
			True
		),
		("ruby", "空文だけの else 節の本体の除去", "begin\nalpha\nrescue\nbeta\nelse\n;\nend", "begin\nalpha\nrescue\nbeta\nelse\nend", True),
		("ruby", "空文と単一文の本体の修飾子化", "if alpha\n;\nbeta\nend", "beta if alpha", True),
		("ruby", "空文が後に続く末尾の文の返戻", "def alpha\nbeta\n;\nend", "def alpha\nreturn beta\nend", True),
		(
			"ruby",
			"ヒアドキュメントを開始する見出と同じ行の末尾の文の返戻",
			"def alpha(a = <<~E); beta\n  t\nE\nend",
			"def alpha(a = <<~E) return beta\n  t\nE\nend",
			True
		),
		("ruby", "括弧で包む複文の重複した空文の除去", "alpha = (beta;;gamma)", "alpha = (beta;gamma)", True),
		("ruby", "空文だけの本体と共に残りの文を除いた候補", "alpha do\n;\nbeta\nend", "alpha do\nend", False),
		(
			"ruby",
			"空文だけの本体の else 節を除いた候補（begin の値が変わる）",
			"begin\nalpha\nrescue\nbeta\nelse\n;\nend",
			"begin\nalpha\nrescue\nbeta\nend",
			False
		),
		("ruby", "空文だけの本体の rescue 節を除いた候補", "begin\nalpha\nrescue\n;\nend", "begin\nalpha\nend", False),
		("ruby", "空文だけの括弧の実引数を除いた候補（実引数の数が変わる）", "alpha((;))", "alpha()", False),
		("ruby", "空文だけの括弧の被演算子を除いた候補", "alpha = (;) + 1", "alpha = + 1", False),
		("ruby", "本文を括弧の中に置いたヒアドキュメントの冗長な括弧の除去", "x = (<<~E\n  t\nE\n;)\n", "x = <<~E\n  t\nE\n", True),
		("ruby", "本文を括弧の中に置いたヒアドキュメントの後の文の除去", "x = (<<~E\n  t\nE\nb)\n", "x = <<~E\n  t\nE\n", False),
		("ruby", "本文を括弧の中に置いたヒアドキュメントの本文の変更", "x = (<<~E\n  t\nE\n;)\n", "x = <<~E\n  u\nE\n", False),
		("ruby", "末尾でない文の返戻への変更", "def alpha\nbeta\n;\ngamma\nend", "def alpha\nreturn beta\ngamma\nend", False),
		(
			"ruby",
			"ヒアドキュメントを開始する見出の行の末尾でない文の返戻への変更",
			"def alpha(a = <<~E); beta; gamma\n  t\nE\nend",
			"def alpha(a = <<~E) return beta; gamma\n  t\nE\nend",
			False
		),
		("ruby", "本体の頭の空文の行の行末コメントを見出の行の行末へ置いた候補", "alpha do\n; # k\nbeta\nend", "alpha do # k\nbeta\nend", True),
		("ruby", "ヒアドキュメントの終端の後の空文の行の行末コメントを開始の行の行末へ置いた候補", "x(<<~E)\n  t\nE\n; # k\n", "x(<<~E) # k\n  t\nE\n", True),
		(
			"ruby",
			"除いた then とヒアドキュメントの後の空文の行の行末コメントを開始の行の行末へ置いた候補",
			"if x(<<~E) then\n  t\nE\n; # k\nbeta\ngamma\nend",
			"if x(<<~E) # k\n  t\nE\nbeta\ngamma\nend",
			True
		),
		("ruby", "本体の頭の空文の行の行末コメントを除いた候補", "alpha do\n; # k\nbeta\nend", "alpha do\nbeta\nend", False),
		("ruby", "本体の頭の空文の行の行末コメントを後の文の後へ移した候補", "alpha do\n; # k\nbeta\ngamma\nend", "alpha do\nbeta\ngamma # k\nend", False),
		("ruby", "ヒアドキュメントの後の空文の行の行末コメントを前の文の行末へ移した候補", "beta\nx(<<~E)\n  t\nE\n; # k\n", "beta # k\nx(<<~E)\n  t\nE\n", False),
		("ruby", "ヒアドキュメントの後の空文の行の行末コメントを本文へ混ぜた候補", "x(<<~E)\n  t\nE\n; # k\n", "x(<<~E)\n  t # k\nE\n", False),
		(
			"ruby",
			"除いた then とヒアドキュメントの後の空文の行の行末コメントを本体の後へ移した候補",
			"if x(<<~E) then\n  t\nE\n; # k\nbeta\ngamma\nend",
			"if x(<<~E)\n  t\nE\nbeta\ngamma # k\nend",
			False
		)
	]
)

# Ruby の真偽の判定だけに用いる `0`，`1`（整数は値に依らず真，整形仕様 6.2）の照合
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "修飾子の条件の 0 の真への置換", "alpha if 0", "alpha if true", True),
		("ruby", "反復の条件の 0 の真への置換", "alpha while 0", "alpha while true", True),
		(
			"ruby",
			"elsif の条件の 1 の真への置換",
			"if alpha then beta; gamma; elsif 1 then delta; beta; end",
			"if alpha then beta; gamma; elsif true then delta; beta; end",
			True
		),
		("ruby", "被演算子の何れかを選ぶ演算の全ての数値リテラルの置換", "alpha = (0 or false) ? beta : gamma", "alpha = (true or false) ? beta : gamma", True),
		("ruby", "否定の被演算子の 0 の真への置換", "alpha = !0", "alpha = !true", True),
		("ruby", "条件の 0 の偽への置換（Ruby の 0 は真）", "alpha if 0", "alpha if false", False),
		("ruby", "条件の 0, 1 でない整数の置換", "alpha if 2", "alpha if true", False),
		("ruby", "リテラルでない被演算子と並ぶ数値リテラルの置換", "alpha = beta && 1 ? gamma : delta", "alpha = beta && true ? gamma : delta", False),
		("ruby", "格納する値の数値リテラルの置換", "alpha = 1", "alpha = true", False),
		("ruby", "格納する値を選ぶ演算の数値リテラルの置換", "alpha = 0 && 1", "alpha = true && true", False),
		("ruby", "条件の値でない分岐の値の数値リテラルの置換", "alpha = beta ? 1 : 0", "alpha = beta ? true : true", False),
		("ruby", "比較の対象の数値リテラルの置換", "case 1\nwhen 1 then alpha\nend", "case true\nwhen true then alpha\nend", False)
	]
)

# 原文の先頭の `#!` の，定義の説明への統合（整形仕様 8.4.4）と記号の保持（整形仕様 8.5.2）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"ruby",
			"ドキュメントの無い定義の前の `#!` の説明への統合",
			"#!/usr/bin/env ruby\ndef f(a)\n\treturn a\nend\n",
			"# #!\n# /usr/bin/env ruby\n# @param a\n# @return\ndef f(a)\n\treturn a\nend\n",
			True
		),
		("ruby", "記号と本文の間に区切の無い `#!` の説明への統合", "#!ruby\ndef f\nend\n", "# #!ruby\ndef f\nend\n", True),
		(
			"ruby",
			"統合した `#!` の記号を除いた候補",
			"#!/usr/bin/env ruby\ndef f(a)\n\treturn a\nend\n",
			"# /usr/bin/env ruby\n# @param a\n# @return\ndef f(a)\n\treturn a\nend\n",
			False
		),
		(
			"ruby",
			"統合した `#!` の本文を除いた候補",
			"#!/usr/bin/env ruby\ndef f(a)\n\treturn a\nend\n",
			"# #!\n# @param a\n# @return\ndef f(a)\n\treturn a\nend\n",
			False
		),
		(
			"ruby",
			"定義の前の `#!` を除いた候補",
			"#!/usr/bin/env ruby\ndef f(a)\n\treturn a\nend\n",
			"# @param a\n# @return\ndef f(a)\n\treturn a\nend\n",
			False
		),
		(
			"ruby",
			"ドキュメントより前の `#!` の位置の保持",
			"#!/usr/bin/env ruby\n# Doc\ndef f\nend\n",
			"#! /usr/bin/env ruby\n# Doc\ndef f\nend\n",
			True
		),
		(
			"ruby",
			"ドキュメントより前の `#!` を説明へ統合した候補",
			"#!/usr/bin/env ruby\n# Doc\ndef f\nend\n",
			"# #!\n# /usr/bin/env ruby\n# Doc\ndef f\nend\n",
			False
		),
		(
			"ruby",
			"ドキュメントより前の `#!` の記号を `#` へ変えた候補",
			"#!/usr/bin/env ruby\n# Doc\ndef f\nend\n",
			"# /usr/bin/env ruby\n# Doc\ndef f\nend\n",
			False
		),
		("ruby", "ドキュメントより前の `#!` を除いた候補", "#!/usr/bin/env ruby\n# Doc\ndef f\nend\n", "# Doc\ndef f\nend\n", False),
		("ruby", "定義の前でない `#!` の保持", "#!/usr/bin/env ruby\nx = 1\n", "#! /usr/bin/env ruby\nx = 1\n", True),
		("ruby", "定義の前でない `#!` の記号を `#` へ変えた候補", "#!/usr/bin/env ruby\nx = 1\n", "# #!/usr/bin/env ruby\nx = 1\n", False),
		("ruby", "定義の前の本文の無い `#!` の説明への統合", "#!\ndef f\nend\n", "# #!\ndef f\nend\n", True),
		("ruby", "定義の前の本文の無い `#!` を除いた候補", "#!\ndef f\nend\n", "def f\nend\n", False),
		("ruby", "本文の無い `#!` を除いた候補", "#!\nx = 1\n", "x = 1\n", False),
		("javascript", "原文の最初のコードより前の通常コメントを除いた候補", "// note\nfunction f() {}\n", "/**\n *\n */\nfunction f() {}\n", False),
		(
			"javascript",
			"`#!` と続く通常コメントの説明への統合",
			"#!/usr/bin/env node\n// note\nfunction f() {}\n",
			"/**\n * #!\n * /usr/bin/env node\n * note\n */\nfunction f() {}\n",
			True
		),
		("javascript", "定義の前でない `#!` の記号を `//` へ変えた候補", "#!/usr/bin/env node\nx();\n", "// #!/usr/bin/env node\nx();\n", False)
	]
)

# `return` を補う文の中の独立コメントの位置（整形仕様 8.5.4）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"ruby",
			"最初の when 節の前のコメントを見出の行の前へ置いた候補",
			"def f\n\tcase x\n\t# c\n\twhen 1\n\t\ta\n\twhen 2\n\t\tb\n\tend\nend\n",
			"def f\n\t# c\n\treturn case x when 1 then a when 2 then b end\nend\n",
			True
		),
		(
			"ruby",
			"中身がコメントだけの反復のコメントを，包んだ反復の行の前へ置いた候補",
			"def f\n\twhile x\n\t\t# c\n\tend\nend\n",
			"def f\n\t# c\n\treturn (while x do end)\nend\n",
			True
		),
		(
			"ruby",
			"中身がコメントだけの反復のコメントを，包んだ反復の後へ移した候補",
			"def f\n\twhile x\n\t\t# c\n\tend\nend\n",
			"def f\n\treturn (while x do end)\n\t# c\nend\n",
			False
		),
		(
			"ruby",
			"最初の when 節の前のコメントを case の後へ移した候補",
			"def f\n\tcase x\n\t# c\n\twhen 1\n\t\ta\n\twhen 2\n\t\tb\n\tend\nend\n",
			"def f\n\treturn case x when 1 then a when 2 then b end\n# c\nend\n",
			False
		)
	]
)

# 見出の中の通常コメントの，説明の末尾への統合（整形仕様 8.4.5）と項目の順（整形仕様 8.4.9）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"ruby",
			"見出の中のコメントを説明の末尾へ原文の順で置いた候補",
			"# First\n# @param a Alpha\n# @return Value\ndef f(\n # Third\n # @param a More\n\n # Fourth\n a\n)\n\treturn a\nend\n",
			"# First\n# Third\n# @param a More\n# Fourth\n# @param a Alpha\n# @return Value\ndef f(a)\n\treturn a\nend\n",
			True
		),
		(
			"ruby",
			"見出の中の項目を定義の前の同じ対象の項目の後へ置いた候補",
			"# First\n# @param a Alpha\n# @return Value\ndef f(\n # Third\n # @param a More\n\n # Fourth\n a\n)\n\treturn a\nend\n",
			"# First\n# Third\n# @param a Alpha\n# @param a More\n# Fourth\n# @return Value\ndef f(a)\n\treturn a\nend\n",
			False
		),
		(
			"ruby",
			"見出の中の項目に続く説明を概要へ移した候補",
			"# First\n# @param a Alpha\n# @return Value\ndef f(\n # Third\n # @param a More\n\n # Fourth\n a\n)\n\treturn a\nend\n",
			"# First\n# Third\n# Fourth\n# @param a Alpha\n# @param a More\n# @return Value\ndef f(a)\n\treturn a\nend\n",
			False
		)
	]
)

# 入力の論理行の本文の先頭の列挙番号の点（整形仕様 8.3.4）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"ruby",
			"文区切で行頭に為るタグの後の番号の点での文区切",
			"# Doc. @param v 1. First.\ndef f(v)\n\treturn v\nend\n",
			"# Doc\n# @param v 1\n# First\n# @return\ndef f(v)\n\treturn v\nend\n",
			True
		),
		(
			"ruby",
			"文区切で行頭に為るタグの後の番号を列挙番号と読んだ候補",
			"# Doc. @param v 1. First.\ndef f(v)\n\treturn v\nend\n",
			"# Doc\n# @param v 1. First\n# @return\ndef f(v)\n\treturn v\nend\n",
			False
		),
		(
			"ruby",
			"入力の論理行を始めるタグの後の列挙番号の保持",
			"# Doc\n# @param v 1. First.\ndef f(v)\n\treturn v\nend\n",
			"# Doc\n# @param v 1. First\n# @return\ndef f(v)\n\treturn v\nend\n",
			True
		),
		(
			"ruby",
			"入力の論理行を始めるタグの後の列挙番号の点で分けた候補",
			"# Doc\n# @param v 1. First.\ndef f(v)\n\treturn v\nend\n",
			"# Doc\n# @param v 1\n# First\n# @return\ndef f(v)\n\treturn v\nend\n",
			False
		)
	]
)

# 同期するドキュメントの間の通常コメント（整形仕様 8.4.6）と，其の形式として読めないドキュメント（整形仕様 8.4.8）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"２つのドキュメントの間の通常コメントの位置の保持",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"/**\n * @addtogroup A\n * @{\n */\n// Gamma\n/**\n * Beta\n */\nvoid beta() {}\n",
			True
		),
		(
			"c",
			"ドキュメントの間の通常コメントを説明へ混ぜた候補",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"/**\n * @addtogroup A\n * @{\n * Gamma\n * Beta\n */\nvoid beta() {}\n",
			False
		),
		(
			"c",
			"ドキュメントの間の通常コメントを除いた候補",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"/**\n * @addtogroup A\n * @{\n * Beta\n */\nvoid beta() {}\n",
			False
		),
		(
			"c",
			"説明へ統合した通常コメントのタグと読まれる字をエスケープした候補",
			"// Update the\n// @HD line\nint f(int a) { return a; }\n",
			"/**\n * Update the\n * \\@HD line\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"java",
			"行内タグの始まりを含む Markdown 形式のドキュメントと間の通常コメントの保持",
			"class A {\n\t/// Use `{@link` here.\n\t// note\n\t/// b\n\tvoid f() {}\n}\n",
			"class A {\n\t/// Use `{@link` here\n\t// note\n\t/// b\n\tvoid f() {}\n}\n",
			True
		),
		(
			"javascript",
			"行内タグの外の閉じない波括弧と間の通常コメントの保持",
			"/** a { x */\n// note\n/** b */\nfunction f() {}\n",
			"/** a { x */\n// note\n/** b */\nfunction f() {}\n",
			True
		),
		(
			"javascript",
			"閉じない行内タグを持つドキュメントの後の通常コメントの保持",
			"/** a {@link {x} */\n// note\n/** b */\nfunction f() {}\n",
			"/**\n * a {@link {x}\n */\n// note\n/**\n * b\n */\nfunction f() {}\n",
			True
		)
	]
)

# 閉じない行内タグを持つドキュメントの定義の同期の停止（整形仕様 8.4.8）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"同期を止める定義のドキュメントの間の通常コメントを前へ移した候補",
			"/** a {@link {x} */\n// note\n/** b */\nfunction f() {}\n",
			"// note\n/**\n * a {@link {x}\n */\n/**\n * b\n */\nfunction f() {}\n",
			False
		)
	]
)

# 説明の字のエスケープ（整形仕様 8.4.4）の照合
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"説明の行頭の字のエスケープを解いた候補",
			"/**\n * Alpha\n * \\\\ beta\n */\nvoid f() {}\n",
			"/**\n * Alpha\n * \\ beta\n */\nvoid f() {}\n",
			False
		),
		(
			"java",
			"説明の文字参照を字へ変えた候補",
			"class A {\n\t/** Alpha &#64;beta */\n\tvoid f() {}\n}\n",
			"class A {\n\t/** Alpha @beta */\n\tvoid f() {}\n}\n",
			False
		),
		("rust", "説明の行頭の見出の記号のエスケープを解いた候補", "/// Alpha\n/// \\# beta\nfn f() {}\n", "/// Alpha\n/// # beta\nfn f() {}\n", False),
		("swift", "説明の行頭の一覧の記号のエスケープを解いた候補", "/// Alpha\n/// \\- beta\nfunc f() {}\n", "/// Alpha\n/// - beta\nfunc f() {}\n", False),
		("ruby", "説明の行頭の字のエスケープを解いた候補", "# Alpha\n# \\\\ beta\ndef f\nend\n", "# Alpha\n# \\ beta\ndef f\nend\n", False)
	]
)

# メソッド末尾の `return` の後の空文と，真偽の判定でない単項演算の照合
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "メソッド末尾の return の後の空文を除いた候補", "def f\n\treturn a\n\t;;\nend\n", "def f\n\treturn a\nend\n", True),
		("ruby", "ビット反転の被演算子の数値リテラルの置換", "x = ~1\n", "x = ~0\n", False)
	]
)

# 括弧の中の，真偽の判定だけに届く数値リテラル（整形仕様 6.2）の照合
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "空文を持つ括弧の中の条件の 1 の真への置換", "a if (1;;)\n", "a if true\n", True),
		("ruby", "コメントを持つ括弧の中の条件の 1 の真への置換", "a if (1 # k\n)\n", "a if true # k\n", True),
		("ruby", "条件の算術の被演算子の数値リテラルの置換", "a if 1 + 0\n", "a if 0 + 0\n", False),
		("ruby", "括弧の中の捨てる文の数値リテラルの置換", "a if (1; 0)\n", "a if (0; 0)\n", False)
	]
)

# 空文を除ける文の並びと，真偽の判定を行う構文の種類毎（整形仕様 6.2）の照合
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "BEGIN の本体の空文の除去", "BEGIN { ;; a }\n", "BEGIN { a }\n", True),
		("ruby", "END の本体の空文の除去", "END { ;; a }\n", "END { a }\n", True),
		("ruby", "式展開の中の空文の除去", "x = \"#{;;a}\"\n", "x = \"#{a}\"\n", True),
		("ruby", "if の条件の 1 の真への置換", "if 1\n\ta\n\tb\nend\n", "if true\n\ta\n\tb\nend\n", True),
		("ruby", "unless の条件の 1 の真への置換", "unless 1\n\ta\n\tb\nend\n", "unless true\n\ta\n\tb\nend\n", True),
		("ruby", "unless 修飾子の条件の 0 の真への置換", "a unless 0\n", "a unless true\n", True),
		("ruby", "until の条件の 1 の真への置換", "until 1\n\ta\n\tb\nend\n", "until true\n\ta\n\tb\nend\n", True),
		("ruby", "until 修飾子の条件の 1 の真への置換", "a until 1\n", "a until true\n", True),
		("ruby", "while の条件の 1 の真への置換", "while 1\n\ta\n\tb\nend\n", "while true\n\ta\n\tb\nend\n", True),
		("ruby", "条件の && の被演算子の真への置換", "a if (1 && 0)\n", "a if true && true\n", True),
		("ruby", "条件の || の被演算子の真への置換", "a if (1 || 0)\n", "a if true || true\n", True),
		("ruby", "条件の and の被演算子の真への置換", "a if (1 and 0)\n", "a if (true and true)\n", True),
		("ruby", "not の被演算子の 1 の真への置換", "x = (not 1)\n", "x = (not true)\n", True)
	]
)

# ERB のテンプレートの地の文・タグの区切・コメントタグと，読み毎の変換したプログラム（整形仕様 3.1, 5.6, 7.2.2, 8.6）の照合
SELF_CHECK_PAIRS.extend(
	[
		("erb", "タグの中の空白の整形", "a <%=b+c%> d\n", "a <%= b + c %> d\n", True),
		("erb", "地の文の後のタグの複数の文の改行", "x<% a = 1; b = 2 %>\ny\n", "x<%\na = 1\nb = 2\n%>\ny\n", True),
		("erb", "メソッドの本体としてだけ読める ensure 節を持つテンプレート", "<% w\n%><%ensure%>", "<%\nw\n%><% ensure %>", True),
		("erb", "行頭の % の行を Ruby と読む変換だけが読めるテンプレート", "<%if a%>\nb\n% end\n", "<% if a %>\nb\n% end\n", True),
		("erb", "Action View の変換だけが読めるテンプレート", "<%=alpha do |x|%>a<%end%>\n", "<%= alpha do |x| %>a<% end %>\n", True),
		("erb", "内容の無いコメントタグの除去", "a<%# %>b <%= c %>\n", "ab <%= c %>\n", True),
		("erb", "コメントタグの継続行の記号の追加", "<%# a\nb %>c\n", "<%# a\n * b %>c\n", True),
		("erb", "中身が１行に為り置ける位置の無い行末コメントの除去", "<% x = 1 # d\n%>ef\n", "<% x = 1 %>ef\n", True),
		("erb", "中身が１行に為り置ける位置の無い独立したコメントの除去", "<%\n# d\nx\n%>ef\n", "<% x %>ef\n", True),
		("erb", "地の文の行末空白を除いた候補", "a \n<%b%>\n", "a\n<% b %>\n", False),
		("erb", "地の文の改行の種別を変えた候補", "a\r\n<%b%>\n", "a\n<% b %>\n", False),
		("erb", "行の始まりのタグの中へ改行を足した候補（trim_mode が `<>` の出力に改行が増える）", "<% a = 1; b = 2 %>\ny\n", "<%\na = 1\nb = 2\n%>\ny\n", False),
		("erb", "行の始まりのタグの中から改行を除いた候補（trim_mode が `<>` の出力の改行が減る）", "<%\na\n%>\ny\n", "<% a %>\ny\n", False),
		("erb", "直後の改行を除く終了の区切を変えた候補", "x<%b -%>y\n", "x<% b %>y\n", False),
		("erb", "２つのタグを１つに纏めた候補", "<% a %><% b %>c\n", "<% a; b %>c\n", False),
		("erb", "コメントタグの本文を変えた候補", "<%# a %>b\n", "<%# c %>b\n", False),
		("erb", "内容の在るコメントタグを除いた候補", "a<%# k %>b\n", "ab\n", False),
		("erb", "コメントタグを地の文の後へ移した候補", "a<%# k %>b\n", "ab<%# k %>\n", False),
		("erb", "内容の無いコメントタグを加えた候補", "a<%=b%>c\n", "a<%= b %><%# %>c\n", False),
		("erb", "内容の無いコメントタグを別の位置へ移した候補", "a<%# %>b\n", "ab<%# %>\n", False),
		("erb", "直後のタグの前の空白を除かせる，内容の無いコメントタグの除去", "<%= z -%>  <%# %><%- y -%>\n", "<%= z -%>  <%- y -%>\n", False),
		("erb", "条件の式と本体に分かれた地の文を纏める，内容の無いコメントタグの除去", "<% unless\n%>a<%# %>b<% end %>\n", "<% unless\n%>ab<% end %>\n", False),
		("erb", "改行の在るタグの，置ける位置の在る行末コメントを除いた候補", "<% x = 1 # d\ny\n%>ef\n", "<%\nx = 1\ny\n%>ef\n", False),
		("erb", "直後に改行を置く変換だけが読めるタグの，置ける位置の在る行末コメントを除いた候補", "x<%= y -%>z\n<% x = 1 # d\n-%>\n", "x<%= y -%>z\n<% x = 1 -%>\n", False),
		("erb", "行末コメントの後の改行を除き地の文をコメントへ取り込んだ候補", "<% x # c\n%>t\n", "<% x # c %>t\n", False),
		("erb", "行の始まりのタグの見出と本体の区切の保持", "<%if a;b%>x<%end%>\n", "<% if a; b %>x<% end %>\n", True),
		("erb", "行の始まりのタグの見出と本体の区切を除いた候補（条件が実引数を持つ呼出に為る）", "<% if a; b %>x<% end %>\n", "<% if a b %>x<% end %>\n", False),
		("erb", "式のタグのコードを変えた候補", "a<%=b%>\n", "a<%= c %>\n", False),
		("erb", "行頭の % の行のコードを変えた候補", "<%if a%>\nb\n% c; end\n", "<% if a %>\nb\n% d; end\n", False),
		(
			"erb",
			"Action View の変換だけが読めるタグのコードを変えた候補",
			"<%=alpha do |x|%>a<%=b%><%end%>\n",
			"<%= alpha do |x| %>a<%= c %><% end %>\n",
			False
		),
		("erb", "タグで始まる行の行末の改行を除く変換だけで出力を変える，タグの中の改行の追加", "% (\n<% a = 1 %>\nx\n", "% (\n<%\na = 1\n%>\nx\n", False),
		(
			"erb",
			"全てのタグの直後の改行を除く変換だけが読めるテンプレート",
			"y <% case(a) %>\n<% when 1 %>\nx\n<% end %>\n% (\n",
			"y <% case a %>\n<% when 1 %>\nx\n<% end %>\n% (\n",
			True
		),
		(
			"erb",
			"全てのタグの直後の改行を除く変換だけが読めるタグのコードを変えた候補",
			"y <% case(a) %>\n<% when 1 %>\nx\n<% end %>\n% (\n",
			"y <% case b %>\n<% when 1 %>\nx\n<% end %>\n% (\n",
			False
		),
		(
			"erb",
			"Action View のタグだけの行の改行を除く変換だけが読めるテンプレート",
			"<%= alpha do |x| %>\n<% case(x) %>\n<% when 1 %>\ny\n<% end %>\n<% end %>\n",
			"<%= alpha do |x| %>\n<% case x %>\n<% when 1 %>\ny\n<% end %>\n<% end %>\n",
			True
		),
		(
			"erb",
			"直後に改行を置く変換だけが読めるタグの，中身が１行に為り置ける位置の無い独立したコメントの除去",
			"<% case a -%>\n<% when 1 -%>\n<% # d\nx = 1 -%>\n<% end -%>\n",
			"<% case a -%>\n<% when 1 -%>\n<% x = 1 -%>\n<% end -%>\n",
			True
		),
		("erb", "同じ行に地の文の続くタグの，中の改行の前に置ける行末コメントを除いた候補", "<% x = 1 # d\ny %>ef\n", "<% x = 1\ny %>ef\n", False),
		("erb", "コメントだけのタグのコメントを除いた候補", "<% # c\n-%>\nb\n", "<% -%>\nb\n", False),
		("erb", "改行の出力をコードの前から後へ移した候補", "x\n<% a\n%>\n<% b %>\ny\n", "x\n<% a %>\n<%\nb\n%>\ny\n", False),
		(
			"erb",
			"Action View がエンコーディング宣言と共に除く，空白を挟まずに続くタグを出力へ戻した候補",
			"<%# coding: utf-8%><%=a%>\n<%= b do |x| %>y<% end %>\n",
			"<%# coding: utf-8 %><%= a %>\n<%= b do |x| %>y<% end %>\n",
			False
		),
		("erb", "Action View が変換に失敗するタグ", "<%| x%>a\n", "<%| x %>a\n", False),
		("erb", "何れの変換も読めないテンプレート", "<%end%>a\n", "<% end %>a\n", False)
	]
)

# PHP のタグの独立コメントを除けるのは，必ず改行する境界（整形仕様 7.2.1 の展開する本体の境界と文の間）を持たない１行のタグだけとする（整形仕様 7.2.2，8.6）
SELF_CHECK_PAIRS.extend(
	[
		("php", "２文のタグを１行へ潰し，先頭の独立コメントを除いた候補", "<?php\n// k\na();\nb();\n?>", "<?php a(); b(); ?>", False),
		("php", "終了タグの無い２文を１行へ潰し，独立コメントを除いた候補", "<?php\n// k\na();\nb();", "<?php a(); b();", False),
		("php", "２文のタグを１行へ潰し，文の間の独立コメントを除いた候補", "<?php\na();\n// k\nb();\n?>", "<?php a(); b(); ?>", False),
		("php", "２文のタグを１行へ潰し，囲みの独立コメントを除いた候補", "<?php\n/* k */\na();\nb();\n?>", "<?php a(); b(); ?>", False),
		("php", "３つの代入を１行へ潰し，独立コメントを除いた候補", "<?php\n// Copyright X\n$a = 1;\n$b = 2;\n$c = 3;", "<?php $a = 1; $b = 2; $c = 3;", False),
		("php", "関数の本体を１行へ潰し，独立コメントを除いた候補", "<?php\nfunction f() {\n// k\na();\n}", "<?php function f() { a(); }", False),
		("php", "２文の分岐の本体を１行へ潰し，独立コメントを除いた候補", "<?php\nif ($a) {\n// k\nb();\nc();\n}\n?>", "<?php if ($a) { b(); c(); } ?>", False),
		(
			"php",
			"２文の反復の本体を１行へ潰し，独立コメントを除いた候補",
			"<?php\nforeach ($a as $b) {\n// k\nc($b);\nd($b);\n}\n?>",
			"<?php foreach($a as $b) { c($b); d($b); } ?>",
			False
		),
		(
			"php",
			"クラスの本体を１行へ潰し，独立コメントを除いた候補",
			"<?php\nclass A {\n// k\nconst B = 1;\nconst C = 2;\n}\n?>",
			"<?php class A { const B = 1; const C = 2; } ?>",
			False
		),
		("php", "波括弧を残した単一文の本体を１行へ潰し，独立コメントを除いた候補", "<?php\n// k\nif ($a) { b(); }\n?>\n", "<?php if($a) { b(); } ?>\n", False),
		(
			"php",
			"単一文の後の else 節を１行へ潰し，独立コメントを除いた候補",
			"<?php\n// k\nif ($a) b(); else c();\n?>\n",
			"<?php if($a) b(); else c(); ?>\n",
			False
		),
		(
			"php",
			"地の文の後の代替構文の文と閉じを１行へ潰し，独立コメントを除いた候補",
			"<?php if ($a): ?>\nx\n<?php\n// k\nfoo();\nendif;\n?>\ny\n",
			"<?php if($a): ?>\nx\n<?php foo(); endif; ?>\ny\n",
			False
		),
		(
			"php",
			"地の文の後の閉じと次の文を１行へ潰し，独立コメントを除いた候補",
			"<?php if ($a) { ?>\nx\n<?php\n// k\n} b();\n?>\ny\n",
			"<?php if($a) { ?>\nx\n<?php } b(); ?>\ny\n",
			False
		),
		("php", "空の本体の関数の定義を１行へ潰し，独立コメントを除いた候補", "w <?php\nfunction f() {\n// k\n}\n?>x\n", "w <?php function f() {} ?>x\n", False),
		("php", "１文だけの１行のタグの，置ける行の無い独立コメントの除去", "<?php\n// k\na();\n?>\nx\n", "<?php a(); ?>\nx\n", True),
		("php", "波括弧を省いた単一文の本体の１行のタグの，置ける行の無い独立コメントの除去", "<?php\n// k\nif ($a) { b(); }\n?>\n", "<?php if($a) b(); ?>\n", True),
		("php", "空のクラスの１行のタグの，置ける行の無い独立コメントの除去", "<?php\n// k\nclass A {}\n?>\n", "<?php class A {} ?>\n", True),
		(
			"php",
			"名前の並びの波括弧だけを持つ１行のタグの，置ける行の無い独立コメントの除去",
			"<p><?php\n// k\nuse A\\{B, C};\n?>\nx\n",
			"<p><?php use A\\{ B, C }; ?>\nx\n",
			True
		)
	]
)

# ERB のタグのコメントを除けるのは，必ず改行する境界（整形仕様 7.2.1）を持たない１行のタグだけとする（整形仕様 7.2.2，8.6）
SELF_CHECK_PAIRS.extend(
	[
		("erb", "２文のタグを１行へ潰し，先頭の独立コメントを除いた候補", "<%\n# k\nfoo\nbar\n%>x\n", "<% foo; bar %>x\n", False),
		("erb", "２文のタグを１行へ潰し，文の間の独立コメントを除いた候補", "<%\nfoo\n# k\nbar\n%>x\n", "<% foo; bar %>x\n", False),
		("erb", "２文のタグを１行へ潰し，前の文の行末コメントを除いた候補", "<%\nfoo # k\nbar\n%>x\n", "<% foo; bar %>x\n", False),
		("erb", "２文のタグを１行へ潰し，後の文の行末コメントを除いた候補", "<%\nfoo\nbar # k\n%>x\n", "<% foo; bar %>x\n", False),
		("erb", "３文のタグを１行へ潰し，全ての独立コメントを除いた候補", "<%\n# k\na\n# m\nb\n# n\nc\n%>x\n", "<% a; b; c %>x\n", False),
		("erb", "２文の分岐の本体を１行へ潰し，独立コメントを除いた候補", "<%\nif a\n# k\nb\nc\nend\n%>x\n", "<% if a then b; c end %>x\n", False),
		("erb", "メソッドの本体を１行へ潰し，独立コメントを除いた候補", "<%\ndef f\n# k\na\nb\nend\n%>x\n", "<% def f; a; return b; end %>x\n", False),
		(
			"erb",
			"式のタグの２文のブロックを１行へ潰し，独立コメントを除いた候補",
			"<%=\n# k\nitems.map do |a|\nb(a)\nc(a)\nend\n%>x\n",
			"<%= items.map do |a| b(a); c(a) end %>x\n",
			False
		),
		(
			"erb",
			"２文の else 節を１行へ潰し，独立コメントを除いた候補",
			"<%\nif a\nb\nelse\n# k\nc\nd\nend\n%>x\n",
			"<% if a then b else c; d end %>x\n",
			False
		),
		("erb", "地の文の後の文と閉じを１行へ潰し，独立コメントを除いた候補", "<% if a %>y<%\n# k\nfoo\nend\n%>x\n", "<% if a %>y<% foo; end %>x\n", False),
		("erb", "空の本体のメソッドの定義を１行へ潰し，独立コメントを除いた候補", "w <%\ndef f\n# k\nend\n%>x\n", "w <% def f; end %>x\n", False),
		("erb", "パターンの分岐の節を１行へ潰し，独立コメントを除いた候補", "w <%\n# k\ncase a\nin 1\nb\nend\n%>x\n", "w <% case a; in 1 then b; end %>x\n", False),
		("erb", "修飾子化して１行に為るタグの，置ける行の無い独立コメントの除去", "<%\nif a\n# k\nb\nend\n%>x\n", "<% b if a %>x\n", True),
		("erb", "全ての節が単一文の１行の分岐の，置ける行の無い独立コメントの除去", "<%\nif a\n# k\nb\nelse\nc\nend\n%>x\n", "<% if a then b else c end %>x\n", True),
		(
			"erb",
			"全ての節が単一文の１行の値の分岐の，置ける行の無い独立コメントの除去",
			"w <%\n# k\ncase a\nwhen 1\nb\nend\n%>x\n",
			"w <% case a when 1 then b end %>x\n",
			True
		),
		(
			"erb",
			"閉じだけの１行のタグの，置ける行の無い独立コメントの除去",
			"<% items.each do |a| %>y<%\n# k\nend\n%>x\n",
			"<% items.each do |a| %>y<% end %>x\n",
			True
		)
	]
)

# ERB のコメントタグの，処理系が読むエンコーディング宣言の保存（整形仕様 5.1.2）と，半角の字だけの本文の文字種（整形仕様 8.3）
SELF_CHECK_PAIRS.extend(
	[
		("erb", "エンコーディング宣言のコロンを全角へ換えた候補", "<%# coding: cp932 %>\n<%= a %>\n", "<%# coding： cp932 %>\n<%= a %>\n", False),
		("erb", "既定と同じエンコーディング宣言のコロンを全角へ換えた候補", "<%# coding: utf-8 %>\n<%= a %>\n", "<%# coding： utf-8 %>\n<%= a %>\n", False),
		("erb", "エンコーディング宣言の等号を全角へ換えた候補", "<%# coding=cp932 %>\n<%= a %>\n", "<%# coding＝cp932 %>\n<%= a %>\n", False),
		(
			"erb",
			"囲みの在るエンコーディング宣言のコロンを全角へ換えた候補",
			"<%# -*- coding: cp932 -*- %>\n<%= a %>\n",
			"<%# -*- coding： cp932 -*- %>\n<%= a %>\n",
			False
		),
		("erb", "仮引数の宣言の括弧とコロンを全角へ換えた候補", "<%# locals: (a:) %>\n<%= a %>\n", "<%# locals： （a：） %>\n<%= a %>\n", False),
		(
			"erb",
			"凍結の宣言のコロンを全角へ換えた候補",
			"<%# frozen_string_literal: true %>\n<%= a %>\n",
			"<%# frozen_string_literal： true %>\n<%= a %>\n",
			False
		),
		("erb", "エンコーディング宣言の値をバッククォートで囲んだ候補", "<%# coding: cp932 %>\n<%= a %>\n", "<%# coding: `cp932` %>\n<%= a %>\n", False),
		("erb", "全角の字の後のエンコーディング宣言のコロンを全角へ換えた候補", "<%# 説明 coding: utf-8 %>\n<%= a %>\n", "<%# 説明 coding：utf-8 %>\n<%= a %>\n", False),
		(
			"erb",
			"全角の字を持つコメントタグの後の，半角の字だけのコメントタグのコロンを全角へ換えた候補",
			"<%# 説明 %>\n<%# abc: d %>\n<%= a %>\n",
			"<%# 説明 %>\n<%# abc：d %>\n<%= a %>\n",
			False
		),
		(
			"erb",
			"全角の字を持つコメントタグの後の，半角の字だけのコメントタグの中で閉じる括弧を全角へ換えた候補",
			"<%# 説明 %>\n<%# locals: (a:) %>\n<%= a %>\n",
			"<%# 説明 %>\n<%# locals: （a:） %>\n<%= a %>\n",
			False
		),
		(
			"erb",
			"半角の字だけのコメントタグの中で閉じる括弧の，片側だけを全角へ換えた候補",
			"<%# 説明 %>\n<%# (c) %>\n<%= a %>\n",
			"<%# 説明 %>\n<%# （c) %>\n<%= a %>\n",
			False
		),
		("erb", "半角の字だけのコメントタグの中で閉じる山括弧を全角へ換えた候補", "<%# 説明 %>\n<%# <c> %>\n<%= a %>\n", "<%# 説明 %>\n<%# ＜c＞ %>\n<%= a %>\n", False),
		("erb", "エンコーディング宣言の前後の空白の整形", "<%#coding:utf-8%>\n<%= a %>\n", "<%# coding:utf-8 %>\n<%= a %>\n", True),
		("erb", "宣言でないコメントタグのコロンの全角化", "<%# 説明: x %>\n<%= a %>\n", "<%# 説明：x %>\n<%= a %>\n", True),
		("erb", "全角の字を持つ他のコメントタグの括弧と対応する括弧の全角化", "<%# 説明 ( 甲 %><%# abc ) %>\n<%= a %>\n", "<%# 説明（甲 %><%# abc） %>\n<%= a %>\n", True),
		("erb", "半角の字の後の全角のコロンの半角化", "<%# a： b %>\n<%= a %>\n", "<%# a: b %>\n<%= a %>\n", True)
	]
)

# 行末コメントを前のコードの行末に置く事の，次の行の空文の `;` と，除かれる区切だけの行の `;` に依らない照合（整形仕様 8.1.1, 8.2, 8.5.3, 8.6）
SELF_CHECK_PAIRS.extend(
	[
		("javascript", "空文だけの行の行末コメントを独立コメントへ変えた候補", "a();\n; // k\nb();\n", "a();\n// k\nb();\n", False),
		("javascript", "空文だけの行の行末コメントを次の文の行末へ移した候補", "a();\n; // k\nb();\n", "a();\nb(); // k\n", False),
		("php", "空文だけの行の行末コメントを独立コメントへ変えた候補", "<?php\na();\n; // k\nb();\n", "<?php\na();\n// k\nb();\n", False),
		("php", "空文だけの行の行末コメントを次の文の行末へ移した候補", "<?php\na();\n; // k\nb();\n", "<?php\na();\nb(); // k\n", False),
		("ruby", "空文だけの行の行末コメントを独立コメントへ変えた候補", "a\n; # k\nb\n", "a\n# k\nb\n", False),
		("ruby", "空文だけの行の行末コメントを次の文の行末へ移した候補", "a\n; # k\nb\n", "a\nb # k\n", False),
		(
			"csharp",
			"空文だけの行の行末コメントを独立コメントへ変えた候補",
			"class A {\n\tvoid F() {\n\t\tG();\n\t\t; // k\n\t\tH();\n\t}\n}\n",
			"class A {\n\t/**\n\t * <summary></summary>\n\t */\n\tvoid F() {\n\t\tG();\n\t\t// k\n\t\tH();\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"go",
			"空文だけの行の行末コメントを独立コメントへ変えた候補",
			"package a\n\nfunc f() {\n\tg()\n\t; // k\n\th()\n}\n",
			"package a\n\n// f\nfunc f() {\n\tg()\n\t// k\n\th()\n\treturn\n}\n",
			False
		),
		(
			"java",
			"空文だけの行の行末コメントを次の文の行末へ移した候補",
			"class A {\n\tvoid f() {\n\t\ta();\n\t\t; // k\n\t\tb();\n\t}\n}\n",
			"class A {\n\t/**\n\t *\n\t */\n\tvoid f() {\n\t\ta();\n\t\tb(); // k\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"kotlin",
			"区切だけの行の行末コメントを独立コメントへ変えた候補",
			"fun f() {\n\tg()\n\t; // k\n\th()\n}\n",
			"/**\n *\n */\nfun f() {\n\tg()\n\t// k\n\th()\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"区切だけの行の行末コメントを独立コメントへ変えた候補",
			"func f() {\n\tg()\n\t; // k\n\th()\n}\n",
			"/**\n *\n */\nfunc f() {\n\tg()\n\t// k\n\th()\n\treturn\n}\n",
			False
		),
		("scss", "区切だけの行の行末コメントを独立コメントへ変えた候補", "a {\n\tb: c;\n\t; // k\n\td: e;\n}\n", "a {\n\tb: c;\n\t// k\n\td: e;\n}\n", False),
		(
			"javascript",
			"クラスの本体の区切だけの行の行末コメントを独立コメントへ変えた候補",
			"class A {\n\ta = 1;\n\t; // k\n\tb = 2;\n}\n",
			"class A {\n\ta = 1;\n\t// k\n\tb = 2;\n}\n",
			False
		),
		("javascript", "前にコードの無い区切だけの行の行末コメントを独立コメントへ変えた候補", "; // k\nb();\n", "// k\nb();\n", False),
		(
			"go",
			"空文だけの行の行末コメントを，補った返戻の行末へ移した候補",
			"package a\n\nfunc f() {\n\ta()\n\tx = 1\n\t; // k\n}\n",
			"package a\n\n// f\nfunc f() {\n\ta()\n\tx = 1\n\treturn // k\n}\n",
			False
		),
		("erb", "タグの頭の空文の行末コメントを次の文の行末へ移した候補", "<% ; # k\na\nb\n%>\ny\n", "<%\na # k\nb\n%>\ny\n", False),
		("erb", "タグの頭の空文の行末コメントを除いた候補", "<% ; # k\na\nb\n%>\ny\n", "<%\na\nb\n%>\ny\n", False),
		("erb", "開始の区切の次の行の空文の行末コメントを次の文の行末へ移した候補", "x\n<%\n; # k\na\n%>\n", "x\n<%\na # k\n%>\n", False),
		("javascript", "空文だけの行の行末コメントの，前の文の行末への移動", "a();\n; // k\nb();\n", "a(); // k\nb();\n", True),
		("javascript", "空文だけの行の行末コメントの，前の文の行末コメントの後への追加", "a(); // j\n; // k\nb();\n", "a(); // j // k\nb();\n", True),
		(
			"javascript",
			"本体の頭の空文だけの行の行末コメントの，見出の行末への移動",
			"function f() {\n; // k\na();\nb();\n}\n",
			"/**\n *\n */\nfunction f() { // k\n\ta();\n\tb();\n\treturn;\n}\n",
			True
		),
		(
			"csharp",
			"空文だけの行の行末コメントの，前の文の行末への移動",
			"class A {\n\tvoid F() {\n\t\tG();\n\t\t; // k\n\t\tH();\n\t}\n}\n",
			"class A {\n\t/**\n\t * <summary></summary>\n\t */\n\tvoid F() {\n\t\tG(); // k\n\t\tH();\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"メンバーの間の区切だけの行の行末コメントの，前のメンバーの行末への移動",
			"class A {\n\tint a;\n\t; // k\n\tint b;\n}\n",
			"class A {\n\tint a; // k\n\tint b;\n}\n",
			True
		),
		(
			"go",
			"空文だけの行の行末コメントの，返戻を補った本体の最後の文の行末への移動",
			"package a\n\nfunc f() {\n\ta()\n\tx = 1\n\t; // k\n}\n",
			"package a\n\n// f\nfunc f() {\n\ta()\n\tx = 1 // k\n\treturn\n}\n",
			True
		),
		("erb", "タグの頭の空文を除いた行の行末コメントの保持", "<% ; # k\na\nb\n%>\ny\n", "<% # k\na\nb\n%>\ny\n", True),
		("erb", "開始の区切の次の行の空文の行末コメントの，開始の区切の行末への移動", "x\n<%\n; # k\na\n%>\n", "x\n<% # k\na\n%>\n", True),
		("css", "前にコードの無い区切だけの行を残した時の，其の行末コメントの保持", "; /* k */\na {\n\tb: c;\n}\n", "; /* k */\n\na {\n\tb: c;\n}\n", True),
		("javascript", "空文だけの行を残した時の，其の行末コメントの保持", "a();\n; // k\nb();\n", "a();\n; // k\nb();\n", True),
		("ruby", "空文だけの波括弧のブロックの見出の行末コメントを除いた候補", "a.each { # k\n;\n}\n", "a.each {}\n", False),
		("ruby", "空文だけの do のブロックの見出の行末コメントを除いた候補", "a.each do # k\n;\nend\n", "a.each do end\n", False),
		("ruby", "空文だけの分岐の見出の行末コメントを除いた候補", "if c then # k\n;\nend\n", "if c then end\n", False),
		("ruby", "本体の頭に空文の在る分岐を修飾子化し，見出の行末コメントを除いた候補", "if c then # k\n;\ny\nend\n", "y if c\n", False),
		("ruby", "空文だけの反復の見出の行末コメントを除いた候補", "while c do # k\n;\nend\n", "while c do end\n", False),
		("ruby", "空文だけのクラスの見出の行末コメントを除いた候補", "class A # k\n;\nend\n", "class A end\n", False),
		("ruby", "空文だけのメソッドの見出の行末コメントを除いた候補", "def f # k\n;\nend\n", "#\ndef f() end\n", False),
		("ruby", "空文だけのラムダの見出の行末コメントを除いた候補", "x = -> { # k\n;\n}\n", "x = -> {}\n", False),
		("ruby", "空文だけの行の行末コメントの本文を変えて積んだ候補", "begin\n; # k1\n; # k2\nend\n", "begin # 1 # k2\nend\n", False),
		("ruby", "空文だけの２行の行末コメントの１つを除いた候補", "begin\n; # k1\n; # k2\nend\n", "begin # k2\nend\n", False),
		("javascript", "次の行が空文の行末コメントを除いた候補", "a(); // k\n;\nb();\n", "a();\nb();\n", False),
		("javascript", "本体の空文が次の行に在る反復の行末コメントを除いた候補", "while (a()) // k\n;\nb();\n", "while(a());\n\nb();\n", False),
		(
			"go",
			"次の行が空文の行末コメントを除いた候補",
			"package a\n\nfunc f() {\n\tg() // k\n\t;\n\th()\n}\n",
			"package a\n\n// f\nfunc f() {\n\tg()\n\th()\n\treturn\n}\n",
			False
		),
		(
			"rust",
			"次の行が空文の行末コメントを除いた候補",
			"fn f() {\n\tg(); // k\n\t;\n\th();\n}\n",
			"/**\n *\n */\nfn f() {\n\tg();\n\th();\n\treturn;\n}\n",
			False
		),
		("cpp", "次の行が空の宣言の型の見出の行末コメントを除いた候補", "struct A { // k\n\t;\n\tint a;\n};\n", "struct A {\n\tint a;\n};\n", False),
		(
			"php",
			"次の行が空文で，其の後に停止後のデータの在る行末コメントを除いた候補",
			"<?php\na(); // k\n;\n__halt_compiler();data\n",
			"<?php\na();\n\n__halt_compiler();data\n",
			False
		),
		("ruby", "空文だけの波括弧のブロックの見出の行末コメントの保持", "a.each { # k\n;\n}\n", "a.each {} # k\n", True),
		("ruby", "本体の頭に空文の在る分岐の修飾子化と，見出の行末コメントの保持", "if c then # k\n;\ny\nend\n", "y if c # k\n", True),
		("ruby", "空文だけの２行の行末コメントの，見出の行末への移動", "begin\n; # k1\n; # k2\nend\n", "begin end # k1 # k2\n", True),
		("ruby", "ヒアドキュメントの後の空文の行の行末コメントの，開始の行の行末への移動", "x = <<~E\nt\nE\n; # k\nb\n", "x = <<~E # k\nt\nE\n\nb\n", True),
		("javascript", "本体の空文が次の行に在る反復の行末コメントの保持", "while (a()) // k\n;\nb();\n", "while(a()); // k\n\nb();\n", True),
		(
			"javascript",
			"次の行の空文を残した時の，前の文の行末コメントの保持",
			"switch (a) {\ncase 1:\n\tb();\n\tbreak; // k\n\t;\ndefault:\n\tc();\n}\n",
			"switch(a) {\ncase 1:\n\tb();\n\tbreak; // k\n\t;\ndefault:\n\tc();\n}\n",
			True
		),
		(
			"php",
			"文の終わりの直後が停止後のデータの，置ける行末の無い行末コメントの除去",
			"<?php\na();\n__halt_compiler() // k\n;data\n",
			"<?php\na();\n\n__halt_compiler();data\n",
			True
		),
		(
			"csharp",
			"XML の項目の要素の本文の頭の区切子の除去",
			"class A {\n\t/// <summary>: 標高</summary>\n\tpublic int B;\n}\n",
			"class A {\n\t/**\n\t * <summary>標高</summary>\n\t */\n\tpublic int B;\n}\n",
			True
		),
		(
			"csharp",
			"XML の項目の要素の本文の頭の区切子と語を除いた候補",
			"class A {\n\t/// <summary>: 標高</summary>\n\tpublic int B;\n}\n",
			"class A {\n\t/**\n\t * <summary>高</summary>\n\t */\n\tpublic int B;\n}\n",
			False
		),
		(
			"csharp",
			"XML の項目でない要素の本文の頭の区切子を除いた候補",
			"class A {\n\t/// <summary>高さ<para>: 標高</para></summary>\n\tpublic int B;\n}\n",
			"class A {\n\t/**\n\t * <summary>高さ<para>標高</para></summary>\n\t */\n\tpublic int B;\n}\n",
			False
		),
		(
			"rust",
			"１行に畳んだ本体のメンバーのドキュメントの見出の，通常コメントへの変更",
			"struct A {\n\t/// alpha\n\t///\n\t/// # Returns\n\t/// beta\n\tb: u8,\n}\n",
			"// alpha\n// # Returns\n// beta\nstruct A { b: u8 }\n",
			True
		),
		(
			"rust",
			"１行に畳んだ本体のメンバーのドキュメントの見出の本文を除いた候補",
			"struct A {\n\t/// alpha\n\t///\n\t/// # Returns\n\t/// beta\n\tb: u8,\n}\n",
			"// alpha\n// # Returns\nstruct A { b: u8 }\n",
			False
		),
		(
			"rust",
			"１行に畳んだ本体のメンバーのドキュメントの見出と本文の順を変えた候補",
			"struct A {\n\t/// alpha\n\t///\n\t/// # Returns\n\t/// beta\n\tb: u8,\n}\n",
			"// alpha\n// beta\n// # Returns\nstruct A { b: u8 }\n",
			False
		),
		(
			"swift",
			"ネストした仮引数の行の内，名前の無い行の本文としての保持",
			"/// alpha\n///\n/// - Parameters:\n///   - : beta\n///   - b: gamma\nfunc f(b: Int) {\n\tg()\n}\n",
			"/**\n * alpha\n * - Parameters:\n * -: beta\n * - Parameter b: gamma\n */\nfunc f(b: Int) {\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"ネストした仮引数の行の内，名前の無い行を除いた候補",
			"/// alpha\n///\n/// - Parameters:\n///   - : beta\n///   - b: gamma\nfunc f(b: Int) {\n\tg()\n}\n",
			"/**\n * alpha\n * - Parameters:\n * - Parameter b: gamma\n */\nfunc f(b: Int) {\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"csharp",
			"複数行の要素を持つ行形式のドキュメントの，仮引数の項目の並替",
			"class A {\n\t/// <summary>\n\t/// alpha\n\t/// </summary>\n\t/// <param name=\"c\">gamma</param>\n\t/// <param name=\"b\">beta</param>\n\tint F(int b, int c) {\n\t\treturn b;\n\t}\n}\n",
			"class A {\n\t/**\n\t * <summary>\n\t * alpha\n\t * </summary>\n\t * <param name=\"b\">beta</param>\n\t * <param name=\"c\">gamma</param>\n\t * <returns></returns>\n\t */\n\tint F(int b, int c) {\n\t\treturn b;\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"複数行の要素を持つ行形式のドキュメントの，仮引数の説明を入れ替えた候補",
			"class A {\n\t/// <summary>\n\t/// alpha\n\t/// </summary>\n\t/// <param name=\"c\">gamma</param>\n\t/// <param name=\"b\">beta</param>\n\tint F(int b, int c) {\n\t\treturn b;\n\t}\n}\n",
			"class A {\n\t/**\n\t * <summary>\n\t * alpha\n\t * </summary>\n\t * <param name=\"b\">gamma</param>\n\t * <param name=\"c\">beta</param>\n\t * <returns></returns>\n\t */\n\tint F(int b, int c) {\n\t\treturn b;\n\t}\n}\n",
			False
		),
		(
			"go",
			"初期値の異なる複数の宣言の統合",
			"package a\n\nfunc f() {\n\t// alpha\n\tvar b = g(1) + 2\n\n\t// beta\n\tvar c = h(3)\n\ti(b, c)\n}\n",
			"package a\n\n// f\nfunc f() {\n\t// alpha\n\t// beta\n\tvar b, c = g(1) + 2, h(3)\n\ti(b, c)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"初期値の順を入れ替えて統合した候補",
			"package a\n\nfunc f() {\n\t// alpha\n\tvar b = g(1) + 2\n\n\t// beta\n\tvar c = h(3)\n\ti(b, c)\n}\n",
			"package a\n\n// f\nfunc f() {\n\t// alpha\n\t// beta\n\tvar b, c = h(3), g(1) + 2\n\ti(b, c)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"統合した宣言の説明を落とした候補",
			"package a\n\nfunc f() {\n\t// alpha\n\tvar b = g(1) + 2\n\n\t// beta\n\tvar c = h(3)\n\ti(b, c)\n}\n",
			"package a\n\n// f\nfunc f() {\n\t// alpha\n\tvar b, c = g(1) + 2, h(3)\n\ti(b, c)\n\treturn\n}\n",
			False
		),
		(
			"go",
			"メンバーの無いインターフェースの戻値を持つ関数の空白の追加",
			"package a\n\n// alpha\nfunc f(b any) (interface{}, error) {\n\treturn nil, nil\n}\n",
			"package a\n\n// alpha\nfunc f(b any) (interface {}, error) {\n\treturn nil, nil\n}\n",
			True
		),
		(
			"go",
			"メンバーの無いインターフェースを構造体へ変えた候補",
			"package a\n\n// alpha\nfunc f(b any) (interface{}, error) {\n\treturn nil, nil\n}\n",
			"package a\n\n// alpha\nfunc f(b any) (struct {}, error) {\n\treturn nil, nil\n}\n",
			False
		),
		(
			"go",
			"括弧の中の，ASCII の英数字・`_` でない字が続く感嘆符の後への空白の追加",
			"package a\n\n// alpha (b != c) d\nfunc f() {\n\tg()\n}\n",
			"package a\n\n// alpha (b! = c) d\nfunc f() {\n\tg()\n\treturn\n}\n",
			True
		),
		(
			"go",
			"括弧の中の感嘆符の後の語を落とした候補",
			"package a\n\n// alpha (b != c) d\nfunc f() {\n\tg()\n}\n",
			"package a\n\n// alpha (b! =) d\nfunc f() {\n\tg()\n\treturn\n}\n",
			False
		),
		(
			"javascript",
			"複数行の JSX の要素の開始タグの中の行末コメントの，要素の終わりの行の行末への移動",
			"function f() {\n\treturn (\n\t\t<A\n\t\t\tb=\"beta\" // alpha\n\t\t\tc=\"gamma\"\n\t\t>\n\t\t\t<D>{h => {\n\t\t\t\ta();\n\t\t\t\tb();\n\t\t\t}}</D>\n\t\t</A>\n\t);\n}\n",
			"/**\n *\n * @return\n */\nfunction f() {\n\treturn (\n\t\t<A b=\"beta\" c=\"gamma\">\n\t\t\t<D>\n\t\t\t\t{\n\t\t\t\t\th => {\n\t\t\t\t\t\ta();\n\t\t\t\t\t\tb();\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t</D>\n\t\t</A> // alpha\n\t);\n}\n",
			True
		),
		(
			"javascript",
			"複数行の JSX の要素の開始タグの中の行末コメントの本文を変えた候補",
			"function f() {\n\treturn (\n\t\t<A\n\t\t\tb=\"beta\" // alpha\n\t\t\tc=\"gamma\"\n\t\t>\n\t\t\t<D>{h => {\n\t\t\t\ta();\n\t\t\t\tb();\n\t\t\t}}</D>\n\t\t</A>\n\t);\n}\n",
			"/**\n *\n * @return\n */\nfunction f() {\n\treturn (\n\t\t<A b=\"beta\" c=\"gamma\">\n\t\t\t<D>\n\t\t\t\t{\n\t\t\t\t\th => {\n\t\t\t\t\t\ta();\n\t\t\t\t\t\tb();\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t</D>\n\t\t</A> // beta\n\t);\n}\n",
			False
		),
		(
			"javascript",
			"複数行の JSX の要素の開始タグの中の行末コメントを，要素の本文の文の行末へ移した候補",
			"function f() {\n\treturn (\n\t\t<A\n\t\t\tb=\"beta\" // alpha\n\t\t\tc=\"gamma\"\n\t\t>\n\t\t\t<D>{h => {\n\t\t\t\ta();\n\t\t\t\tb();\n\t\t\t}}</D>\n\t\t</A>\n\t);\n}\n",
			"/**\n *\n * @return\n */\nfunction f() {\n\treturn (\n\t\t<A b=\"beta\" c=\"gamma\">\n\t\t\t<D>\n\t\t\t\t{\n\t\t\t\t\th => {\n\t\t\t\t\t\ta(); // alpha\n\t\t\t\t\t\tb();\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t</D>\n\t\t</A>\n\t);\n}\n",
			False
		),
		(
			"javascript",
			"複数行の JSX の要素の開始タグの中の行末コメントを，要素の終わりより後の行の行末へ移した候補",
			"function f() {\n\treturn (\n\t\t<A\n\t\t\tb=\"beta\" // alpha\n\t\t\tc=\"gamma\"\n\t\t>\n\t\t\t<D>{h => {\n\t\t\t\ta();\n\t\t\t\tb();\n\t\t\t}}</D>\n\t\t</A>\n\t);\n}\n",
			"/**\n *\n * @return\n */\nfunction f() {\n\treturn (\n\t\t<A b=\"beta\" c=\"gamma\">\n\t\t\t<D>\n\t\t\t\t{\n\t\t\t\t\th => {\n\t\t\t\t\t\ta();\n\t\t\t\t\t\tb();\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t</D>\n\t\t</A>\n\t); // alpha\n}\n",
			False
		),
		(
			"python",
			"本体の終わりの文の行末コメントの後への返戻の追加",
			"def f(a):\n    with a:\n        g(a)  # alpha\n\n\ndef h():\n    g(1)\n",
			"def f(a):\n\twith a:\n\t\tg(a) # alpha\n\treturn\n\ndef h():\n\tg(1)\n\treturn\n",
			True
		),
		(
			"python",
			"本体の終わりの文の行末コメントを，追加した返戻の行末へ移した候補",
			"def f(a):\n    with a:\n        g(a)  # alpha\n\n\ndef h():\n    g(1)\n",
			"def f(a):\n\twith a:\n\t\tg(a)\n\treturn # alpha\n\ndef h():\n\tg(1)\n\treturn\n",
			False
		),
		(
			"javascript",
			"実引数の無名関数のドキュメントの，通常コメントへの変更",
			"g(\n\t/** alpha */\n\tfunction() {\n\t\treturn 1;\n\t}\n);\n",
			"g(\n\t// alpha\n\tfunction() {\n\t\treturn 1;\n\t}\n);\n",
			True
		),
		(
			"javascript",
			"実引数の無名関数のドキュメントの本文を落とした候補",
			"g(\n\t/** alpha */\n\tfunction() {\n\t\treturn 1;\n\t}\n);\n",
			"g(\n\t//\n\tfunction() {\n\t\treturn 1;\n\t}\n);\n",
			False
		),
		(
			"javascript",
			"メソッドを持つ配列の要素のドキュメントの，通常コメントへの変更",
			"const a = [\n\t/** alpha */\n\t{ a: 1, b() { c(); } },\n\t{ a: 2 }\n];\n",
			"const a = [\n\t// alpha\n\t{\n\t\ta: 1,\n\t\t/**\n\t\t *\n\t\t */\n\t\tb() {\n\t\t\tc();\n\t\t\treturn;\n\t\t}\n\t},\n\t{ a: 2 }\n];\n",
			True
		),
		(
			"javascript",
			"メソッドを持つ配列の要素のドキュメントの本文を変えた候補",
			"const a = [\n\t/** alpha */\n\t{ a: 1, b() { c(); } },\n\t{ a: 2 }\n];\n",
			"const a = [\n\t// beta\n\t{\n\t\ta: 1,\n\t\t/**\n\t\t *\n\t\t */\n\t\tb() {\n\t\t\tc();\n\t\t\treturn;\n\t\t}\n\t},\n\t{ a: 2 }\n];\n",
			False
		)
	]
)

# 行末コメントの積んだ記号は，其の言語の行形式の記号の全てを文の終わりの後の空白に続く記号として読み，前置の記号を揃える（整形仕様 8.4.4，8.5.5）
SELF_CHECK_PAIRS.extend(
	[
		("c", "列挙子の行末の `//!` の並びを，行末へ積む", "enum A { B, //! First //! Next\n\tC };\n", "enum A { B, C }; // First // Next\n", True),
		("c", "列挙子の行末の `//!` の並びの後の物を除いた候補", "enum A { B, //! First //! Next\n\tC };\n", "enum A { B, C }; // First\n", False),
		(
			"c",
			"列挙子の行末の `//!` の並びの後の物の本文を変えた候補",
			"enum A { B, //! First //! Next\n\tC };\n",
			"enum A { B, C }; // First // Text\n",
			False
		),
		(
			"c",
			"列挙子の行末の `//!` の並びの後の物を，次の宣言の行末へ移した候補",
			"enum A { B, //! First //! Next\n\tC };\nint d;\n",
			"enum A { B, C }; // First\nint d; // Next\n",
			False
		),
		(
			"c",
			"文の行末の `//!` の並びを，通常コメントの記号で積む",
			"void f(void) {\n\tuse(1); //! First //! Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // First // Next\n\tuse(2);\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"文の行末の `//!` の並びの後の物を除いた候補",
			"void f(void) {\n\tuse(1); //! First //! Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // First\n\tuse(2);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の行末の `//!` の並びの後の物を，次の文の行末へ移した候補",
			"void f(void) {\n\tuse(1); //! First //! Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // First\n\tuse(2); // Next\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の行末の `//!` の並びの前の物の本文を変えた候補",
			"void f(void) {\n\tuse(1); //! First //! Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // Fist // Next\n\tuse(2);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の行末の `///` の並びを，通常コメントの記号で積む",
			"void f(void) {\n\tuse(1); /// First /// Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // First // Next\n\tuse(2);\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"文の行末の `///` の並びの前の物を除いた候補",
			"void f(void) {\n\tuse(1); /// First /// Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // Next\n\tuse(2);\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"文の行末の `///` の並びの後の物を，次の文の行末へ移した候補",
			"void f(void) {\n\tuse(1); /// First /// Next\n\tuse(2);\n}\n",
			"/**\n *\n */\nvoid f(void) {\n\tuse(1); // First\n\tuse(2); // Next\n\treturn;\n}\n",
			False
		),
		("rust", "列挙子の行末の物の後へ，型の後の `//!` を積む", "enum A { B, // a\n\tC } //! b\n", "enum A { B, C } // a //! b\n", True),
		("rust", "型の後の `//!` を除いた候補", "enum A { B, // a\n\tC } //! b\n", "enum A { B, C } // a\n", False),
		("rust", "型の後の `//!` の本文を変えた候補", "enum A { B, // a\n\tC } //! b\n", "enum A { B, C } // a //! c\n", False)
	]
)

# 列挙を１行へ集めた時の，前の行の列挙子を対象とする独立行のドキュメントの記法の，列挙の前への移動（整形仕様 8.4.1，8.5.4）
SELF_CHECK_PAIRS.extend(
	[
		("c", "独立行の `//!<` を，列挙の前の独立コメントとする", "enum A { B, //!< a\n\t//!< c\n\tC };\n", "// c\nenum A { B, C }; // a\n", True),
		("c", "独立行の `//!<` を除いた候補", "enum A { B, //!< a\n\t//!< c\n\tC };\n", "enum A { B, C }; // a\n", False),
		("c", "独立行の `//!<` の本文を変えた候補", "enum A { B, //!< a\n\t//!< c\n\tC };\n", "// d\nenum A { B, C }; // a\n", False),
		(
			"c",
			"独立行の `//!<` を，前の宣言の前へ移した候補",
			"int d;\nenum A { B, //!< a\n\t//!< c\n\tC };\n",
			"// c\nint d;\nenum A { B, C }; // a\n",
			False
		)
	]
)

# 閉じて居ないコード例を持つドキュメントへ統合した本文は，統合の後の並びを１つの本文として読む（整形仕様 8.3.2, 8.4.4, 8.4.6）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"コード例の中と為る通常コメントの行を，字を変えずに統合する",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * ; beta\n * ...\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"コード例の中と為る行の頭の区切子を除いた候補",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * beta\n * ...\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"コード例の中と為る区切子だけの行を除いた候補",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * ; beta\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"コード例の中と為る行を除いた候補",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * ...\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"コード例の中と為る行を，コード例の前へ移した候補",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\n",
			"/**\n * Alpha\n * ; beta\n * ```\n * ...\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"コード例の中と為る行を，次の関数のドキュメントへ移した候補",
			"/**\n * Alpha\n * ```\n */\n// ; beta\n// ...\nvoid f() {}\nvoid g() {}\n",
			"/**\n * Alpha\n * ```\n * ...\n */\nvoid f() {}\n/**\n * ; beta\n */\nvoid g() {}\n",
			False
		),
		(
			"cpp",
			"上のコード例の区切子を保ち，後の項目の前へ通常コメントを統合する",
			"/**\n * Alpha\n * ```\n * ; gamma\n */\n/**\n * Delta\n * ; @note epsilon\n */\n// ; zeta\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * ; gamma\n */\n/**\n * Delta\n * zeta\n * @note epsilon\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"上のコード例の区切子の欠落",
			"/**\n * Alpha\n * ```\n * ; gamma\n */\n/**\n * Delta\n * ; @note epsilon\n */\n// ; zeta\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * gamma\n */\n/**\n * Delta\n * zeta\n * @note epsilon\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"最後のドキュメントの項目の欠落",
			"/**\n * Alpha\n * ```\n * ; gamma\n */\n/**\n * Delta\n * ; @note epsilon\n */\n// ; zeta\nvoid f() {}\n",
			"/**\n * Alpha\n * ```\n * ; gamma\n */\n/**\n * Delta\n * zeta\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"上のコード例とは独立した囲みと後の項目の保持",
			"/**\n * ```\n */\n/**\n * Alpha\n * ; @return beta\n */\n// ```\nvoid f(int x) {}\n",
			"/**\n * ```\n */\n/**\n * Alpha\n * ```\n * ; @return beta\n */\nvoid f(int x) {}\n",
			True
		),
		(
			"cpp",
			"上のコード例とは独立した囲みと後の項目の欠落",
			"/**\n * ```\n */\n/**\n * Alpha\n * ; @return beta\n */\n// ```\nvoid f(int x) {}\n",
			"/**\n * ```\n */\n/**\n * Alpha\n * ```\n * ; @return\n */\nvoid f(int x) {}\n",
			False
		),
		(
			"cpp",
			"最後の説明への通常コメントの統合",
			"/**\n * Alpha\n * @note beta\n */\n/**\n * Gamma\n * @note delta\n */\n// epsilon\nvoid f() {}\n",
			"/**\n * Alpha\n * @note beta\n */\n/**\n * Gamma\n * epsilon\n * @note delta\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"２つの記録の項目の交換",
			"/**\n * Alpha\n * @note beta\n */\n/**\n * Gamma\n * @note delta\n */\n// epsilon\nvoid f() {}\n",
			"/**\n * Alpha\n * @note delta\n */\n/**\n * Gamma\n * epsilon\n * @note beta\n */\nvoid f() {}\n",
			False
		),
		(
			"cpp",
			"項目の後への通常コメントの移動",
			"/**\n * Alpha\n * @note beta\n */\n/**\n * Gamma\n * @note delta\n */\n// epsilon\nvoid f() {}\n",
			"/**\n * Alpha\n * @note beta\n */\n/**\n * Gamma\n * @note delta\n * epsilon\n */\nvoid f() {}\n",
			False
		)
	]
)

# 改行を含む囲みの後の行形式は，開始の前に同じ行のコードが在る行末コメントで，囲みの後へ積む（整形仕様 8.1.1，8.5.5）
SELF_CHECK_PAIRS.extend(
	[
		("javascript", "改行を含む囲みと其の後の行形式を，文の行末へ積む", "a(); /* k\n */ // n\nb();\n", "a(); // k // n\nb();\n", True),
		("javascript", "改行を含む囲みの後の行形式を除いた候補", "a(); /* k\n */ // n\nb();\n", "a(); // k\nb();\n", False),
		("javascript", "改行を含む囲みを除いた候補", "a(); /* k\n */ // n\nb();\n", "a(); // n\nb();\n", False),
		("javascript", "改行を含む囲みの後の行形式を，次の文の行末へ移した候補", "a(); /* k\n */ // n\nb();\n", "a(); // k\nb(); // n\n", False),
		("javascript", "改行を含む囲みの後の行形式を，次の文の前の独立行へ移した候補", "a(); /* k\n */ // n\nb();\n", "a(); // k\n// n\nb();\n", False),
		("javascript", "改行を含む囲みの後の行形式の本文を変えた候補", "a(); /* k\n */ // n\nb();\n", "a(); // k // m\nb();\n", False),
		("swift", "改行を含む囲みと其の後の行形式を，文の行末へ積む", "a() /* k\n */ // n\nb()\n", "a() // k // n\nb()\n", True),
		("swift", "改行を含む囲みの後の行形式を除いた候補", "a() /* k\n */ // n\nb()\n", "a() // k\nb()\n", False),
		("swift", "改行を含む囲みの後の行形式を，次の文の行末へ移した候補", "a() /* k\n */ // n\nb()\n", "a() // k\nb() // n\n", False),
		("swift", "改行を含む囲みの本文を変えた候補", "a() /* k\n */ // n\nb()\n", "a() // m // n\nb()\n", False)
	]
)

# パーサーが文の分方を読み違えて文の数だけが揃う並びの，行末コメントのアンカーの対応（整形仕様 8.1.1，8.5.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"javascript",
			"`await` の後の行コメントを文の行末へ積み，後の文の行末の物を其の後へ積む",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // q // r\n\tx = c /* s\n\t */;\n\t/* t */ ++d;\n};\n",
			True
		),
		(
			"javascript",
			"`await` の文の行末の物を除いた候補",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // q\n\tx = c /* s\n\t */;\n\t/* t */ ++d;\n};\n",
			False
		),
		(
			"javascript",
			"`await` の後の行コメントを除いた候補",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // r\n\tx = c /* s\n\t */;\n\t/* t */ ++d;\n};\n",
			False
		),
		(
			"javascript",
			"`await` の文の行末の物を，次の文の行末へ移した候補",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // q\n\tx = c /* s\n\t */; // r\n\t/* t */ ++d;\n};\n",
			False
		),
		(
			"javascript",
			"`await` の文の行末の物の本文を変えた候補",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // q // m\n\tx = c /* s\n\t */;\n\t/* t */ ++d;\n};\n",
			False
		),
		(
			"javascript",
			"前置の演算子の前の改行を含む囲みを除いた候補",
			"const f = async () => {\n\tawait // q\n\tb; // r\n\tx = c /* s\n\t */ /* t */ ++d\n};\n",
			"const f = async () => {\n\tawait b; // q // r\n\tx = c;\n\t/* t */ ++d;\n};\n",
			False
		)
	]
)

# 前のメンバーのドキュメントの記号へ密着する頭 `<` は記号の一部で，論理行の頭の区切子は其の後から除く（整形仕様 8.3.2，8.5.2）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"メンバーの `//!<` の後の区切子を除く",
			"struct P {\n\tint x; //!< ; a\n\tint y;\n};\n",
			"struct P {\n\tint x; //!< a\n\tint y;\n};\n",
			True
		),
		("c", "メンバーの `//!<` を除いた候補", "struct P {\n\tint x; //!< ; a\n\tint y;\n};\n", "struct P {\n\tint x;\n\tint y;\n};\n", False),
		(
			"c",
			"メンバーの `//!<` の本文を変えた候補",
			"struct P {\n\tint x; //!< ; a\n\tint y;\n};\n",
			"struct P {\n\tint x; //!< b\n\tint y;\n};\n",
			False
		),
		(
			"c",
			"メンバーの `//!<` を，次のメンバーへ移した候補",
			"struct P {\n\tint x; //!< ; a\n\tint y;\n};\n",
			"struct P {\n\tint x;\n\tint y; //!< a\n};\n",
			False
		)
	]
)

# 前のメンバーのドキュメントの直後に積んだ記号は，後の本文の論理行を始め，本文の無い前の論理行を残さない正誤対（整形仕様 8.3.2, 8.5, 8.5.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"メンバー：" + name,
		f"struct P {{\n\tint x; {before}\n\tint y;\n}};\n",
		f"struct P {{\n\tint x; {after}\n\tint y;\n}};\n",
		is_kept
	) for lang in ("c", "cpp") for name, before, after, is_kept in (
		("直後に積んだ `//!` の後の積んだ記号", "//!< //! First //! Next", "//!< First //! Next", True),
		("直後に積んだ `//!<`", "//!< //!< First", "//!< First", True),
		("直後に積んだ `///<` の後の列挙番号", "///< ///< 1. First", "///< 1. First", True),
		("区切子の後の積んだ記号", "//!< ; //! Next", "//!< Next", True),
		("区切子の後の本文の先頭の記号", "///< ; ! ///<", "///< ///<", True),
		("感嘆符の後の文境界", "//!< a! b", "//!< a! //!< b", True),
		("種類の違う積んだ記号", "///< a. //!< b", "///< a //!< b", True),
		("末尾の区切子の除去", "//!< First. ;", "//!< First", True),
		("直後に積んだ `///<` の後の本文を変えた候補", "///< ///< First", "///< Next", False),
		("直後に積んだ `//!` の後の本文を除いた候補", "//!< //! First", "//!<", False),
		("積んだ論理行を除いた候補", "//!< //! First //! Next", "//!< //! //!< First", False),
		("積んだ論理行の順を替えた候補", "//!< First //!< Next", "//!< Next //!< First", False),
		("積んだ論理行の本文を変えた候補", "//!< a! b", "//!< a! //!< c", False),
		("積んだ記号の種類を変えた候補", "//!< a ///< b", "//!< a //!< b", False),
		("積んだ `//!` を前のメンバーの記号へ変えた候補", "//!< a //! b", "//!< a //!< b", False),
		("頭の記号の種類を変えた候補", "//!< a", "///< a", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(lang, "列挙の行末：" + name, f"enum A {{ B, {before}\n\tC }};\n", f"enum A {{ B, C }}; {after}\n", is_kept) for lang in
	("c", "cpp") for name, before, after, is_kept in (
		("直後に積んだ `///<` の後の本文を通常コメントの本文とする", "///< ///< 1. First", "// 1. First", True),
		("直後に積んだ `//!` の後の本文を通常コメントの本文とする", "//!< //! First", "// First", True),
		("直後に積んだ `///<` の後の本文を変えた通常コメントの候補", "///< ///< 1. First", "// 1. Next", False),
		("列挙番号でない点の前の数を除いた通常コメントの候補", "///< ///< 1. First", "// ///< First", False)
	)
)

# 行末へ積んだ論理行の記号は種類を保ち，所属しないドキュメントの記録だけが，最初の記号と同じ記号を共に通常コメントの記号へ変える正誤対（整形仕様 8.1.2, 8.4.3, 8.5.5）
SELF_CHECK_PAIRS.extend(
	(lang, name, form.format(before), form.format(after), is_kept) for lang, form, pairs in (
		(
			"c",
			"struct P {{\n\tint x; {0}\n\tint y;\n}};\n",
			(
				("通常コメントの積んだ記号を `//!<` へ変えた候補", "// a // b", "// a //!< b", False),
				("通常コメントの積んだ記号を `///<` へ変えた候補", "// a // b", "// a ///< b", False),
				("通常コメントの積んだ記号を `//!` へ変えた候補", "// a // b", "// a //! b", False),
				("通常コメントの積んだ記号を `///` へ変えた候補", "// a // b", "// a /// b", False),
				("通常コメントへ積んだ `//!` を `//` へ変えた候補", "// a //! b", "// a // b", False),
				("前のメンバーのドキュメントへ積んだ物を `//` へ変えた候補", "//!< a //!< b", "//!< a // b", False),
				("メンバーの前のメンバーのドキュメントを通常コメントへ変えた候補", "///< a", "// a", False),
				("メンバーの前のメンバーのドキュメントの頭を除いた候補", "//!< a", "//! a", False),
				("所属しない `///` と其の積んだ記号を通常コメントへ変える", "/// a /// b", "// a // b", True),
				("所属しない `///` へ積んだ `//!` を残す", "/// a //! b", "// a //! b", True),
				("囲みの中の積んだ記号を残す", "/* 甲 /// b; */", "// 甲 /// b;", True),
				("囲みの中の積んだ記号の後の本文を変えた候補", "/* 甲 /// b; */", "// 甲 /// c;", False),
				("後に空白だけが在る記号を本文として残した候補", "// 甲．乙 //! ", "// 甲 // 乙 //！", False),
				("本文の無い積んだ記号の除去", "// 甲．乙 //! ", "// 甲 // 乙", True)
			)
		),
		(
			"c",
			"/**\n *\n */\nvoid f() {{\n\tg(1); {0}\n\treturn;\n}}\n",
			(
				("文の行末の積んだ記号を `//!` へ変えた候補", "// a // b", "// a //! b", False),
				("文の行末の `//!` の並びを通常コメントへ変える", "//! a //! b", "// a // b", True),
				("文の行末の `//!` の最初だけを通常コメントへ変えた候補", "//! a //! b", "// a //! b", False)
			)
		),
		(
			"rust",
			"enum E {{ A, B }} {0}\n",
			(
				("積んだ記号を内側のドキュメントへ変えた候補", "// a // b", "// a //! b", False),
				("積んだ記号を `///` へ変えた候補", "// a // b", "// a /// b", False),
				("積んだ内側のドキュメントを残す", "// a //! b", "// a //! b", True)
			)
		),
		(
			"java",
			"class C {{\n\tint a; {0}\n\tint b;\n}}\n",
			(("積んだ記号を `///` へ変えた候補", "// a // b", "// a /// b", False), ("所属しない `///` の並びを通常コメントへ変える", "/// a /// b", "// a // b", True))
		)
	) for name, before, after, is_kept in pairs
)

# 定義の前の独立行の前のメンバーのドキュメントは，後の定義の説明でなく前のメンバーへ所属する正誤対（整形仕様 8.1.2, 8.3.2, 8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		name,
		f"class Ring {{\n\tint size;\n{before}\tvoid append(int root) {{\n\t}}\n}};\n",
		f"class Ring {{\n\tint size;\n\n{after}\tvoid append(int root) {{}}\n}};\n",
		is_kept
	) for name, before, after, is_kept in (
		("空の前のメンバーのドキュメントを除く", "\t///< ...\n", "\t/**\n\t *\n\t * @param root\n\t */\n", True),
		("前のメンバーのドキュメントの後の空の物を除く", "\t/**< after */\n\t//!< ;\n", "\t/**< after */\n\t/**\n\t *\n\t * @param root\n\t */\n", True),
		(
			"前のメンバーのドキュメントのコード例を保つ",
			"\t//!< @code\n\t//!< ; root\n\t//!< @endcode\n",
			"\t//!< @code\n\t//!< ; root\n\t//!< @endcode\n\t/**\n\t *\n\t * @param root\n\t */\n",
			True
		),
		(
			"定義と前のメンバーのドキュメントを別の本文として読む",
			"\t//! <pre>\n\t//!< , inner...\n\t//!< </pre>\n",
			"\t/**\n\t * <pre>\n\t */\n\t//!< inner\n\t//!< </pre>\n",
			True
		),
		("前のメンバーのドキュメントを除いた候補", "\t/**< after */\n\t//!< ;\n", "\t/**\n\t *\n\t * @param root\n\t */\n", False),
		(
			"前のメンバーのドキュメントのコード例の行を変えた候補",
			"\t//!< @code\n\t//!< ; root\n\t//!< @endcode\n",
			"\t//!< @code\n\t//!< root\n\t//!< @endcode\n\t/**\n\t *\n\t * @param root\n\t */\n",
			False
		),
		("前のメンバーのドキュメントを後の定義へ纏めた候補", "\t///< before\n", "\t/**\n\t * before\n\t * @param root\n\t */\n", False),
		("前のメンバーのドキュメントの記号の種類を変えた候補", "\t///< before\n", "\t//!< before\n\t/**\n\t *\n\t * @param root\n\t */\n", False),
		(
			"新しいドキュメントを前のメンバーのドキュメントの後に置き，隣り合うコード例の中の行を保つ",
			"\t///< @code\n\t// Split\n\t///< , inner...\n",
			"\t///< @code\n\t///< , inner...\n\t/**\n\t * Split\n\t * @param root\n\t */\n",
			True
		),
		(
			"新しいドキュメントを前のメンバーのドキュメントの後に置く",
			"\t///< a\n\t// Split\n\t///< , inner...\n",
			"\t///< a\n\t///< inner\n\t/**\n\t * Split\n\t * @param root\n\t */\n",
			True
		),
		(
			"新しいドキュメントの前で隣り合うコード例の中の行を変えた候補",
			"\t///< @code\n\t// Split\n\t///< , inner...\n",
			"\t///< @code\n\t///< inner\n\t/**\n\t * Split\n\t * @param root\n\t */\n",
			False
		),
		(
			"新しいドキュメントを前のメンバーのドキュメントの間に置いた候補",
			"\t///< @code\n\t// Split\n\t///< , inner...\n",
			"\t///< @code\n\t/**\n\t * Split\n\t * @param root\n\t */\n\t///< inner\n",
			False
		),
		(
			"既存のドキュメントを挟む前のメンバーのドキュメントを別に読む",
			"\t///< @code\n\t//! Split\n\t// Rest\n\t///< , inner...\n",
			"\t///< @code\n\t/**\n\t * Split\n\t * Rest\n\t * @param root\n\t */\n\t///< inner\n",
			True
		),
		(
			"既存のドキュメントを前のメンバーのドキュメントの後へ移した候補",
			"\t///< @code\n\t//! Split\n\t///< , inner...\n",
			"\t///< @code\n\t///< , inner...\n\t/**\n\t * Split\n\t * @param root\n\t */\n",
			False
		),
		(
			"既存のドキュメントを前のメンバーのドキュメントの前に保つ",
			"\t//! Merge\n\t///< inner\n\t// Rest\n",
			"\t/**\n\t * Merge\n\t * Rest\n\t * @param root\n\t */\n\t///< inner\n",
			True
		)
	)
)

# 後に続く前のメンバーのドキュメントが其の形式として読めない定義の，同期を止める正誤対（整形仕様 8.1.2, 8.4.2, 8.4.8）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		name,
		f"class Ring {{\n{before}\tvoid append(int root) {{\n\t}}{after}\n}};\n",
		f"class Ring {{\n{candidate}\tvoid append(int root) {{}}{after}\n}};\n",
		is_kept
	) for after in ("\n\t///< @code", " ///< @code") for name, before, candidate, is_kept in (
		("既存のドキュメントを其の儘保つ", "\t//! First\n", "\t//! First\n", True),
		("ドキュメントを加えない", "", "", True),
		(
			"統合しない通常コメントを挟む前のメンバーのドキュメントを別に読む",
			"\t///< @code\n\t// Split\n\t///< , inner...\n",
			"\t///< @code\n\t// Split\n\t///< inner\n",
			True
		),
		("記法を変えた候補", "\t//! First\n", "\t/**\n\t * First\n\t */\n", False),
		("項目を加えた候補", "\t//! First\n", "\t//! First\n\t//! @param root\n", False),
		("新しいドキュメントを加えた候補", "", "\t/**\n\t *\n\t * @param root\n\t */\n", False)
	)
)

# 行末の物と次の行からの物は別の本文で，後の行の終了は行末の開始を閉じない正誤対（整形仕様 8.1.2，8.4.8）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		name,
		"class Ring {\n\t//! First\n\tvoid append(int root) {\n\t} ///< @code\n\t///< @endcode\n};\n",
		f"class Ring {{\n{candidate}\tvoid append(int root) {{}} ///< @code\n\t///< @endcode\n}};\n",
		is_kept
	) for name, candidate, is_kept in
	(("行末の開始で止まる定義のドキュメントを其の儘保つ", "\t//! First\n", True), ("行末の開始で止まる定義のドキュメントの記法を変えた候補", "\t/**\n\t * First\n\t */\n", False))
)

# 同期しない定義の前でも，記号の一部の頭 `<` は中身でなく，空の前のメンバーのドキュメントだけを除く正誤対（整形仕様 8.1.2，8.3.2）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		f"{name}（後が {next_member}）",
		f"class Ring {{\n\tint size;\n{before}\t{next_member}\n}};\n",
		f"class Ring {{\n\tint size;\n{after}\t{next_member}\n}};\n",
		is_kept
	) for next_member in ("int next;", "class Node {};") for name, before, after, is_kept in (
		("空の前のメンバーのドキュメントを除く", "\t///< ;\n", "", True),
		("続く空の前のメンバーのドキュメントを除く", "\t//!<\n\t//!< ;\n\t//!< ...\n", "", True),
		("空の囲みの前のメンバーのドキュメントを除く", "\t/**< ; */\n", "", True),
		("中身の有る物の前後の空の物を除く", "\t///< ;\n\t///< a\n\t///< ...\n", "\t///< a\n", True),
		("空の物と共に中身の有る物を除いた候補", "\t///< ;\n\t///< a\n", "", False),
		("空の物の後の本文を変えた候補", "\t///< ;\n\t///< a\n", "\t///< b\n", False),
		("本文が `<` のドキュメントを除いた候補", "\t/// <\n", "", False),
		("コード例の区切子だけの行を除いた候補", "\t///< @code\n\t///< ;\n\t///< @endcode\n", "\t///< @code\n\t///< @endcode\n", False)
	)
)

# 囲みのドキュメントの前に在る行の記号の物は，後の物を本文へ入れない為に同じ種別の囲みで置く（整形仕様 8.5.2，8.6）
SELF_CHECK_PAIRS.extend(
	[
		("c", "後置の囲みの前の行コメントを囲みで置く", "enum A { B, // a\n\tC }; /**< b */\n", "enum A { B, C }; /* a */ /**< b */\n", True),
		("c", "後置の囲みの前の行コメントを除いた候補", "enum A { B, // a\n\tC }; /**< b */\n", "enum A { B, C }; /**< b */\n", False),
		("c", "行コメントの後の後置の囲みを除いた候補", "enum A { B, // a\n\tC }; /**< b */\n", "enum A { B, C }; /* a */\n", False),
		("c", "行コメントの後の後置の囲みの本文を変えた候補", "enum A { B, // a\n\tC }; /**< b */\n", "enum A { B, C }; /* a */ /**< c */\n", False),
		(
			"rust",
			"囲みの内側のドキュメントの前の行コメントを囲みで置く",
			"enum A { B, // a\n\tC } /*! 一つ．二つ */\n",
			"enum A { B, C } /* a */ /*!\n * 一つ\n * 二つ\n */\n",
			True
		),
		("rust", "行コメントの後の囲みの内側のドキュメントを除いた候補", "enum A { B, // a\n\tC } /*! 一つ．二つ */\n", "enum A { B, C } // a\n", False),
		(
			"rust",
			"囲みの内側のドキュメントの前の `//!` を `/*! */` で置く",
			"enum A { B, //! a\n\tC } /*! 一つ．二つ */\n",
			"enum A { B, C } /*! a */ /*!\n * 一つ\n * 二つ\n */\n",
			True
		),
		("rust", "`//!` を除いた候補", "enum A { B, //! a\n\tC } /*! 一つ．二つ */\n", "enum A { B, C } /*!\n * 一つ\n * 二つ\n */\n", False),
		("rust", "`//!` の後の囲みを除いた候補", "enum A { B, //! a\n\tC } /*! 一つ．二つ */\n", "enum A { B, C } //! a\n", False),
		(
			"rust",
			"`//!` の本文を変えた候補",
			"enum A { B, //! a\n\tC } /*! 一つ．二つ */\n",
			"enum A { B, C } /*! b */ /*!\n * 一つ\n * 二つ\n */\n",
			False
		),
		(
			"rust",
			"`//!` を通常コメントの囲みへ変えた候補",
			"enum A { B, //! a\n\tC } /*! 一つ．二つ */\n",
			"enum A { B, C } /* a */ /*!\n * 一つ\n * 二つ\n */\n",
			False
		),
		(
			"rust",
			"`//!` を後の囲みの後へ移した候補",
			"enum A { B, //! a\n\tC } /*! 一つ．二つ */\n",
			"enum A { B, C } /*!\n * 一つ\n * 二つ\n */ /*! a */\n",
			False
		)
	]
)

# 開いた儘のコード例で終わる項目は最後に置き，文区切で行頭に出た項目の綴りを揃え，関数へのポインターの `(void)` を除く正誤対（整形仕様 2.3, 5.2, 8.3.2, 8.4.6, 8.5.2）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"開いたコード例で終わる項目を最後に置く",
			"/** a\n * @return w\n * @param x v\n * ```\n * b\n */\nint f(int x) {\n\treturn x;\n}\n",
			"/**\n * a\n * @return w\n * @param x v\n * ```\n * b\n */\nint f(int x) {\n\treturn x;\n}\n",
			True
		),
		(
			"c",
			"項目を開いたコード例の後へ移した候補",
			"/** a\n * @return w\n * @param x v\n * ```\n * b\n */\nint f(int x) {\n\treturn x;\n}\n",
			"/**\n * a\n * @param x v\n * ```\n * b\n * @return w\n */\nint f(int x) {\n\treturn x;\n}\n",
			False
		),
		("c", "文区切で行頭に出た項目の綴り", "/** alpha. \\return b */\nint f(int x);\n", "/**\n * alpha\n * @return b\n */\nint f(int x);\n", True),
		(
			"c",
			"文区切で行頭に出た項目を変えた候補",
			"/** alpha. \\return b */\nint f(int x);\n",
			"/**\n * alpha\n * @note b\n */\nint f(int x);\n",
			False
		),
		("cpp", "修飾名の関数ポインターの空の仮引数", "void (*A::f)(void) = 0;\n", "void (*A::f)() = 0;\n", True),
		("cpp", "修飾名の関数ポインターの仮引数を除いた候補", "void (*A::f)(int) = 0;\n", "void (*A::f)() = 0;\n", False),
		("cpp", "修飾名の関数ポインターの名前を変えた候補", "void (*A::f)(void) = 0;\n", "void (*B::f)() = 0;\n", False),
		("cpp", "関数ポインターの仮引数の空の仮引数", "void f(T (*g)(void));\n", "void f(T (*g)());\n", True),
		("cpp", "関数ポインターの仮引数を値に変えた候補", "void f(T (*g)(void));\n", "void f(T (g)());\n", False),
		(
			"rust",
			"関数の本体の開きの行の内側のドキュメントを，本体の先頭へ置く",
			"fn f() { //! abc\n\tg();\n}\n",
			"fn f() {\n\t/*!\n\t * abc\n\t */\n\tg();\n\treturn;\n}\n",
			True
		),
		("rust", "モジュールの空の本体の開きの行の内側のドキュメントを，外側のドキュメントへ移す", "mod m { //! abc\n}\n", "/**\n * abc\n */\nmod m {}\n", True),
		(
			"rust",
			"本体の開きの行の内側のドキュメントを，通常コメントへ変えた候補",
			"fn f() { //! abc\n\tg();\n}\n",
			"fn f() {\n\t// abc\n\tg();\n\treturn;\n}\n",
			False
		),
		("rust", "本体の開きの行の内側のドキュメントを除いた候補", "fn f() { //! abc\n\tg();\n}\n", "fn f() {\n\tg();\n\treturn;\n}\n", False),
		("rust", "本体の開きの行の内側のドキュメントを，次の定義へ移した候補", "mod m { //! abc\n}\nfn f() {}\n", "mod m {}\n/** abc */\nfn f() {}\n", False)
	]
)

# 開いた儘のコード例で終わるドキュメントの保持，メンバーへのポインターと既知の型の宣言の `(void)` を除く正誤対（整形仕様 2.3, 5.2, 8.3.2, 8.4.6, 8.5.2）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"開いたコード例の後へドキュメントを纏める",
			"/** a\n * ```\n * b\n */\n/**\n * c\n * @param x v\n */\nint f(int x) { return x; }\n",
			"/**\n * a\n * ```\n * b\n * c\n * @param x v\n */\nint f(int x) {\n\treturn x;\n}\n",
			False
		),
		(
			"c",
			"開いたコード例の後のドキュメントを纏めない",
			"/** a\n * ```\n * b\n */\n/**\n * c\n * @param x v\n */\nint f(int x) { return x; }\n",
			"/**\n * a\n * ```\n * b\n */\n/**\n * c\n * @param x v\n * @return\n */\nint f(int x) {\n\treturn x;\n}\n",
			True
		),
		(
			"c",
			"開いたコード例の中へ入れた項目を除いた候補",
			"/** a\n * ```\n * b\n */\n/**\n * c\n * @param x v\n */\nint f(int x) { return x; }\n",
			"/**\n * a\n * ```\n * b\n * c\n */\nint f(int x) {\n\treturn x;\n}\n",
			False
		),
		(
			"java",
			"コード例を開かない Javadoc の後へドキュメントを纏める",
			"class A {\n\t/** @deprecated d\n\t * ```\n\t * b\n\t */\n\t/** c\n\t * @param x v\n\t */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/**\n\t * c\n\t * @deprecated d\n\t * ```\n\t * b\n\t * @param x v\n\t * @return\n\t */\n\tint f(int x) {\n\t\treturn x;\n\t}\n}\n",
			False
		),
		(
			"java",
			"コード例を開かない Javadoc を纏めない",
			"class A {\n\t/** @deprecated d\n\t * ```\n\t * b\n\t */\n\t/** c\n\t * @param x v\n\t */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/**\n\t * @deprecated d\n\t * ```\n\t * b\n\t */\n\t/**\n\t * c\n\t * @param x v\n\t * @return\n\t */\n\tint f(int x) {\n\t\treturn x;\n\t}\n}\n",
			True
		),
		(
			"java",
			"コード例を開かない Javadoc の後の項目の説明を除いた候補",
			"class A {\n\t/** @deprecated d\n\t * ```\n\t * b\n\t */\n\t/** c\n\t * @param x v\n\t */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/**\n\t * c\n\t * @deprecated d\n\t * ```\n\t * b\n\t * @param x\n\t * @return\n\t */\n\tint f(int x) {\n\t\treturn x;\n\t}\n}\n",
			False
		),
		("cpp", "メンバーへのポインターの変数の `(void)`", "void (A::*b)(void) = 0;\n", "void (A::*b)() = 0;\n", True),
		("cpp", "メンバーへのポインターの名前を変えた候補", "void (A::*b)(void) = 0;\n", "void (A::*c)() = 0;\n", False),
		("cpp", "メンバーへのポインターの仮引数の `(void)`", "void f(void (A::*b)(void));\n", "void f(void (A::*b)());\n", True),
		(
			"cpp",
			"既知の型の関数へのポインターの仮引数の `(void)`",
			"typedef int a_t;\n\na_t f(a_t (*b)(void), a_t *c);\n",
			"typedef int a_t;\n\na_t f(a_t (*b)(), a_t *c);\n",
			True
		),
		(
			"cpp",
			"既知の型の関数へのポインターの仮引数を変えた候補",
			"typedef int a_t;\n\na_t f(a_t (*b)(void), a_t *c);\n",
			"typedef int a_t;\n\na_t f(a_t (*b)(int), a_t *c);\n",
			False
		),
		("cpp", "戻値と同じ型の仮引数の `(void)`", "a_t f(a_t (*b)(void));\n", "a_t f(a_t (*b)());\n", True),
		("cpp", "既定値を持つ仮引数の `(void)`", "a::b f(a::b (*c)(void) = 0);\n", "a::b f(a::b (*c)() = 0);\n", True),
		("cpp", "仮引数の既定値を変えた候補", "a::b f(a::b (*c)(void) = 0);\n", "a::b f(a::b (*c)() = 1);\n", False),
		("cpp", "変数の初期化を関数の宣言に変えた候補", "a_t f((a_t(*b)()));\n", "a_t f(a_t(*b)());\n", False),
		("cpp", "修飾名の括弧と数値の積の括弧", "int a = (b::c) * (3);\n", "int a = (b::c) * 3;\n", True),
		("cpp", "修飾名の括弧と数値の積の演算子を変えた候補", "int a = (b::c) * (3);\n", "int a = (b::c) & 3;\n", False),
		(
			"cpp",
			"修飾名の括弧と積の連なりの右の括弧",
			"int f(int a, int d) { return a * (b::c) * (d); }\n",
			"int f(int a, int d) { return a * (b::c) * d; }\n",
			True
		),
		(
			"cpp",
			"修飾名の括弧と論理積の連なりの右の括弧",
			"int f(int a, int d) { return a & (b::c) & (d); }\n",
			"int f(int a, int d) { return a & (b::c) & d; }\n",
			True
		),
		(
			"cpp",
			"修飾名の括弧との積を先に計算する括弧を外した候補",
			"int f(int a, int d) { return a * ((b::c) * (d)); }\n",
			"int f(int a, int d) { return a * (b::c) * d; }\n",
			False
		),
		("cpp", "呼出規約を持つ仮引数の `(void)`", "a_t f(a_t (__stdcall *b)(void));\n", "a_t f(a_t (__stdcall *b)());\n", True),
		(
			"cpp",
			"関数の中の宣言のメンバーへのポインターの仮引数の `(void)`",
			"void f() {\n\ta_t *g(a_t (B::*c)(void));\n\treturn;\n}\n",
			"void f() {\n\ta_t *g(a_t (B::*c)());\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"関数の中の宣言のメンバーへのポインターの仮引数を変えた候補",
			"void f() {\n\ta_t *g(a_t (B::*c)(void));\n\treturn;\n}\n",
			"void f() {\n\ta_t *g(a_t (B::*d)());\n\treturn;\n}\n",
			False
		),
		("cpp", "初期化子の並びを持つコンストラクターの返戻の補完", "A::A() : b(1) {\n\tf();\n}\n", "A::A() : b(1) {\n\tf();\n\treturn;\n}\n", True)
	]
)

# コメントの説明対象・項目・積んだ記号の読みの正誤対（整形仕様 8.1.2, 8.3.2, 8.3.4, 8.4, 8.5.2, 8.5.5）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"配列の要素の前のドキュメントを通常コメントへ変える",
			"const int A[] = {\n\t/** 先頭 */\n\t1,\n\t2\n};\n",
			"const int A[] = {\n\t// 先頭\n\t1,\n\t2\n};\n",
			True
		),
		(
			"c",
			"添字で指定する要素の前のドキュメントを通常コメントへ変える",
			"const int A[] = {\n\t/** 先頭 */\n\t[0] = 1,\n\t[1] = 2\n};\n",
			"const int A[] = {\n\t// 先頭\n\t[0] = 1,\n\t[1] = 2\n};\n",
			True
		),
		(
			"c",
			"名前で指定するメンバーの前のドキュメントを通常コメントへ変えた候補",
			"const Box A = {\n\t/** 幅 */\n\t.W = 1,\n\t.H = 2\n};\n",
			"const Box A = {\n\t// 幅\n\t.W = 1,\n\t.H = 2\n};\n",
			False
		),
		("c", "列挙子の前のドキュメントを通常コメントへ変えた候補", "enum E {\n\t/** 幅 */\n\tW = 1,\n\tH\n};\n", "enum E {\n\t// 幅\n\tW = 1,\n\tH\n};\n", False),
		(
			"cpp",
			"配列の要素の前のドキュメントを通常コメントへ変える",
			"const int A[] = {\n\t/** 先頭 */\n\t1,\n\t2\n};\n",
			"const int A[] = {\n\t// 先頭\n\t1,\n\t2\n};\n",
			True
		),
		(
			"cpp",
			"添字で指定する要素の前のドキュメントを通常コメントへ変える",
			"const int A[] = {\n\t/** 先頭 */\n\t[0] = 1,\n\t[1] = 2\n};\n",
			"const int A[] = {\n\t// 先頭\n\t[0] = 1,\n\t[1] = 2\n};\n",
			True
		),
		(
			"cpp",
			"名前で指定するメンバーの前のドキュメントを通常コメントへ変えた候補",
			"const Box A = {\n\t/** 幅 */\n\t.W = 1,\n\t.H = 2\n};\n",
			"const Box A = {\n\t// 幅\n\t.W = 1,\n\t.H = 2\n};\n",
			False
		),
		(
			"cpp",
			"列挙子の前のドキュメントを通常コメントへ変えた候補",
			"enum E {\n\t/** 幅 */\n\tW = 1,\n\tH\n};\n",
			"enum E {\n\t// 幅\n\tW = 1,\n\tH\n};\n",
			False
		),
		(
			"csharp",
			"列挙の中の指示の前のドキュメントを通常コメントへ変える",
			"enum E {\n\t#region a\n\tW,\n\t/// <summary>右</summary>\n\t#endregion\n\tH\n}\n",
			"enum E {\n\t#region a\n\tW,\n\t// <summary>右</summary>\n\t#endregion\n\tH\n}\n",
			True
		),
		(
			"csharp",
			"列挙子の前のドキュメントを通常コメントへ変えた候補（指示を挟まない物）",
			"enum E {\n\t#region a\n\tW,\n\t/// <summary>右</summary>\n\tH\n\t#endregion\n}\n",
			"enum E {\n\t#region a\n\tW,\n\t// <summary>右</summary>\n\tH\n\t#endregion\n}\n",
			False
		),
		(
			"csharp",
			"最上位の指示の前のドキュメントを通常コメントへ変えた候補",
			"/// <summary>右</summary>\n#region a\nclass A {}\n#endregion\n",
			"// <summary>右</summary>\n#region a\nclass A {}\n#endregion\n",
			False
		),
		(
			"csharp",
			"添字で指定する項目の前のドキュメントを通常コメントへ変える",
			"class M {\n\tT A = new T {\n\t\t/// <summary>先</summary>\n\t\t[\"a\"] = 1,\n\t\t[\"b\"] = 2\n\t};\n}\n",
			"class M {\n\tT A = new T {\n\t\t// <summary>先</summary>\n\t\t[\"a\"] = 1,\n\t\t[\"b\"] = 2\n\t};\n}\n",
			True
		),
		(
			"csharp",
			"名前で指定するメンバーの前のドキュメントを通常コメントへ変えた候補",
			"class M {\n\tT A = new T {\n\t\t/// <summary>先</summary>\n\t\tW = 1,\n\t\tH = 2\n\t};\n}\n",
			"class M {\n\tT A = new T {\n\t\t// <summary>先</summary>\n\t\tW = 1,\n\t\tH = 2\n\t};\n}\n",
			False
		),
		(
			"csharp",
			"実引数の前のドキュメントを宣言の前の通常コメントへ変える",
			"class M {\n\tT A = Make(\n\t\t/// <summary>先</summary>\n\t\t1\n\t);\n}\n",
			"class M {\n\t// <summary>先</summary>\n\tT A = Make(1);\n}\n",
			True
		),
		(
			"csharp",
			"実引数の前のドキュメントの本文を変えた候補",
			"class M {\n\tT A = Make(\n\t\t/// <summary>先</summary>\n\t\t1\n\t);\n}\n",
			"class M {\n\t// <summary>後</summary>\n\tT A = Make(1);\n}\n",
			False
		),
		(
			"csharp",
			"初期値の前のドキュメントを宣言の前の通常コメントへ変える",
			"class M {\n\tint A =\n\t\t/// <summary>先</summary>\n\t\t3;\n}\n",
			"class M {\n\t// <summary>先</summary>\n\tint A = 3;\n}\n",
			True
		),
		(
			"csharp",
			"宣言の前のドキュメントを通常コメントへ変えた候補",
			"class M {\n\t/// <summary>先</summary>\n\tint A = 3;\n}\n",
			"class M {\n\t// <summary>先</summary>\n\tint A = 3;\n}\n",
			False
		),
		(
			"csharp",
			"区切子だけの通常コメントを挟む論理行を１つのドキュメントへ合わせる",
			"class M {\n\t/// <summary>\n\t/// a\n\t// ...\n\t/// </summary>\n\tvoid F() {}\n}\n",
			"class M {\n\t/**\n\t * <summary>a</summary>\n\t */\n\tvoid F() {}\n}\n",
			True
		),
		(
			"csharp",
			"空の囲みを挟む論理行を１つのドキュメントへ合わせる",
			"class M {\n\t/// <summary>a</summary>\n\t/** */\n\t/// <param name=\"b\">c</param>\n\tvoid F(int b) {}\n}\n",
			"class M {\n\t/**\n\t * <summary>a</summary>\n\t * <param name=\"b\">c</param>\n\t */\n\tvoid F(int b) {}\n}\n",
			True
		),
		(
			"csharp",
			"中身の在る通常コメントを挟む論理行を１つのドキュメントへ合わせた候補",
			"class M {\n\t/// <summary>a</summary>\n\t// x\n\t/// <param name=\"b\">c</param>\n\tvoid F(int b) {}\n}\n",
			"class M {\n\t// x\n\t/**\n\t * <summary>a</summary>\n\t * <param name=\"b\">c</param>\n\t */\n\tvoid F(int b) {}\n}\n",
			False
		),
		(
			"csharp",
			"区切子だけの通常コメントを挟む論理行の後ろを落とした候補",
			"class M {\n\t/// <summary>a</summary>\n\t// ...\n\t/// <remarks>b</remarks>\n\tvoid F() {}\n}\n",
			"class M {\n\t/**\n\t * <summary>a</summary>\n\t */\n\tvoid F() {}\n}\n",
			False
		),
		(
			"csharp",
			"項目の要素の本文の頭の区切子を除く",
			"/// <summary>: 概</summary>\n/// <example>: 例</example>\nclass A {}\n",
			"/**\n * <summary>概</summary>\n * <example>例</example>\n */\nclass A {}\n",
			True
		),
		(
			"csharp",
			"項目でない要素の本文の頭の区切子を除いた候補",
			"/// <summary>概<c>: 例</c></summary>\nclass A {}\n",
			"/**\n * <summary>概<c>例</c></summary>\n */\nclass A {}\n",
			False
		),
		(
			"csharp",
			"項目の要素の本文の中の区切子を除いた候補",
			"/// <example>例: b</example>\nclass A {}\n",
			"/**\n * <example>例 b</example>\n */\nclass A {}\n",
			False
		),
		(
			"typescript",
			"タグの直後の和文の前へ空白を補う",
			"/**\n * 説明\n * @fooの説明\n */\nfunction f() {}\n",
			"/**\n * 説明\n * @foo の説明\n */\nfunction f() {}\n",
			True
		),
		(
			"typescript",
			"空白を補ったタグの名前を変えた候補",
			"/**\n * 説明\n * @fooの説明\n */\nfunction f() {}\n",
			"/**\n * 説明\n * @bar の説明\n */\nfunction f() {}\n",
			False
		),
		(
			"typescript",
			"空白を補ったタグの説明を変えた候補",
			"/**\n * 説明\n * @fooの説明\n */\nfunction f() {}\n",
			"/**\n * 説明\n * @foo の内容\n */\nfunction f() {}\n",
			False
		),
		(
			"swift",
			"表に無い一覧の語の項目を戻値の後へ寄せる",
			"/// 説明\n/// - Note: : 補足\n/// - Returns: 結果\nfunc f() -> Int { 1 }\n",
			"/**\n * 説明\n * - Returns: 結果\n * - Note: 補足\n */\nfunc f() -> Int {\n\treturn 1\n}\n",
			True
		),
		(
			"swift",
			"表に無い一覧の語の項目を寄せない候補",
			"/// 説明\n/// - Note: 補足\n/// - Returns: 結果\nfunc f() -> Int { 1 }\n",
			"/**\n * 説明\n * - Note: 補足\n * - Returns: 結果\n */\nfunc f() -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"swift",
			"表に無い一覧の語の項目の語を変えた候補",
			"/// 説明\n/// - Note: 補足\n/// - Returns: 結果\nfunc f() -> Int { 1 }\n",
			"/**\n * 説明\n * - Returns: 結果\n * - Warning: 補足\n */\nfunc f() -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"swift",
			"一覧の語でない箇条を戻値の後へ寄せた候補",
			"/// 説明\n/// - 補足: 甲\n/// - Returns: 結果\nfunc f() -> Int { 1 }\n",
			"/**\n * 説明\n * - Returns: 結果\n * - 補足: 甲\n */\nfunc f() -> Int {\n\treturn 1\n}\n",
			False
		),
		(
			"rust",
			"空文だけの本体の独立した通常コメントを内側のドキュメントの説明へ統合する",
			"fn f() {\n\t// 甲\n\t//! 乙\n\t;\n}\n",
			"/**\n * 乙\n * 甲\n */\nfn f() {}\n",
			True
		),
		(
			"rust",
			"空文だけの本体の内側のドキュメントへ通常コメントを統合し，外側の記法を保つ",
			"/// 頭\nfn f() {\n\t// 甲\n\t//! 乙\n\t;\n}\n",
			"/// 頭\n/**\n * 乙\n * 甲\n */\nfn f() {}\n",
			True
		),
		("rust", "空文だけの本体の独立した通常コメントを落とした候補", "fn f() {\n\t// 甲\n\t//! 乙\n\t;\n}\n", "/**\n * 乙\n */\nfn f() {}\n", False),
		(
			"rust",
			"空文だけの本体の独立した通常コメントを内側のドキュメントの前へ統合した候補",
			"fn f() {\n\t// 甲\n\t//! 乙\n\t;\n}\n",
			"/**\n * 甲\n * 乙\n */\nfn f() {}\n",
			False
		),
		("rust", "見出の直後の行末コメントを説明へ統合した候補", "fn f() { // 甲\n\t//! 乙\n\t;\n}\n", "/**\n * 乙\n * 甲\n */\nfn f() {}\n", False),
		("rust", "見出の直後の行末コメントを行末に残す", "fn f() { // 甲\n\t//! 乙\n\t;\n}\n", "/**\n * 乙\n */\nfn f() {} // 甲\n", True),
		("rust", "行末の空の内側のドキュメントの記号を除く", "fn f(x: i32) {\n\tg(x); //! //! b\n}\n", "fn f(x: i32) {\n\tg(x); //! b\n}\n", True),
		("rust", "行末の空の内側のドキュメントの後の本文を変えた候補", "fn f(x: i32) {\n\tg(x); //! //! b\n}\n", "fn f(x: i32) {\n\tg(x); //! c\n}\n", False),
		(
			"c",
			"積んだ記号：///< ;///< foo → ///< foo",
			"struct P {\n\tint x; ///< ;///< foo\n\tint y;\n};\n",
			"struct P {\n\tint x; ///< foo\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// ;// foo → // foo",
			"struct P {\n\tint x; // ;// foo\n\tint y;\n};\n",
			"struct P {\n\tint x; // foo\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲 // ;// 乙 → // 甲 // 乙",
			"struct P {\n\tint x; // 甲 // ;// 乙\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 // 乙\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲．乙 //! 丙 → // 甲 // 乙 //! 丙",
			"struct P {\n\tint x; // 甲．乙 //! 丙\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 // 乙 //! 丙\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲．乙 //! 丙 → // 甲 // 乙",
			"struct P {\n\tint x; // 甲．乙 //! 丙\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 // 乙\n\tint y;\n};\n",
			False
		),
		(
			"c",
			"積んだ記号：// 甲． //!  → // 甲",
			"struct P {\n\tint x; // 甲． //! \n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲; //!  → // 甲；",
			"struct P {\n\tint x; // 甲; //! \n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲；\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲 // → // 甲 //",
			"struct P {\n\tint x; // 甲 //\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 //\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲 // → // 甲",
			"struct P {\n\tint x; // 甲 //\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲\n\tint y;\n};\n",
			False
		),
		(
			"c",
			"積んだ記号：// 甲。// 乙 → // 甲 // 乙",
			"struct P {\n\tint x; // 甲。// 乙\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 // 乙\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// 甲。// 乙 → // 甲",
			"struct P {\n\tint x; // 甲。// 乙\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲\n\tint y;\n};\n",
			False
		),
		(
			"c",
			"積んだ記号：// a!// b → // a! // b",
			"struct P {\n\tint x; // a!// b\n\tint y;\n};\n",
			"struct P {\n\tint x; // a! // b\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：// a! // // b → // a! // // b",
			"struct P {\n\tint x; // a! // // b\n\tint y;\n};\n",
			"struct P {\n\tint x; // a! // // b\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：/* 甲 // b, c */ → // 甲 // b, c",
			"struct P {\n\tint x; /* 甲 // b, c */\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲 // b, c\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"積んだ記号：/* 甲 // b, c */ → // 甲",
			"struct P {\n\tint x; /* 甲 // b, c */\n\tint y;\n};\n",
			"struct P {\n\tint x; // 甲\n\tint y;\n};\n",
			False
		),
		(
			"c",
			"列挙の行末：///< ///< 1. First と  → // First",
			"enum A { B, ///< ///< 1. First\n\tC };\n",
			"enum A { B, C }; // First\n",
			False
		),
		(
			"c",
			"列挙の行末：/// 甲 ///  と /**< 乙 */ → /* 甲 */ /**< 乙 */",
			"enum A { B, /// 甲 /// \n\tC }; /**< 乙 */\n",
			"enum A { B, C }; /* 甲 */ /**< 乙 */\n",
			True
		),
		(
			"c",
			"列挙の行末：/// 甲 ///  と /**< 乙 */ → /**< 乙 */",
			"enum A { B, /// 甲 /// \n\tC }; /**< 乙 */\n",
			"enum A { B, C }; /**< 乙 */\n",
			False
		),
		("c", "列挙の行末：// 甲 // と // 乙 → // 甲 // // 乙", "enum A { B, // 甲 //\n\tC }; // 乙\n", "enum A { B, C }; // 甲 // // 乙\n", True),
		("c", "列挙の行末：// 甲 // と // 乙 → // 甲 //", "enum A { B, // 甲 //\n\tC }; // 乙\n", "enum A { B, C }; // 甲 //\n", False),
		(
			"c",
			"列挙の行末：//!< First と //!< 「Next」 b → // First //!< 「Next」b",
			"enum A { B, //!< First\n\tC }; //!< 「Next」 b\n",
			"enum A { B, C }; // First //!< 「Next」b\n",
			True
		)
	]
)

# 閉じない引用符を含む文だけを保護し，前後の文を照らす正誤対（整形仕様 5.4，5.6）
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"閉じない引用符の文だけを保ち，前後を整形する",
			"void f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nvoid g() {\n  y  = 2;\n}\n",
			"void f() {\n\tx = 1;\n\ty = 'a' 'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			True,
			True
		),
		(
			"c",
			"閉じない引用符の後の空白を変えた候補",
			"void f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nvoid g() {\n  y  = 2;\n}\n",
			"void f() {\n\tx = 1;\n\ty = 'a' 'p q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"c",
			"閉じない引用符の前の空白を変えた候補",
			"void f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nvoid g() {\n  y  = 2;\n}\n",
			"void f() {\n\tx = 1;\n\ty = 'a'  'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"c",
			"閉じない引用符の文の前の値を変えた候補",
			"void f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nvoid g() {\n  y  = 2;\n}\n",
			"void f() {\n\tx = 4;\n\ty = 'a' 'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"c",
			"閉じない引用符の文の後の値を変えた候補",
			"void f() {\n  x  = 1;\n  y = 'a' 'p  q\n}\nvoid g() {\n  y  = 2;\n}\n",
			"void f() {\n\tx = 1;\n\ty = 'a' 'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 4;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"kotlin",
			"閉じない引用符の文だけを保ち，前後を整形する",
			"fun f() {\n  val  t=1\n  val s=\"a  b; c()\n  val  u=2\n}\nval v=\"d  e\nval  w=3\n",
			"fun f() {\n\tval t = 1\n\tval s=\"a  b; c()\n\tval u = 2\n}\nval v=\"d  e\nval w = 3\n",
			True,
			True
		),
		(
			"kotlin",
			"閉じない引用符の後の空白を変えた候補",
			"fun f() {\n  val  t=1\n  val s=\"a  b; c()\n  val  u=2\n}\nval v=\"d  e\nval  w=3\n",
			"fun f() {\n\tval t = 1\n\tval s=\"a b; c()\n\tval u = 2\n}\nval v=\"d  e\nval w = 3\n",
			False,
			True
		),
		(
			"kotlin",
			"閉じない引用符の前の空白を変えた候補",
			"fun f() {\n  val  t=1\n  val s=\"a  b; c()\n  val  u=2\n}\nval v=\"d  e\nval  w=3\n",
			"fun f() {\n\tval t = 1\n\tval s = \"a  b; c()\n\tval u = 2\n}\nval v=\"d  e\nval w = 3\n",
			False,
			True
		),
		(
			"kotlin",
			"閉じない引用符の文の前の値を変えた候補",
			"fun f() {\n  val  t=1\n  val s=\"a  b; c()\n  val  u=2\n}\nval v=\"d  e\nval  w=3\n",
			"fun f() {\n\tval t = 4\n\tval s=\"a  b; c()\n\tval u = 2\n}\nval v=\"d  e\nval w = 3\n",
			False,
			True
		),
		(
			"kotlin",
			"閉じない引用符の文の後の値を変えた候補",
			"fun f() {\n  val  t=1\n  val s=\"a  b; c()\n  val  u=2\n}\nval v=\"d  e\nval  w=3\n",
			"fun f() {\n\tval t = 1\n\tval s=\"a  b; c()\n\tval u = 4\n}\nval v=\"d  e\nval w = 3\n",
			False,
			True
		)
	]
)

# 変数・仮引数の名前の後の `<` は比較で，テンプレートと成り得る名前の後の物は型引数を開く正誤対（整形仕様 6.4.1）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"仮引数の比較の並びの括弧の除去",
			"int f(int a, int b, int c, int d) {\n\treturn a<(b+c)>(d);\n}\n",
			"int f(int a, int b, int c, int d) {\n\treturn a < b + c > d;\n}\n",
			True
		),
		(
			"cpp",
			"仮引数の比較を論理積で繋いだ式の空白",
			"bool f(int a, int b, int c, int d) {\n\treturn a<b&&c>(d+1);\n}\n",
			"bool f(int a, int b, int c, int d) {\n\treturn a < b && c > d + 1;\n}\n",
			True
		),
		(
			"cpp",
			"局所変数の比較の並びの括弧の除去",
			"int f(int b, int c) {\n\tint a = 1;\n\treturn g(a<(b)>(c));\n}\n",
			"int f(int b, int c) {\n\tint a = 1;\n\treturn g(a < b > c);\n}\n",
			True
		),
		(
			"cpp",
			"仮引数の比較の値を変えた候補",
			"int f(int a, int b, int c, int d) {\n\treturn a<(b+c)>(d);\n}\n",
			"int f(int a, int b, int c, int d) {\n\treturn a < b + d > d;\n}\n",
			False
		),
		(
			"cpp",
			"仮引数の比較の結合を変えた候補",
			"int f(int a, int b, int c) {\n\treturn a<(b)>(c);\n}\n",
			"int f(int a, int b, int c) {\n\treturn a < (b > c);\n}\n",
			False
		),
		(
			"cpp",
			"宣言の無い名前の型引数を比較へ変えた候補",
			"int f(int b, int c, int d) {\n\treturn a<(b+c)>(d);\n}\n",
			"int f(int b, int c, int d) {\n\treturn (a < b + c) > d;\n}\n",
			False
		),
		(
			"cpp",
			"関数テンプレートの型引数を比較へ変えた候補",
			"template<int N> int a(int v);\nint f() {\n\treturn a<(1+2)>(3);\n}\n",
			"template<int N> int a(int v);\nint f() {\n\treturn (a < 1 + 2) > 3;\n}\n",
			False
		),
		(
			"cpp",
			"関数テンプレートと多重定義の関数の型引数を比較へ変えた候補",
			"template<int N> int a(int v);\nint a(int v);\nint f() {\n\treturn a<(1+2)>(3);\n}\n",
			"template<int N> int a(int v);\nint a(int v);\nint f() {\n\treturn (a < 1 + 2) > 3;\n}\n",
			False
		),
		(
			"cpp",
			"変数を隠すメンバーテンプレートの型引数を比較へ変えた候補",
			"int a;\nstruct S {\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n\tint f() {\n\t\treturn a<(1+2)>(3);\n\t}\n};\n",
			"int a;\nstruct S {\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n\tint f() {\n\t\treturn (a < 1 + 2) > 3;\n\t}\n};\n",
			False
		),
		(
			"cpp",
			"有効範囲の外の仮引数と同じ名前の型引数を比較へ変えた候補",
			"void g(int a) {}\nint f() {\n\treturn a<(1+2)>(3);\n}\n",
			"void g(int a) {}\nint f() {\n\treturn (a < 1 + 2) > 3;\n}\n",
			False
		)
	]
)

# ECMAScript の空白の字はトークンの間だけで揃え，リテラルの中の物は値とする正誤対（整形仕様 2.1，5.2）
SELF_CHECK_PAIRS.extend(
	[
		("javascript", "改行の後の全角スペースに続く二項演算子", "f = a\n　+ 2;\n", "f = a + 2;\n", True),
		("javascript", "改行の後の改行しない空白に続く二項演算子", "f = a\n\u00a0- b;\n", "f = a - b;\n", True),
		("javascript", "改行の後の全角スペースに続く二項演算子を文の始まりへ変えた候補", "f = a\n　+ 2;\n", "f = a;\n+2;\n", False),
		("javascript", "全角スペースを持つ文列を半角スペースへ変えた候補", "f = '甲　乙';\n", "f = '甲 乙';\n", False),
		("javascript", "全角スペースを持つテンプレートの文列を半角スペースへ変えた候補", "f = `　${ a　}　`;\n", "f = `　${ a } `;\n", False),
		("javascript", "テンプレートの文列の式の中の全角スペースの整形", "f = `　${a　+ b}　`;\n", "f = `　${ a + b }　`;\n", True),
		("javascript", "全角スペースを持つ正規表現を半角スペースへ変えた候補", "f = /　/;\n", "f = / /;\n", False),
		("typescript", "改行の後の全角スペースに続く二項演算子", "f = a\n　+ 2;\n", "f = a + 2;\n", True),
		("typescript", "改行の後の改行しない空白に続く二項演算子", "f = a\n\u00a0- b;\n", "f = a - b;\n", True),
		("typescript", "改行の後の全角スペースに続く二項演算子を文の始まりへ変えた候補", "f = a\n　+ 2;\n", "f = a;\n+2;\n", False),
		("typescript", "全角スペースを持つ文列を半角スペースへ変えた候補", "f = '甲　乙';\n", "f = '甲 乙';\n", False),
		("typescript", "全角スペースを持つテンプレートの文列を半角スペースへ変えた候補", "f = `　${ a　}　`;\n", "f = `　${ a } `;\n", False),
		("typescript", "テンプレートの文列の式の中の全角スペースの整形", "f = `　${a　+ b}　`;\n", "f = `　${ a + b }　`;\n", True),
		("typescript", "全角スペースを持つ正規表現を半角スペースへ変えた候補", "f = /　/;\n", "f = / /;\n", False)
	]
)

# 演算子の直後の行継続は空白でなく，前に空白の無い `&` と変数の後の `&` は二項演算と読む正誤対（整形仕様 2.1，6.4.1）
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "符号の後の行継続を持つ実引数の括弧", "g = foo +\\\na\n", "g = foo(+a)\n", True),
		("ruby", "符号の後の行継続を持つ実引数を二項演算へ変えた候補", "g = foo +\\\na\n", "g = foo + a\n", False),
		("ruby", "メソッドの呼出の符号の後の行継続を持つ実引数の括弧", "h = foo.bar +\\\na\n", "h = foo.bar(+a)\n", True),
		("ruby", "メソッドの呼出の符号の後の行継続を持つ実引数を二項演算へ変えた候補", "h = foo.bar +\\\na\n", "h = foo.bar + a\n", False),
		("ruby", "メソッドの呼出の後の二項演算の行継続を実引数へ変えた候補", "h = foo.bar + \\\na\n", "h = foo.bar(+a)\n", False),
		("ruby", "変数の後の符号の行継続の除去", "a = 1\no = a -\\\n2.abs\n", "a = 1\no = a - 2.abs\n", True),
		("ruby", "変数の後の符号の行継続を実引数へ変えた候補", "a = 1\no = a -\\\n2.abs\n", "a = 1\no = a(- 2.abs)\n", False),
		("ruby", "前に空白の無い `&` の空白", "k = foo&b\n", "k = foo & b\n", True),
		("ruby", "前に空白の無い `&` をブロックの引数へ変えた候補", "k = foo&b\n", "k = foo(&b)\n", False),
		("ruby", "メソッドの呼出の後の前に空白の無い `&` の空白", "m = foo.bar&b\n", "m = foo.bar & b\n", True),
		("ruby", "メソッドの呼出の後の前に空白の無い `&` をブロックの引数へ変えた候補", "m = foo.bar&b\n", "m = foo.bar(&b)\n", False),
		("ruby", "変数の後の `&` の空白", "a = 1\nu = a &b\n", "a = 1\nu = a & b\n", True),
		("ruby", "前に空白の在る `&` の括弧", "v = foo &b\n", "v = foo(&b)\n", True),
		("ruby", "前に空白の在る `&` を二項演算へ変えた候補", "v = foo &b\n", "v = foo & b\n", False),
		("ruby", "前に空白の無い `&` の後の比較の結合を変えた候補", "k = foo&b == c\n", "k = foo & (b == c)\n", False),
		("ruby", "前に空白の無い `&` の後の加算の空白", "k = foo&b+c\n", "k = foo & b + c\n", True)
	]
)

# 行末コメントの前の区切を除いても，コメントが前のコードの行の行末に在る正誤対（整形仕様 6.2, 8.1.1, 8.5.3）
SELF_CHECK_PAIRS.extend(
	[
		("erb", "終了の区切を取り込む行末コメントの前の区切の除去", "<% foo; # k %>\n", "<% foo # k %>\n", True),
		("erb", "終了の区切を取り込む行末コメントの前の区切と共にコメントを除いた候補", "<% foo; # k %>\n", "<% foo %>\n", False),
		("erb", "終了の区切を取り込む行末コメントの前の区切と共に本文を変えた候補", "<% foo; # k %>\n", "<% foo # m %>\n", False),
		("erb", "行末コメントの前の区切と共にコメントを次の文へ移した候補", "<%\nfoo; # k\nbar\n%>\n", "<%\nfoo\nbar # k\n%>\n", False),
		("erb", "行末コメントの前の区切と共に独立したコメントへ変えた候補", "<%\nfoo; # k\nbar\n%>\n", "<%\nfoo\n# k\nbar\n%>\n", False),
		("erb", "行末コメントの前の文字リテラルの値を除いた候補", "<%\nx = ?; # k\ny\n%>\n", "<%\nx = ? # k\ny\n%>\n", False)
	]
)

# 宣言の位置に依らず隠され得る名前，エラー領域の空白，前の行から続く文の正誤対（整形仕様 5.4, 5.6, 6.4.1）
SELF_CHECK_PAIRS.extend(
	[
		(
			"cpp",
			"変数を隠す，使用より後のメンバーテンプレートの型引数の空白",
			"int a;\nstruct S {\n\tint f() {\n\t\treturn a<(1+2)>(3);\n\t}\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n};\n",
			"int a;\nstruct S {\n\tint f() {\n\t\treturn a<(1 + 2)>(3);\n\t}\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n};\n",
			True
		),
		(
			"cpp",
			"変数を隠す，使用より後のメンバーテンプレートの型引数を比較へ変えた候補",
			"int a;\nstruct S {\n\tint f() {\n\t\treturn a<(1+2)>(3);\n\t}\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n};\n",
			"int a;\nstruct S {\n\tint f() {\n\t\treturn (a < 1 + 2) > 3;\n\t}\n\ttemplate<int N> int a(int v) {\n\t\treturn v;\n\t}\n};\n",
			False
		),
		(
			"cpp",
			"基底クラスのメンバーが隠し得る変数の型引数を比較へ変えた候補",
			"int a;\nstruct S : B {\n\tint f() {\n\t\treturn a<(1+2)>(3);\n\t}\n};\n",
			"int a;\nstruct S : B {\n\tint f() {\n\t\treturn (a < 1 + 2) > 3;\n\t}\n};\n",
			False
		),
		("javascript", "エラー領域の全角スペースの保持", "f(;　) @ a　b c;\nx  =  1;\n", "f(;　) @ a　b c;\nx = 1;\n", True, True),
		("javascript", "エラー領域の全角スペースを半角スペースへ変えた候補", "f(;　) @ a　b c;\nx  =  1;\n", "f(; ) @ a b c;\nx = 1;\n", False, True),
		("typescript", "エラー領域の全角スペースの保持", "f(;　) @ a　b c;\nx  =  1;\n", "f(;　) @ a　b c;\nx = 1;\n", True, True),
		("typescript", "エラー領域の全角スペースを半角スペースへ変えた候補", "f(;　) @ a　b c;\nx  =  1;\n", "f(; ) @ a b c;\nx = 1;\n", False, True),
		(
			"c",
			"前の行から続く閉じない引用符の文の保持",
			"void f() {\n  y  =  1 +\n'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\ty  =  1 +\n'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			True,
			True
		),
		(
			"c",
			"前の行から続く閉じない引用符の文の，前の行の空白を変えた候補",
			"void f() {\n  y  =  1 +\n'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\ty = 1 +\n'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"c",
			"閉じない引用符の文の前のコメントの整形",
			"void f() {\n  // 甲。\n  y  = 'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\t// 甲\n\ty  = 'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			True,
			True
		),
		(
			"c",
			"初期化子の並びの閉じない引用符の前の空白を変えた候補",
			"void f() {\n  char  y[] = {'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\tchar y[] = {'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"cpp",
			"前の行から続く閉じない引用符の文の保持",
			"void f() {\n  y  =  1 +\n'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\ty  =  1 +\n'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			True,
			True
		),
		(
			"cpp",
			"前の行から続く閉じない引用符の文の，前の行の空白を変えた候補",
			"void f() {\n  y  =  1 +\n'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\ty = 1 +\n'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"cpp",
			"閉じない引用符の文の前のコメントの整形",
			"void f() {\n  // 甲。\n  y  = 'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\t// 甲\n\ty  = 'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			True,
			True
		),
		(
			"cpp",
			"初期化子の並びの閉じない引用符の前の空白を変えた候補",
			"void f() {\n  char  y[] = {'p  q\n}\nvoid g() {\n  y = 2;\n}\n",
			"void f() {\n\tchar y[] = {'p  q\n}\n\n/**\n *\n */\nvoid g() {\n\ty = 2;\n\treturn;\n}\n",
			False,
			True
		),
		(
			"kotlin",
			"前の行から続く閉じない引用符の文の保持",
			"fun f() {\n  val  t=1\n  val s  = 1 +\n\"a  b\n  val  u=2\n}\n",
			"fun f() {\n\tval t = 1\n\tval s  = 1 +\n\"a  b\n\tval u = 2\n}\n",
			True,
			True
		),
		(
			"kotlin",
			"前の行から続く閉じない引用符の文の，前の行の空白を変えた候補",
			"fun f() {\n  val  t=1\n  val s  = 1 +\n\"a  b\n  val  u=2\n}\n",
			"fun f() {\n\tval t = 1\n\tval s = 1 +\n\"a  b\n\tval u = 2\n}\n",
			False,
			True
		),
		(
			"kotlin",
			"増分の後の行の閉じない引用符の，前の文の整形",
			"fun f() {\n  t ++\n  val s=\"a  b\n  val  u=2\n}\n",
			"fun f() {\n\tt++\n\tval s=\"a  b\n\tval u = 2\n}\n",
			True,
			True
		),
		(
			"cpp",
			"仮引数の比較を並べた実引数の冗長な括弧",
			"void h(int a, int b, int c, int d) {\n\tk((a < b), (c > d));\n}\n",
			"void h(int a, int b, int c, int d) {\n\tk(a < b, c > d);\n}\n",
			True
		),
		(
			"cpp",
			"仮引数の比較を並べた実引数の比較の向きの変更",
			"void h(int a, int b, int c, int d) {\n\tk((a < b), (c > d));\n}\n",
			"void h(int a, int b, int c, int d) {\n\tk(a > b, c > d);\n}\n",
			False
		),
		("cpp", "宣言の見えない名前の比較を並べた実引数の括弧の除去", "void h() {\n\tk((a < b), (c > d));\n}\n", "void h() {\n\tk(a < b, c > d);\n}\n", False),
		(
			"cpp",
			"ファイルの変数の比較を並べた実引数の冗長な括弧",
			"int a, b, c, d;\nvoid h() {\n\tk((a < b), (c > d));\n}\n",
			"int a, b, c, d;\nvoid h() {\n\tk(a < b, c > d);\n}\n",
			True
		),
		(
			"cpp",
			"クラスのメンバーが隠し得る変数の比較を並べた実引数の括弧の除去",
			"int a, b, c, d;\nvoid S::h() {\n\tk((a < b), (c > d));\n}\n",
			"int a, b, c, d;\nvoid S::h() {\n\tk(a < b, c > d);\n}\n",
			False
		),
		(
			"cpp",
			"クラスの外の定義の仮引数の比較を並べた実引数の冗長な括弧",
			"void S::h(int a, int b, int c, int d) {\n\tk((a < b), (c > d));\n}\n",
			"void S::h(int a, int b, int c, int d) {\n\tk(a < b, c > d);\n}\n",
			True
		),
		(
			"cpp",
			"using 宣言の名前の比較を並べた実引数の括弧の除去",
			"void h(int a, int b, int c, int d) {\n\tusing n::a;\n\tk((a < b), (c > d));\n}\n",
			"void h(int a, int b, int c, int d) {\n\tusing n::a;\n\tk(a < b, c > d);\n}\n",
			False
		),
		(
			"cpp",
			"仮引数と同じ綴りの修飾した名前の型引数を比較へ変えた候補",
			"void h(int a, int b, int c, int d) {\n\tx = n::a<(1 + 2)>(3);\n}\n",
			"void h(int a, int b, int c, int d) {\n\tx = (n::a < 1 + 2) > 3;\n}\n",
			False
		),
		(
			"cpp",
			"仮引数と同じ綴りの修飾した名前の型引数の空白",
			"void h(int a, int b, int c, int d) {\n\tx = n::a<(1+2)>(3);\n}\n",
			"void h(int a, int b, int c, int d) {\n\tx = n::a<(1 + 2)>(3);\n}\n",
			True
		),
		(
			"cpp",
			"変数テンプレートの初期値の自身の型引数を比較へ変えた候補",
			"template<int N> int a = a<(N + 1)>(3);\n",
			"template<int N> int a = (a < N + 1) > 3;\n",
			False
		),
		(
			"kotlin",
			"閉じない引用符の前の，引用符を埋め込んだリテラルの文の整形",
			"fun f() {\n  t(\"${'\"'}\",1)\n  val s=\"a  b\n}\n",
			"fun f() {\n\tt(\"${'\"'}\", 1)\n\tval s=\"a  b\n}\n",
			True,
			True
		),
		(
			"c",
			"閉じない引用符の前の，行継続を含むリテラルの文の整形",
			"void f() {\n  t(\"a\\\nb\",1);\n  y  = 'p  q\n}\n",
			"void f() {\n\tt(\"a\\\nb\", 1);\n\ty  = 'p  q\n}\n",
			True,
			True
		)
	]
)

# パーサーの読みと処理系の読みが分かれる，許される変換の正誤対
SELF_CHECK_PAIRS.extend(
	[
		("ruby", "定数の名前のコマンド呼出の符号付の引数", "Foo +a\n", "Foo(+a)\n", True),
		("ruby", "定数の名前のコマンド呼出の二項演算への変更の拒否", "Foo +a\n", "Foo + a\n", False),
		("ruby", "定数の二項演算のコマンド呼出への変更の拒否", "Foo + a\n", "Foo(+a)\n", False),
		("ruby", "修飾した定数の名前のコマンド呼出の符号付の引数", "A::Foo +b\n", "A::Foo(+b)\n", True),
		("ruby", "修飾した定数の名前の変更の拒否", "A::Foo +b\n", "C::Foo(+b)\n", False),
		("ruby", "範囲の終端の数値に密着した符号", "d = 1..(-2.abs)\n", "d = 1..-2.abs\n", True),
		("ruby", "範囲の終端の呼出の後の符号の受手への移動の拒否", "d = 1..-(2.abs)\n", "d = 1..-2.abs\n", False),
		("ruby", "範囲演算子に密着した正規表現", "foo .. /x/\n", "foo../x/\n", True),
		("ruby", "範囲演算子に密着した正規表現の変更の拒否", "foo .. /x/\n", "foo../y/\n", False),
		("java", "空文だけの波括弧の本体", "class A{void b(){if(g){;}}}", "class A{void b(){if(g);}}", True),
		("java", "空文だけの波括弧の本体の空のブロックへの変更の拒否", "class A{void b(){if(g){;}}}", "class A{void b(){if(g){}}}", False),
		("java", "空文の後の文の脱落の拒否", "class A{void b(){if(g){;h();}}}", "class A{void b(){if(g);}}", False),
		(
			"rust",
			"定数だけに展開する標準のマクロの末尾値",
			"/**\n * a\n * @return b\n */\n#[expect(dead_code)]\nfn d() -> u32 {\n\tline!()\n}\n",
			"/**\n * a\n * @return b\n */\n#[expect(dead_code)]\nfn d() -> u32 {\n\treturn line!();\n}\n",
			True
		),
		(
			"rust",
			"コンパイル時の条件のマクロの末尾値",
			"/**\n * a\n * @return b\n */\nfn d() -> bool {\n\tcfg!(windows)\n}\n",
			"/**\n * a\n * @return b\n */\nfn d() -> bool {\n\treturn cfg!(windows);\n}\n",
			True
		),
		(
			"rust",
			"一時値を作るマクロの末尾値の移動の拒否",
			"/**\n * a\n * @return b\n */\nfn d() -> String {\n\tformat!(\"{}\", a())\n}\n",
			"/**\n * a\n * @return b\n */\nfn d() -> String {\n\treturn format!(\"{}\", a());\n}\n",
			False
		),
		(
			"rust",
			"未確認の属性を持つ関数の末尾値の移動の拒否",
			"/**\n * a\n * @return b\n */\n#[custom]\nfn d() -> u32 {\n\tline!()\n}\n",
			"/**\n * a\n * @return b\n */\n#[custom]\nfn d() -> u32 {\n\treturn line!();\n}\n",
			False
		),
		("scss", "コメントの後の数値に密着した減算", "a{b:1px /* c */-2px}", "a{b:1px /* c */ - 2px}", True),
		("scss", "コメントの後の減算の負の数値への変更の拒否", "a{b:1px /* c */-2px}", "a{b:1px /* c */ -2px}", False),
		("scss", "演算子の後のコメントを挟む減算", "$a:1 -/* d */2;", "$a:1 - /* d */ 2;", True),
		("scss", "指数を持つ数値からの減算", "a{width:1e3-$b}", "a{width:1e3 - $b}", True),
		("scss", "指数の後の単位に密着した記号の減算への変更の拒否", "a{width:1e3px-$b}", "a{width:1e3px - $b}", False),
		(
			"html",
			"無効な値の宣言を持つブロック",
			"<div><b>a</b><p style=\"float: foo; position: left\">c</p><i>d</i></div>",
			"<div>\n<b>a</b>\n<p style=\"float: foo; position: left\">c</p>\n<i>d</i>\n</div>",
			True
		),
		(
			"html",
			"接頭辞付の貼付の位置を持つブロック",
			"<div><b>a</b><p style=\"position: -webkit-sticky\">c</p><i>d</i></div>",
			"<div>\n<b>a</b>\n<p style=\"position: -webkit-sticky\">c</p>\n<i>d</i>\n</div>",
			True
		),
		(
			"html",
			"値の確定しない浮動の前後の空白の拒否",
			"<div><b>a</b><p style=\"float: var(--x)\">c</p><i>d</i></div>",
			"<div>\n<b>a</b>\n<p style=\"float: var(--x)\">c</p>\n<i>d</i>\n</div>",
			False
		),
		(
			"html",
			"無効な値の宣言に依らず残る浮動の前後の空白の拒否",
			"<div><b>a</b><p style=\"float: left; float: foo\">c</p><i>d</i></div>",
			"<div>\n<b>a</b>\n<p style=\"float: left; float: foo\">c</p>\n<i>d</i>\n</div>",
			False
		),
		("typescript", "予約語の後の改行を挟む確定代入の宣言", "let\na!: B;", "let a!: B;", True),
		("typescript", "予約語の後の改行を挟む宣言の型の変更の拒否", "let\na!: B;", "let a!: C;", False),
		("typescript", "文の区切の後のラベルの宣言への変更の拒否", "let;\na: B;", "let a: B;", False),
		("typescript", "予約語の後の改行を挟む既定の公開", "export\ndefault a;", "export default a;", True),
		("typescript", "予約語の後の改行を挟む既定の公開の値の変更の拒否", "export\ndefault a;", "export default b;", False),
		("typescript", "予約語の後の改行を挟む名前空間の公開", "export\nas namespace J;", "export as namespace J;", True),
		("javascript", "行頭の改行しない空白の後の除算", "v1\n\u00a0/ v2 / v3;\n", "v1 / v2 / v3;\n", True),
		("javascript", "行頭の改行しない空白の後の除算の脱落の拒否", "v1\n\u00a0/ v2 / v3;\n", "v1 / v2;\n", False),
		("scss", "補間の中の引用符の無い URL の斜線", "b{top:\"#{url(//a)}\"}", "b{top:\"#{url(//a)}\";}", True),
		("scss", "補間の中の引用符の無い URL の変更の拒否", "b{top:\"#{url(//a)}\"}", "b{top:\"#{url(//b)}\"}", False),
		("ruby", "符号付の値から始まる複数の引数のコマンド呼出", "Foo +a, 3\n", "Foo(+a, 3)\n", True),
		("ruby", "符号付の値から始まる複数の引数の変更の拒否", "Foo +a, 3\n", "Foo(+a, 4)\n", False),
		("ruby", "符号付の値から始まる複数の引数の並びの外への移動の拒否", "Foo +a, 3\n", "Foo(+a), 3\n", False),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "for(var a // k\nof b) c();\n", "for(var a of b) c(); // k\n", True),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "for(var a // k\nof b) c();\n", "for(var a in b) c(); // k\n", False),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "for(var a // k\nof b) c();\n", "for(var a of b) c();\n", False),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "export const a = await\n// k\nb;\n", "// k\nexport const a = await b;\n", True),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "export const a = await\n// k\nb;\n", "export const a = await b;\n// k\n", False),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "var a = await\nb;\n", "var a = await b;\n", False),
		(
			"javascript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"class A {\n\tstatic\n\tstatic\n\ta = 1;\n}\n",
			"class A {\n\tstatic static;\n\ta = 1;\n}\n",
			True
		),
		(
			"javascript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"class A {\n\tstatic\n\tstatic\n\ta = 1;\n}\n",
			"class A {\n\tstatic;\n\tstatic a = 1;\n}\n",
			False
		),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "class A {\n\tget\n\t*a() {}\n}\n", "class A {\n\tget;\n\t*a() {}\n}\n", True),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "class A {\n\tb\n\ta = 1;\n}\n", "class A {\n\tb;\n\ta = 1;\n}\n", True),
		(
			"javascript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"class A {\n\tget\n\ta() { return 1; }\n}\n",
			"class A {\n\tget;\n\ta() { return 1; }\n}\n",
			False
		),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "class A {\n\tasync\n\ta() {}\n}\n", "class A {\n\tasync a() {}\n}\n", False),
		(
			"javascript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"import a from \"m\"\nwith { type: \"json\" };\n",
			"import a from \"m\" with { type: \"json\" };\n",
			True
		),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "import a from \"m\"\nwith { type: \"json\" };\n", "import a from \"m\";\n", False),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "export { b }\nfrom \"n\";\n", "export { b } from \"n\";\n", True),
		("javascript", "自動の `;` を補わない改行（整形仕様 5.2）", "export { b }\nfrom \"n\";\n", "export { b };\nfrom;\n\"n\";\n", False),
		("typescript", "自動の `;` を補わない改行（整形仕様 5.2）", "a = new\nB(c);\n", "a = new B(c);\n", True),
		("typescript", "自動の `;` を補わない改行（整形仕様 5.2）", "a = new\nB(c);\n", "a = B(c);\n", False),
		(
			"typescript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"type D = { readonly\n[E in F]: G };\n",
			"type D = { readonly [E in F]: G };\n",
			True
		),
		("typescript", "自動の `;` を補わない改行（整形仕様 5.2）", "type D = { readonly\n[E in F]: G };\n", "type D = { [E in F]: G };\n", False),
		(
			"typescript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"function f(g: H): asserts g\nis I {}\n",
			"function f(g: H): asserts g is I {}\n",
			True
		),
		(
			"typescript",
			"自動の `;` を補わない改行（整形仕様 5.2）",
			"function f(g: H): asserts g\nis I {}\n",
			"function f(g: H): asserts g is J {}\n",
			False
		),
		("javascript", "タグの記号の間の空白（トークン間空白仕様 3.2.1）", "a = <b / >;\nc = <d>x< / d>;\n", "a = <b />;\nc = <d>x</d>;\n", True),
		("javascript", "タグの記号の間の空白を除いた要素の名前の変更の拒否", "a = <b / >;\n", "a = <c />;\n", False),
		(
			"typescript",
			"別の改行のエラーを持つ文と並ぶ，公開の指定子の後の `from` の改行（整形仕様 5.2）",
			"let\na!: B;\nexport type { L }\nfrom \"n\" with {type:\"json\"};\n",
			"let a!: B;\n\nexport type { L } from \"n\" with { type: \"json\" };\n",
			True
		),
		(
			"csharp",
			"型引数の並びを保たせない符号の前の比較の括弧（C# 言語仕様 6.2.5，整形仕様 6.4.1）",
			"class A { void B() { c = (d < e) > -g; } }\n",
			"class A { void B() { c = d < e > -g; } }\n",
			True
		),
		(
			"csharp",
			"型引数の並びを保たせない符号の前の比較を減算へ変えた候補の拒否（C# 言語仕様 6.2.5）",
			"class A { void B() { c = d < e > -g; } }\n",
			"class A { void B() { c = d < (e > -g); } }\n",
			False
		),
		("tsx", "タグの記号の間の空白（トークン間空白仕様 3.2.1）", "a = <b\n/\n>;\nc = <>x< / >;\n", "a = <b />;\nc = <>x</>;\n", True),
		("tsx", "要素の本文の斜線の後の空白の変更の拒否", "a = <b>x / y</b>;\n", "a = <b>x /y</b>;\n", False),
		(
			"typescript",
			"行を改めた終端の前の独立コメントは終端を含む行の前（整形仕様 8.5.4）",
			"class P {\n\tleft = 1\n\t// a\n\t;\n\tb = 2;\n}\n",
			"class P {\n\t// a\n\tleft = 1;\n\tb = 2;\n}\n",
			True
		),
		(
			"typescript",
			"行を改めた終端の前の独立コメントの次の文の前への移動の拒否",
			"class P {\n\tleft = 1\n\t// a\n\t;\n\tb = 2;\n}\n",
			"class P {\n\tleft = 1;\n\t// a\n\tb = 2;\n}\n",
			False
		),
		(
			"java",
			"行を改めた終端の前の独立コメントは終端を含む行の前（整形仕様 8.5.4）",
			"class A {\n\tint a\n\t// c\n\t;\n\tint b;\n}\n",
			"class A {\n\t// c\n\tint a;\n\tint b;\n}\n",
			True
		),
		(
			"java",
			"行を改めた終端の前の独立コメントの次の宣言の前への移動の拒否",
			"class A {\n\tint a\n\t// c\n\t;\n\tint b;\n}\n",
			"class A {\n\tint a;\n\t// c\n\tint b;\n}\n",
			False
		),
		(
			"java",
			"空の本体の前の独立コメントは制御構文の行の前（整形仕様 8.5.4）",
			"class A {\n\tvoid f() {\n\t\tif(x)\n\t\t// c\n\t\t;\n\t\telse\n\t\t// d\n\t\t;\n\t\tg();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\t// c\n\t\tif(x);\n\t\t// d\n\t\telse;\n\t\tg();\n\t\treturn;\n\t}\n}\n",
			True
		),
		(
			"java",
			"空の本体の前の独立コメントの後の節への移動の拒否",
			"class A {\n\tvoid f() {\n\t\tif(x)\n\t\t// c\n\t\t;\n\t\telse a();\n\t\tg();\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tif(x);\n\t\t// c\n\t\telse a();\n\t\tg();\n\t\treturn;\n\t}\n}\n",
			False
		),
		("python", "`//` を記号に持たない言語の本文の `//`（整形仕様 4.2.3）", "y = 2  # 計算。// 甲\n", "y = 2 # 計算 # // 甲\n", True),
		("python", "`//` を記号に持たない言語の本文の `//` の脱落の拒否", "y = 2  # 計算。// 甲\n", "y = 2 # 計算 # 甲\n", False),
		("ruby", "文境界に密着した積んだ記号（整形仕様 8.5.5）", "a = 4  # a!# b\n", "a = 4 # a! # b\n", True),
		("ruby", "行頭の区切子に密着した積んだ記号（整形仕様 8.3.2）", "a = 5  # ;# foo\n", "a = 5 # foo\n", True),
		("ruby", "文境界に密着した積んだ記号の後の本文の変更の拒否", "a = 4  # a!# b\n", "a = 4 # a! # c\n", False),
		(
			"cpp",
			"空の仮引数の関数へのポインターと初期化子の宣言の統合",
			"void f(int a, int b, int c, int d) { int (*p)(); int n(5); }\n",
			"void f(int a, int b, int c, int d) {\n\tint (*p)(), n(5);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"空の仮引数の関数へのポインターと初期化子の値の変更の拒否",
			"void f(int a, int b, int c, int d) { int (*p)(); int n(5); }\n",
			"void f(int a, int b, int c, int d) {\n\tint (*p)(), n(6);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"値の名前から始まる比較と大域の名前の実引数",
			"void f(int a, int b, int c, int d) { g((a < b), c > ::d); }\n",
			"void f(int a, int b, int c, int d) {\n\tg(a < b, c > ::d);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"型と確定しない名前から始まる比較の括弧の除去の拒否",
			"void f(int a, int b, int c, int d) { g((h < b), c > ::d); }\n",
			"void f(int a, int b, int c, int d) {\n\tg(h < b, c > ::d);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"値の名前から始まる比較の右の括弧",
			"void f(int a, int b, int c, int d) { g((a < b && c > (d))); }\n",
			"void f(int a, int b, int c, int d) {\n\tg(a < b && c > d);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"独立した行で要素のタグを始める `<` は本文の字（整形仕様 8.3.4）",
			"///<summary>\n///Text\n///</summary>\nvoid Load();\n",
			"/**\n * <summary>\n * Text\n * </summary>\n */\nvoid Load();\n",
			True
		),
		(
			"cpp",
			"独立した行のドキュメントの要素のタグの脱落の拒否",
			"///<summary>\n///Text\n///</summary>\nvoid Load();\n",
			"/**\n * Text\n */\nvoid Load();\n",
			False
		),
		(
			"cpp",
			"見出の中の，統合すると読めなく為る通常コメントは統合しない（整形仕様 8.4.4）",
			"/** Urn */\nint kvass(int pear)\n/** @code wqa */\n{ return pear; }\n",
			"/**\n * Urn\n * @param pear\n * @return\n */\n// @code wqa\nint kvass(int pear) {\n\treturn pear;\n}\n",
			True
		),
		(
			"cpp",
			"見出の中の，統合すると読めなく為る通常コメントの統合の拒否",
			"/** Urn */\nint kvass(int pear)\n/** @code wqa */\n{ return pear; }\n",
			"/**\n * Urn\n * @code wqa\n * @param pear\n * @return\n */\nint kvass(int pear) {\n\treturn pear;\n}\n",
			False
		),
		(
			"cpp",
			"見出の中の，統合しない通常コメントの脱落の拒否",
			"/** Urn */\nint kvass(int pear)\n/** @code wqa */\n{ return pear; }\n",
			"/**\n * Urn\n * @param pear\n * @return\n */\nint kvass(int pear) {\n\treturn pear;\n}\n",
			False
		),
		(
			"cpp",
			"見出の中の独立した前のメンバーの記法の頭は本文に残らない（整形仕様 8.4.3, 8.4.5）",
			"int ember(int wine, int pear\n///< wqa\n) { return pear; }\n",
			"/**\n * wqa\n * @param wine\n * @param pear\n * @return\n */\nint ember(int wine, int pear) {\n\treturn pear;\n}\n",
			True
		),
		(
			"cpp",
			"見出の中の独立した前のメンバーの記法の頭を本文に加えた候補",
			"int ember(int wine, int pear\n///< wqa\n) { return pear; }\n",
			"/**\n * < wqa\n * @param wine\n * @param pear\n * @return\n */\nint ember(int wine, int pear) {\n\treturn pear;\n}\n",
			False
		),
		(
			"cpp",
			"見出の中の独立した前のメンバーの記法の本文の脱落の拒否",
			"int ember(int wine, int pear\n///< wqa\n) { return pear; }\n",
			"/**\n *\n * @param wine\n * @param pear\n * @return\n */\nint ember(int wine, int pear) {\n\treturn pear;\n}\n",
			False
		),
		(
			"cpp",
			"`template` の宣言の中の独立した前のメンバーの記法の統合（整形仕様 8.4.5）",
			"template<class T\n//!< wqa\n> int f(int a) { return a; }\n",
			"/**\n * wqa\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"`template` の宣言の中の独立した前のメンバーの記法の本文の変更の拒否",
			"template<class T\n//!< wqa\n> int f(int a) { return a; }\n",
			"/**\n * wqb\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"java",
			"形式の異なる見出の中のドキュメントは前へ置き，通常コメントは定義の前のドキュメントの説明の末尾へ原文の順で統合する（整形仕様 8.4.4, 8.4.6）",
			"class A {\n\t/// 概要\n\t// 注記\n\t@Deprecated\n\t// 補足\n\t/** 説明 */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/**\n\t * 説明\n\t */\n\t/// 概要\n\t/// 注記\n\t/// 補足\n\t/// @param x\n\t/// @return\n\t@Deprecated int f(int x) {\n\t\treturn x;\n\t}\n}\n",
			True
		),
		(
			"java",
			"見出の中の通常コメントをドキュメントの説明の前へ統合した候補",
			"class A {\n\t/// 概要\n\t// 注記\n\t@Deprecated\n\t// 補足\n\t/** 説明 */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/**\n\t * 説明\n\t */\n\t/// 補足\n\t/// 概要\n\t/// 注記\n\t/// @param x\n\t/// @return\n\t@Deprecated int f(int x) {\n\t\treturn x;\n\t}\n}\n",
			False
		),
		(
			"java",
			"定義の前のドキュメントが在る時に，形式の異なる見出の中のドキュメントを同期した候補",
			"class A {\n\t/// 概要\n\t// 注記\n\t@Deprecated\n\t// 補足\n\t/** 説明 */\n\tint f(int x) { return x; }\n}\n",
			"class A {\n\t/// 概要\n\t// 注記\n\t/**\n\t * 説明\n\t * 補足\n\t * @param x\n\t * @return\n\t */\n\t@Deprecated int f(int x) {\n\t\treturn x;\n\t}\n}\n",
			False
		),
		("cpp", "同期しない宣言の前の記号の異なるドキュメントは別の記録（整形仕様 8.4.6）", "/// a\n//! b\nint x;\n", "/**\n * a\n */\n/**\n * b\n */\nint x;\n", True),
		("cpp", "同期しない宣言の前の記号の異なるドキュメントの一方の脱落の拒否", "/// a\n//! b\nint x;\n", "/**\n * a\n */\nint x;\n", False),
		("cpp", "独立した通常コメントの中の ` // ` は本文（整形仕様 8.5.5）", "// 例（注記） // TS\nint x = 1;\n", "// 例（注記）// TS\nint x = 1;\n", True),
		("cpp", "独立した通常コメントの中の ` // ` の後の本文の脱落の拒否", "// 例（注記） // TS\nint x = 1;\n", "// 例（注記）\nint x = 1;\n", False),
		(
			"java",
			"全角の字を表す文字参照の前の空白（整形仕様 8.3.2）",
			"/**\n * a&#30002;b\n */\nclass A {}\n",
			"/**\n * a &#30002; b\n */\nclass A {}\n",
			True
		),
		("java", "文字参照の綴りの変更の拒否", "/**\n * a&#30002;b\n */\nclass A {}\n", "/**\n * a &#30003; b\n */\nclass A {}\n", False),
		(
			"c",
			"行コメントの物理行の連結は最後のバックスラッシュだけを除く（整形仕様 5.2）",
			"enum Kind {\n\tSoft, ///< beta. gamma\\\\\n\n\tHard\n};\n",
			"enum Kind { Soft, Hard }; /* beta */ /* gamma\\ */\n",
			True
		),
		(
			"c",
			"行コメントの連結の後に残るバックスラッシュの脱落の拒否",
			"enum Kind {\n\tSoft, ///< beta. gamma\\\\\n\n\tHard\n};\n",
			"enum Kind { Soft, Hard }; /* beta */ /* gamma */\n",
			False
		),
		(
			"ruby",
			"括弧付の可視性の呼出の定義の前のドキュメント（整形仕様 2.6, 8.4）",
			"private((def h; a; end))\n",
			"#\n# @return\nprivate(\n\tdef h\n\t\treturn a\n\tend\n)\n",
			True
		),
		(
			"ruby",
			"可視性の呼出でない呼出の実引数の定義の前へ加えたドキュメントの拒否",
			"wrap((def h; a; end))\n",
			"#\n# @return\nwrap(\n\tdef h\n\t\treturn a\n\tend\n)\n",
			False
		),
		(
			"javascript",
			"行境界の後の Unicode の空白と HTML 風コメントの開始（整形仕様 2.1, 5.2）",
			"v1\n / v2 / v3;\nv7 <!--v8;\n",
			"v1 / v2 / v3;\nv7 <!--v8;\n",
			True
		),
		("javascript", "HTML 風コメントの開始の右辺の変更の拒否", "v1\n / v2 / v3;\nv7 <!--v8;\n", "v1 / v2 / v3;\nv7 <!--v9;\n", False),
		(
			"c",
			"実引数の数で文字列化する転送先を選ばない呼出（整形仕様 5.6）",
			"#define A(x) #x\n#define B(x) (x)\n#define PICK(a, b, n, ...) n\n#define LOG(...) PICK(__VA_ARGS__, A, B)(__VA_ARGS__)\nint a = LOG(g+h);\n",
			"#define A(x) #x\n#define B(x) (x)\n#define PICK(a, b, n, ...) n\n#define LOG(...) PICK(__VA_ARGS__, A, B)(__VA_ARGS__)\n\nint a = LOG(g + h);\n",
			True
		),
		(
			"c",
			"実引数の数で文字列化する転送先を選ぶ呼出の空白の変更の拒否",
			"#define A(x) #x\n#define B(x) (x)\n#define PICK(a, b, n, ...) n\n#define LOG(...) PICK(__VA_ARGS__, B, A)(__VA_ARGS__)\nint a = LOG(g+h);\n",
			"#define A(x) #x\n#define B(x) (x)\n#define PICK(a, b, n, ...) n\n#define LOG(...) PICK(__VA_ARGS__, B, A)(__VA_ARGS__)\n\nint a = LOG(g + h);\n",
			False
		),
		(
			"c",
			"連結で出来た，文字列化しない名前の呼出（整形仕様 5.6）",
			"#define JOIN_(a, b) a##b\n#define JOIN(a, b) JOIN_(a, b)\n#define T1(x) #x\n#define T2(x) (x)\n#define G(n, x) JOIN(T, n)(x)\nint a = G(2,g+h);\n",
			"#define JOIN_(a, b) a##b\n#define JOIN(a, b) JOIN_(a, b)\n#define T1(x) #x\n#define T2(x) (x)\n#define G(n, x) JOIN(T, n)(x)\n\nint a = G(2, g + h);\n",
			True
		),
		(
			"c",
			"連結で出来た，文字列化する名前の呼出の空白の変更の拒否",
			"#define JOIN_(a, b) a##b\n#define JOIN(a, b) JOIN_(a, b)\n#define T1(x) #x\n#define T2(x) (x)\n#define G(n, x) JOIN(T, n)(x)\nint a = G(1,g+h);\n",
			"#define JOIN_(a, b) a##b\n#define JOIN(a, b) JOIN_(a, b)\n#define T1(x) #x\n#define T2(x) (x)\n#define G(n, x) JOIN(T, n)(x)\n\nint a = G(1, g + h);\n",
			False
		),
		(
			"cpp",
			"名前空間のメンバーが隠し得る変数の比較を並べた実引数の括弧の除去",
			"int a;\nnamespace N { void f(int b, int c, int d) { g((a < b), c > (d)); } }\n",
			"int a;\n\nnamespace N {\n\tvoid f(int b, int c, int d) {\n\t\tg(a < b, c > (d));\n\t\treturn;\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"閉じた有効範囲の仮引数と同じ名前の比較を並べた実引数の括弧の除去",
			"void e(int a) {}\nvoid f(int b, int c, int d) { g((a < b), c > (d)); }\n",
			"void e(int a) {}\n\nvoid f(int b, int c, int d) {\n\tg(a < b, c > (d));\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"値の名前から始まる比較と大域の名前の間に在る実引数",
			"void f(int a, int b, int c, int d) { g((a < b), c, b > ::d); }\n",
			"void f(int a, int b, int c, int d) {\n\tg(a < b, c, b > ::d);\n\treturn;\n}\n",
			True
		),
		("javascript", "JSX の本文の Unicode の空白を半角スペースへ変えた候補（整形仕様 5.6）", "x = <a> <b/></a>;\n", "x = <a> <b/></a>;\n", False),
		("javascript", "文字列の中の置換の式の，行境界の後の Unicode の空白（整形仕様 2.1, 5.2）", "x = `${a\n / b / c}`;\n", "x = `${a / b / c}`;\n", True),
		("ruby", "束縛済の変数の後の，行継続の続く演算子（整形仕様 5.2）", "foo = 1\nfoo +\\\n  a\n", "foo = 1\nfoo + a\n", True),
		(
			"javascript",
			"行継続を持つ文字列の後の閉じない引用符の文だけの保持（整形仕様 5.4）",
			"let  s = \"a\\\nb\";\nlet x = 'a;\n",
			"let s = \"a\\\nb\";\nlet x = 'a;\n",
			True,
			True
		),
		(
			"cpp",
			"行末の前のメンバーの記法の頭は，要素のタグの形でも記号の一部（整形仕様 8.3.2）",
			"struct B {\n\tint a; ///<b>n</b>\n};\n",
			"struct B {\n\tint a; ///< b>n</b>\n};\n",
			True
		),
		(
			"cpp",
			"`template` の宣言の後の通常コメントは全てのドキュメントの説明の末尾へ統合する（整形仕様 8.4.5, 8.4.6）",
			"/** top */\ntemplate<class T>\n// p\n/** d */\nint f(int a) { return a; }\n",
			"/**\n * top\n * d\n * p\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"`template` の宣言の後の通常コメントをドキュメントの説明の前へ統合した候補",
			"/** top */\ntemplate<class T>\n// p\n/** d */\nint f(int a) { return a; }\n",
			"/**\n * top\n * p\n * d\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"仮引数の並びの後のドキュメントの記法は通常コメントとして原文の順で統合する（整形仕様 8.4.5）",
			"/** top */\nint f(int a)\n// p\n/** d */\n{ return a; }\n",
			"/**\n * top\n * p\n * d\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"仮引数の並びの後のドキュメントの記法を通常コメントの前へ統合した候補",
			"/** top */\nint f(int a)\n// p\n/** d */\n{ return a; }\n",
			"/**\n * top\n * d\n * p\n * @param a\n * @return\n */\nint f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"同期しない宣言の前の記号の異なるドキュメントと通常コメント（整形仕様 8.4.6）",
			"// t\n/// a\n//! b\n// p\nint x;\n",
			"// t\n/**\n * a\n */\n/**\n * b\n */\n// p\nint x;\n",
			True
		),
		(
			"cpp",
			"同期しない宣言のドキュメントの前の独立した通常コメントの ` // ` は本文（整形仕様 8.5.5）",
			"// 例（注記） // TS\n/// d\nint x = 1;\n",
			"// 例（注記）// TS\n/**\n * d\n */\nint x = 1;\n",
			True
		),
		(
			"c",
			"行末のドキュメントの連結の後に残るバックスラッシュ（整形仕様 5.2）",
			"/// tail \\\\\n\nint alpha;\nint beta; ///< member \\\\\n\nint gamma;\n",
			"/**\n * tail \\\n */\nint alpha;\nint beta; /**< member \\ */\nint gamma;\n",
			True
		),
		(
			"c",
			"メンバーのドキュメントの連結の後に残るバックスラッシュ（整形仕様 5.2）",
			"struct S {\n\tint x; ///< total \\\\\n\n\tint y;\n};\n",
			"struct S {\n\tint x; /**< total \\ */\n\tint y;\n};\n",
			True
		),
		(
			"c",
			"メンバーのドキュメントの行の連結（整形仕様 5.2）",
			"struct S {\n\tint x; ///< a \\\nb\n\tint y;\n};\n",
			"struct S {\n\tint x; ///< a b\n\tint y;\n};\n",
			True
		),
		(
			"javascript",
			"動かす行末コメントは，後の行末の複数行の囲みの前に積む（整形仕様 8.2, 8.5.5）",
			"class A {\n\tstatic // s\n\ty = 1 /* c\n\t * d */\n}\nf(A)\n",
			"class A {\n\tstatic y = 1; // s // c // d\n}\n\nf(A);\n",
			True
		),
		(
			"go",
			"エラーに取り込まれた完全な関数の外だけを保護する（整形仕様 5.4）",
			"// alpha beta\nfunc alpha(){return 1}(func gamma\n",
			"// alpha beta\nfunc alpha() {\n\treturn 1\n}(func gamma\n",
			True,
			True
		),
		(
			"go",
			"エラーに取り込まれた関数の値の変更の拒否",
			"// alpha beta\nfunc alpha(){return 1}(func gamma\n",
			"// alpha beta\nfunc alpha() {\n\treturn 2\n}(func gamma\n",
			False,
			True
		),
		(
			"go",
			"エラーに取り込まれた関数の外の保護本文の空白の変更の拒否",
			"// alpha beta\nfunc alpha(){return 1}(func gamma\n",
			"// alpha beta\nfunc alpha() {\n\treturn 1\n}( func gamma\n",
			False,
			True
		),
		(
			"go",
			"エラーの前の独立コメントの脱落の拒否",
			"// alpha beta\nfunc alpha(){return 1}(func gamma\n",
			"func alpha() {\n\treturn 1\n}(func gamma\n",
			False,
			True
		),
		("c", "名前に密着した閉じない引用符の行だけを保護する（整形仕様 5.4, 5.6）", "d f'(void) {\nx();y=- 1;}\n", "d f'(void) {\n\nx();\ny = -1;}\n", True, True),
		("c", "名前に密着した閉じない引用符の行の後の値の変更の拒否", "d f'(void) {\nx();y=- 1;}\n", "d f'(void) {\n\nx();\ny = 1;}\n", False, True),
		("c", "名前に密着した閉じない引用符の行の空白の変更の拒否", "d f'(void) {\nx();y=- 1;}\n", "d f'(void){\n\nx();\ny = -1;}\n", False, True),
		(
			"c",
			"桁の区切の引用符を含む数と閉じない引用符の行",
			"int n=1'000;\nchar c = L'ab;\nint  d;\n",
			"int n = 1'000;\nchar c = L'ab;\nint d;\n",
			True,
			True
		),
		("c", "桁の区切の引用符を含む数の変更の拒否", "int n=1'000;\nchar c = L'ab;\nint  d;\n", "int n = 1'001;\nchar c = L'ab;\nint d;\n", False, True),
		(
			"typescript",
			"修飾語の後の改行を繋いだメンバーの後の読めない値（整形仕様 5.2, 5.4）",
			"class Alpha{static\nbeta 3}\n",
			"class Alpha {\n\tstatic beta 3;\n}\n",
			True,
			True
		),
		(
			"typescript",
			"修飾語の後の改行で分けたメンバーの後の読めない値の拒否",
			"class Alpha{static\nbeta 3}\n",
			"class Alpha {\n\tstatic;\n\tbeta 3;\n}\n",
			False,
			True
		),
		(
			"javascript",
			"修飾語の後の改行を繋いだメンバーの後の読めない値（整形仕様 5.2, 5.4）",
			"class Alpha{static\nbeta 3}\n",
			"class Alpha {\n\tstatic beta 3;\n}\n",
			True,
			True
		),
		(
			"javascript",
			"修飾語の後の改行を繋いだメンバーの後の読めない値の変更の拒否",
			"class Alpha{static\nbeta 3}\n",
			"class Alpha {\n\tstatic beta 4;\n}\n",
			False,
			True
		),
		("scss", "選択子の名前を分けるコメントは子孫結合子（整形仕様 5.3.3）", ".i/**/j{k:l}\n", ".i j {\n\tk: l;\n}\n", True),
		("scss", "選択子の名前を分けるコメントの両側を１つの名前へ繋ぐ候補の拒否", ".i/**/j{k:l}\n", ".ij {\n\tk: l;\n}\n", False),
		("scss", "選択子の名前を分ける本文を持つコメントの脱落の拒否", ".i/* m */j{k:l}\n", ".i j {\n\tk: l;\n}\n", False),
		("php", "独立コメントを置ける行の無いタグの部分整形の脱落（整形仕様 8.6）", "<?<?php\n//alpha\nbeta( 1);\n", "<?<?php beta(1);\n", True, True),
		("php", "独立コメントを置ける行の在るタグの部分整形の脱落の拒否", "<?<?php\n//alpha\nbeta( 1);\ngamma();\n", "<?<?php\nbeta(1);\ngamma();\n", False, True),
		(
			"cpp",
			"エラーを持つ包んだ定義のドキュメントの項目は入力の順の儘（整形仕様 8.4.8）",
			"/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\ntemplate<class T> int alpha(int a, int b) {\n\treturn a + ;\n}\n",
			"/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\ntemplate<class T> int alpha(int a, int b) {\n\treturn a + ;\n}\n",
			True,
			True
		),
		(
			"cpp",
			"エラーを持つ包んだ定義のドキュメントの項目の並べ替えの拒否",
			"/**\n * 説明\n * @return 戻値\n * @param b 後\n * @param a 先\n */\ntemplate<class T> int alpha(int a, int b) {\n\treturn a + ;\n}\n",
			"/**\n * 説明\n * @return 戻値\n * @param a 先\n * @param b 後\n */\ntemplate<class T> int alpha(int a, int b) {\n\treturn a + ;\n}\n",
			False,
			True
		),
		(
			"cpp",
			"要素のタグの形の前のメンバーの記法の頭を失った候補の拒否（整形仕様 8.1.2, 8.3.2）",
			"struct B {\n\tint a; ///<b>n</b>\n};\n",
			"struct B {\n\tint a; /// <b>n</b>\n};\n",
			False
		),
		(
			"cpp",
			"`template` の宣言の中の独立した前のメンバーの記法の頭は記号の一部（整形仕様 8.1.2, 8.3.2）",
			"template<class T\n///< d\n> int f(int a) { return a; }\n",
			"/**\n * d\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"`template` の宣言の中の独立した前のメンバーの記法の頭を本文に残した候補の拒否",
			"template<class T\n///< d\n> int f(int a) { return a; }\n",
			"/**\n * < d\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"cpp",
			"`template` の宣言の後の独立した前のメンバーの記法は定義の前のドキュメントへ纏める（整形仕様 8.4.4, 8.4.5）",
			"template<class T>\n///< d\nint f(int a) { return a; }\n",
			"/**\n * d\n * @param a\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			True
		),
		(
			"cpp",
			"`template` の宣言の後の独立した前のメンバーの記法を定義の前に残し項目を分けた候補の拒否",
			"template<class T>\n///< d\nint f(int a) { return a; }\n",
			"///< d\n/**\n * @param a\n */\n/**\n * @return\n */\ntemplate<class T> int f(int a) {\n\treturn a;\n}\n",
			False
		),
		(
			"php",
			"末尾迄を覆うエラーの中の独立した文の整形（整形仕様 5.4）",
			"<?php\n});\nfunction f() { % for % } $y = 'a';\n$z  =  1;\n",
			"<?php\n});\nfunction f() { % for % } $y = 'a';\n$z = 1;\n",
			True,
			True
		),
		(
			"php",
			"末尾迄を覆うエラーの中の独立した文の値の変更の拒否",
			"<?php\n});\nfunction f() { % for % } $y = 'a';\n$z  =  1;\n",
			"<?php\n});\nfunction f() { % for % } $y = 'a';\n$z = 2;\n",
			False,
			True
		),
		(
			"php",
			"末尾迄を覆うエラーの中の読めない行の空白の変更の拒否",
			"<?php\n});\nfunction f() { % for % } $y = 'a';\n$z  =  1;\n",
			"<?php\n});\nfunction f() { % for  % } $y = 'a';\n$z = 1;\n",
			False,
			True
		)
	]
)

# 括弧の無い範囲・閉タグが終える文・コメントを挟む値を，処理系の読みで比べる正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"代入の左辺の積の括弧の除去（整形仕様 6.4）",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * c += 1;\n}\n",
			True
		),
		(
			"c",
			"代入の左辺の積の範囲の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * (c += 1);\n}\n",
			False
		),
		(
			"c",
			"代入の左辺の積の結合の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c * d) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * (c * d) = 1;\n}\n",
			False
		),
		(
			"c",
			"右の端が数値の代入の左辺の括弧の除去",
			"int f(int b, int c, int d) {\n\t(b * 3) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * 3 = 1;\n}\n",
			True
		),
		(
			"c",
			"右の端が数値の代入の左辺の値の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * 3) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * 4 = 1;\n}\n",
			False
		),
		(
			"c",
			"代入の左辺の積の演算子の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * c -= 1;\n}\n",
			False
		),
		(
			"cpp",
			"代入の左辺の積の括弧の除去（整形仕様 6.4）",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * c += 1;\n}\n",
			True
		),
		(
			"cpp",
			"代入の左辺の積の範囲の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * (c += 1);\n}\n",
			False
		),
		(
			"cpp",
			"代入の左辺の積の結合の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c * d) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * (c * d) = 1;\n}\n",
			False
		),
		(
			"cpp",
			"右の端が数値の代入の左辺の括弧の除去",
			"int f(int b, int c, int d) {\n\t(b * 3) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * 3 = 1;\n}\n",
			True
		),
		(
			"cpp",
			"右の端が数値の代入の左辺の値の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * 3) = 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * 4 = 1;\n}\n",
			False
		),
		(
			"cpp",
			"代入の左辺の積の演算子の変更の拒否",
			"int f(int b, int c, int d) {\n\t(b * c) += 1;\n}\n",
			"int f(int b, int c, int d) {\n\tb * c -= 1;\n}\n",
			False
		),
		("css", "本文の無いコメントを挟む名前と丸括弧の空白への置換（整形仕様 8.3.4）", "a{--b:c/**/(d);}", "a{--b:c (d);}", True),
		("css", "本文の無いコメントを挟む名前と丸括弧の呼出への変更の拒否", "a{--b:c/**/(d);}", "a{--b:c(d);}", False),
		("css", "コメントを挟む名前と丸括弧の前後の空白の補完", "a{--b:c/* x */(d);}", "a{--b:c /* x */ (d);}", True),
		("css", "名前と丸括弧の間のコメントの括弧内への移動の拒否", "a{--b:c/* x */(d);}", "a{--b:c (/* x */ d);}", False),
		("css", "名前と丸括弧の間の本文を持つコメントの除去の拒否", "a{--b:c/* x */(d);}", "a{--b:c (d);}", False),
		("css", "本文の無いコメントを挟む値の融合の拒否", "a{--b:1/**/2;}", "a{--b:12;}", False),
		("css", "本文の無いコメントを挟む数値と名前の融合の拒否", "a{--b:1/**/px;}", "a{--b:1px;}", False),
		("scss", "本文の無いコメントを挟む名前と丸括弧の空白への置換（整形仕様 8.3.4）", "a{--b:c/**/(d);}", "a{--b:c (d);}", True),
		("scss", "本文の無いコメントを挟む名前と丸括弧の呼出への変更の拒否", "a{--b:c/**/(d);}", "a{--b:c(d);}", False),
		("scss", "コメントを挟む名前と丸括弧の前後の空白の補完", "a{--b:c/* x */(d);}", "a{--b:c /* x */ (d);}", True),
		("scss", "名前と丸括弧の間のコメントの括弧内への移動の拒否", "a{--b:c/* x */(d);}", "a{--b:c (/* x */ d);}", False),
		("scss", "名前と丸括弧の間の本文を持つコメントの除去の拒否", "a{--b:c/* x */(d);}", "a{--b:c (d);}", False),
		("scss", "本文の無いコメントを挟む値の融合の拒否", "a{--b:1/**/2;}", "a{--b:12;}", False),
		("scss", "本文の無いコメントを挟む数値と名前の融合の拒否", "a{--b:1/**/px;}", "a{--b:1px;}", False),
		(
			"scss",
			"カスタムプロパティーの名前の後の行コメントを，波括弧の値の後の行末に置く（整形仕様 8.6）",
			"a{--b//c\n: {d:e;\ng:h;};i:j}",
			"a {\n\t--b: {\n\t\td: e;\n\t\tg: h;\n\t}; // c\n\ti: j;\n}\n",
			True
		),
		(
			"scss",
			"カスタムプロパティーの名前の後の行コメントを，次の宣言の行末へ移した候補",
			"a{--b//c\n: {d:e;\ng:h;};i:j}",
			"a {\n\t--b: {\n\t\td: e;\n\t\tg: h;\n\t};\n\ti: j; // c\n}\n",
			False
		),
		(
			"scss",
			"カスタムプロパティーの波括弧の値の中の行末コメントと，名前の後の行末コメントの順を変えた候補（整形仕様 8.2）",
			"a{--b//c\n: {d:e;/*f*/\ng:h;};i:j}",
			"a {\n\t--b: {\n\t\td: e; /* f */\n\t\tg: h;\n\t}; // c\n\ti: j;\n}\n",
			False
		),
		(
			"php",
			"閉タグが終える空の本体に続く `else` の空白の整理",
			"<?php if ($a) ?>\n<?php else f(); ?>\n",
			"<?php if($a) ?>\n<?php else f(); ?>\n",
			True
		),
		(
			"php",
			"閉タグが終える空の本体に続く `else` の本体の分離の拒否",
			"<?php if ($a) ?>\n<?php else f(); ?>\n",
			"<?php if($a) ?>\n<?php else; f(); ?>\n",
			False
		),
		(
			"php",
			"閉タグが終える文に続く `else` の所属の変更の拒否",
			"<?php if ($a) if ($b) h() ?>\n<?php else f(); ?>\n",
			"<?php if ($a) { if ($b) h() ?>\n<?php } else f(); ?>\n",
			False
		),
		(
			"php",
			"閉タグが終える文に続く `else` の所属の明示",
			"<?php if ($a) if ($b) h() ?>\n<?php else f(); ?>\n",
			"<?php if ($a) { if ($b) h() ?>\n<?php else f(); } ?>\n",
			True
		),
		(
			"php",
			"明示して終えた文の後の閉タグに続く `else` への変更の拒否",
			"<?php if ($a) h() ?>\n<?php else f(); ?>\n",
			"<?php if ($a) h(); ?>\n<?php else f(); ?>\n",
			False
		),
		(
			"php",
			"閉タグが終える `do` の本体に続く `while` の空白の整理",
			"<?php do ?>\n<?php while ($a); ?>\n",
			"<?php do ?>\n<?php while($a); ?>\n",
			True
		),
		("php", "閉タグが終える `do` の条件の変更の拒否", "<?php do ?>\n<?php while ($a); ?>\n", "<?php do ?>\n<?php while($b); ?>\n", False),
		("php", "閉タグで終える `__halt_compiler()` の後のデータの変更の拒否", "<?php\n__halt_compiler() ?>\na", "<?php\n__halt_compiler()\n?>\nb", False),
		("php", "閉タグで終える `__halt_compiler()` の前の改行の補完", "<?php\n__halt_compiler() ?>\na", "<?php\n__halt_compiler()\n?>\na", True),
		("ruby", "符号から始まる引数の並びの括弧の補完（整形仕様 6.4）", "puts +a, 3\n", "puts(+a, 3)\n", True),
		("ruby", "符号から始まる引数の並びの符号の除去の拒否", "puts +a, 3\n", "puts(a, 3)\n", False),
		("ruby", "符号から始まる引数の並びの引数の範囲の変更の拒否", "puts +a * b, 3\n", "puts(+a, b, 3)\n", False),
		("ruby", "符号から始まる引数の並びの後置の条件の引数への変更の拒否", "puts +a, 3 if b\n", "puts(+a, (3 if b))\n", False),
		("ruby", "脱出の値の並びの符号の空白の整理", "def f(a)\n  return +a,3\nend\n", "def f(a)\n\treturn +a, 3\nend\n", True),
		("ruby", "脱出の値の並びの符号の変更の拒否", "def f(a)\n  return +a,3\nend\n", "def f(a)\n\treturn -a, 3\nend\n", False),
		("ruby", "脱出の語に密着する値の括弧の空白の補完", "loop do\n  next(a; b)\nend\n", "loop do\n\tnext (a; b)\nend\n", True),
		("ruby", "脱出の語に密着する値の括弧の内容の変更の拒否", "loop do\n  next(a; b)\nend\n", "loop do\n\tnext (b; a)\nend\n", False),
		("ruby", "多重代入の右辺の変数の加算の呼出への変更の拒否", "x = 1\ny = 2\na, b = x +y, 3\n", "x = 1\ny = 2\na, b = x(+y, 3)\n", False),
		("ruby", "多重代入の右辺の変数の加算の空白の整理", "x = 1\ny = 2\na, b = x +y, 3\n", "x = 1\ny = 2\na, b = x + y, 3\n", True),
		("ruby", "引数の中の変数の加算の呼出への変更の拒否", "x = 1\ny = 2\nputs x +y, 3\n", "x = 1\ny = 2\nputs x(+y, 3)\n", False),
		("ruby", "ハッシュの値の変数の加算の呼出への変更の拒否", "x = 1\ny = 2\nh = { k: x +y, j: 3 }\n", "x = 1\ny = 2\nh = { k: x(+y, j: 3) }\n", False),
		("ruby", "変数と同じ名前のメソッドの符号から始まる並びの括弧の補完", "x = 1\na.x +b, 3\n", "x = 1\na.x(+b, 3)\n", True),
		("ruby", "論理否定の被演算子の符号付の引数の括弧の補完", "!puts +a\n", "!puts(+a)\n", True),
		("ruby", "論理否定の範囲の変更の拒否", "!puts +a\n", "(!puts) + a\n", False),
		("ruby", "論理否定した変数の加算の呼出への変更の拒否", "b = 1\na = 2\n!b +a\n", "b = 1\na = 2\n!b(+a)\n", False)
	]
)

# 見出行で終わる説明の末尾へ統合する通常コメント（整形仕様 8.4.4）の正誤対（同じ本文でも，見出行を読まない形式では説明の最後に置く）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"見出行の在る `" + mark.strip() + "` のドキュメントへの統合" + label,
		head + "".join(mark + " " + line + "\n" for line in ("d", "## Note", "a", *items)) + close + "// b\n" + tail,
		head + "".join(mark + " " + line + "\n" for line in (*lines, *items)) + close + tail,
		should_preserve
	) for lang, head, mark, close, items, tail, reads_headings in (
		("c", "/**\n", " *", " */\n", ("@param n x",), "void g(int n) {}\n", True),
		("cpp", "/**\n", " *", " */\n", ("@param n x",), "void g(int n) {}\n", True),
		("java", "class A {\n", "///", "", (), "void g() {}\n}\n", True),
		("java", "class A {\n/**\n", " *", " */\n", (), "void g() {}\n}\n", False),
		("javascript", "/**\n", " *", " */\n", ("@param {number} n x",), "function g(n) {}\n", False),
		("kotlin", "/**\n", " *", " */\n", ("@param n x",), "fun g(n: Int) {}\n", True),
		("php", "<?php\n/**\n", " *", " */\n", ("@param int $n x",), "function g($n) {}\n", True),
		("rust", "", "///", "", (), "fn g() {}\n", True),
		("swift", "", "///", "", ("- Parameter n: x",), "func g(_ n: Int) {}\n", True)
	) for label, lines, should_preserve in (
		("（見出行の前）", ("d", "b", "## Note", "a"), reads_headings),
		("（説明の最後）", ("d", "## Note", "a", "b"), not reads_headings),
		("（脱落）", ("d", "## Note", "a"), False)
	)
)

# 見出行のインデント（CommonMark の ATX 見出は３桁迄）で決まる，通常コメントの統合の位置（整形仕様 8.4.4，8.4.6）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"見出の形の行のインデントの読み：" + label + ("" if should_match else "の逆の位置の拒否"),
		head + mark + first + "\n" + mark + indent + "## Note\n" + close + "// b\n" + tail,
		head + "".join(
			mark + " " + line + "\n" for line in (first.strip(), *(("b", "## Note") if is_heading == should_match else ("## Note", "b")))
		) + close + tail,
		should_match
	) for lang, head, mark, close, tail in (
		("c", "/**\n", " *", " */\n", "void g() {}\n"),
		("java", "class A {\n", "///", "", "void g() {}\n}\n"),
		("kotlin", "/**\n", " *", " */\n", "fun g() {}\n"),
		("php", "<?php\n/**\n", " *", " */\n", "function g() {}\n"),
		("rust", "", "///", "", "fn g() {}\n"),
		("swift", "", "///", "", "func g() {}\n")
	) for label, first, indent, is_heading in (
		("３桁", " d", "    ", True),
		("４桁", " d", "     ", False),
		("記号との区切のタブ", " d", "\t", True),
		("区切の後のタブ", " d", " \t", False),
		("全ての行に共通のインデント", "     d", "     ", True),
		("箇条の項目の本文から２桁", " - d", "     ", True),
		("箇条の項目の本文から４桁", " - d", "       ", False),
		("引用の続き", " > d", "     ", False)
	) for should_match in (True, False) if lang == "c" or label in ("３桁", "４桁", "全ての行に共通のインデント")
)

# 囲みの行のインデントを数える起点（整形仕様 8.4.4，各形式の処理系の読み）で決まる，通常コメントの統合の位置の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"囲みの見出の形の行のインデントの起点：" + label + ("" if should_match else "の逆の位置の拒否"),
		head + "\n".join(rows) + "\n" + indent + "// b\n" + tail,
		head + indent + "/**\n" + "".join(
			indent + " * " + line + "\n" for line in ("d", *(("b", "## Note") if is_heading == should_match else ("## Note", "b")))
		) + indent + " */\n" + tail,
		should_match
	) for lang, label, head, indent, rows, tail, is_heading in (
		("c", "開始記号の後の本文に揃えた行", "", "", ("/** d", "    ## Note */"), "void g() {}\n", True),
		("c", "開始記号の後の本文から４桁", "", "", ("/** d", "        ## Note */"), "void g() {}\n", False),
		("c", "開始記号の後の本文と `*` の行の物理行の桁の差", "", "", ("/** d", " *     ## Note */"), "void g() {}\n", True),
		("cpp", "クラスの中の本文に揃えた行", "class A {\n", "\t", ("\t/** d", "\t    ## Note */"), "\tvoid g() {}\n};\n", True),
		("cpp", "クラスの中の本文から４桁", "class A {\n", "\t", ("\t/** d", "\t        ## Note */"), "\tvoid g() {}\n};\n", False),
		("rust", "開始記号の後の本文に揃えた行", "", "", ("/** d", "    ## Note */"), "fn g() {}\n", True),
		("rust", "トレイトの中の本文に揃えた行", "trait A {\n", "\t", ("\t/** d", "\t    ## Note */"), "\tfn g() {}\n}\n", False),
		("swift", "開始記号の後の本文に揃えた行", "", "", ("/** d", "    ## Note */"), "func g() {}\n", True),
		("swift", "構造体の中の本文に揃えた行", "struct A {\n", "\t", ("\t/** d", "\t    ## Note */"), "\tfunc g() {}\n}\n", False),
		("kotlin", "`*` の無い行", "", "", ("/** d", "        ## Note */"), "fun g() {}\n", True),
		("php", "`*` の無い行", "<?php\n", "", ("/** d", "        ## Note */"), "function g() {}\n", True)
	) for should_match in (True, False)
)

# Doxygen の対のコマンドの中の見出の形の行（整形仕様 8.4.4，8.4.8）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		"c",
		"対のコマンドの中の見出の形の行の" + label,
		"/**\n * d\n * @verbatim\n * ## x\n * @endverbatim\n */\n// b\nvoid g() {}\n",
		"/**\n * " + "\n * ".join(lines) + "\n */\nvoid g() {}\n",
		should_match
	) for label, lines, should_match in (
		("後の統合", ("d", "@verbatim", "## x", "@endverbatim", "b"), True),
		("前の統合の拒否", ("d", "b", "@verbatim", "## x", "@endverbatim"), False)
	)
)

# 見出行としない行（`#` が７個の行とコード例の中の行）で説明を終えない事と，項目の後の概要のタグの行も説明とする事（整形仕様 8.4.4, 8.4.8, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for pair in (
		(
			"７個の `#` の行の後の統合",
			"/**\n * d\n * ####### a\n */\n// b\nvoid g(void) {}\n",
			"/**\n * d\n * ####### a\n * b\n */\nvoid g(void) {}\n",
			True
		),
		(
			"７個の `#` の行の前の統合",
			"/**\n * d\n * ####### a\n */\n// b\nvoid g(void) {}\n",
			"/**\n * d\n * b\n * ####### a\n */\nvoid g(void) {}\n",
			False
		),
		(
			"コード例の中の `#` の行の後の統合",
			"/**\n * d\n * ```\n * ## x\n * ```\n * a\n */\n// b\nvoid g(void) {}\n",
			"/**\n * d\n * ```\n * ## x\n * ```\n * a\n * b\n */\nvoid g(void) {}\n",
			True
		),
		(
			"コード例の中の `#` の行の前の統合",
			"/**\n * d\n * ```\n * ## x\n * ```\n * a\n */\n// b\nvoid g(void) {}\n",
			"/**\n * d\n * b\n * ```\n * ## x\n * ```\n * a\n */\nvoid g(void) {}\n",
			False
		),
		(
			"項目の後の概要の末尾への統合",
			"/**\n * @param a x\n * @brief b\n */\n// c\nvoid g(int a) {}\n",
			"/**\n * @brief b\n * c\n * @param a x\n */\nvoid g(int a) {}\n",
			True
		),
		(
			"項目の後の概要の前への統合",
			"/**\n * @param a x\n * @brief b\n */\n// c\nvoid g(int a) {}\n",
			"/**\n * c\n * @brief b\n * @param a x\n */\nvoid g(int a) {}\n",
			False
		),
		(
			"項目の後の概要の寄せの欠落",
			"/**\n * @note a\n * @brief b\n */\nvoid g(void) {}\n",
			"/**\n * @note a\n * @brief b\n */\nvoid g(void) {}\n",
			False
		),
		(
			"纏めたドキュメントの節を始めるタグの後の概要の前置の欠落",
			"/**\n * @defgroup Beta\n * @brief a\n */\n/** b */\nvoid g(void) {}\n",
			"/**\n * b\n * @defgroup Beta\n * @brief a\n */\nvoid g(void) {}\n",
			False
		),
		(
			"見出行の後の概要の寄せの欠落",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(void) {}\n",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(void) {}\n",
			False
		),
		(
			"見出行の後の概要の先頭への寄せ",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(void) {}\n",
			"/**\n * @brief b\n * ## Note\n * a\n */\nvoid g(void) {}\n",
			True
		),
		(
			"先頭の概要の見出行の後への移動",
			"/**\n * @brief b\n * ## Note\n * a\n */\nvoid g(void) {}\n",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(void) {}\n",
			False
		),
		(
			"エラーを持つ定義の，見出行の後の概要の保持",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(int n) { n = = 1; }\n",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(int n) {\n\tn = = 1;\n}\n",
			True,
			True
		),
		(
			"エラーを持つ定義の，見出行の後の概要の寄せ",
			"/**\n * ## Note\n * a\n * @brief b\n */\nvoid g(int n) { n = = 1; }\n",
			"/**\n * @brief b\n * ## Note\n * a\n */\nvoid g(int n) {\n\tn = = 1;\n}\n",
			False,
			True
		)
	)
)

# 題の後の句点を除いた後の見出を項目と読む事（整形仕様 8.3.4, 8.4.6, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		"rust",
		"`" + mark + "` の続く戻値の見出の" + label,
		"/// Alpha\n/// # Errors\n/// Beta\n/// # Returns" + mark + "\n/// Gamma\nfn f() -> i32 { return 1; }\n",
		candidate,
		should_preserve
	) for mark in ("。", ".", " ．") for label, candidate, should_preserve in (
		("寄せ", "/// Alpha\n/// # Returns\n/// Gamma\n/// # Errors\n/// Beta\nfn f() -> i32 { return 1; }\n", True),
		("寄せの欠落", "/// Alpha\n/// # Errors\n/// Beta\n/// # Returns\n/// Gamma\nfn f() -> i32 { return 1; }\n", False),
		("本文の脱落", "/// Alpha\n/// # Returns\n/// # Errors\n/// Beta\nfn f() -> i32 { return 1; }\n", False)
	)
)

# 指示のコードの後の，前の宣言へ所属しないドキュメントの記法を通常コメントとして積む事（整形仕様 8.1.2，8.5.5）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp", "h") for pair in (
		("指示の行末へ積んだドキュメントの記号", "#define ALPHA 1 //! First //! Next\n", "#define ALPHA 1 // First // Next\n", True),
		("指示の行末へ積んだドキュメントの後の論理行の脱落", "#define ALPHA 1 //! First //! Next\n", "#define ALPHA 1 // First\n", False),
		("指示の行末へ積んだドキュメントの順の入替", "#define ALPHA 1 //! First //! Next\n", "#define ALPHA 1 // Next // First\n", False),
		("指示へ所属する前のメンバーのドキュメントの通常コメントへの変更", "#define ALPHA 1 //!< First\n", "#define ALPHA 1 // First\n", False)
	)
)

# 別のシグネチャの説明を始めるタグ（JSDoc の `@callback` と YARD の `@!method`）の後の項目を，外側の項目と照合せず寄せない事（整形仕様 8.4.7）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, label, head + documented + tail, head + candidate + tail, should_preserve) for lang,
	head,
	documented,
	tail,
	candidates in (
		(
			"javascript",
			"/**\n * a\n",
			" * @param b c\n * @callback D\n * @summary e\n * @param f g\n",
			" */\nfunction h(b) {}\n",
			(
				("`@callback` の中の項目の保持", " * @param b c\n * @callback D\n * @summary e\n * @param f g\n", True),
				("`@callback` の中の仮引数の外側への移動", " * @param b c\n * @param f g\n * @callback D\n * @summary e\n", False),
				("`@callback` の中の概要の外側への移動", " * @summary e\n * @param b c\n * @callback D\n * @param f g\n", False),
				("`@callback` の中の仮引数の脱落", " * @param b c\n * @callback D\n * @summary e\n", False)
			)
		),
		(
			"ruby",
			"# a\n",
			"# @param b c\n# @return d\n# @!method e(f)\n#   @param f g\n#   @return i\n",
			"def h(b)\n\treturn b\nend\n",
			(
				("`@!method` の中の項目の保持", "# @param b c\n# @return d\n# @!method e(f)\n# @param f g\n# @return i\n", True),
				("`@!method` の中の仮引数の外側への移動", "# @param b c\n# @param f g\n# @return d\n# @!method e(f)\n# @return i\n", False),
				("`@!method` の中の戻値の脱落", "# @param b c\n# @return d\n# @!method e(f)\n# @param f g\n", False)
			)
		)
	) for label, candidate, should_preserve in candidates
)

# 囲みの終端の前の区切の空白を，積んだ記号の後の空白と読まない事（整形仕様 4.2.3，8.5.5）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for pair in (
		(
			"囲みの本文の終わりの記号を字の儘保つメンバーの行末コメント",
			"struct Alpha {\n\tint a; /* 甲; //!< */\n};\n",
			"struct Alpha {\n\tint a; // 甲；//!<\n};\n",
			True
		),
		("囲みの本文の終わりの記号の脱落", "struct Alpha {\n\tint a; /* 甲; //!< */\n};\n", "struct Alpha {\n\tint a; // 甲；\n};\n", False)
	)
)

# ドキュメントの囲みの終端の `**/` を終端の記号と読む事（整形仕様 8.5.2）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp") for pair in (
		("空白の後の `**/` の終端の記号への統一", "#define ALPHA \"a\" /**< The path **/\n", "#define ALPHA \"a\" /**< The path */\n", True),
		("終端の記号の `*` の本文への混入", "#define ALPHA \"a\" /**< The path **/\n", "#define ALPHA \"a\" /**< The path * */\n", False),
		("本文に密着する `*` の脱落", "#define ALPHA \"a\" /**< The **path**/\n", "#define ALPHA \"a\" /**< The **path */\n", False)
	)
)

# 先行するコードの無い空文の行の行末コメントを除く事（整形仕様 8.2，8.6）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("c", "cpp", "javascript") for pair in (
		("先頭の空文の行の行末コメントを除いた候補", "; // k\nalpha();\n", "alpha();\n", True),
		("先頭の空文の行の行末コメントを次の文の行末へ移した候補", "; // k\nalpha();\n", "alpha(); // k\n", False),
		("前にコードの在る空文の行の行末コメントを除いた候補", "beta();\n; // k\nalpha();\n", "beta();\nalpha();\n", False)
	)
)

# `switch` の節と `for` の代替の本体記法の中の空文を除く事（整形仕様 6.2）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, *pair) for lang in ("javascript", "typescript") for pair in (
		("節の中の空文の除去", "switch(a) {\ncase 1:\n\tb();\n\t;\n\tc();\n}\n", "switch(a) {\ncase 1:\n\tb();\n\tc();\n}\n", True),
		("節の中の空の本体の脱落", "switch(a) {\ncase 1:\n\tif(b) ;\n\tc();\n}\n", "switch(a) {\ncase 1:\n\tif(b) c();\n}\n", False)
	)
)

SELF_CHECK_PAIRS.append(
	(
		"csharp",
		"節の中の空文の除去",
		"class A {\n\tvoid F() {\n\t\tswitch(a) {\n\t\tcase 1:\n\t\t\tb();\n\t\t\t;\n\t\t\tbreak;\n\t\t}\n\t}\n}\n",
		"class A {\n\tvoid F() {\n\t\tswitch(a) {\n\t\tcase 1:\n\t\t\tb();\n\t\t\tbreak;\n\t\t}\n\t}\n}\n",
		True
	)
)

SELF_CHECK_PAIRS.extend(
	("php", *pair) for pair in (
		(
			"`for` の代替の本体の空文の除去",
			"<?php\nfor(; $a;):\n\tb();\n\t;\n\tc();\nendfor;\n",
			"<?php\nfor(; $a;):\n\tb();\n\tc();\nendfor;\n",
			True
		),
		("`for` の代替の本体の後の文の脱落", "<?php\nfor(; $a;):\n\tb();\n\t;\n\tc();\nendfor;\n", "<?php\nfor(; $a;):\n\tb();\nendfor;\n", False)
	)
)

# 複合セレクターの間のコメントを，SCSS では子孫結合子，CSS では読み飛ばす物と読む事（整形仕様 5.3.3）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"`" + left + "/* c */" + right + "` の" + label,
		left + "/* c */" + right + "{k:l}\n",
		candidate + " {\n\tk: l;\n}\n",
		should_preserve
	) for left, right in ((".a", ".b"), ("a", ":hover"), ("a", "::before"), ("#a", "[x]"), ("*", ".b"), (".a", "#b")) for lang in
	("css", "scss") for label, candidate, should_preserve in (
		("コメントの両側の空白の補完", left + " /* c */ " + right, lang == "scss"),
		("コメントの両側の密着", left + "/* c */" + right, True),
		("コメントの脱落", left + (" " if lang == "scss" else "") + right, False),
		("子結合子への変更", left + " > /* c */ " + right, False),
		*((("コメントの後の複合セレクターへの変更", left + right + " /* c */", False),) if lang == "scss" else ())
	)
)

# SCSS で子孫結合子と為らない位置のコメントと，続けて並ぶコメントの正誤対（整形仕様 5.3.3）
SELF_CHECK_PAIRS.extend(
	(
		("scss", "続けて並ぶコメントの両側の空白の補完", ".a/* c *//* d */.b{k:l}\n", ".a /* c */ /* d */ .b {\n\tk: l;\n}\n", True),
		("scss", "続けて並ぶコメントの後の複合セレクターへの変更", ".a/* c *//* d */.b{k:l}\n", ".a.b /* c */ /* d */ {\n\tk: l;\n}\n", False),
		("scss", "引数の中のセレクターの間のコメントの空白の補完", ":not(.a/* c */.b){k:l}\n", ":not(.a /* c */ .b) {\n\tk: l;\n}\n", True),
		("scss", "引数の中の複合セレクターの子孫結合子への変更", ":not(/* c */.a.b){k:l}\n", ":not(/* c */ .a .b) {\n\tk: l;\n}\n", False),
		("scss", "引数の先頭のコメントの空白の補完", ":not(/* c */.a){k:l}\n", ":not(/* c */ .a) {\n\tk: l;\n}\n", True),
		("scss", "属性セレクターの中のコメントの空白の補完", "a[x/* c */=\"v\"]{k:l}\n", "a[x /* c */ = \"v\"] {\n\tk: l;\n}\n", True),
		("scss", "属性セレクターの前への空白の補完", "a[/* c */x]{k:l}\n", "a [/* c */ x] {\n\tk: l;\n}\n", False),
		("scss", "子結合子の前のコメントの空白の補完", ".a/* c */>.b{k:l}\n", ".a /* c */ > .b {\n\tk: l;\n}\n", True),
		("scss", "子結合子の前のコメントの後の子孫結合子への変更", ".a/* c */>.b{k:l}\n", ".a /* c */ .b {\n\tk: l;\n}\n", False)
	)
)

# CSS，SCSS の種別の異なるコメントの前後関係と，同じ種別のコメントの順（整形仕様 8.2）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, label, source, candidate, should_match) for lang in ("css", "scss") for label, source, candidate, should_match in (
		("行末のコメントを後の文中のコメントの後へ置く形", "a{b/* c */\n:d/* e */;f:g}\n", "a {\n\tb: d /* e */; /* c */\n\tf: g;\n}\n", True),
		("行末と文中のコメントの種別の入替えの拒否", "a{b/* c */\n:d/* e */;f:g}\n", "a {\n\tb: d /* c */; /* e */\n\tf: g;\n}\n", False),
		("行末のコメントの後の宣言への移動の拒否", "a{b/* c */\n:d/* e */;f:g}\n", "a {\n\tb: d /* e */;\n\tf: g; /* c */\n}\n", False),
		("行末のコメントの順の入替えの拒否", "a{b/* c */\n:d;/* e */\nf:g}\n", "a {\n\tb: d; /* e */ /* c */\n\tf: g;\n}\n", False),
		("文中のコメントの順の入替えの拒否", "a{b:/* c */d/* e */;f:g}\n", "a {\n\tb: /* e */ d /* c */;\n\tf: g;\n}\n", False),
		("独立コメントの順の入替えの拒否", "a{\n/* c */\n/* e */\nb:d}\n", "a {\n\t/* e */\n\t/* c */\n\tb: d;\n}\n", False)
	)
)

# 記号を密着した綴りの別のタグ（`@param:` 等，整形仕様 8.4）と，除いた本体の囲みの閉じの前の独立コメント（整形仕様 6.5, 8.2, 8.5.4）の正誤対
SELF_CHECK_PAIRS.extend(
	("javascript", label, source, candidate, should_match) for label, source, candidate, should_match in (
		(
			"記号を密着したタグと別の仮引数の項目の補完",
			"/**\n * a\n * @param: b c\n */\nfunction d(b) {}\n",
			"/**\n * a\n * @param b\n * @param: b c\n */\nfunction d(b) {}\n",
			True
		),
		(
			"記号を密着したタグの仮引数の項目への変更の拒否",
			"/**\n * a\n * @param: b c\n */\nfunction d(b) {}\n",
			"/**\n * a\n * @param b c\n */\nfunction d(b) {}\n",
			False
		),
		(
			"記号を密着したタグの脱落の拒否",
			"/**\n * a\n * @param: b c\n */\nfunction d(b) {}\n",
			"/**\n * a\n * @param b\n */\nfunction d(b) {}\n",
			False
		),
		(
			"記号を密着した説明のタグの前の仮引数の項目の補完",
			"/**\n * @description：a\n */\nfunction d(b) {}\n",
			"/**\n *\n * @param b\n * @description: a\n */\nfunction d(b) {}\n",
			True
		),
		(
			"記号を密着した説明のタグの概要への変更の拒否",
			"/**\n * @description: a\n */\nfunction d(b) {}\n",
			"/**\n * @description a\n * @param b\n */\nfunction d(b) {}\n",
			False
		),
		(
			"外側の囲みを除いた本体の閉じの前のコメントを後のコード行の前へ置く形",
			"while(a) {\n\t{\n\t\tb();\n\t\tc();\n\t}\n\t// d\n}\ne();\n",
			"while(a) {\n\tb();\n\tc();\n}\n\n// d\ne();\n",
			True
		),
		(
			"外側の囲みを除いた本体の閉じの前のコメントの本体の中への移動の拒否",
			"while(a) {\n\t{\n\t\tb();\n\t\tc();\n\t}\n\t// d\n}\ne();\n",
			"while(a) {\n\tb();\n\tc();\n// d\n}\ne();\n",
			False
		),
		(
			"残した内側の囲みの閉じの前のコメントの保持",
			"while(a) {\n\t{\n\t\tb();\n\t\tc();\n\t\t// d\n\t}\n}\ne();\n",
			"while(a) {\n\tb();\n\tc();\n// d\n}\ne();\n",
			True
		),
		(
			"残した内側の囲みの閉じの前のコメントの本体の外への移動の拒否",
			"while(a) {\n\t{\n\t\tb();\n\t\tc();\n\t\t// d\n\t}\n}\ne();\n",
			"while(a) {\n\tb();\n\tc();\n}\n\n// d\ne();\n",
			False
		),
		(
			"単一の条件分岐を包む本体の閉じの前のコメントを後のコード行の前へ置く形",
			"while(a) {\n\tif(b) {\n\t\tif(c) d();\n\t\telse e();\n\t}\n\t// f\n}\ng();\n",
			"while(a) if(b) {\n\tif(c) d();\n\telse e();\n}\n\n// f\ng();\n",
			True
		),
		(
			"単一の条件分岐を包む本体の閉じの前のコメントの条件分岐の中への移動の拒否",
			"while(a) {\n\tif(b) {\n\t\tif(c) d();\n\t\telse e();\n\t}\n\t// f\n}\ng();\n",
			"while(a) if(b) {\n\tif(c) d();\n\telse e();\n// f\n}\ng();\n",
			False
		)
	)
)

# 位置をずらす空白の補い・除去と同じ原文に在る，コメントを挟む名前と丸括弧（整形仕様 5.3.3）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		label + separated,
		selector + "{--d:e/* f */(g);}\n",
		formatted + " {\n\t--d: " + value + ";\n}\n",
		should_preserve
	) for lang, label, selector, formatted in (
		("css", "序数の空白を詰める規則の中の", ":nth-child(2n + 1)", ":nth-child(2n+1)"),
		("scss", "セレクターを分けるコメントを持つ規則の中の", ".a/* c */.b", ".a /* c */ .b")
	) for separated, value, should_preserve in (("名前と丸括弧の間の空白の補完", "e /* f */ (g)", True), ("名前と丸括弧の呼出への変更", "e(/* f */ g)", False))
)

# 比較の括弧の除去の正誤対：括弧を除いた並びをパーサーが型引数と読んでも，入力から比較と決まる物を認める（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"比較の括弧：" + label,
		"void f() {\n\t" + source + ";\n}\n",
		"void f() {\n\t" + candidate + ";\n}\n",
		should_preserve
	) for lang, label, source, candidate, should_preserve in (
		("cpp", "二項演算の右辺の後の閉じ", "b(i && (c < d + 1), e > (g, h))", "b(i && c < d + 1, e > (g, h))", True),
		("cpp", "論理積を挟む閉じ", "i = (c < d) && e > (g, h)", "i = c < d && e > (g, h)", True),
		("cpp", "実引数の全体の括弧", "b((c < d + 1), e > (g, h))", "b(c < d + 1, e > (g, h))", True),
		("cpp", "名前だけの並び", "b(i && (c < d), e > (g, h))", "b(i && c < d, e > (g, h))", False),
		("cpp", "型引数を取る名前", "b(i && (c < d + 1), e > (g, h), c<1>(2))", "b(i && c < d + 1, e > (g, h), c<1>(2))", False),
		("cpp", "型引数の呼出を比較に変えた候補", "i = c<(d && e)>(g, h)", "i = (c < d && e) > (g, h)", False),
		("cpp", "比較を型引数の呼出に変えた候補", "i = (c < d) && e > (g, h)", "i = c<(d && e)>(g, h)", False),
		("cpp", "右辺の値の変更", "b(i && (c < d + 1), e > (g, h))", "b(i && c < d + 2, e > (g, h))", False),
		("cpp", "比較の向きの変更", "i = (c < d) && e > (g, h)", "i = c < d && e < (g, h)", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"比較の括弧：" + label,
		*("class A {\n\tvoid F() {\n\t\t" + text + ";\n\t}\n}\n" for text in (source, candidate)),
		should_preserve
	) for label, source, candidate, should_preserve in (
		("名前で終わる閉じ", "C(a < b, (c > (d)))", "C(a < b, c > d)", True),
		("名前を挟む閉じ", "C(a < b, m, (c > d))", "C(a < b, m, c > d)", True),
		("論理積の後の閉じ", "C(e && (a < b), c > d)", "C(e && a < b, c > d)", True),
		("丸括弧で始まる右辺", "C(a < b, (c > (d, e)))", "C(a < b, c > (d, e))", False),
		("右辺の名前の変更", "C(a < b, (c > (d)))", "C(a < b, c > e)", False),
		("比較の向きの変更", "C(a < b, (c > (d)))", "C(a < b, c < d)", False),
		("`out` の宣言への変更", "C(a < b, (c > (d)))", "C(out a<b, c> d)", False),
		("`out` の宣言を比較に変えた候補", "C(out a<b, c> d)", "C(a < b, c > d)", False)
	)
)

# コロンの本体の空文の正誤対（整形仕様 6.2）
SELF_CHECK_PAIRS.extend(
	("php", "コロンの本体の空文：" + label, source, candidate, should_preserve) for label, source, candidate, should_preserve in (
		("コメントの後", "<?php if(m): /* n */ ; ?>o<?php endif; ?>\n", "<?php if(m) /* n */: ?>o<?php endif; ?>\n", True),
		("文中コメントの行末への変更", "<?php if(m): /* n */ ; ?>o<?php endif; ?>\n", "<?php if(m): // n ?>o<?php endif; ?>\n", False),
		("本文の前", "<?php if(m): ; ?>o<?php endif; ?>\n", "<?php if(m): ?>o<?php endif; ?>\n", True),
		("反復", "<?php while(m): ; a(); endwhile; ?>\n", "<?php while(m): a(); endwhile; ?>\n", True),
		("後の文の脱落", "<?php if(m): ; a(); endif; ?>\n", "<?php if(m): endif; ?>\n", False),
		("本文の脱落", "<?php if(m): ; ?>o<?php endif; ?>\n", "<?php if(m): ?><?php endif; ?>\n", False),
		("条件の無い本体への変更", "<?php if(m): ; ?>o<?php endif; ?>\n", "<?php if(m); ?>o<?php ; ?>\n", False)
	)
)

# 外来内容の `link`・`style` と空白の保持の正誤対（トークン間空白仕様 3.2.3）
SELF_CHECK_PAIRS.extend(
	("html", "スタイルの対象：" + label, head + "<p class=\"a\"> x </p>\n", head + "<p class=\"a\">x</p>\n", should_preserve) for label,
	head,
	should_preserve in (
		("SVG の中の link", "<svg><link rel=\"stylesheet\" href=\"a.css\" /></svg>\n", True),
		("HTML の link", "<link rel=\"stylesheet\" href=\"a.css\">\n", False),
		("統合点の中の link", "<svg><foreignObject><link rel=\"stylesheet\" href=\"a.css\"></foreignObject></svg>\n", False),
		("MathML の中の style", "<math>\n\t<style>\n\t\t.a {\n\t\t\twhite-space: pre;\n\t\t}\n\t</style>\n</math>\n", True),
		("SVG の中の style", "<svg>\n\t<style>\n\t\t.a {\n\t\t\twhite-space: pre;\n\t\t}\n\t</style>\n</svg>\n", False)
	)
)

# 宣言の型の前後のマクロと，返戻の補完の正誤対（整形仕様 6.6）
SELF_CHECK_PAIRS.extend(
	("c", "宣言の前後のマクロ：" + label, head + " {\n\tb(1);\n}\n", candidate + " {\n\tb(1);\n" + tail + "}\n", should_preserve) for label,
	head,
	candidate,
	tail,
	should_preserve in (
		("実引数付の前置", "A(x) void f(void)", "A(x) void f()", "\treturn;\n", True),
		("型の前後", "A void B f(int n)", "A void B f(int n)", "\treturn;\n", True),
		("値を返す関数の返戻の補完", "A int B f(int n)", "A int B f(int n)", "\treturn;\n", False),
		("実引数付の前置と値を返す関数の返戻の補完", "A(x) int f(int n)", "A(x) int f(int n)", "\treturn;\n", False),
		("前置のマクロの実引数の変更", "A(x) void f(int n)", "A(y) void f(int n)", "\treturn;\n", False),
		("前置のマクロの脱落", "A void B f(int n)", "void B f(int n)", "\treturn;\n", False),
		("後置のマクロの変更", "A void B f(int n)", "A void C f(int n)", "\treturn;\n", False)
	)
)

# 引用符を含む，引用符の無い URL の後の値の正誤対（整形仕様 5.6）
SELF_CHECK_PAIRS.extend(
	("css", "URL の中の引用符：" + label, ".a{b:" + source + "}\n", ".a {\n\tb: " + candidate + ";\n}\n", should_preserve) for label,
	source,
	candidate,
	should_preserve in (
		("後の文字列の引用符の統一", "url(g'h) format('i')", "url(g'h) format(\"i\")", True),
		("閉じだけの文字列の引用符の統一", "url(k'l) ')'", "url(k'l) \")\"", True),
		("後の文字列の値の変更", "url(g'h) format('i')", "url(g'h) format(\"j\")", False),
		("後の文字列の脱落", "url(k'l) ')'", "url(k'l)", False),
		("本文の引用符の変更", "url(g'h) format('i')", "url(g\"h) format(\"i\")", False),
		("本文の空白の追加", "url(g'h) format('i')", "url(g' h) format(\"i\")", False)
	)
)

# 引用符の対を含む，引用符で始まらない SCSS の URL の正誤対（整形仕様 5.6）
SELF_CHECK_PAIRS.extend(
	("scss", "URL の中の引用符の対：" + label, ".a{b:" + source + "}\n", ".a {\n\tb: " + candidate + ";\n}\n", should_preserve) for label,
	source,
	candidate,
	should_preserve in (
		("閉括弧を含む文字列", "url(c\"d)e\");f:g", "url(c\"d)e\");\n\tf: g", True),
		("閉括弧を含む単一引用符の文字列", "url(c'd)e');f:g", "url(c'd)e');\n\tf: g", True),
		("閉括弧を含む文字列の中の補間", "url(c\"#{\")\"})e\");f:g", "url(c\"#{\")\"})e\");\n\tf: g", True),
		("補間の中の URL", "\"#{url(c\"d)}\")}\";f:g", "\"#{url(c\"d)}\")}\";\n\tf: g", True),
		("閉括弧の後の変更", "url(c\"d)e\");f:g", "url(c\"d)h\");\n\tf: g", False),
		("閉括弧の後の空白の追加", "url(c\"d)e\");f:g", "url(c\"d) e\");\n\tf: g", False),
		("引用符の変更", "url(c\"d)e\");f:g", "url(c'd)e');\n\tf: g", False),
		("後の宣言の脱落", "url(c\"d)e\");f:g", "url(c\"d)e\")", False),
		("後の宣言の取込", "url(c\"d)e\");f:g", "url(c\"d)e;f:g\")", False),
		("中の呼出の後の値の改行", "url(c('d')) e('f'),url(c('g')) e('h')", "url(c('d'))\n\te(\"f\"),\n\turl(c('g'))\n\te(\"h\")", True),
		("補間の中の URL の中の呼出", "\"#{url(c(d))}\";f:g", "\"#{url(c(d))}\";\n\tf: g", True),
		("中の呼出の実引数の変更", "url(c('d')) e('f')", "url(c('g')) e(\"f\")", False),
		("中の呼出の後の本文の変更", "url(c('d'), 'e') f('g')", "url(c('d'), 'h') f(\"g\")", False),
		("中の呼出の後の本文の空白の変更", "url(c('d'), 'e') f('g')", "url(c('d'),'e') f(\"g\")", False),
		("中の呼出の後の値の変更", "url(c('d')) e('f')", "url(c('d')) e(\"g\")", False),
		("中の呼出の後の値の脱落", "url(c('d')) e('f'),url(c('g')) e('h')", "url(c('d')) e(\"f\"), url(c('g'))", False)
	)
)

# 文字列の中のサーバー側のタグの正誤対（整形仕様 5.2）
SELF_CHECK_PAIRS.extend(
	(lang, "サーバー側のタグ：" + label, "a{b:" + source + "}\n", "a {\n\tb: " + candidate + ";\n}\n", should_preserve) for lang in
	("css", "scss") for label, source, candidate, should_preserve in (
		("区切と同じ引用符を持つタグの外側の引用符の統一", "'{% t 'c' %}' '{% d %}'", "\"{% t 'c' %}\" \"{% d %}\"", True),
		("語に密着するタグ内の引用符の保持", "'{{'v'}}'", "\"{{'v'}}\"", True),
		("語に密着するタグ内の引用符の脱落", "'{{'v'}}'", "\"{{v}}\"", False),
		("タグの中の宣言の区切", "'{% t 'c;d' %}';e:f", "\"{% t 'c;d' %}\";\n\te: f", True),
		("タグの中の引用符の変更", "'{% t 'c' %}'", "'{% t \"c\" %}'", False),
		("外側と異なる引用符の変更", "'{% t \"c\" %}'", "\"{% t 'c' %}\"", False),
		("タグの中のエスケープの追加", "'{% t \"c\" %}'", "\"{% t \\\"c\\\" %}\"", False),
		("タグの中のエスケープの除去", "'{% t 'c\\'d' %}'", "\"{% t 'c'd' %}\"", False),
		("タグの中の空白の変更", "'{% t 'c' %}'", "\"{% t  'c' %}\"", False),
		("タグの中の本文の変更", "'{% t 'c;d' %}'", "\"{% t 'c;e' %}\"", False),
		("タグの後の本文の脱落", "'{% t 'c' %}d'", "\"{% t 'c' %}\"", False),
		("タグの種別の変更", "'{% t 'c' %}'", "\"{{ t 'c' }}\"", False),
		("別々の文字列の引用符の統一", "'{{' '}}'", "\"{{\" \"}}\"", True),
		("間に値を持つ別々の文字列の引用符の統一", "'{{ ' attr(c) ' }}'", "\"{{ \" attr(c) \" }}\"", True),
		("別々の文字列の結合", "'{{' '}}'", "\"{{ }}\"", False),
		("別々の文字列のタグへの変更", "'{{' '}}'", "\"{{' '}}\"", False),
		("別々の文字列の入替", "'{{' '}}'", "\"}}\" \"{{\"", False),
		("別々の文字列の脱落", "'{{' '}}'", "\"{{\"", False),
		("別々の文字列の間の値の脱落", "'{{ ' attr(c) ' }}'", "\"{{ \" \" }}\"", False),
		("タグの入替", "'{% t 'c' %}' '{% t 'd' %}'", "\"{% t 'd' %}\" \"{% t 'c' %}\"", False),
		("タグの後の宣言の脱落", "'{% t 'c;d' %}';e:f", "\"{% t 'c;d' %}\"", False)
	)
)

# HTML の `style` の文字列の中のサーバー側のタグの正誤対（整形仕様 5.2）
SELF_CHECK_PAIRS.extend(
	(
		"html",
		"`style` のサーバー側のタグ：" + label,
		"<style>\na{b:'{% t 'c;d' %}' '{{ e }}'}\n</style>\n<p title=\"{{ 'f' }}\">g</p>\n",
		"<style>\n\ta {\n\t\tb: " + candidate + ";\n\t}\n</style>\n<p title=\"" + title + "\">g</p>\n",
		should_preserve
	) for label, candidate, title, should_preserve in (
		("外側の引用符の統一", "\"{% t 'c;d' %}\" \"{{ e }}\"", "{{ 'f' }}", True),
		("タグの中の引用符の変更", "'{% t \"c;d\" %}' \"{{ e }}\"", "{{ 'f' }}", False),
		("後の文字列の脱落", "\"{% t 'c;d' %}\"", "{{ 'f' }}", False),
		("`style` の外の本文の変更", "\"{% t 'c;d' %}\" \"{{ e }}\"", "{{ 'h' }}", False)
	)
)

# 数学関数の中の `/` と，条件の関数 `if()` の `:` の，密着する前後の値の読みの正誤対（整形仕様 5.3.3）
SELF_CHECK_PAIRS.extend(
	(lang, "区切のトークン：" + label, "a{b:" + source + "}\n", "a {\n\tb: " + candidate + ";\n}\n", should_preserve) for lang in
	("css", "scss") for label, source, candidate, should_preserve in (
		("除算の両側の空白", "calc(1px/2)", "calc(1px / 2)", True),
		("続く除算の両側の空白", "calc(100% - 1.5em/2/3)", "calc(100% - 1.5em / 2 / 3)", True),
		("括弧と関数の中の除算の両側の空白", "min((1px/2),-webkit-calc(3px/var(--c)))", "min((1px / 2), -webkit-calc(3px / var(--c)))", True),
		("コメントの後の除算の両側の空白", "calc(1px/* c *//2)", "calc(1px /* c */ / 2)", True),
		("除数の変更", "calc(1px/2)", "calc(1px / 3)", False),
		("被除数の単位の変更", "calc(1px/2)", "calc(1em / 2)", False),
		("除数の符号の脱落", "calc(1px/-2)", "calc(1px / 2)", False),
		("乗算への変更", "calc(1px/2)", "calc(1px * 2)", False),
		("除算の脱落", "calc(1px/2)", "calc(1px)", False),
		("除数の入替", "calc(1px/2/3)", "calc(1px / 3 / 2)", False),
		("除算の順の変更", "calc(1px/(2/3))", "calc(1px / 2 / 3)", False),
		("除算の横のコメントの脱落", "calc(1px/* c *//2)", "calc(1px / 2)", False),
		("条件と特性の名前の後の空白", "if(style(--c:1):1px;else:2px)", "if(style(--c: 1): 1px; else: 2px)", True),
		(
			"ネストした条件の後の空白",
			"if(media(width:1px):if(style(--c:d):e;else:f);else:g)",
			"if(media(width: 1px): if(style(--c: d): e; else: f); else: g)",
			True
		),
		("条件の値の変更", "if(style(--c:1):1px;else:2px)", "if(style(--c: 2): 1px; else: 2px)", False),
		("条件の名前の変更", "if(style(--c:1):1px;else:2px)", "if(style(--d: 1): 1px; else: 2px)", False),
		("選ぶ値の変更", "if(style(--c:1):1px;else:2px)", "if(style(--c: 1): 1px; else: 3px)", False),
		("選ぶ値の入替", "if(style(--c:1):1px;else:2px)", "if(style(--c: 1): 2px; else: 1px)", False),
		("選ぶ値の脱落", "if(style(--c:1):1px;else:2px)", "if(style(--c: 1): 1px)", False),
		("条件の後の区切の脱落", "if(style(--c:1):1px;else:2px)", "if(style(--c: 1): 1px; else 2px)", False),
		("条件のセレクターの擬似クラスの前後の分離", "if(supports(selector(a:hover)):c;else:d)", "if(supports(selector(a: hover)): c; else: d)", False)
	)
)

# 括弧で囲んだ二項演算を左辺とする比較の，括弧の除去の正誤対（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"二項演算の後の比較：" + label,
		"void f() {\n\tb(" + source + ");\n}\n",
		"void f() {\n\tb(" + candidate + ");\n\treturn;\n}\n",
		should_preserve
	) for label, source, candidate, should_preserve in (
		("左辺の括弧の除去", "(i+c)<d, e<g>(h)", "i + c < d, e<g>(h)", True),
		("左辺の括弧の保持", "(i+c)<d, e<g>(h)", "(i + c) < d, e<g>(h)", True),
		("左辺の演算の変更", "(i+c)<d, e<g>(h)", "i - c < d, e<g>(h)", False),
		("左辺の名前の変更", "(i+c)<d, e<g>(h)", "i + j < d, e<g>(h)", False),
		("右辺の変更", "(i+c)<d, e<g>(h)", "i + c < k, e<g>(h)", False),
		("後の実引数の変更", "(i+c)<d, e<g>(h)", "i + c < d, e<k>(h)", False),
		("後の実引数の脱落", "(i+c)<d, e<g>(h)", "i + c < d", False),
		("実引数の入替", "(i+c)<d, e<g>(h)", "e<g>(h), i + c < d", False),
		("比較を先に行う括弧の移動", "(i+c)<d, e<g>(h)", "i + (c < d), e<g>(h)", False),
		("比較の全体の括弧の除去に依る型引数への変更", "(i+c<d), e>(h)", "i + c < d, e > (h)", False),
		("名前だけの比較の全体の括弧の除去に依る型引数への変更", "(c<d), e>(h)", "c < d, e > (h)", False),
		("他の実引数の比較の全体の括弧の除去に依る型引数への変更", "(i+c)<d, (i+c<d), e>(h)", "(i + c) < d, i + c < d, e > (h)", False)
	)
)

# 比較の結果を左辺とする比較の，括弧の除去の正誤対（整形仕様 6.4）
SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"比較の結果の比較：" + label,
		"class A { void B() { c = " + source + "; } }\n",
		"class A { void B() { c = " + candidate + "; } }\n",
		should_preserve
	) for label, source, candidate, should_preserve in (
		("間接参照の前の括弧の除去", "(d < e) > *g", "d < e > *g", True),
		("同じ並びの空白の変更", "d<e>*g", "d < e > *g", True),
		("右の比較の括弧の除去", "d < (e > *g)", "d < e > *g", False),
		("右の比較への括弧の移動", "(d < e) > *g", "d < (e > *g)", False),
		("間接参照の脱落", "(d < e) > *g", "d < e > g", False),
		("比較の積への変更", "(d < e) > *g", "d < e * g", False),
		("積の被演算子の比較の括弧の除去", "(d < e) * g", "d < e * g", False),
		("右辺の変更", "(d < e) > *g", "d < e > *h", False)
	)
)

# 型を実引数に取るマクロだけを持つ本体の，波括弧の除去の正誤対（整形仕様 6.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"型を取るマクロの本体：" + label,
		"void f(int c) {\n\t" + source + "\n}\n",
		"void f(int c) {\n\t" + candidate + "\n\treturn;\n}\n",
		should_preserve
	) for lang in ("c", "cpp") for label, source, candidate, should_preserve in (
		("波括弧の除去", "if(c) {\n\t\tM(int);\n\t}", "if(c) M(int);", True),
		("両方の分岐の波括弧の除去", "if(c) { M(int); } else { M(double); }", "if(c) M(int);\n\telse M(double);", True),
		("型の変更", "if(c) {\n\t\tM(int);\n\t}", "if(c) M(char);", False),
		("型の脱落", "if(c) {\n\t\tM(int);\n\t}", "if(c) M();", False),
		("型の字の幅の変更", "if(c) {\n\t\tM(int);\n\t}", "if(c) M(ｉｎｔ);", False),
		("型の括弧の追加", "if(c) {\n\t\tM(int);\n\t}", "if(c) M((int));", False),
		("マクロの名前の変更", "if(c) {\n\t\tM(int);\n\t}", "if(c) N(int);", False),
		("分岐の型の入替", "if(c) { M(int); } else { M(double); }", "if(c) M(double);\n\telse M(int);", False),
		("分岐の外への移動", "if(c) {\n\t\tM(int);\n\t}", "if(c);\n\tM(int);", False),
		("後の文の分岐の外への移動", "if(c) {\n\t\tM(int);\n\t\tg();\n\t}", "if(c) M(int);\n\tg();", False),
		("本体の脱落", "if(c) {\n\t\tM(int);\n\t}", "if(c);", False)
	)
)

# 未読のインクルードが定義し得るマクロを含む演算の括弧の除去の正誤対（整形仕様 5.7.2，6.4）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"未読のインクルードとマクロの演算の括弧：" + label,
		head + "int alpha(int count) { return ((count - 1) / SIZE) + 1; }\n",
		head + "int alpha(int count) { return (count - 1) / SIZE + 1; }\n",
		should_preserve
	) for lang in ("c", "cpp") for label, head, should_preserve in (
		("定義の後のインクルード", "#define SIZE 16\n#include \"sizes.h\"\n", False),
		("インクルードの後の未定義の時だけの定義", "#include \"sizes.h\"\n#ifndef SIZE\n#define SIZE 16\n#endif\n", False),
		("インクルードの後の無条件の定義", "#include \"sizes.h\"\n#define SIZE 16\n", True),
		("インクルードの後の未定義の名前", "#include \"sizes.h\"\n", True),
		("インクルードの無い未定義の時だけの定義", "#ifndef SIZE\n#define SIZE 16\n#endif\n", False),
		("取消の後の未定義の時だけの定義", "#undef SIZE\n#ifndef SIZE\n#define SIZE 16\n#endif\n", True)
	)
)

# 非同期の関数の中の `await` の後の正規表現の正誤対（ECMAScript の AwaitExpression）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"待機の後の正規表現：" + label,
		"async function a() {\n" + source + "\n}\n",
		"async function a() {\n\t" + candidate + "\n}\n",
		should_preserve
	) for lang in ("javascript", "typescript") for label, source, candidate, should_preserve in (
		("続く文の分離", "await /x/ / b; await /y/ / c; // e", "await /x/ / b;\n\tawait /y/ / c; // e", True),
		("`=` に始まる本文", "await /=x / / b; await /y/ / c; // e", "await /=x / / b;\n\tawait /y/ / c; // e", True),
		("正規表現の本文の変更", "await /x/ / b; await /y/ / c; // e", "await /z/ / b;\n\tawait /y/ / c; // e", False),
		("正規表現の本文の空白の変更", "await /x / / b; await /y/ / c; // e", "await /x/ / b;\n\tawait /y/ / c; // e", False),
		("正規表現の境界の変更", "await /x/ / b; await /y/ / c; // e", "await /x\\/ / b;\n\tawait /y/ / c; // e", False),
		("正規表現のフラグの追加", "await /x/ / b; await /y/ / c; // e", "await /x/g / b;\n\tawait /y/ / c; // e", False),
		("除数の変更", "await /x/ / b; await /y/ / c; // e", "await /x/ / d;\n\tawait /y/ / c; // e", False),
		("待機の脱落", "await /x/ / b; await /y/ / c; // e", "/x/ / b;\n\tawait /y/ / c; // e", False),
		("別の単項の演算子への変更", "await /x/ / b; await /y/ / c; // e", "void /x/ / b;\n\tawait /y/ / c; // e", False),
		("待機の範囲の変更", "await /x/ / b; await /y/ / c; // e", "await (/x/ / b);\n\tawait /y/ / c; // e", False),
		("文の入替", "await /x/ / b; await /y/ / c; // e", "await /y/ / c;\n\tawait /x/ / b; // e", False),
		("文の脱落", "await /x/ / b; await /y/ / c; // e", "await /x/ / b; // e", False),
		("コメントの脱落", "await /x/ / b; await /y/ / c; // e", "await /x/ / b;\n\tawait /y/ / c;", False),
		("コメントの変更", "await /x/ / b; await /y/ / c; // e", "await /x/ / b;\n\tawait /y/ / c; // f", False),
		("コメントの別の文への移動", "await /x/ / b; await /y/ / c; // e", "await /x/ / b; // e\n\tawait /y/ / c;", False)
	)
)

# 名前と値を並べる Go の定数の宣言の分割と，宣言の中のコメントの正誤対（整形仕様 6.7，8.5.3）
SELF_CHECK_PAIRS.extend(
	("go", "定数の宣言の分割：" + label, "package p\n\n" + source + "\n", "package p\n\n" + candidate + "\n", should_preserve) for label,
	source,
	candidate,
	should_preserve in (
		("前のコメントを最初の宣言に残す", "// a\nconst f, g = 1, 2", "// a\nconst f = 1\nconst g = 2", True),
		("前のコメントの後の宣言への移動", "// a\nconst f, g = 1, 2", "const f = 1\n// a\nconst g = 2", False),
		("前のコメントの脱落", "// a\nconst f, g = 1, 2", "const f = 1\nconst g = 2", False),
		("前のコメントの変更", "// a\nconst f, g = 1, 2", "// b\nconst f = 1\nconst g = 2", False),
		("閉じの前のコメントを最後の宣言に残す", "const (\n\tf, g = 1, 2\n\t/* a */ )", "const (\n\tf = 1\n)\n\nconst (\n\t/* a */ g = 2\n)", True),
		(
			"前と閉じの前のコメントの両方を残す",
			"// b\nconst (\n\tf, g = 1, 2\n\t/* a */ )",
			"// b\nconst (\n\tf = 1\n)\n\nconst (\n\t/* a */ g = 2\n)",
			True
		),
		("閉じの前のコメントの前の宣言への移動", "const (\n\tf, g = 1, 2\n\t/* a */ )", "const (\n\t/* a */ f = 1\n)\n\nconst (\n\tg = 2\n)", False),
		(
			"閉じの前のコメントの間の宣言への移動",
			"const (\n\tf, g, h = 1, 2, 3\n\t/* a */ )",
			"const (\n\tf = 1\n)\n\nconst (\n\t/* a */ g = 2\n)\n\nconst (\n\th = 3\n)",
			False
		),
		(
			"前と閉じの前のコメントの入替",
			"// b\nconst (\n\tf, g = 1, 2\n\t/* a */ )",
			"// a\nconst (\n\tf = 1\n)\n\nconst (\n\t/* b */ g = 2\n)",
			False
		),
		("閉じの前のコメントの脱落", "const (\n\tf, g = 1, 2\n\t/* a */ )", "const (\n\tf = 1\n)\n\nconst (\n\tg = 2\n)", False),
		("閉じの前のコメントの変更", "const (\n\tf, g = 1, 2\n\t/* a */ )", "const (\n\tf = 1\n)\n\nconst (\n\t/* b */ g = 2\n)", False),
		("値の入替", "const (\n\tf, g = 1, 2\n\t/* a */ )", "const (\n\tf = 2\n)\n\nconst (\n\t/* a */ g = 1\n)", False)
	)
)

# 空のマクロの在る定義と，構文エラーを保つ別の定義のドキュメントの正誤対（整形仕様 5.4，8.4）
SELF_CHECK_PAIRS.extend(
	(
		"c",
		"空のマクロと構文エラーの在る定義のドキュメント：" + label,
		"#define L(x)\n/**\n * alpha\n */\nvoid f() {\n  L( t )\n  if (c) { g(1); }\n}\n\n/**\n * beta\n */\nvoid h() {\n  g(2);\n  L( t ) E( c, 1 )\n  {\n    g(1);\n  }\n}\n",
		"#define L(x)\n\n/**\n * " + first + "\n */\nvoid f() {\n\tL(t)\n\tif(c) g(1);\n}\n\n/**\n * " + second +
		"\n */\nvoid h() {\n\tg(2);\n\tL(t)\n\tE(c, 1) {\n\t\tg(1);\n\t}\n}\n",
		should_preserve,
		True
	) for label, first, second, should_preserve in (
		("保持", "alpha", "beta", True),
		("空のマクロの側の変更", "zeta", "beta", False),
		("エラーの側の変更", "alpha", "zeta", False),
		("本文の入替", "beta", "alpha", False)
	)
)

# 条文から手で作った，文中・行末のコメントの置場（整形仕様 8.1.1, 8.2, 8.5.3, 8.6），空文の除去，宣言の分割（整形仕様 6.7）及び空白を保つ要素の中の埋込内容（整形仕様 5.6）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"csharp",
			"コメントの置場：指示の行の囲みを前の宣言の区切の前へ移す形",
			"class C {\nint y;\n#line /* d */ 5\nint x;\n}\n",
			"class C {\n\tint y /* d */;\n\n\t#line 5\n\n\tint x;\n}\n",
			True
		),
		(
			"csharp",
			"コメントの置場：指示の行の囲みを後の宣言へ移した形の拒否",
			"class C {\nint y;\n#line /* d */ 5\nint x;\n}\n",
			"class C {\n\tint y;\n\n\t#line 5\n\n\t/* d */ int x;\n}\n",
			False
		),
		(
			"csharp",
			"コメントの置場：指示の行の囲みを最も近い位置より前へ移した形の拒否",
			"class C {\nint y;\n#line /* d */ 5\nint x;\n}\n",
			"class C {\n\tint /* d */ y;\n\n\t#line 5\n\n\tint x;\n}\n",
			False
		),
		(
			"csharp",
			"コメントの置場：置ける指示の行の囲みの脱落の拒否",
			"class C {\nint y;\n#line /* d */ 5\nint x;\n}\n",
			"class C {\n\tint y;\n\n\t#line 5\n\n\tint x;\n}\n",
			False
		),
		("csharp", "空文：最上位の空文の除去", "a();\n;\nb();\n", "a();\nb();\n", True),
		("csharp", "空文：最上位の文の脱落の拒否", "a();\nb();\n", "a();\n", False),
		(
			"csharp",
			"コメントの置場：最上位の空文の前の囲みを前の文の区切の前へ移す形",
			"a();\n#pragma warning restore X\n/* c */ ;\n",
			"a() /* c */;\n\n#pragma warning restore X\n",
			True
		),
		(
			"csharp",
			"コメントの置場：最上位の空文の前の囲みの脱落の拒否",
			"a();\n#pragma warning restore X\n/* c */ ;\n",
			"a();\n\n#pragma warning restore X\n",
			False
		),
		(
			"csharp",
			"コメントの置場：最上位の空文の前の囲みを文の中へ移した形の拒否",
			"a();\n#pragma warning restore X\n/* c */ ;\n",
			"a(/* c */);\n\n#pragma warning restore X\n",
			False
		),
		("csharp", "コメントの置場：宣言の後の空文の前の囲みを其の宣言の前へ移す形", "class A {}\nclass B {} /* c */ ;\n", "class A {}\n\n/* c */ class B {}\n", True),
		("csharp", "コメントの置場：宣言の後の囲みを別の宣言へ移した形の拒否", "class A {}\nclass B {} /* c */ ;\n", "/* c */ class A {}\n\nclass B {}\n", False),
		(
			"csharp",
			"コメントの置場：宣言の後の囲みを宣言の名前の前へ移した形の拒否",
			"class A {}\nclass B {} /* c */ ;\n",
			"class A {}\n\nclass /* c */ B {}\n",
			False
		),
		(
			"go",
			"コメントの置場：返戻の後の改行を含む囲みを返戻の前へ移す形",
			"package a\nfunc f(k int) int {\n\tg()\n\treturn (/* one\ntwo */ k)\n}\n",
			"package a\n\nfunc f(k int) int {\n\tg()\n\t/* one\n\t * two */ return k\n}\n",
			True
		),
		(
			"go",
			"コメントの置場：返戻の後の改行を含む囲みを前の文へ移した形の拒否",
			"package a\nfunc f(k int) int {\n\tg()\n\treturn (/* one\ntwo */ k)\n}\n",
			"package a\n\nfunc f(k int) int {\n\t/* one\n\t * two */ g()\n\treturn k\n}\n",
			False
		),
		(
			"go",
			"コメントの置場：返戻の後の改行を含む囲みの脱落の拒否",
			"package a\nfunc f(k int) int {\n\tg()\n\treturn (/* one\ntwo */ k)\n}\n",
			"package a\n\nfunc f(k int) int {\n\tg()\n\treturn k\n}\n",
			False
		),
		(
			"go",
			"コメントの置場：改行を含まない囲みを返戻の前へ移した形の拒否",
			"package a\nfunc f(k int) int {\n\treturn (/* one */ k)\n}\n",
			"package a\n\nfunc f(k int) int {\n\t/* one */ return k\n}\n",
			False
		),
		(
			"go",
			"コメントの置場：最後の要素の後の改行を含む囲みを其の要素の前へ移す形",
			"package a\nvar z = []int{1, 2, /* one\ntwo */}\n",
			"package a\n\nvar z = []int{1, /* one\n * two */ 2}\n",
			True
		),
		(
			"go",
			"コメントの置場：最後の要素の後の囲みを前の要素へ移した形の拒否",
			"package a\nvar z = []int{1, 2, /* one\ntwo */}\n",
			"package a\n\nvar z = []int{ /* one\n * two */ 1, 2}\n",
			False
		),
		(
			"javascript",
			"コメントの置場：同じ隙間の囲みを順を保って移す形",
			"function f() {\n\tg();\n\treturn (/* one */ /* two\nthree */ b) + z;\n}\n",
			"function f() {\n\tg();\n\t/* one */ /* two\n\t * three */ return b + z;\n}\n",
			True
		),
		(
			"javascript",
			"コメントの置場：同じ隙間の囲みの順の入替えの拒否",
			"function f() {\n\tg();\n\treturn (/* one */ /* two\nthree */ b) + z;\n}\n",
			"function f() {\n\tg();\n\t/* two\n\t * three */ /* one */ return b + z;\n}\n",
			False
		),
		(
			"javascript",
			"コメントの置場：同じ隙間の囲みの一方の脱落の拒否",
			"function f() {\n\tg();\n\treturn (/* one */ /* two\nthree */ b) + z;\n}\n",
			"function f() {\n\tg();\n\t/* two\n\t * three */ return b + z;\n}\n",
			False
		),
		(
			"typescript",
			"コメントの置場：`<` の前で文を終える改行を含む囲みを補った `;` の前に置く形",
			"let h: a.b /* x\ny */<c>d;\n",
			"let h: a.b /* x\n * y */;\n\n<c>d;\n",
			True
		),
		(
			"typescript",
			"コメントの置場：`<` の前で文を終える改行を含む囲みを最も近い位置より前へ移した形の拒否",
			"let h: a.b /* x\ny */<c>d;\n",
			"let /* x\n * y */ h: a.b;\n\n<c>d;\n",
			False
		),
		("typescript", "コメントの置場：`<` の前で文を終える改行を含む囲みの脱落の拒否", "let h: a.b /* x\ny */<c>d;\n", "let h: a.b;\n\n<c>d;\n", False),
		(
			"python",
			"コメントの置場：残る括弧の開きの行末コメントの保持",
			"eta = (  # own b\n\tbeta +\n\tdelta)\n",
			"eta = ( # own b\n\tbeta +\n\tdelta\n)\n",
			True
		),
		(
			"python",
			"コメントの置場：残る括弧の開きの行末コメントを中身の行へ移した形の拒否",
			"eta = (  # own b\n\tbeta +\n\tdelta)\n",
			"eta = (\n\tbeta + # own b\n\tdelta\n)\n",
			False
		),
		("python", "コメントの置場：残る括弧の開きの行末コメントの脱落の拒否", "eta = (  # own b\n\tbeta +\n\tdelta)\n", "eta = (\n\tbeta +\n\tdelta\n)\n", False),
		(
			"scss",
			"コメントの置場：行の最後に為る囲みを値の並びの前へ移す形",
			"a {\n\tb: f(1px, 2px 3px /* c */);\n}\n",
			"a {\n\tb: f(\n\t\t1px,\n\t\t/* c */ 2px 3px\n\t);\n}\n",
			True
		),
		(
			"scss",
			"コメントの置場：行の最後に為る囲みを値の間へ移した形の拒否",
			"a {\n\tb: f(1px, 2px 3px /* c */);\n}\n",
			"a {\n\tb: f(\n\t\t1px,\n\t\t2px /* c */ 3px\n\t);\n}\n",
			False
		),
		(
			"scss",
			"コメントの置場：行の最後に為る囲みを前の引数へ移した形の拒否",
			"a {\n\tb: f(1px, 2px 3px /* c */);\n}\n",
			"a {\n\tb: f(\n\t\t/* c */ 1px,\n\t\t2px 3px\n\t);\n}\n",
			False
		),
		(
			"scss",
			"コメントの置場：行の最後に為る囲みの順の入替えの拒否",
			"a {\n\tb: f(1px, 2px /* e */ 3px /* f */);\n}\n",
			"a {\n\tb: f(\n\t\t1px,\n\t\t2px /* f */ /* e */ 3px\n\t);\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：条件付前処理の後の囲みを本体の閉じの前に残す形",
			"class A {\n#if B\nvar g = 1\n#endif\n/* d */ }\n",
			"class A {\n\t#if B\n\n\tvar g = 1\n\n\t#endif\n/* d */}\n",
			True
		),
		(
			"swift",
			"コメントの置場：条件付前処理の後の囲みを始まりの指示の行の前へ移した形の拒否",
			"class A {\n#if B\nvar g = 1\n#endif\n/* d */ }\n",
			"class A {\n\t/* d */ #if B\n\n\tvar g = 1\n\n\t#endif\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：条件付前処理の後の囲みを枝の中へ移した形の拒否",
			"class A {\n#if B\nvar g = 1\n#endif\n/* d */ }\n",
			"class A {\n\t#if B\n\n\t/* d */ var g = 1\n\n\t#endif\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：条件付前処理の後の囲みの脱落の拒否",
			"class A {\n#if B\nvar g = 1\n#endif\n/* d */ }\n",
			"class A {\n\t#if B\n\n\tvar g = 1\n\n\t#endif\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：統合した宣言の後の囲みを最後の宣言子の前へ移す形",
			"func f() { let a = 1; let b = 2 /* c */ }\n",
			"/**\n *\n */\nfunc f() {\n\tlet a = 1, /* c */ b = 2\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"コメントの置場：統合した宣言の後の囲みを別の宣言子へ移した形の拒否",
			"func f() { let a = 1; let b = 2 /* c */ }\n",
			"/**\n *\n */\nfunc f() {\n\tlet /* c */ a = 1, b = 2\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：統合した宣言の後の囲みの脱落の拒否",
			"func f() { let a = 1; let b = 2 /* c */ }\n",
			"/**\n *\n */\nfunc f() {\n\tlet a = 1, b = 2\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：分割した宣言の後の囲みを別の宣言へ移した形の拒否",
			"func f() { let a = 1, b = 2 /* c */ }\n",
			"/**\n *\n */\nfunc f() {\n\tlet /* c */ a = 1\n\tlet b = 2\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：分割した宣言の後の囲みを最後の宣言子の前へ移す形",
			"func f() { let a = 1, b = 2 /* c */ }\n",
			"/**\n *\n */\nfunc f() {\n\tlet a = 1\n\tlet /* c */ b = 2\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"コメントの置場：共有する型の前の囲みを名前と共に移す形",
			"func f() { var a, b /* p */: Int }\n",
			"/**\n *\n */\nfunc f() {\n\tvar a: Int\n\tvar b /* p */: Int\n\treturn\n}\n",
			True
		),
		("swift", "コメントの置場：後置の記号の前の，置ける位置の無い囲みの脱落", "let a = (b(1)/* c */)!\n", "let a = b(1)!\n", True),
		("swift", "コメントの置場：後置の記号の前の囲みを括弧の中へ移した形の拒否", "let a = (b(1)/* c */)!\n", "let a = b(/* c */ 1)!\n", False),
		("swift", "コメントの置場：名前の後の囲みの，前に置ける時の脱落の拒否", "let a = (b/* c */)!\n", "let a = b!\n", False),
		("swift", "コメントの置場：置ける位置の在る囲みの脱落の拒否", "let a = b(1) /* c */ + d\n", "let a = b(1) + d\n", False),
		(
			"php",
			"宣言の分割：メンバーと定数の分割",
			"<?php\nclass A {\n\t#[B]\n\tprotected ?int $h = 3, $i;\n\tconst int C = 1, D = 2;\n}\n",
			"<?php\nclass A {\n\t#[B] protected ?int $h = 3;\n\t#[B] protected ?int $i;\n\n\tconst int C = 1;\n\tconst int D = 2;\n}\n",
			True
		),
		(
			"php",
			"宣言の分割：属性の脱落の拒否",
			"<?php\nclass A {\n\t#[B]\n\tprotected ?int $h = 3, $i;\n}\n",
			"<?php\nclass A {\n\t#[B] protected ?int $h = 3;\n\tprotected ?int $i;\n}\n",
			False
		),
		(
			"php",
			"宣言の分割：型の変更の拒否",
			"<?php\nclass A {\n\tprotected ?int $h = 3, $i;\n}\n",
			"<?php\nclass A {\n\tprotected ?int $h = 3;\n\tprotected int $i;\n}\n",
			False
		),
		("php", "宣言の分割：順の入替えの拒否", "<?php\nconst E = f(), F = g();\n", "<?php\nconst F = g();\nconst E = f();\n", False),
		(
			"html",
			"空白を保つ要素の中の <script> の整形",
			"<pre><b>rho\n\t\tsigma</b><script>phi( );</script></pre>\n",
			"<pre><b>rho\n\t\tsigma</b><script>\n\tphi();\n</script></pre>\n",
			True
		),
		(
			"html",
			"空白を保つ要素の中の <script> の変更の拒否",
			"<pre><b>rho</b><script>phi( );</script></pre>\n",
			"<pre><b>rho</b><script>\n\tpsi();\n</script></pre>\n",
			False
		),
		(
			"html",
			"空白を保つ要素の <script> の前の本文の変更の拒否",
			"<pre><b>rho</b><script>phi( );</script></pre>\n",
			"<pre><b>rho</b>\n<script>\n\tphi();\n</script></pre>\n",
			False
		),
		(
			"html",
			"空白を保つ要素の中の読まない <script> の変更の拒否",
			"<pre><script type=\"x\">a  b</script></pre>\n",
			"<pre><script type=\"x\">a b</script></pre>\n",
			False
		),
		(
			"csharp",
			"コメントの置場：条件付前処理の後の囲みを其の全体の前の文へ移す形",
			"class C {\nvoid F() {\nc();\n#if D\ng();\n#endif\n/* e */ ;\n}\n}\n",
			"class C {\n\tvoid F() {\n\t\tc() /* e */;\n\t\t#if D\n\t\tg();\n\t\t#endif\n\t}\n}\n",
			True
		),
		(
			"csharp",
			"コメントの置場：条件付前処理の後の囲みを枝の中の文へ移した形の拒否",
			"class C {\nvoid F() {\nc();\n#if D\ng();\n#endif\n/* e */ ;\n}\n}\n",
			"class C {\n\tvoid F() {\n\t\tc();\n\t\t#if D\n\t\tg() /* e */;\n\t\t#endif\n\t}\n}\n",
			False
		),
		(
			"csharp",
			"コメントの置場：条件付前処理の後の，前の文へ移せる囲みの脱落の拒否",
			"class C {\nvoid F() {\nc();\n#if D\ng();\n#endif\n/* e */ ;\n}\n}\n",
			"class C {\n\tvoid F() {\n\t\tc();\n\t\t#if D\n\t\tg();\n\t\t#endif\n\t}\n}\n",
			False
		),
		("php", "コメントの置場：コードの無いタグの中の囲みの脱落", "<?php u(); ?>\n<?php /* w */ ; ?>\n", "<?php u(); ?>\n<?php ?>\n", True),
		(
			"php",
			"コメントの置場：コードの無いタグの中の囲みを前のタグの文へ移した形の拒否",
			"<?php u(); ?>\n<?php /* w */ ; ?>\n",
			"<?php u() /* w */; ?>\n<?php ?>\n",
			False
		),
		("php", "コメントの置場：タグの中の文の後の囲みを其の文の区切の前へ移す形", "<?php u(); /* w */ ; ?>\n", "<?php u() /* w */; ?>\n", True),
		("php", "コメントの置場：タグの中の文の後の囲みの脱落の拒否", "<?php u(); /* w */ ; ?>\n", "<?php u(); ?>\n", False),
		("javascript", "コメントの置場：文の間の囲みを後の文の前に残す形", "a(); /* x */ b();\n", "a();\n/* x */ b();\n", True),
		("javascript", "コメントの置場：文の間の囲みを前の文の行の行末の物へ変えた形の拒否", "a(); /* x */ b();\n", "a(); /* x */\nb();\n", False),
		("javascript", "コメントの置場：文の間の囲みを独立した行へ変えた形の拒否", "a(); /* x */ b();\n", "a();\n/* x */\nb();\n", False),
		("javascript", "コメントの置場：空文の前の囲みを後の文の前へ移す形", "a(); /* x */ ;\nb();\n", "a();\n/* x */ b();\n", True),
		("javascript", "コメントの置場：空文の前の囲みを前の文へ移した形の拒否", "a(); /* x */ ;\nb();\n", "a() /* x */;\nb();\n", False),
		(
			"java",
			"コメントの置場：分割したメンバーの前の宣言子の後の囲みを其の宣言子と共に移す形",
			"class A { int a /* x */, b; }\n",
			"class A {\n\tint a /* x */;\n\tint b;\n}\n",
			True
		),
		(
			"java",
			"コメントの置場：分割したメンバーの前の宣言子の後の囲みを後の宣言子へ移した形の拒否",
			"class A { int a /* x */, b; }\n",
			"class A {\n\tint a;\n\tint /* x */ b;\n}\n",
			False
		),
		(
			"java",
			"コメントの置場：分割したメンバーの後の宣言子の前の囲みを前の宣言子へ移した形の拒否",
			"class A { int a, /* x */ b; }\n",
			"class A {\n\tint a /* x */;\n\tint b;\n}\n",
			False
		),
		(
			"c",
			"コメントの置場：統合した宣言の間の囲みを後の宣言子の前へ移す形",
			"void f() { int a = 1; /* x */ int b = 2; g(a, b); }\n",
			"void f() {\n\tint a = 1, /* x */ b = 2;\n\tg(a, b);\n}\n",
			True
		),
		(
			"c",
			"コメントの置場：統合した宣言の間の囲みを前の宣言子へ移した形の拒否",
			"void f() { int a = 1; /* x */ int b = 2; g(a, b); }\n",
			"void f() {\n\tint a = 1 /* x */, b = 2;\n\tg(a, b);\n}\n",
			False
		),
		(
			"kotlin",
			"コメントの置場：文の間の囲みを前の文の行の行末の物へ変えた形の拒否",
			"fun f() { a(); /* x */ b() }\n",
			"fun f() {\n\ta() /* x */\n\tb()\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：条件付前処理の枝の終わりの前の囲みを枝の中の構文の前へ移す形",
			"func alpha() {\n\tbeta()\n\t#if GAMMA\n\t.delta()\n\t/* epsilon */ #endif\n\treturn\n}\n",
			"func alpha() {\n\tbeta()\n\t#if GAMMA\n\t/* epsilon */ .delta()\n\t#endif\n\treturn\n}\n",
			True
		),
		(
			"swift",
			"コメントの置場：条件付前処理の枝の終わりの前の囲みを枝の外へ移した形の拒否",
			"func alpha() {\n\tbeta()\n\t#if GAMMA\n\t.delta()\n\t/* epsilon */ #endif\n\treturn\n}\n",
			"func alpha() {\n\t/* epsilon */ beta()\n\t#if GAMMA\n\t.delta()\n\t#endif\n\treturn\n}\n",
			False
		),
		(
			"swift",
			"コメントの置場：条件付前処理の枝の終わりの前の囲みの脱落の拒否",
			"func alpha() {\n\tbeta()\n\t#if GAMMA\n\t.delta()\n\t/* epsilon */ #endif\n\treturn\n}\n",
			"func alpha() {\n\tbeta()\n\t#if GAMMA\n\t.delta()\n\t#endif\n\treturn\n}\n",
			False
		),
		(
			"go",
			"コメントの置場：続く宣言の共有する型の中の囲みを最初の宣言の型へ移す形",
			"package p\n\n// f は変数を使う\nfunc f() {\n\tvar alpha func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tvar beta func(veryLongFirstParameter /* 型の説明 */ int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n}\n",
			"package p\n\n// f は変数を使う\nfunc f() {\n\tvar alpha func(\n\t\tveryLongFirstParameter /* 型の説明 */ int,\n\t\tveryLongSecondParameter int,\n\t)\n\tvar beta func(\n\t\tveryLongFirstParameter int,\n\t\tveryLongSecondParameter int,\n\t)\n\tuse(alpha, beta)\n\treturn\n}\n",
			True
		),
		(
			"go",
			"コメントの置場：続く宣言の共有する型の中の囲みの脱落の拒否",
			"package p\n\n// f は変数を使う\nfunc f() {\n\tvar alpha func(veryLongFirstParameter int, veryLongSecondParameter int)\n\tvar beta func(veryLongFirstParameter /* 型の説明 */ int, veryLongSecondParameter int)\n\tuse(alpha, beta)\n}\n",
			"package p\n\n// f は変数を使う\nfunc f() {\n\tvar alpha func(\n\t\tveryLongFirstParameter int,\n\t\tveryLongSecondParameter int,\n\t)\n\tvar beta func(\n\t\tveryLongFirstParameter int,\n\t\tveryLongSecondParameter int,\n\t)\n\tuse(alpha, beta)\n\treturn\n}\n",
			False
		)
	]
)

# 後置の型を共有する宣言を分けた時の行末コメントの位置（最後の宣言の行，整形仕様 8.1.1，8.2）の正誤対
SELF_CHECK_PAIRS.extend(
	("go", "型を共有する宣言の行末コメント：" + label, source, candidate, should_match) for label, source, candidate, should_match in (
		(
			"最後の宣言の行",
			"package p\n\ntype T struct {\n\tx, y int // a\n}\n",
			"package p\n\ntype T struct {\n\tx int\n\ty int // a\n}\n",
			True
		),
		(
			"最初の宣言の行への移動",
			"package p\n\ntype T struct {\n\tx, y int // a\n}\n",
			"package p\n\ntype T struct {\n\tx int // a\n\ty int\n}\n",
			False
		),
		("脱落", "package p\n\ntype T struct {\n\tx, y int // a\n}\n", "package p\n\ntype T struct {\n\tx int\n\ty int\n}\n", False),
		(
			"独立コメントへの変更",
			"package p\n\ntype T struct {\n\tx, y int // a\n}\n",
			"package p\n\ntype T struct {\n\tx int\n\t// a\n\ty int\n}\n",
			False
		),
		(
			"型の閉じの行への移動",
			"package p\n\ntype T struct {\n\tx, y int // a\n}\n",
			"package p\n\ntype T struct {\n\tx int\n\ty int\n} // a\n",
			False
		),
		(
			"名前毎のコメントの行",
			"package p\n\ntype T struct {\n\tx, // a\n\ty int // b\n}\n",
			"package p\n\ntype T struct {\n\tx int // a\n\ty int // b\n}\n",
			True
		),
		(
			"名前毎のコメントの行の入替え",
			"package p\n\ntype T struct {\n\tx, // a\n\ty int // b\n}\n",
			"package p\n\ntype T struct {\n\tx int // b\n\ty int // a\n}\n",
			False
		),
		(
			"最上位の最後の宣言の行",
			"package p\n\nvar x, y int // a\nvar z string\n",
			"package p\n\nvar x int\nvar y int // a\nvar z string\n",
			True
		),
		(
			"最上位の後の宣言の行への移動",
			"package p\n\nvar x, y int // a\nvar z string\n",
			"package p\n\nvar x int\nvar y int\nvar z string // a\n",
			False
		),
		(
			"最後の宣言の型の閉じの行",
			"package p\n\ntype T struct {\n\tx, y struct { b, c int } // a\n}\n",
			"package p\n\ntype T struct {\n\tx struct {\n\t\tb int\n\t\tc int\n\t}\n\n\ty struct {\n\t\tb int\n\t\tc int\n\t} // a\n}\n",
			True
		),
		(
			"最初の宣言の型の閉じの行への移動",
			"package p\n\ntype T struct {\n\tx, y struct { b, c int } // a\n}\n",
			"package p\n\ntype T struct {\n\tx struct {\n\t\tb int\n\t\tc int\n\t} // a\n\n\ty struct {\n\t\tb int\n\t\tc int\n\t}\n}\n",
			False
		),
		(
			"最後の宣言の型の中への移動",
			"package p\n\ntype T struct {\n\tx, y struct { b, c int } // a\n}\n",
			"package p\n\ntype T struct {\n\tx struct {\n\t\tb int\n\t\tc int\n\t}\n\n\ty struct {\n\t\tb int\n\t\tc int // a\n\t}\n}\n",
			False
		)
	)
)

SELF_CHECK_PAIRS.extend(
	("swift", "型を共有する宣言の行末コメント：" + label, "struct A {\n\tvar x, y: B // a\n}\n", candidate, should_match) for label,
	candidate,
	should_match in (
		("最後の宣言の行", "struct A {\n\tvar x: B\n\tvar y: B // a\n}\n", True),
		("最初の宣言の行への移動", "struct A {\n\tvar x: B // a\n\tvar y: B\n}\n", False),
		("脱落", "struct A {\n\tvar x: B\n\tvar y: B\n}\n", False)
	)
)

# 後の定義の見出としても読める区切の無いマクロの後のコメント（整形仕様 5.2, 8.1, 8.6）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"区切の無いマクロの後のコメント：" + label,
		"A(B)\n// c\n#if D\n#endif\nint e(B)\n{\n\treturn f();\n}\n",
		head + "/**\n *\n * @return\n */\nint e(B) {\n\treturn f();\n}\n",
		should_match,
		True
	) for lang in ("c", "cpp", "h") for label, head, should_match in (
		("後の指示の前", "A(B)\n\n// c\n#if D\n\n#endif\n\n", True),
		("脱落", "A(B)\n\n#if D\n\n#endif\n\n", False),
		("本文の変更", "A(B)\n\n// g\n#if D\n\n#endif\n\n", False),
		("マクロの前への移動", "// c\nA(B)\n\n#if D\n\n#endif\n\n", False),
		("行末への移動", "A(B) // c\n\n#if D\n\n#endif\n\n", False),
		("条件の中への移動", "A(B)\n\n#if D\n\n// c\n#endif\n\n", False),
		("後の定義の前への移動", "A(B)\n\n#if D\n\n#endif\n\n// c\n", False),
		("マクロの実引数の変更", "A(C)\n\n// c\n#if D\n\n#endif\n\n", False),
		("マクロの脱落", "// c\n#if D\n\n#endif\n\n", False),
		("マクロの条件の中への移動", "// c\n#if D\n\nA(B)\n\n#endif\n\n", False)
	)
)

# 行末コメントの空の論理行の除去と，本文の在る論理行の保持（整形仕様 8.5.5）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, "行末の積んだ記号：" + label, source, candidate, should_match) for lang in ("python", "ruby") for label,
	source,
	candidate,
	should_match in (
		("空の論理行の除去", "a = 1 # # -20.16\nb = 2\n", "a = 1 # -20.16\nb = 2\n", True),
		("空の論理行の後の本文の変更の拒否", "a = 1 # # -20.16\nb = 2\n", "a = 1 # 20.16\nb = 2\n", False),
		("空の論理行の後の本文の脱落の拒否", "a = 1 # # c\nb = 2\n", "a = 1\nb = 2\n", False),
		("空の論理行の後の本文の後の行末への移動の拒否", "a = 1 # # c\nb = 2\n", "a = 1\nb = 2 # c\n", False),
		("本文の在る論理行の脱落の拒否", "a = 1 # c # d\nb = 2\n", "a = 1 # d\nb = 2\n", False),
		("独立コメントの本文の始めの記号の脱落の拒否", "# # c\nb = 2\n", "# c\nb = 2\n", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		("python", "行末の積んだ記号：制御文の見出の空の論理行の除去", "if a == 2: # # if a = 2\n    b = 1\n", "if a == 2: # if a = 2\n\tb = 1\n", True),
		("java", "行末の積んだ記号：メンバーの空の論理行の除去", "class A {\n\tint a; // // c\n}\n", "class A {\n\tint a; // c\n}\n", True),
		("java", "行末の積んだ記号：メンバーの本文の在る論理行の脱落の拒否", "class A {\n\tint a; // b // c\n}\n", "class A {\n\tint a; // c\n}\n", False),
		("c", "行末の積んだ記号：指示の空の論理行の除去", "#define A 1 // // b\n", "#define A 1 // b\n", True),
		("c", "行末の積んだ記号：指示の本文の在る論理行の脱落の拒否", "#define A 1 // b // c\n", "#define A 1 // c\n", False),
		("go", "行末の積んだ記号：名前迄を記号とする記法の脱落の拒否", "package p\n\nvar a = 1 //nolint // b\n", "package p\n\nvar a = 1 // b\n", False),
		("html", "行末の積んだ記号：埋込内容の空の論理行の除去", "<script>\na = 1; // // b\n</script>\n", "<script>\n\ta = 1; // b\n</script>\n", True),
		(
			"html",
			"行末の積んだ記号：埋込内容の本文の在る論理行の脱落の拒否",
			"<script>\na = 1; // b // c\n</script>\n",
			"<script>\n\ta = 1; // c\n</script>\n",
			False
		)
	)
)

# プリプロセッサーディレクティブの中のコメントの位置と，論理行毎に閉じる前のメンバーのドキュメント（整形仕様 5.2, 8.2, 8.5.2, 8.5.5）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, "指示の中のコメント：" + label, source, candidate, should_match) for lang in ("c", "cpp", "h") for label,
	source,
	candidate,
	should_match in (
		(
			"論理行毎に閉じる前のメンバーのドキュメント",
			"#define A \\\n\tint b; /**< c\n\t        * d */ \\\n\tint e; /**<\n\t        * f\n\t        */ \\\n\tint g;\n",
			"#define A int b; /**< c */ /**< d */ int e; /**< f */ int g;\n",
			True
		),
		(
			"前のメンバーのドキュメントの脱落",
			"#define A \\\n\tint b; /**< c\n\t        * d */ \\\n\tint e; /**<\n\t        * f\n\t        */ \\\n\tint g;\n",
			"#define A int b; /**< c */ int e; /**< f */ int g;\n",
			False
		),
		(
			"前のメンバーの記号の脱落",
			"#define A \\\n\tint b; /**< c\n\t        * d */ \\\n\tint e; /**<\n\t        * f\n\t        */ \\\n\tint g;\n",
			"#define A int b; /**< c */ /** d */ int e; /**< f */ int g;\n",
			False
		),
		(
			"別のメンバーへの移動",
			"#define A \\\n\tint b; /**< c\n\t        * d */ \\\n\tint e; /**<\n\t        * f\n\t        */ \\\n\tint g;\n",
			"#define A int b; /**< c */ int e; /**< d */ /**< f */ int g;\n",
			False
		),
		(
			"最後のメンバーの後への移動",
			"#define A \\\n\tint b; /**< c\n\t        * d */ \\\n\tint e; /**<\n\t        * f\n\t        */ \\\n\tint g;\n",
			"#define A int b; /**< c */ /**< d */ int e; int g; /**< f */\n",
			False
		),
		("文中の位置の保持", "#define A b /* c */ + d /* e */ + f // g\n", "#define A b /* c */ + d /* e */ + f // g\n", True),
		("文中のコメントの後のトークンの後への移動", "#define A b /* c */ + d /* e */ + f // g\n", "#define A b + /* c */ d /* e */ + f // g\n", False),
		("文中のコメントの前のトークンの前への移動", "#define A b /* c */ + d /* e */ + f // g\n", "#define A b /* c */ + /* e */ d + f // g\n", False)
	)
)

# コメントの中の改行が前の文を終える（言語仕様の自動セミコロン挿入）時の，文中のコメントの位置（整形仕様 8.2，8.5.3）の正誤対
SELF_CHECK_PAIRS.extend(
	(lang, "改行を含む文中のコメント：" + label, source, candidate, should_match) for lang in ("javascript", "typescript") for label,
	source,
	candidate,
	should_match in (
		("前の文の終わりの前", "a() /* b\nc */ d.e(f)\n", "a() /* b\n * c */;\nd.e(f);\n", True),
		("後の文の始まりの前", "a() /* b\nc */ d.e(f)\n", "a();\n/* b\n * c */ d.e(f);\n", True),
		("前の行で終わる文への移動", "a()\n/* b\nc */ d.e(f)\n", "a() /* b\n * c */;\nd.e(f);\n", False),
		("後の文の中への移動", "a() /* b\nc */ d.e(f)\n", "a();\nd.e(/* b\n * c */ f);\n", False),
		("前の文の中への移動", "a() /* b\nc */ d.e(f)\n", "a(/* b\n * c */);\nd.e(f);\n", False),
		("脱落", "a() /* b\nc */ d.e(f)\n", "a();\nd.e(f);\n", False),
		("除いた波括弧の後", "if (a) {\n\tb();\n} /* c\nd */ e()\n", "if(a) b();\n\n/* c\n * d */ e();\n", True),
		("除いた波括弧の中への移動", "if (a) {\n\tb();\n} /* c\nd */ e()\n", "if(a) b() /* c\n * d */;\n\ne();\n", False),
		("文を終えない閉じの後", "if (a) {\n\tb();\n} /* c\nd */ e()\n", "if (a) {\n\tb();\n}\n\n/* c\n * d */ e();\n", True)
	)
)

SELF_CHECK_PAIRS.extend(
	("typescript", "改行を含む文中のコメント：" + label, "interface A {\n\tb: {} /* c\nd */ e: F\n}\n", candidate, should_match) for label,
	candidate,
	should_match in (
		("型のメンバーの区切の前", "interface A { b: {} /* c\n * d */, e: F }\n", True),
		("型のメンバーの `;` の前", "interface A {\n\tb: {} /* c\n\t * d */;\n\te: F;\n}\n", True),
		("前のメンバーの型の中への移動", "interface A { b: { /* c\n * d */ }, e: F }\n", False),
		("後のメンバーの中への移動", "interface A { b: {}, e: /* c\n * d */ F }\n", False)
	)
)

# 説明項目の引数の後の，説明の頭の区切子（整形仕様 8.3.2，8.4.1）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"説明の頭の区切子：" + item + label,
		prefix + "/**\n * " + before + "\n */\n" + target,
		prefix + "/**\n * " + after + "\n */\n" + target,
		should_match
	) for lang, prefix, target, items in (
		("c", "", "int count;\n", ("@retval 1", "@param b")),
		("cpp", "", "int count;\n", ("@retval 1", "@throws E", "@tparam T", "@param b")),
		("h", "", "int count;\n", ("@retval 1", "@throws E", "@tparam T", "@param b")),
		("java", "", "interface A { }\n", ("@throws E", "@param b")),
		("kotlin", "", "val count = 1\n", ("@throws E", "@property b", "@param b")),
		("php", "<?php\n", "interface A { }\n", ("@throws E", "@see E", "@link E", "@uses E", "@used-by E"))
	) for i, item in enumerate(items) for label, before, after, should_match in (
		("の後のコロン", item + " : note", item + " note", True),
		("に付くコロンの脱落の拒否", item + ": note", item + " note", False),
		("の後の複数の区切子", item + " , ; note", item + " note", True),
		("の後のコロンと説明の脱落の拒否", item + " : note", item, False),
		("の引数の脱落の拒否", item + " : note", item.split()[0] + " note", False),
		("の説明の変更の拒否", item + " : note", item + " other", False)
	)[:2 if i > 1 and lang != "cpp" else None]
)

# 形式が定めない同義の綴りの項目の順（整形仕様 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		"php",
		"PHPDoc に無い `@exception` の" + label,
		"<?php\n/**\n * a\n * @since 1\n * @exception E b\n * @throws F c\n */\nfunction f() { g(); }\n",
		"<?php\n/**\n * a\n * " + "\n * ".join(items) + "\n */\nfunction f() {\n\tg();\n\treturn;\n}\n",
		should_match
	) for label, items, should_match in (
		("表の種類の後への配置", ("@throws F c", "@since 1", "@exception E b"), True),
		("失敗条件の種類への配置の拒否", ("@exception E b", "@throws F c", "@since 1"), False)
	)
)

# `.h` を C++ のコードとして照らす（整形仕様 3.1）事の正誤対
SELF_CHECK_PAIRS.extend(
	("h", "ヘッダーの" + label, source, candidate, should_match) for label, source, candidate, should_match in (
		("`decltype` の参照型の括弧の除去の拒否", "int a; decltype((a)) b=a;", "int a;\ndecltype(a) b = a;\n", False),
		(
			"`decltype(auto)` の返戻の括弧の除去の拒否",
			"int a; decltype(auto) f(){return (a);}",
			"int a;\n\ndecltype(auto) f() {\n\treturn a;\n}\n",
			False
		),
		("メンバーへのポインターの `(void)`", "void (A::*b)(void) = 0;\n", "void (A::*b)() = 0;\n", True),
		("送出例外のタグの統一", "/** @exception E a */\nint count;\n", "/**\n * @throws E a\n */\nint count;\n", True),
		("方向を持つ仮引数のタグの統一", "/** \\param[out] b a */\nint count;\n", "/**\n * @param[out] b a\n */\nint count;\n", True)
	)
)

# 同じ種別のコメントだけが原文の順を保つ事（整形仕様 8.2），前のメンバーのドキュメントの記法（整形仕様 8.4.5），見出の境界の行末のドキュメント（整形仕様 8.1.1），段落を取らない項目の行頭の区切子（整形仕様 8.3.2）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		label + ("" if not old else "：" + old.strip() + " → " + new.strip() + " の拒否"),
		source,
		candidate.replace(old, new, 1) if old else candidate,
		not old
	) for lang, label, source, candidate, changes in (
		(
			"cpp",
			"仮引数の後の前のメンバーのドキュメント",
			"void function_with_a_rather_long_name(char *a_rather_long_parameter_name, /*!< V one */\n\tchar another_rather_long_parameter_name, /**< V two */\n\tint yet_another_rather_long_parameter_name /*!< V three */\n)\n{\n\tg();\n}\n",
			"/**\n *\n * @param a_rather_long_parameter_name\n * @param another_rather_long_parameter_name\n * @param yet_another_rather_long_parameter_name\n */\nvoid function_with_a_rather_long_name(\n\tchar *a_rather_long_parameter_name, /*!< V one */\n\tchar another_rather_long_parameter_name, /**< V two */\n\tint yet_another_rather_long_parameter_name /*!< V three */\n) {\n\tg();\n\treturn;\n}\n",
			(
				(" /*!< V one */", ""),
				("V two", "V too"),
				(", /*!< V one */", ", /* V one */"),
				(", /*!< V one */", ", // V one"),
				(", /*!< V one */", ", /** V one */"),
				(" * @param a_rather_long_parameter_name\n", " * @param a_rather_long_parameter_name V one\n"),
				(" /*!< V three */\n) {", "\n) { // V three")
			)
		),
		(
			"cpp",
			"見出の境界へ移る行末のドキュメント",
			"static void f(char *d,     /*!< Vector */\n              char n) /*!< Desired */\n{\n\tg();\n}\n",
			"/**\n *\n * @param d\n * @param n\n */\nstatic void f(char *d, char n) { // Vector // Desired\n\tg();\n\treturn;\n}\n",
			(
				(" // Vector", ""),
				(" // Desired", ""),
				("Vector", "Vectors"),
				("// Vector // Desired", "// Desired // Vector"),
				(" // Desired\n\tg();", "\n\tg(); // Desired"),
				("@param d", "@param d Vector"),
				("static void f(char *d, char n) { // Vector // Desired", "// Vector\n// Desired\nstatic void f(char *d, char n) {")
			)
		),
		(
			"cpp",
			"本体の開きの前の行の終わりのドキュメント",
			"void f(char n) /** D */\n{\n\tg();\n}\n",
			"/**\n *\n * @param n\n */\nvoid f(char n) { // D\n\tg();\n\treturn;\n}\n",
			((" // D", ""), ("// D", "// E"), (" // D\n\tg();", "\n\tg(); // D"), (" *\n * @param n", " * D\n * @param n"))
		),
		(
			"cpp",
			"異なる種別のコメントの前後",
			"int f(int n) {\n\tif(n > 1) { /* A */\n\t\t/* B */\n\t\treturn g(n); /* C */\n\t}\n\t/* D */\n\treturn 0; /* E */\n}\n",
			"/**\n *\n * @param n\n * @return\n */\nint f(int n) {\n\t// B\n\tif(n > 1) return g(n); // A // C\n\t// D\n\treturn 0; // E\n}\n",
			(
				("\t// B\n", ""),
				(" // A", ""),
				("// A // C", "// C // A"),
				("// B\n\tif(n > 1) return g(n); // A // C\n\t// D", "// D\n\tif(n > 1) return g(n); // A // C\n\t// B"),
				("\t// B\n\tif(n > 1) return g(n); // A", "\tif(n > 1) return g(n); // B // A"),
				(" // C\n\t// D\n\treturn 0; // E", "\n\t// D\n\treturn 0; // C // E"),
				("// C\n\t// D\n\treturn 0; // E", "// E\n\t// D\n\treturn 0; // C")
			)
		),
		(
			"c",
			"関数の外の文の異なる種別のコメントの前後",
			"if (n > 1) {  /* A */\n  /* B */\n  return g(n);\n}\n/* C */\nreturn 0;\n",
			"// B\nif(n > 1) return g(n); // A\n\n// C\nreturn 0;\n",
			(
				(" // A", ""),
				("// B\n", ""),
				("// B\nif(n > 1) return g(n); // A\n\n// C", "// C\nif(n > 1) return g(n); // A\n\n// B"),
				(" // A", " // A // B")
			)
		),
		(
			"cpp",
			"ファイルの項目の行頭の区切子",
			"/**\n  * @file           : alpha.c\n  * @brief : beta\n  */\nint a;\n",
			"/**\n * @file alpha.c\n * @brief beta\n */\nint a;\n",
			(
				("alpha.c", "alpa.c"),
				("@file alpha.c", "@file"),
				("@file", "@dir"),
				(" * @file alpha.c\n * @brief beta\n", " * @brief beta\n * @file alpha.c\n")
			)
		),
		(
			"cpp",
			"型のメンバーの後の前のメンバーのドキュメント",
			"struct S { int a; /*!< V */ };\n",
			"struct S {\n\tint a; /*!< V */\n};\n",
			(("/*!< V */", "// V"), ("/*!< V */", "/* V */"), (" /*!< V */", ""))
		),
		(
			"cpp",
			"全角スペースの後の積んだ記号",
			"int a; // 甲　// 乙\n",
			"int a; // 甲 // 乙\n",
			((" // 乙", ""), ("甲 // 乙", "乙 // 甲"), ("甲 // 乙", "甲 //乙"))
		),
		(
			"c",
			"行連結に為る本文を囲みへ変えた前のメンバーのドキュメント",
			"struct S {\n\tint a; ///< V\\. W\n\tint b;\n};\n",
			"struct S {\n\tint a; /**< V\\ */ ///< W\n\tint b;\n};\n",
			(("/**< V", "/* V"), ("/**< V", "/*!< V"), ("/**< V", "/** V"), ("///< W", "// W"), (" /**< V\\ */", ""))
		),
		(
			"cpp",
			"列挙子の後の前のメンバーのドキュメント",
			"enum E { A, /**< V */\n B };\n",
			"enum E {\n\tA, /**< V */\n\tB\n};\n",
			(("/**< V */", "// V"), ("/**< V */\n\tB", "\n\tB /**< V */"))
		),
		(
			"c",
			"行連結を持つマクロの定義の前の，マクロ名と比べる条件を持つ反復の行末コメント",
			"void k(void) {\n  for (u = o; u != NULL; u = u->n)\n    h(); /* A */\n}\n#define M 1 +  \\\n\t2\n",
			"/**\n *\n */\nvoid k() {\n\tfor(u = o; u != NULL; u = u->n) h(); // A\n\treturn;\n}\n\n#define M 1 + 2\n",
			(
				(" // A", ""),
				("// A", "// B"),
				(" h(); // A\n\treturn;", " h();\n\treturn; // A"),
				("u != NULL", "u == NULL"),
				("u != NULL", "u"),
				("1 + 2", "1 - 2")
			)
		),
		(
			"c",
			"単一の文だけを持つ反復の本体の開きの行末コメント",
			"int f(int n) {\n\tfor(;;) { /* A */\n\t\tif(n) return n; /* B */\n\t\telse g();\n\t}\n}\n",
			"/**\n *\n * @param n\n * @return\n */\nint f(int n) {\n\tfor(;;) { // A\n\t\tif(n) return n; // B\n\t\telse g();\n\t}\n}\n",
			(
				(" // A", ""),
				(" // A\n\t\tif(n) return n; // B", "\n\t\tif(n) return n; // A // B"),
				(" // A\n\t\tif(n) return n; // B", " // B\n\t\tif(n) return n; // A"),
				("int f(int n) {\n\tfor(;;) { // A", "int f(int n) { // A\n\tfor(;;) {")
			)
		)
	) for old, new in (("", ""), *changes)
)

# 定義の見えないマクロの修飾語を含む宣言を持つ定義のドキュメントの同期（整形仕様 5.2, 5.4, 8.4.8, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"修飾語のマクロを持つ定義の項目の" + label + "：" + (header + body).strip(),
		"/**\n  * @brief  Alpha.\n  * @note   Once.\n  * @param  b Beta.\n  * @retval None\n  */\n" + header + "\n{\n" + body + "}\n",
		"/**\n * " + "\n * ".join(items) + "\n */\n" + header + " {\n" + body + "\treturn;\n}\n",
		should_match,
		is_erroneous
	) for langs, is_erroneous, header, body in (
		(("c", "cpp"), True, "void f(int b)", "\t__IO uint32_t a = 0, c = 0;\n\tg(a, c);\n"),
		(("c", "cpp"), True, "void f(int b)", "\t*(__IO uint32_t *)A = (uint32_t)B;\n"),
		(("c", "cpp"), True, "void f(int b)", "\tu = sizeof(__IO uint32_t);\n"),
		(("c", "cpp"), False, "void f(int b)", "\tuint32_t __IO *p;\n\tg(p);\n"),
		(("c", "cpp"), True, "void f(__IO uint32_t *b)", "\tg(b);\n"),
		(("c", "cpp"), False, "void __weak f(int b)", "\tg(b);\n"),
		(("cpp",), True, "void f(LIFETIMEBOUND const S &b)", "\tg(b);\n"),
		(("cpp",), True, "void f(LIFETIMEBOUND const std::string &b)", "\tg(b);\n"),
		(("cpp",), True, "void f(LIFETIMEBOUND const std::vector<int> &b)", "\tg(b);\n"),
		(("cpp",), True, "void f(int b)", "\tfor(API const std::string &x : s) g(x);\n"),
		(("cpp",), True, "void f(int b)", "\tfor(API S x : s) g(x);\n")
	) for lang in langs for label, items, should_match in (
		("寄せ", ("@brief Alpha", "@param b Beta", "@retval None", "@note Once"), True),
		("脱落の拒否", ("@brief Alpha", "@param b Beta", "@retval None"), False),
		("順の入替えの拒否", ("@brief Alpha", "@retval None", "@param b Beta", "@note Once"), False),
		("説明の変更の拒否", ("@brief Alpha", "@param b Beta", "@retval None", "@note Twice"), False)
	)
)

# 適応で読むエラーの残る木の，宣言の位置のマクロの呼出の並び（整形仕様 5.2，5.4）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"余る修飾語を持つ仮引数の後の，宣言の位置のマクロの呼出の並び" + ("" if not old else "：" + old.strip() + " → " + new.strip() + " の拒否"),
		"namespace d {\nstruct R {\n    explicit R(LIFETIMEBOUND const S& s) {}\n};\ntemplate<typename T>\nvoid v(const T& x)\n{\n    o(x);\n}\nDEF(char)\nDEF(signed char)\n} // namespace d\n",
		"namespace d {\n\tstruct R {\n\t\t/**\n\t\t *\n\t\t * @param s\n\t\t */\n\t\texplicit R(LIFETIMEBOUND const S &s) {}\n\t};\n\n\t/**\n\t *\n\t * @param x\n\t */\n\ttemplate<typename T> void v(const T &x) {\n\t\to(x);\n\t\treturn;\n\t}\n\n\tDEF(char)\n\tDEF(signed char)\n} // namespace d\n"
		.replace(old, new),
		not old,
		True
	) for old, new in (
		("", ""),
		("\tDEF(char)\n", ""),
		("\tDEF(char)\n\tDEF(signed char)\n", "\tDEF(signed char)\n\tDEF(char)\n"),
		("DEF(signed char)", "DEF(signed)"),
		("LIFETIMEBOUND const", "const"),
		("\t\to(x);\n", ""),
		("\t}\n\n\tDEF(char)\n", "\t\tDEF(char)\n\t}\n\n")
	)
)

# 演算子の被演算子を囲む括弧の，型引数の並びの中での除去（整形仕様 6.4）と，前処理の行の引用の中のコメントの記号（整形仕様 5.2）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"型引数の `noexcept` の式の括弧：" + candidate,
		"void f() {\n\tx = g<" + source + ">(b);\n}\n",
		"/**\n *\n */\nvoid f() {\n\tx = g<" + candidate + ">(b);\n\treturn;\n}\n",
		should_match
	) for source, candidate, should_match in (
		("(noexcept(a))", "noexcept(a)", True),
		("noexcept(a)", "noexcept(a)", True),
		("(noexcept(a)), T", "noexcept(a), T", True),
		("(noexcept(a))", "noexcept(b)", False),
		("(noexcept(a))", "sizeof(a)", False),
		("(noexcept(a)), T", "T, noexcept(a)", False),
		("noexcept(h(a))", "noexcept(h(b))", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		"c",
		"前処理の行の引用の中の囲みの開始の後のコメント" + ("" if not old else "：" + old.strip() + " → " + new.strip() + " の拒否"),
		"#define GLOB \"src/*.c\"\n#/* After. */\n#if defined(__cplusplus)\nextern \"C\" {\n#endif\nint CALL api(int value);\n#if defined(__cplusplus)\n/* iota\n kappa */ }\n#endif\n",
		"#define GLOB \"src/*.c\"\n\n# // After\n\n#if defined(__cplusplus)\n\nextern \"C\" {\n\n#endif\n\nint CALL api(int value);\n\n#if defined(__cplusplus)\n\n/* iota\n * kappa */}\n\n#endif\n"
		.replace(old, new),
		not old,
		True
	) for old, new in
	(("", ""), ("/* iota\n * kappa */", ""), ("kappa", "kapp"), (" // After", ""), ("src/*.c", "src/*.h"), ("int value", "int"))
)

SELF_CHECK_PAIRS.extend(
	(
		lang,
		"前処理の指示の " + literal + " の後の文中のコメント" + ("" if not old else "：" + old + " → " + new + " の拒否"),
		"#define GLOB " + literal + "\nint alpha;\n/* iota */ int beta;\n",
		"#define GLOB " + literal + "\n\nint alpha;\n/* iota */ int beta;\n".replace(old, new),
		not old
	) for lang, literal in (("c", "\"src/*.c\""), ("c", "\"src//c\""), ("c", "'/*'"), ("cpp", "R\"(src/*.c)\"")) for old, new in
	(("", ""), ("/* iota */ ", ""), ("iota", "iot"), ("beta", "alpha"))
)

# 本体の無い `declare module` の終端の補完（整形仕様 6.2）と，文字列の途中の行から始まるヒアドキュメントの本文（整形仕様 5.6）の正誤対
SELF_CHECK_PAIRS.extend(
	("typescript", "宣言の終端と空文：" + candidate, source, candidate, should_match) for source, candidate, should_match in (
		("declare module \"alpha\"\nbeta()\n", "declare module \"alpha\";\n\nbeta();\n", True),
		("export declare module \"alpha\" /* gamma\n */ beta()\n", "export declare module \"alpha\" /* gamma\n */;\n\nbeta();\n", True),
		("declare module \"alpha\"\nbeta()\n", "declare module \"alpha\";\n;\nbeta();\n", False),
		("declare module \"alpha\"\nbeta()\n", "declare module \"beta\";\n\nbeta();\n", False),
		("class Alpha {}\nbeta()\n", "class Alpha {}\n;\nbeta();\n", False),
		("switch(alpha) {\ncase 1:\n\tbeta()\n}\n", "switch(alpha) {\ncase 1:\n\tbeta();\n}\n", True),
		("switch(alpha) {\ncase 1:\n\tbeta()\n}\n", "switch(alpha) {\ncase 1:\n\tbeta();\n\t;\n}\n", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		"ruby",
		"文字列の途中の行から始まる本文" + ("" if not old else "：" + old + " → " + new + " の拒否"),
		"alpha = [<<~A,<<~B,'beta\n\t#{ gamma } \"\\n\nA\n\tdelta\nB\nepsilon']\n",
		"alpha = [<<~A, <<~B, \"beta\n\t#{gamma} \"\\n\nA\n\tdelta\nB\nepsilon\"]\n".replace(old, new),
		not old
	) for old, new in (
		("", ""),
		("beta", "bet"),
		("epsilon", "epsilo"),
		("gamma", "beta"),
		("\\n", "\\t"),
		("\tdelta", "\tdelt"),
		("\t#{gamma} \"\\n\nA\n\tdelta\n", "\tdelta\nA\n\t#{gamma} \"\\n\n")
	)
)

# １６進のエスケープを終える空白を名前の字と読まず，名前の途中の空白と，終える空白だけで分けたセレクターを区別する正誤対（CSS Syntax の「エスケープしたコードポイントの消費」，整形仕様 5.3.3）
SELF_CHECK_PAIRS.extend(
	(lang, "エスケープで終わる名前：" + repr(source) + " → " + repr(candidate), source, candidate, should_preserve) for lang in
	("css", "scss") for source, candidate, should_preserve in (
		("a{\\61/* c */:d;}\n", "a {\n\t\\61 /* c */: d;\n}\n", True),
		("a{\\61/* c */:d;}\n", "a {\n\t\\62 /* c */: d;\n}\n", False),
		("a{\\61/* c */:d;}\n", "a {\n\t\\61 : d;\n}\n", False),
		("a{\\61 b:d;}\n", "a {\n\t\\61 b: d;\n}\n", True),
		("a{\\61 b:d;}\n", "a {\n\t\\61b: d;\n}\n", False),
		("\\61/* c */ .b{d:e;}\n", "\\61  /* c */ .b {\n\td: e;\n}\n", True),
		("\\61/* c */ .b{d:e;}\n", "/* c */ \\61 .b {\n\td: e;\n}\n", False),
		("\\61/* c */ .b{d:e;}\n", "\\61  .b {\n\td: e;\n}\n", False),
		("\\61  .b{d:e;}\n", "\\61  .b {\n\td: e;\n}\n", True),
		("\\61  .b{d:e;}\n", "\\61 .b {\n\td: e;\n}\n", False),
		("\\61 .b{d:e;}\n", "\\61  .b {\n\td: e;\n}\n", False)
	)
)

# 空白を伴うコメントが分けるセレクターを子孫結合子と読む事（整形仕様 5.3.3）の正誤対
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"`" + left + " /* c */" + right + "` の" + label,
		"x{" + left + " /* c */" + right + "{k:l;}}\n",
		"x {\n\t" + candidate + " {\n\t\tk: l;\n\t}\n}\n",
		should_preserve
	) for left, right in
	(("a", "&"), ("&", "&"), (".a", ".b"), ("a", ":hover"), ("a", "::before"), ("#a", "[x]"), (".a", "#b")) for lang in
	("css", "scss") for label, candidate, should_preserve in (
		("コメントの後の空白の補完", left + " /* c */ " + right, True),
		("コメントの前の空白の除去", left + "/* c */" + right, lang == "scss"),
		("コメントの脱落", left + " " + right, False),
		("子結合子への変更", left + " > /* c */ " + right, False),
		("前後の入替", right + " /* c */ " + left, left == right)
	)
)

# 名前が `url` のミックスインの引数を引用符の無い URL と読まず，URL の本文は変えない事の正誤対（整形仕様 5.6）
SELF_CHECK_PAIRS.extend(
	(
		"scss",
		"名前が `url` のミックスイン：" + repr(old) + " → " + repr(new),
		"@mixin url($a,$b:0){c:$a $b;}\n.d{@include url(1px,2px);@include e(url(f,g));}\n",
		"@mixin url($a, $b: 0) {\n\tc: $a $b;\n}\n\n.d {\n\t@include url(1px, 2px);\n\t@include e(url(f,g));\n}\n".replace(old, new),
		not old
	) for old, new in
	(("", ""), ("1px, 2px", "2px, 1px"), ("1px, 2px", "1px"), ("$b: 0", "$b"), ("$b: 0", "$b: 1"), ("url(f,g)", "url(f, g)"))
)

# 古典スクリプトの，非同期でない関数の中と関数の外の `await` と，生成関数でない関数の中の `yield` を名前と読む事の正誤対（整形仕様 3.1）
SELF_CHECK_PAIRS.extend(
	(
		"typescript",
		"名前の `await` と `yield`：" + repr(old) + " → " + repr(new),
		"function a() {\nawait\nb();\n}\nawait\nb();\nasync function c() {\nawait\nb();\n}\nfunction d() {\nyield\nin e;\n}\n",
		"/**\n *\n */\nfunction a() {\n\tawait;\n\tb();\n\treturn;\n}\n\nawait;\nb();\n\n/**\n *\n */\nasync function c() {\n\tawait b();\n\treturn;\n}\n\n/**\n *\n */\nfunction d() {\n\tyield in e;\n\treturn;\n}\n"
		.replace(old, new),
		not old
	) for old, new in (
		("", ""),
		("\tawait;\n\tb();", "\tb();"),
		("\tawait;\n\tb();", "\tawait(b());"),
		("\tawait b();", "\tb();"),
		("}\n\nawait;\nb();", "}\n\nb();\nawait;"),
		("yield in e", "await in e"),
		("yield in e", "yield in b")
	)
)

# 入力に在る説明の無い項目の行コメントと，前の定義へ補完で加えた同じ項目の正誤対（整形仕様 8.4.2，8.5.4）
SELF_CHECK_PAIRS.extend(
	(
		"ruby",
		"補完で加えた項目と同じ本文の入力の項目：" + repr(old) + " → " + repr(new),
		"def f\n  a\nend\n\n#\n# @return\ndef g = b\n\nputs 1\n",
		"#\n# @return\ndef f\n\treturn a\nend\n\n#\n# @return\ndef g = b\n\nputs 1\n".replace(old, new),
		not old
	) for old, new in (("", ""), ("#\n# @return\ndef g = b\n", "def g = b\n\n# @return\n"))
)

# `:` を含む名前を逆引用符で囲む Swift の仮引数の項目の正誤対（整形仕様 8.4.2）
SELF_CHECK_PAIRS.extend(
	(
		"swift",
		"`:` を含む仮引数名の項目：" + repr(old) + " → " + repr(new),
		"/**\n * 保つ\n * - Parameters:\n *   - `a:b`: 値\n */\nfunc f(`a:b`: Int, `c:d`: Int) {}\n",
		"/**\n * 保つ\n * - Parameter `a:b`: 値\n * - Parameter `c:d`:\n */\nfunc f(`a:b`: Int, `c:d`: Int) {}\n".replace(old, new),
		not old
	) for old, new in (("", ""), ("`a:b`: 値", "`a:c`: 値"))
)

# 複数行の生文字列の本文の `"#` で閉じない Swift のトークンの正誤対（整形仕様 5.2）
SELF_CHECK_PAIRS.extend(
	(
		"swift",
		"本文に `\"#` を持つ複数行の生文字列：" + repr(old) + " → " + repr(new),
		"let a = #\"\"\"\np \"# +/* q\n\"\"\"#\nf(b + /* \"\"\" */1, \"c +/* d\")\nlet e = ##\"\"\"\n\"# \"## r\n\"\"\"##\nlet g = b + /* #\" */2\n",
		"let a = #\"\"\"\np \"# +/* q\n\"\"\"#\n\nf(b + /* \"\"\" */ 1, \"c +/* d\")\n\nlet e = ##\"\"\"\n\"# \"## r\n\"\"\"##\nlet g = b + /* #\" */ 2\n"
		.replace(old, new),
		not old
	) for old, new in (("", ""), ("\"# +/* q", "\"# + /* q"), ("/* #\" */ 2", "/* # */ 2"))
)

# 条文が並替・統合を求める為に入力の儘を受理せず，拒否の対だけを持つ入力の，拒否の候補のエラーだけを戻した候補の受理の対
SELF_CHECK_PAIRS.extend(
	[
		(key, "誤りを戻した候補：" + name, source, candidate.replace(old, new), True) for lang, label, old, new in (
			("javascript", "関数の説明へ統合する通常コメントの脱落", " * Doc\n", " * Doc\n * extra\n"),
			(
				"cpp",
				"コード例の中と為る行を，次の関数のドキュメントへ移した候補",
				" * ...\n */\nvoid f() {}\n/**\n * ; beta",
				" * ; beta\n * ...\n */\nvoid f() {}\n/**\n *"
			),
			("c", "関数の定義の仮引数の説明の同期の欠落", "b B\n * @param a A", "a A\n * @param b B"),
			("java", "例外の同義タグの説明の改変", "IllegalStateException", "IllegalArgumentException"),
			("java", "宣言のドキュメントの例外の同義タグを揃えない", "@exception", "@throws"),
			("java", "同期する定義のドキュメントの例外の同義タグを揃えない", "@exception", "@throws"),
			("java", "定義のドキュメントへ統合したアノテーションの行コメントの脱落", "the item\n", "the item\n\t * @Pre(\"x\")\n"),
			("javascript", "揃える同義タグ（returns）を揃えない", "@returns", "@return"),
			("javascript", "分けた宣言の値の関数の中の定義の説明の改変", "label", "name"),
			("javascript", "メンバーの説明を持つ値の関数の中のタグの説明の改変", "label", "name"),
			(
				"php",
				"可変変数の名前の項目を同じ名前の仮引数の項目と読む寄せ",
				"int $$beta Box\n * @param int $count Size",
				"$beta\n * @param int $count Size\n * @param int $$beta Box"
			),
			("php", "空の本体の関数の定義を１行へ潰し，独立コメントを除いた候補", " function f() {} ", "\n/**\n * k\n */\nfunction f() {}\n"),
			(
				"cpp",
				"定義のドキュメントを通常コメントへ変え纏めを避けた候補",
				"/* plain alpha */\n/* gamma text */\n/**\n",
				"/*! plain alpha */\n/*! gamma text */\n/**\n"
			),
			("cpp", "節を始める Doxygen のコマンドの行を説明の前に残した候補（整形仕様 8.4.4）", "\\note alpha\n * Beta", "\\note alpha\n */\n/**\n * Beta"),
			("cpp", "括弧の中に改行を持つ行末の囲みの後の，メンバーのドキュメントの記号の変更", "// 丙", "//!< 丙"),
			("c", "項目の後の概要の寄せの欠落", "@note a\n * @brief b", "@brief b\n * @note a"),
			("cpp", "項目の後の概要の寄せの欠落", "@note a\n * @brief b", "@brief b\n * @note a"),
			("c", "纏めたドキュメントの節を始めるタグの後の概要の前置の欠落", "b\n * @defgroup Beta\n * @brief a", "@defgroup Beta\n * @brief a\n */\n/**\n * b"),
			("cpp", "纏めたドキュメントの節を始めるタグの後の概要の前置の欠落", "b\n * @defgroup Beta\n * @brief a", "@defgroup Beta\n * @brief a\n */\n/**\n * b"),
			(
				"rust",
				"失敗の条件の見出を戻値の見出の前に残した候補（整形仕様 8.4.9）",
				"# Panics\n * 壊れる\n * # Returns\n * 戻す",
				"# Returns\n * 戻す\n * # Panics\n * 壊れる"
			),
			("swift", "表に無い一覧の語の項目の語を変えた候補", "Warning", "Note"),
			("go", "定数の宣言の分割：閉じの前のコメントの間の宣言への移動", "/* a */ g = 2\n)\n\nconst (\n\t", "g = 2\n)\n\nconst (\n\t/* a */ "),
			("ruby", "ヒアドキュメントの後の空文の行の行末コメントを前の文の行末へ移した候補", " # k\nx(<<~E)", "\nx(<<~E) # k")
		) for key, name, source, candidate, *_ in SELF_CHECK_PAIRS if (key, name) == (lang, label)
	]
)

# スタイルシートの未知のアット規則の条件のトークンと，エラーを持つスタイルシートのコメントの正誤対（整形仕様 5.3.1，5.4）
SELF_CHECK_PAIRS.extend(
	("html", label, source, candidate, should_preserve, is_erroneous) for label, source, candidate, should_preserve, is_erroneous in
	(
		(
			"未知の規則の条件の保持",
			"<style>@custom-variant alpha (&:is(.beta *));</style>",
			"<style>\n\t@custom-variant alpha (&:is(.beta *));\n</style>\n",
			True,
			False
		),
		(
			"未知の規則の条件の変更",
			"<style>@custom-variant alpha (&:is(.beta *));</style>",
			"<style>@custom-variant alpha (&: is(.beta *));</style>",
			False,
			False
		),
		(
			"誤りを持つスタイルシートのコメントの脱落",
			"<style>.alpha ! beta {color:red;}\n// gamma\n.delta {color:red;}</style>",
			"<style>.alpha ! beta {color:red;}\n.delta {color:red;}</style>",
			False,
			True
		)
	)
)

# 通常コメントへ変えるドキュメントと，同じ本文の通常コメントの正誤対（整形仕様 8.4.3，8.5.4）
SELF_CHECK_PAIRS.extend(
	(
		"javascript",
		"通常コメントへ変えるドキュメントと同じ本文の通常コメント：" + repr(old) + " → " + repr(new),
		"function f() {\n\t/**\n\t * Alpha\n\t * @param b\n\t */\n\tconst g = (b) => b;\n\t// @param b\n\tg(1);\n}\n",
		"function f() {\n\t// Alpha\n\t// @param b\n\tconst g = (b) => b;\n\t// @param b\n\tg(1);\n}\n".replace(old, new),
		not old
	) for old, new in (("", ""), ("// @param b\n\tconst", "const"), ("// @param b\n\tg", "g"))
)

# 文毎に分けたコメントタグを隙間無く並べる候補の正誤対（整形仕様 5.6, 8.5.2, 8.5.5）
SELF_CHECK_PAIRS.extend(
	("erb", "コメントタグの文区切：" + repr(source) + " → " + repr(candidate), source, candidate, should_preserve) for source, pairs in (
		(
			"<%# One. Two. %>x\n",
			(
				("<%# One %><%# Two %>x\n", True),
				("<%# One %><%# Too %>x\n", False),
				("<%# One %>x\n", False),
				("<%# Two %><%# One %>x\n", False),
				("<%# One %> <%# Two %>x\n", False),
				("<%# One %>\n<%# Two %>x\n", False),
				("<%# One %>x<%# Two %>\n", False),
				("<%# One %><%# %><%# Two %>x\n", False),
				("<%# One %><%# Two %><%# Two %>x\n", False)
			)
		),
		# `<%-` を持つテンプレートは，`-%>` を終了の区切とする変換だけが読む
		(
			"<%- if a %><%# One. Two. %>x<%- end %>\n",
			(("<%- if a %><%# One %><%# Two %>x<%- end %>\n", True), ("<%- if a %><%# One -%><%# Two %>x<%- end %>\n", False))
		),
		("<%# One. Two. %>xy\n", (("<%# One %><%# Two %>xy\n", True), ("<%# One %>x<%# Two %>y\n", False))),
		("<%# One. Two. %><%# %>x\n", (("<%# One %><%# Two %><%# %>x\n", True), ("<%# One %><%# %><%# Two %>x\n", False))),
		("<%# 甲. (a) %><%# (b) %>x\n", (("<%# 甲 %><%# （a） %><%# (b) %>x\n", True), ("<%# 甲 %><%# （a） %><%# （b） %>x\n", False))),
		("<%# One. Two. %><%# Three %>x\n", (("<%# One %><%# Two %><%# Three %>x\n", True), ("<%# One %><%# Two. Three %>x\n", False))),
		("<%# One %><%# Two %>x\n", (("<%# One. Two %>x\n", False),)),
		("<%# a\nb %>x\n", (("<%# a\n * b %>x\n", True), ("<%# a %><%# b %>x\n", False))),
		# Action View は，１つのコメントタグだけの行の改行を除く
		(
			"<%# One. Two. %>\n<%= f do |b| %>\ny\n<% end %>\n",
			(
				("<%# One\n * Two %>\n<%= f do |b| %>\ny\n<% end %>\n", True),
				("<%# One %><%# Two %>\n<%= f do |b| %>\ny\n<% end %>\n", False)
			)
		)
	) for candidate, should_preserve in pairs
)

# 値を１つだけ渡す `clone` の呼出の形と，被演算子の形の正誤対（PHP マニュアルの「clone」，規約 2.1）
SELF_CHECK_PAIRS.extend(
	(
		"php",
		"`clone` の呼出の形：" + before + " → " + after,
		f"<?php\n$a = {before};\n",
		f"<?php\n$a = {after};\n",
		should_preserve
	) for before, after, should_preserve in (
		("clone($b,)", "clone $b", True),
		("clone($b,)", "clone $c", False),
		("clone($b ?? $c,)", "clone ($b ?? $c)", True),
		("clone($b ?? $c,)", "clone $b ?? $c", False),
		("clone(...$b,)", "clone(...$b)", True),
		("clone(...$b,)", "clone $b", False),
		("clone(object: $b,)", "clone $b", False),
		("clone($b, $c)", "clone $b", False)
	)
)

# コンパイラー制御文に付いたドキュメントの記法の正誤対（Swift の言語参照の「Compiler Control Statements」，整形仕様 8.1.2）
SELF_CHECK_PAIRS.extend(
	(
		"swift",
		"コンパイラー制御文に付いたドキュメントの記法：" + repr(before) + " → " + repr(after),
		before.replace("@", "#if A\nimport B\n#endif"),
		after.replace("@", "#if A\nimport B\n#endif"),
		should_preserve
	) for before, after, should_preserve in (
		("/** x */\n@\n", "// x\n@\n", True),
		("/** x */\n@\n", "// y\n@\n", False),
		("/** x */\n@\n", "@\n// x\n", False),
		("/** x */\n@\n", "@\n", False),
		("/// x\n@\n", "// x\n@\n", True),
		("// x\n@\n", "/** x */\n@\n", False),
		("/** x */\nimport C\n@\n", "// x\nimport C\n@\n", False),
		("struct S {\n\t/** x */\n\t@\n}\n", "struct S {\n\t// x\n\t@\n}\n", True),
		("struct S {\n\t/** x */\n\t@\n}\n", "struct S {\n\t// y\n\t@\n}\n", False),
		("struct S {\n\t/** x */\n\t@\n}\n", "struct S {\n\t@\n\t// x\n}\n", False),
		("enum S {\n\t/** x */\n\t#warning(\"a\")\n\tcase b\n}\n", "enum S {\n\t// x\n\t#warning(\"a\")\n\tcase b\n}\n", True),
		("enum S {\n\t#warning(\"a\")\n\t/** x */\n\tcase b\n}\n", "enum S {\n\t#warning(\"a\")\n\t// x\n\tcase b\n}\n", False),
		*(
			(
				f"struct S {{\n\t#if A\n\t/** x */\n\t{member}\n\t#endif\n}}\n",
				f"struct S {{\n\t#if A\n\t// x\n\t{member}\n\t#endif\n}}\n",
				False
			) for member in ("var b = 1", "func b() {}")
		)
	)
)

# 前置のアノテーション・ラベルを持つ単一文の本体の波括弧の正誤対（Kotlin の文法の `controlStructureBody` と `statement`，整形仕様 6.5.1）
SELF_CHECK_PAIRS.extend(
	(
		"kotlin",
		"前置を持つ単一文の本体の波括弧：" + before + " → " + repr(after),
		f"fun f() {{\n\t{before}\n\tg()\n}}\n",
		f"fun f() {{\n\t{after}\n\tg()\n}}\n",
		should_preserve
	) for before, after, should_preserve in (
		("if(a) { @S(1) (x as String).length } else { l@ n = 1 }", "if(a) @S(1) (x as String).length\n\telse l@ n = 1", True),
		("if(a) { @S(1) (x as String).length }", "if(a) (x as String).length", False),
		("if(a) { @S(1) (x as String).length }", "if(a) @S(2) (x as String).length", False),
		("if(a) { @S(1) h(); i() }", "if(a) @S(1) h()\n\ti()", False),
		("if(a) { h(); @S(1) i() }", "if(a) @S(1) h()\n\ti()", False),
		("do { l@ n = 2 } while(b)", "do l@ n = 2\n\twhile(b)", True),
		("do { l@ n = 2 } while(b)", "do m@ n = 2\n\twhile(b)", False),
		("do { @S(1) l@ if(b) h() } while(b)", "do @S(1) l@ if(b) h()\n\twhile(b)", True),
		("do { @S(1) l@ if(b) h() } while(b)", "do l@ @S(1) if(b) h()\n\twhile(b)", False),
		("if(a) @S(1) @T(2) l@ if(b) h() else i()", "if(a) {\n\t\t@S(1) @T(2) l@ if(b) h()\n\t\telse i()\n\t}", True),
		("if(a) @S(1) @T(2) l@ if(b) h() else i()", "if(a) {\n\t\t@S(1) @T(2) l@ if(b) h()\n\t} else i()", False),
		("if(a) { l@ val n = 1 }", "if(a) l@ val n = 1", False)
	)
)

# ERB の変換したプログラムの，独りの行の `__END__` の後のデータの正誤対（整形仕様 3.1，5.6）
SELF_CHECK_PAIRS.extend(
	("erb", "プログラムの終わりの後のデータ：" + repr(before) + " → " + repr(after), before, after, should_preserve) for before,
	after,
	should_preserve in (
		("<%\ny  = \"%%>%%>\"\n__END__\n)  z %>c<%#  v  %>\n", "<%\ny = \"%%>%%>\"\n\n__END__\n)  z %>c<%#  v  %>\n", True),
		("<%\ny  = \"%%>%%>\"\n__END__\n)  z %>c<%#  v  %>\n", "<%\ny = \"%%>%%>\"\n\n__END__\n) z %>c<%#  v  %>\n", False),
		("<%\ny  = \"%%>%%>\"\n__END__\n)  z %>c<%#  v  %>\n", "<%\ny = \"%%>%%>\"\n\n__END__\n)  z %>c<%# v %>\n", False),
		("<%\r\ny  = 1\r\n__END__\r\n)  z %>c", "<%\r\ny = 1\r\n\r\n__END__\r\n)  z %>c", True),
		("<% x  = 1\n%><%__END__\n)  z %>c", "<% x = 1\n%><%__END__\n)  z %>c", True),
		("<%\nx  = <<A\n__END__\nA\ny  = 1 %>\n", "<%\nx = <<A\n__END__\nA\ny = 1 %>\n", True),
		("<% if a  %>\n<%__END__\n%><% end  %>\n", "<% if a %>\n<% __END__ %><% end %>\n", True),
		("% x = %w(\n%__END__\n% b)\n% if x\n<% end  %>\n", "% x = %w(\n%__END__\n% b)\n% if x\n<% end %>\n", True),
		("<%\nx  = 1\n__END__ %>c\n", "<%\nx = 1\n\n(__END__)\n%>c\n", True),
		("% x  = 1\n%__END__\n% )  z\n", "% x  = 1\n%__END__\n% )  z\n", True),
		("% if x\n<% end  %>c\n% y\n%__END__\n% )  z\n", "% if x\n<% end %>c\n% y\n%__END__\n% )  z\n", True),
		("% if x\n<% end  %>c\n% y\n%__END__\n% )  z\n", "% if x\n<% end %>c\n% y\n%__END__\n% ) z\n", False)
	)
)

# 前置のアノテーション・ラベルが掛かる範囲の正誤対（Kotlin の文法の `statement`・`unaryPrefix`・`annotation`，整形仕様 2.1，2.4，6.4.1，6.4.7）
# 同じ行の前置は後の前置・後置の式の単位に，文の先頭のアノテーションの連なりの後の改行は後の文の全体に掛かる
# 実引数の無いアノテーションは，後の `(`（`val`・`var` で始まる分解の宣言の物を除く）を実引数，後の `!` を型の一部と読む
SELF_CHECK_PAIRS.extend(
	(
		"kotlin",
		"前置が掛かる範囲：" + repr(before) + " → " + repr(after),
		f"fun f() {{\n\t{before}\n\tg()\n}}\n",
		f"fun f() {{\n\t{after}\n\tg()\n}}\n",
		should_preserve
	) for before, after, should_preserve in (
		("@S(1)\n\t(n + 1)", "@S(1) (n + 1)", True),
		("@S(1) @T(2)\n\t(n * 2) + 1", "@S(1) @T(2)\n\tn * 2 + 1", True),
		("@S(1)\n\t@T(2) n + 1", "@S(1) @T(2) n + 1", True),
		("@S(1)\n\th()", "@S(1) h()", True),
		("@S(1)\n\tl@ (n + 1)", "@S(1) l@ (n + 1)", True),
		("l@ @S(1)\n\tn + 1", "l@ @S(1) n + 1", True),
		("(@S(1)\n\tn + 1)", "@S(1) n + 1", True),
		("(@S(1) @T(2) n)", "@S(1) @T(2) n", True),
		("val v = @S(1)\n\tn + 1", "val v = @S(1) n + 1", True),
		("if(a) @S(1)\n\tn + 1", "if(a) {\n\t\t@S(1)\n\t\tn + 1\n\t}", True),
		("@S(1) (n) + 1", "@S(1) n + 1", True),
		("@[A] (n)", "@[A] n", True),
		("l@ (fun() {})", "l@ fun() {}", True),
		("@A() @B()\n\t(n + 1)", "@A @B() (n + 1)", True),
		("@A()\n\tn + 1", "@A\n\tn + 1", True),
		("@[A() B(1) C D()] (n + 1)", "@[A B(1) C D] (n + 1)", True),
		("val p: @A() (Int) -> Unit = q", "val p: @A (Int) -> Unit = q", True),
		("class D @A() constructor(n: Int)", "class D @A constructor(n: Int)", True),
		("@A() (val e, val i) = x", "@A (val e, val i) = x", True),
		("@A() (var e, val i) = x", "@A (var e, val i) = x", True),
		("@S(1)\n\tn + 1", "@S(1) n + 1", False),
		("@S(1)\r\tn + 1", "@S(1) n + 1", False),
		("@S(1)\n\t/* c */ n + 1", "@S(1) /* c */ n + 1", False),
		("@S(1)\n\t\"a\" + n", "@S(1) \"a\" + n", False),
		("@S(1)\n\tm = 1", "@S(1) m = 1", False),
		("@S(1)\n\tl@ n + 1", "@S(1) l@ n + 1", False),
		("@S(1)\n\tl@ (n * 2) + 1", "@S(1)\n\tl@ n * 2 + 1", False),
		("h()\n\t@S(1)\n\tl@ (n * 2) + 1", "h()\n\t@S(1)\n\tl@ n * 2 + 1", False),
		("@S(1) /* a\n\tb */ n + 1", "@S(1) /* a\n\tb */\n\tn + 1", False),
		("if(a) @S(1)\n\tn + 1", "if(a) @S(1) n + 1", False),
		("val v = @S(1) (n + 1)", "val v = @S(1) n + 1", False),
		("@S(1) ((n + 1))", "@S(1) n + 1", False),
		("@S(1) (n * 2) + 1", "@S(1) n * 2 + 1", False),
		("@S(1) (n * 2) + 1", "@S(1) (n * 2 + 1)", False),
		("@S(1) (@T(2) n + 1)", "@S(1) @T(2) n + 1", False),
		("@S(1) (fun() {})", "@S(1) fun() {}", False),
		("l@ (n + 1)", "l@ n + 1", False),
		("l@ (n + 1)", "k@ (n + 1)", False),
		("@A() (n)", "@A (n)", False),
		("h { @A() (n + 1) }", "h { @A (n + 1) }", False),
		("@A()\n\t(n)", "@A\n\t(n)", False),
		("h(@A() /* c */ (n))", "h(@A /* c */ (n))", False),
		("val v = @A() !a", "val v = @A !a", False),
		("@A()\n\t(!a) && b", "@A\n\t(!a) && b", False),
		("for(@A() (b, c) in x) h()", "for(@A (b, c) in x) h()", False),
		*(
			(f"@S(1) (n {operator} m)", f"@S(1) n {operator} m", False) for operator in
			("*", "..", "to", "?:", "as", "is", "<", "==", "&&", "||")
		)
	)
)

# 文を直に持つファイルの，アノテーションの後の改行の正誤対（Kotlin の文法の `script`，整形仕様 2.1）
SELF_CHECK_PAIRS.append(("kotlin", "ファイルの直下の前置が掛かる範囲", "@S(1)\nn + 1\n", "@S(1) n + 1\n", False))
# 後のコードの無いアノテーションを持つ，書きかけの入力の受理（整形仕様 5.4）
SELF_CHECK_PAIRS.append(("kotlin", "後のコードの無いアノテーション", "fun f() {}\n@A\n", "fun f() {}\n@A\n", True, True))

# 括弧で始まる文の前の文中コメントの正誤対（整形仕様 8.1.1，8.5.3）
SELF_CHECK_PAIRS.extend(
	(
		"kotlin",
		"括弧で始まる文の前のコメント：" + repr(before) + " → " + repr(after),
		f"fun f() {{\n\t{before}\n\tg()\n}}\n",
		f"fun f() {{\n\t{after}\n\tg()\n}}\n",
		should_preserve
	) for before, after, should_preserve in (
		("h()\n\t/* c */ (n)", "h()\n\t/* c */ (n)", True),
		("@S(1) /* c */ (n)", "@S(1) /* c */ (n)", True),
		("l@ /* c */ (n)", "l@ /* c */ (n)", True),
		("h()\n\t/* c */ (n + 1)", "h()\n\t(/* c */ n + 1)", False),
		("@S(1) /* c */ (n)", "@S(1) (/* c */ n)", False)
	)
)

# 反復の見出の区切に接するコメントの正誤対（整形仕様 6.2, 8.2, 8.5.3）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"反復の見出のコメント：" + repr(before) + " → " + repr(after),
		opener + before + closer,
		opener + after + closer,
		should_preserve
	) for lang, opener, closer in (
		("c", "void f() {\n\t", "\n}\n"),
		("csharp", "class A {\n\tvoid f() {\n\t\t", "\n\t}\n}\n"),
		("java", "class A {\n\tvoid f() {\n\t\t", "\n\t}\n}\n"),
		("javascript", "function f() {\n\t", "\n}\n"),
		("php", "<?php\n", "\n")
	) for before, after, should_preserve in (
		("for(/* a */;/* b */;/* c */) g();", "while(true /* a */ /* b */ /* c */) g();", True),
		("for /* a */ (;/* b */true;/* c */) g();", "while /* a */ (/* b */ true /* c */) g();", True),
		("for(/* a */;/* b */;) g();", "while(true /* b */ /* a */) g();", False),
		("for(/* a */;;) g();", "while(/* a */ true) g();", False),
		("for /* a */ (;/* b */true;/* c */) g();", "while /* a */ (true /* b */ /* c */) g();", False),
		("for(; // a\n;) g();", "while(true) g(); // a", True),
		("for(; // a\n;) g();", "while(true) g();\n// a", False),
		("for(;/* a */;++i) g();", "for(; /* a */; ++i) g();", True),
		("for(/* a */;;/* b */) g();", "while(\n\t\t/* a */ /* b */ true\n\t) g();", True),
		("for(;true;/* a */) g();", "while(\n\t\t/* a */ true\n\t) g();", True),
		("while(true /* a */) g();", "while(\n\t\t/* a */ true\n\t) g();", True),
		("while(true /* a */) g();", "while(\n\t\ttrue\n\t) /* a */ g();", False)
	)[:12 if lang == "c" else 2]
)

# PHP の代替構文の，単一の文だけを持つ無条件の反復の正誤対（整形仕様 6.2）
SELF_CHECK_PAIRS.extend(
	(
		"php",
		"無条件の反復の代替構文：" + repr(before) + " → " + repr(after),
		"<?php\n" + before + "\ng();\n",
		"<?php\n" + after + "\ng();\n",
		should_preserve
	) for before, after, should_preserve in (
		("for(;;): f();\n// a\nendfor;", "while(true) f();\n// a", True),
		("for(;;): f(); endfor;", "while(true) f(1);", False),
		("for(;;): f(); h(); endfor;", "while(true) f();\nh();", False)
	)
)

# 除く括弧の外と中から同じ位置へ移る文中のコメントの順の正誤対（整形仕様 8.2）
SELF_CHECK_PAIRS.extend(
	(
		"java",
		"同じ位置へ移る文中のコメントの順：" + after,
		"class A {\n\tvoid f() {\n\t\tx = (/* a */ (/* b */ y));\n\t}\n}\n",
		"class A {\n\tvoid f() {\n\t\tx = " + after + ";\n\t}\n}\n",
		should_preserve
	) for after, should_preserve in (("/* a */ /* b */ y", True), ("/* b */ /* a */ y", False))
)

# コメントと文字列の本文の NUL の正誤対（整形仕様 5.1.1，2.3）
SELF_CHECK_PAIRS.extend(
	("kotlin", "本文の NUL：" + repr(before) + " → " + repr(after), before, after, should_preserve) for before,
	after,
	should_preserve in (
		("val a=2 // c\0d\n", "val a = 2 // c\0d\n", True),
		("val a=2 // c\0d\n", "val a = 2 // c\0e\n", False),
		("val a=2 // c\0d\n", "val a = 2 // cd\n", False),
		("val a=2 // c\0d\n", "val a = 2 // c\ue000d\n", False),
		("val a=2 // c\0d\n", "val a = 2 // c\ue000\ue002d\n", False),
		("/* c\0d */\nval a=2\n", "// c\0d\nval a = 2\n", True),
		("val a=\"b\0c\"\n", "val a = \"b\0c\"\n", True),
		("val a=\"b\0c\"\n", "val a = \"bc\"\n", False)
	)
)

# コメントに密着する符号の，コメントが終えた前の値と別のトークンの読みの正誤対（整形仕様 5.3.3，トークン間空白仕様 3.3）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"コメントに密着する符号：" + before + " → " + after,
		"a{b:" + before + ";}",
		"a {\n\tb: " + after + ";\n}\n",
		should_preserve
	) for lang, before, after, should_preserve in (
		("css", "\\61 /**/- c", "\\61  - c", True),
		("css", "\\61 /**/- c", "\\61 -c", False),
		("css", "\\61 /**/- c", "\\61 - c", False),
		("css", "c/* d */-2px", "c /* d */ -2px", True),
		("css", "c/* d */-2px", "c /* d */ - 2px", False),
		("css", "c/**/-2px", "c-2px", False),
		("css", "7/* d */% 4", "7 /* d */ % 4", True),
		("css", "7/**/% 4", "7% 4", False),
		("css", "calc(c/**/- 2px)", "calc(c - 2px)", False),
		("scss", "\\61 /**/- c", "\\61  - c", True),
		("scss", "\\61 /**/- c", "\\61 -c", False),
		("scss", "c/* 注 */-2", "c /* 注 */ - 2", True),
		("scss", "c/* 注 */-2", "c /* 注 */ -2", False),
		("scss", "c/* d */-$e", "c /* d */ - $e", True),
		("scss", "c/* d */-$e", "c /* d */ -$e", False),
		("scss", "c/* d */-(1 + 2)", "c /* d */ - (1 + 2)", True),
		("scss", "c/* d */-(1 + 2)", "c /* d */ -(1 + 2)", False),
		("scss", "c/**/-e", "c -e", True),
		("scss", "c/**/-e", "c - e", False),
		("scss", "c/* d */-#{$e}", "c /* d */ -#{$e}", True),
		("scss", "c/* d */-#{$e}", "c /* d */ - #{$e}", False),
		("scss", "7/* d */%4", "7 /* d */ % 4", True),
		("scss", "7/* d */%4", "7% /* d */ 4", False),
		("scss", "-webkit-calc(c /* d */+1px)", "-webkit-calc(c /* d */ +1px)", True),
		("scss", "-webkit-calc(c /* d */+1px)", "-webkit-calc(c /* d */ + 1px)", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		"html",
		"`style` の中のコメントに密着する符号：" + after,
		"<style>a{b:\\61 /**/- c;}</style>",
		"<style>\n\ta {\n\t\tb: " + after + ";\n\t}\n</style>\n",
		should_preserve
	) for after, should_preserve in (("\\61  - c", True), ("\\61 -c", False))
)

# カスタムプロパティーの値のエスケープを終える空白の正誤対（整形仕様 5.3.3）
SELF_CHECK_PAIRS.extend(
	(
		"scss",
		"カスタムプロパティーの値のエスケープを終える空白：" + before + " → " + after,
		"a{--b:" + before + ";}",
		"a {\n\t--b: " + after + ";\n}\n",
		should_preserve
	) for before, after, should_preserve in (
		("\\61 /* c */+1px", "\\61/* c */+1px", True),
		("\\61 /* c */+1px", "\\61+1px", False),
		("\\61 /* c */+1px", "\\62/* c */+1px", False),
		("\\61 b", "\\61b", False),
		("\\61  b", "\\61 b", False)
	)
)

# 条件のカスタムプロパティーの値の括弧と語の正誤対（整形仕様 5.3.1，トークン間空白仕様 1.2）
SELF_CHECK_PAIRS.extend(
	(
		"css",
		"条件のカスタムプロパティーの値：" + before + " → " + after,
		"@container style(--a:" + before + "){b{c:d}}",
		"@container style(--a: " + after + ") {\n\tb {\n\t\tc: d;\n\t}\n}\n",
		should_preserve
	) for before, after, should_preserve in (
		("!x   .b(c):d,( .b,[ ~x ] )", "!x .b(c):d, (.b, [~x])", True),
		("!x   .b(c):d,( .b,[ ~x ] )", "!x.b(c):d, (.b, [~x])", False),
		("!x   .b(c):d,( .b,[ ~x ] )", "!x .b(c):d, (.b, [~ x])", False),
		("!x   .b(c):d,( .b,[ ~x ] )", "!x .b(c):d, (.b, ~x)", False),
		("[[ .b ]]", "[[.b]]", True),
		("[[ .b ]]", "[.b]", False),
		("[ ~x ]", "~x", False),
		("( ~x )", "(~x)", True),
		("( ~x )", "~x", False),
		("(x)", "x", False),
		("{x}", "x", False)
	)
)

SELF_CHECK_PAIRS.extend(
	(
		"css",
		"条件のカスタムプロパティーの値：" + head + before + ") → " + head + after + ")",
		head + before + "){b{c:d}}",
		head + after + ") {\n\tb {\n\t\tc: d;\n\t}\n}\n",
		should_preserve
	) for head in ("@container (--a: ", "@supports (--a: ") for before, after, should_preserve in
	(("( ~x )", "(~x)", True), ("(x)", "x", False), ("[ ~x ]", "[~x]", True), ("[ ~x ]", "~x", False))
)

# 除いた丸括弧の中の独立コメントと，後に残る文の終端の正誤対（整形仕様 8.2，8.5.4）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"除いた丸括弧の中の独立コメント：" + repr(before) + " → " + repr(after),
		opener + before + "\nd();\n",
		opener + after + "\n",
		should_preserve
	) for lang, opener, before, after, should_preserve in (
		("php", "<?php\n", "die(\n// c\n);", "// c\ndie;\nd();", True),
		("php", "<?php\n", "die(\n// c\n);", "die;\n// c\nd();", False),
		("php", "<?php\n", "die(\n// c\n);", "die;\nd();\n// c", False),
		("php", "<?php\n", "die(\n// c\n);", "die;\nd();", False),
		("php", "<?php\n", "$a = new B(\n// c\n);", "// c\n$a = new B;\nd();", True),
		("php", "<?php\n", "$a = new B(\n// c\n);", "$a = new B;\n// c\nd();", False),
		("php", "<?php\n", "a()\n// c\n;", "// c\na();\nd();", True),
		("php", "<?php\n", "a()\n// c\n;", "a();\n// c\nd();", False),
		("javascript", "", "a = (b\n// c\n);", "// c\na = b;\nd();", True),
		("javascript", "", "a = (b\n// c\n);", "a = b;\n// c\nd();", False)
	)
)

# C# の型の検査と，型を包む括弧の除去の正誤対（整形仕様 6.4.1）
SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"型を包む括弧：" + before + " → " + after,
		"var a = " + before + ";\n",
		"var a = " + after + ";\n",
		should_preserve
	) for before, after, should_preserve in (
		("b is (int)", "b is int", True),
		("b is (int)", "b is long", False),
		("b is (int)", "b is not int", False),
		("b is (int)", "b as int", False),
		("b is (T[])", "b is T[]", True),
		("b is (T[])", "b is T", False),
		("b is ((A::T))", "b is A::T", True),
		("b is int", "b is int c", False),
		("b switch { { P: (T) when(c) } => d }", "b switch { { P: (T)when(c) } => d }", True),
		("b switch { { P: (T) when(c) } => d }", "b switch { { P: T } when c => d }", False)
	)
)

# 定義の前の最後の記録だけの同期と，上の記録の記法・本文・項目順の保持（整形仕様 8.4.4, 8.4.6, 8.4.9）
for lang, opening, definition, closing, param, result in (
	("c", "", "int f(int x) {\n\treturn x;\n}\n", "", "@param x", "@return"),
	("cpp", "", "int f(int x) {\n\treturn x;\n}\n", "", "@param x", "@return"),
	("csharp", "class A {\n", "int F(int x) {\n\treturn x;\n}\n", "}\n", "<param name=\"x\"></param>", "<returns></returns>"),
	("java", "class A {\n", "int f(int x) {\n\treturn x;\n}\n", "}\n", "@param x", "@return"),
	("rust", "", "fn f(x: i32) -> i32 {\n\tx\n}\n", "", "# Arguments", "# Returns"),
	("kotlin", "", "fun f(x: Int): Int {\n\treturn x\n}\n", "", "@param x", "@return"),
	("swift", "", "func f(x: Int) -> Int {\n\treturn x\n}\n", "", "- Parameter x:", "- Returns:"),
	("php", "<?php\n", "function f($x) {\n\treturn $x;\n}\n", "", "@param $x", "@return"),
	("javascript", "", "function f(x) {\n\treturn x;\n}\n", "", "@param x", "@return"),
	("typescript", "", "function f(x: number): number {\n\treturn x;\n}\n", "", "@param x", "@return")
):
	upper: str = "/**\n * Upper\n * " + result + "\n * " + param + "\n */\n"
	summary: str = "<summary>Last</summary>" if lang == "csharp" else "Last"
	items: str = "" if lang == "rust" else "\n * " + param + "\n * " + result
	last: str = "/**\n * " + summary + items + "\n */\n"
	source: str = opening + upper + "/** " + summary + " */\n// Middle\n" + definition + closing
	merged: str = last.replace("Last", "Last\n * Middle")
	SELF_CHECK_PAIRS.extend(
		(lang, "定義の前の記録の分離：" + label, source, opening + candidate + definition + closing, should_preserve) for label,
		candidate,
		should_preserve in (
			("最後の記録だけを同期", upper + merged, True),
			("上の記録の統合", upper[:-4] + merged[3:], False),
			("上の記録の削除", merged, False),
			("上の本文の変更", upper.replace("Upper", "Other") + merged, False),
			("上の記法の変更", upper.replace("/**", "/*") + merged, False),
			("上の項目の交換", "/**\n * Upper\n * " + param + "\n * " + result + "\n */\n" + merged, False),
			("上への項目の追加", upper.replace("Upper", "Upper\n * " + param) + merged, False),
			("間の通常コメントの統合漏れ", upper + last + "// Middle\n", False),
			("間の通常コメントの脱落", upper + last, False),
			*(
				[] if not items else [
					("上と同じ仮引数の補完漏れ", upper + merged.replace("\n * " + param, ""), False),
					("上と同じ戻値の補完漏れ", upper + merged.replace("\n * " + result, ""), False)
				]
			)
		)
	)

# 見出の中の独立した記録の統合（整形仕様 8.4.5，8.4.6）
for lang, opening, prefix, definition in (
	("c", "", "static", "void f() {}\n"),
	("cpp", "", "template<class T>", "void f() {}\n"),
	("java", "class A {\n", "@Deprecated", "void f() {}\n}\n"),
	("rust", "", "#[inline]", "fn f() {}\n"),
	("kotlin", "", "@A", "fun f() {}\n"),
	("swift", "", "@inline(__always)", "func f() {}\n"),
	("php", "<?php\nclass A {\n", "public", "function f(): void {}\n}\n"),
	("javascript", "", "export", "function f() {}\n"),
	("typescript", "", "export", "function f(): void {}\n")
):
	start: str = opening + "/** Upper */\n"
	lead: str = "/** Last */\n" + prefix + "\n"
	source = start + lead + "/** Head */\n" + definition
	SELF_CHECK_PAIRS.extend(
		(lang, "見出の中の記録：" + label, source, start + candidate + definition, should_preserve) for label, candidate, should_preserve in (
			("最後の記録への統合", "/**\n * Last\n * Head\n */\n" + prefix + "\n", True),
			("統合漏れ", lead + "/** Head */\n", False),
			("脱落", lead, False)
		)
	)

# 空行を挟む同じ記号の行の統合と，記号の異なる行・別々の囲みの区別（整形仕様 8.4.6）
for lang, opening, lines, combined, separate, closing, is_one in (
	("cpp", "", "/// A\n\n/// B\n", "/**\n * A\n * B\n */\n", "/// A\n/** B */\n", "void f() {}\n", True),
	("cpp", "", "/// A\n//! B\n", "/**\n * A\n * B\n */\n", "/// A\n/** B */\n", "void f() {}\n", False),
	("rust", "fn f() {\n", "//! A\n\n//! B\n", "/*!\n * A\n * B\n */\n", "//! A\n/*! B */\n", "g();\n}\n", True),
	("rust", "fn f() {\n", "/*! A */\n//! B\n", "/*!\n * A\n * B\n */\n", "/*! A */\n/*! B */\n", "g();\n}\n", False)
):
	SELF_CHECK_PAIRS.extend(
		(lang, "行形式の記録の境界：" + label, opening + lines + closing, opening + candidate + closing, should_preserve) for label,
		candidate,
		should_preserve in (("統合", combined, is_one), ("分離", separate, not is_one))
	)

# 見出の中の対象より前の通常コメントは統合せず，後の物は統合する（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"見出の中の対象の前後の通常コメント：" + label,
		"[[nodiscard]]\n// A\n/** B */\n// C\nvoid f() {}\n",
		candidate + "[[nodiscard]] void f() {}\n",
		should_preserve
	) for label, candidate, should_preserve in (
		("前を保ち後を統合", "// A\n/**\n * B\n * C\n */\n", True),
		("前も統合", "/**\n * B\n * A\n * C\n */\n", False),
		("前の脱落", "/**\n * B\n * C\n */\n", False)
	)
)

# 見出の前へ移した通常コメントは，説明対象の在る行の前に置く（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	("rust", "見出の中の対象の前の通常コメントの置場：" + label, "#[inline]\n// A\n/** B */\n// C\nfn f() {}\n", candidate, should_preserve) for label,
	candidate,
	should_preserve in (
		("見出の前", "// A\n/**\n * B\n * C\n */\n#[inline]\nfn f() {}\n", True),
		("脱落", "/**\n * B\n * C\n */\n#[inline]\nfn f() {}\n", False),
		("統合", "/**\n * A\n * B\n * C\n */\n#[inline]\nfn f() {}\n", False),
		("本文の変更", "// Z\n/**\n * B\n * C\n */\n#[inline]\nfn f() {}\n", False)
	)
)

# 前置の属性の後のコメントは，最後のドキュメントだけを同期し，其の前の物を１つずつ原文の順で前に置く（整形仕様 8.4.5，8.4.6）
for lang, opening, first, second, definition in (
	("cpp", "", "[[noreturn]]", "[[deprecated]]", "void rise() {}\n"),
	("rust", "", "#[inline]", "#[cold]", "fn rise() {}\n"),
	("typescript", "class A {\n", "@First(K(9))", "@Second(M(2))", "rise() {}\n}\n")
):
	head: str = first + "\n" + second + "\n" + definition
	SELF_CHECK_PAIRS.extend(
		(
			lang,
			"前置の属性の後の" + label,
			opening + first + "\n" + upper + second + "\n" + last + definition,
			opening + candidate + head,
			should_preserve
		) for label, upper, last, candidate, should_preserve in (
			("ドキュメントの分離", "/** Amber */\n", "/** Indigo */\n", "/** Amber */\n/** Indigo */\n", True),
			("ドキュメントの統合", "/** Amber */\n", "/** Indigo */\n", "/**\n * Amber\n * Indigo\n */\n", False),
			("ドキュメントの順の入替", "/** Amber */\n", "/** Indigo */\n", "/** Indigo */\n/** Amber */\n", False),
			("ドキュメントの脱落", "/** Amber */\n", "/** Indigo */\n", "/** Indigo */\n", False),
			("同じ本文のドキュメントの分離", "/** Amber */\n", "/** Amber */\n", "/** Amber */\n/** Amber */\n", True),
			("同じ本文のドキュメントの脱落", "/** Amber */\n", "/** Amber */\n", "/** Amber */\n", False),
			("空のドキュメントの分離", "/** */\n", "/** Amber */\n", "/**\n *\n */\n/** Amber */\n", True),
			("空のドキュメントの脱落", "/** */\n", "/** Amber */\n", "/** Amber */\n", False),
			("通常コメントの配置", "// Amber\n// Ocher\n", "/** Indigo */\n", "// Amber\n// Ocher\n/** Indigo */\n", True),
			("通常コメントの順の入替", "// Amber\n// Ocher\n", "/** Indigo */\n", "// Ocher\n// Amber\n/** Indigo */\n", False),
			("通常コメントの追越", "// Amber\n// Ocher\n", "/** Indigo */\n", "// Amber\n/** Indigo */\n// Ocher\n", False)
		)
	)

# 囲みに置けない通常コメントも，見出の中の対象との前後を保つ（整形仕様 8.4.5，8.5.2）
SELF_CHECK_PAIRS.extend(
	(
		"java",
		"見出の中の囲みに置けない通常コメントの置場：" + label,
		"class A {\n@Deprecated\n// Amber */ x\n/** Indigo */\nvoid rise() {}\n}\n",
		"class A {\n" + candidate + "@Deprecated void rise() {}\n}\n",
		should_preserve
	) for label, candidate, should_preserve in (
		("前", "// Amber */ x\n/** Indigo */\n", True),
		("追越", "/** Indigo */\n// Amber */ x\n", False),
		("脱落", "/** Indigo */\n", False)
	)
)

# 上側に残すドキュメントと囲みに置けない通常コメントは，原文の順で最後のドキュメントの前に置く（整形仕様 8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"見出の中で上側に残す記録と囲みに置けない通常コメントの順：" + label,
		head + "/** Amber */\n// Green */ x\n/** Blue */\n" + tail,
		"class A {\n" + candidate + definition,
		should_preserve
	) for lang, head, tail, definition in (
		("java", "class A {\n@Deprecated\n", "void rise() {}\n}\n", "@Deprecated void rise() {}\n}\n"),
		("typescript", "class A {\n@First\n", "rise() {}\n}\n", "@First\nrise() {}\n}\n")
	) for label, candidate, should_preserve in (
		("保持", "/** Amber */\n// Green */ x\n/** Blue */\n", True),
		("追越", "// Green */ x\n/** Amber */\n/** Blue */\n", False),
		("後置", "/** Amber */\n/** Blue */\n// Green */ x\n", False)
	)
)

# デコレーターの実引数のオブジェクトのメンバーのドキュメントは，メンバーに所属する間は其の位置に保つ（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		"typescript",
		"デコレーターの実引数のメンバーのドキュメント：" + label,
		"class A {\n/** Amber */\n@First({\n/** Indigo */\ncount: 1,\nwidth: 2\n})\nrise() {}\n}\n",
		"class A {\n" + candidate + "rise() {}\n}\n",
		should_preserve
	) for label, candidate, should_preserve in (
		("保持", "/** Amber */\n@First({\n/** Indigo */\ncount: 1,\nwidth: 2\n})\n", True),
		("１行へ畳んだ物の統合", "/**\n * Amber\n * Indigo\n */\n@First({ count: 1, width: 2 })\n", True),
		("脱落", "/** Amber */\n@First({\ncount: 1,\nwidth: 2\n})\n", False),
		("別のメンバーへの移動", "/** Amber */\n@First({\ncount: 1,\n/** Indigo */\nwidth: 2\n})\n", False)
	)
)

# 宣言子毎に分けた宣言の型の名前は，分割の前後で同じく後の関数へのポインターの宣言の型とする（整形仕様 6.7）
SELF_CHECK_PAIRS.extend(
	(lang, "分けた宣言の型の名前と関数へのポインターの宣言：" + label, before + later, after + later, should_preserve) for lang in ("c", "cpp") for later in
	("Kind (*tau)(Kind);\n",) for label, before, after, should_preserve in (
		("最初の宣言子", "Kind epsilon, *zeta;\n", "Kind epsilon;\nKind *zeta;\n", True),
		("後の宣言子", "Kind *zeta, epsilon;\n", "Kind *zeta;\nKind epsilon;\n", True),
		("脱落", "Kind epsilon, *zeta;\n", "Kind epsilon;\n", False)
	)
)

# 同じ名前のメンバーを持つオブジェクトは，並びの中の位置で区別する（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		"typescript",
		"デコレーターの実引数の同じ名前のメンバーのドキュメント：" + label,
		"class A {\n" + opening + first + separator + second + closing + "rise() {}\n}\n",
		"class A {\n" + opening + left + separator + right + closing + "rise() {}\n}\n",
		should_preserve
	) for first, second in (("{\n/** Indigo */\ncount: 1,\nwidth: 2\n}", "{\ncount: 3,\nwidth: 4\n}"),) for name,
	opening,
	separator,
	closing in (("実引数", "@First(", ", ", ")\n"), ("配列", "@First([\n", ",\n", "\n])\n")) for label, left, right, should_preserve in (
		(name + "の保持", first, second, True),
		(name + "の別の要素への移動", first.replace("/** Indigo */\n", ""), second.replace("count", "/** Indigo */\ncount"), False)
	)
)

# 見出の中のメンバーは，オブジェクトの出現順と前に在る区切の数で識別する（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"デコレーターのオブジェクトのメンバーのドキュメント：" + label + ("の保持" if keeps else "の別のメンバーへの移動"),
		"class A {\n" + form.format("/** Indigo */\n", "") + "\nrise() {}\n}\n",
		"class A {\n" + form.format(*(("/** Indigo */\n", "") if keeps else ("", "/** Indigo */\n"))) + "\nrise() {}\n}\n",
		keeps
	) for lang in ("typescript", "javascript") for keeps in (True, False) for label, form in (
		("同じオブジェクト", "@First({{\n{}count: 1,\n{}count: 2\n}})"),
		("別のデコレーター", "@First({{\n{}count: 1,\nwidth: 2\n}})\n@First({{\n{}count: 1,\nwidth: 2\n}})"),
		("条件式", "@First(slate ? {{\n{}count: 1,\nwidth: 2\n}} : {{\n{}count: 1,\nwidth: 2\n}})")
	)
)

# 見出の中のオブジェクトのメンバーのドキュメントは，確定した行の行頭から始まるメンバーの物だけが残り，行の途中から始まるメンバーの物と，後にメンバーの無い物は通常コメントと為る（整形仕様 8.4.3，8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"デコレーターのオブジェクトのメンバーのドキュメントの所属：" + label,
		"class A {\n" + before + "rise() {}\n}\n",
		"class A {\n" + after + "rise() {}\n}\n",
		should_preserve
	) for lang in ("typescript", "javascript") for label, before, after, should_preserve in (
		(
			"１行へ畳んだ２件の統合",
			"@First({\n/** Indigo */\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			"/**\n * Indigo\n * Violet\n */\n@First({ count: 1, width: 2 })\n",
			True
		),
		(
			"１行へ畳んだ２件の片方の脱落",
			"@First({\n/** Indigo */\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			"/** Violet */\n@First({ count: 1, width: 2 })\n",
			False
		),
		(
			"展開した２件の保持",
			"@First({\n/** Indigo */\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			"@First({\n/** Indigo */\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			True
		),
		(
			"展開した前の物の移動",
			"@First({\n/** Indigo */\ncount: 1,\nheight: 3,\n/** Violet */\nwidth: 2\n})\n",
			"@First({\ncount: 1,\n/** Indigo */\nheight: 3,\n/** Violet */\nwidth: 2\n})\n",
			False
		),
		(
			"展開した前の物の統合",
			"@First({\n/** Indigo */\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			"/** Indigo */\n@First({\ncount: 1,\n/** Violet */\nwidth: 2\n})\n",
			False
		),
		(
			"展開した物の後の通常コメントの統合",
			"@First({\n/** Indigo */\n// Violet\ncount: 1,\nwidth: 2\n})\n",
			"/** Violet */\n@First({\n/** Indigo */\ncount: 1,\nwidth: 2\n})\n",
			True
		),
		(
			"最後のメンバーの後の物の統合",
			"@First({\ncount: 1,\nwidth: 2\n/** Indigo */\n})\n",
			"/** Indigo */\n@First({\ncount: 1,\nwidth: 2\n})\n",
			True
		),
		(
			"最後のメンバーの後の物の対象の前への移動",
			"@First({\ncount: 1,\nwidth: 2\n/** Indigo */\n})\n/** Violet */\n",
			"// Indigo\n/** Violet */\n@First({\ncount: 1,\nwidth: 2\n})\n",
			True
		),
		(
			"最後のメンバーの後の物の脱落",
			"@First({\ncount: 1,\nwidth: 2\n/** Indigo */\n})\n/** Violet */\n",
			"/** Violet */\n@First({\ncount: 1,\nwidth: 2\n})\n",
			False
		)
	)
)

# 見出の中の行末・文中のドキュメントの記法は，前のトークンに付く通常コメントと為り，次のメンバーに所属しない（整形仕様 8.1.1，8.4.3）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"デコレーターのオブジェクトの行末・文中のドキュメント：" + label,
		"class A {\n@First({\n" + before + "\n})\nrise() {}\n}\n",
		"class A {\n@First({\n" + after + "\n})\nrise() {}\n}\n",
		should_preserve
	) for lang in ("typescript", "javascript") for label, before, after, should_preserve in (
		("行末", "count: 1, /** Indigo */\nwidth: 2", "count: 1, // Indigo\nwidth: 2", True),
		("行末の物の移動", "count: 1, /** Indigo */\nwidth: 2", "count: 1,\nwidth: 2 // Indigo", False),
		("行末の物の脱落", "count: 1, /** Indigo */\nwidth: 2", "count: 1,\nwidth: 2", False),
		("区切の前", "count: 1 /** Indigo */,\nwidth: 2", "count: 1 /* Indigo */,\nwidth: 2", True),
		("区切の前の物の脱落", "count: 1 /** Indigo */,\nwidth: 2", "count: 1,\nwidth: 2", False),
		("区切の前の物の移動", "count: 1 /** Indigo */,\nwidth: 2", "count: 1,\nwidth: /* Indigo */ 2", False)
	)
)

# 見出の中で，同じ行の後に続く宣言の部分へ所属するドキュメントは，記法と位置を保つ（整形仕様 8.1.1, 8.1.2, 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"宣言の部分のドキュメントの" + label,
		"int f(int alpha, /** Indigo */ int beta) {\n\treturn beta;\n}\n",
		f"int f({params}) {{\n\treturn beta;\n}}\n",
		is_kept
	) for lang in ("c", "cpp") for label, params, is_kept in (
		("保持", "int alpha, /** Indigo */ int beta", True),
		("記法の喪失", "int alpha, /* Indigo */ int beta", False),
		("移動", "/** Indigo */ int alpha, int beta", False),
		("脱落", "int alpha, int beta", False)
	)
)

# 丸括弧の除去で前の構文が変わっても，既定値の前のドキュメントの照合は変わらない（整形仕様 6.4.1，8.2）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"丸括弧で包んだ既定値のドキュメントの" + label,
		"function f(alpha, beta = (/** Indigo */ 2)) {\n\treturn beta;\n}\n",
		f"function f(alpha, {param}) {{\n\treturn beta;\n}}\n",
		is_kept
	) for lang in ("javascript", "typescript") for label, param, is_kept in
	(("保持", "beta = /** Indigo */ 2", True), ("脱落", "beta = 2", False), ("移動", "/** Indigo */ beta = 2", False))
)

SELF_CHECK_PAIRS.extend(
	(
		lang,
		"デコレーターの後の文中のドキュメントの" + label,
		"class A {\n\t@F() /** Indigo */ rise() {}\n}\n",
		f"class A {{\n\t@F()\n\t{member} {{}}\n}}\n",
		is_kept
	) for lang in ("javascript", "typescript") for label, member, is_kept in (
		("保持", "/** Indigo */ rise()", True),
		("記法の喪失", "/* Indigo */ rise()", False),
		("移動", "rise(/** Indigo */)", False),
		("脱落", "rise()", False)
	)
)

# 修飾名の中の名前は，後に続く語に依らず同じ名前と読む（整形仕様 5.2）
SELF_CHECK_PAIRS.extend(
	(
		"typescript",
		"修飾名の中の `" + word + "` の後の語",
		f"const a = (b as c.{word}) as D;\n",
		f"const a = b as c.{word} as D;\n",
		True
	) for word in ("asserts", "interface")
)

# ネストした括弧を持つデコレーターの前への移動も，説明と説明対象の間を修飾だけと読む（整形仕様 8.4.5）
SELF_CHECK_PAIRS.extend(
	(
		lang,
		"デコレーターの実引数の括弧と通常コメントの置場：" + label,
		"class Z {\n@R(\")\", A(\")\"))\n// A\n/** B */\nf() {}\n}\n",
		"class Z {\n" + candidate + "@R(\")\", A(\")\"))\nf() {}\n}\n",
		should_preserve
	) for lang in ("typescript", "tsx", "javascript") for label, candidate, should_preserve in
	(("デコレーターの前", "// A\n/**\n * B\n */\n", True), ("脱落", "/**\n * B\n */\n", False))
)

# 戻値の型の綴りは言語毎に読み，型を省く語は返す値で確かめる（整形仕様 5.7.1，8.4.2）
for lang, lead, definition, closing in (
	("cpp", "using Unit = int;\n", "Unit f() { return 1; }\n", ""),
	*(
		("cpp", "", "auto f() { return " + value + "; }\n", "") for value in
		("1", "true", "nullptr", "-1", "(1 + 2) * 3", "true ? 1 : 2", "(1, 2)", "sizeof(g())", "\"a\" \"b\"", "[]() {}")
	),
	*(
		(lang, "", "function f() { return " + value + "; }\n", "") for lang in ("javascript", "typescript", "tsx") for value in
		("[g()]", "{ a: 1 }", "`a`", "() => {}", "new A()", "(g(), 1)", "typeof g()", "!g()", "g() < 1")
	),
	("java", "class C {\n", "Void f() { return null; }\n", "}\n")
):
	SELF_CHECK_PAIRS.extend(
		(
			lang,
			"上に別のドキュメントを持つ定義の戻値の項目：" + label,
			lead + "/** A */\n/** B */\n" + definition + closing,
			lead + "/** A */\n/**\n * B\n" + item + " */\n" + definition + closing,
			should_preserve
		) for label, item, should_preserve in (("補完", " * @return\n", True), ("補完漏れ", "", False))
	)

# 多重定義出来る演算の結果は，値を持つと断定しない（整形仕様 5.7.1，8.4.2）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"多重定義出来るカンマの演算の戻値の項目：" + label,
		"/** B */\nauto f() { return (g(), 1); }\n",
		"/**\n * B\n" + item + " */\nauto f() { return (g(), 1); }\n",
		True
	) for label, item in (("補完", " * @return\n"), ("補完無し", ""))
)

# 通常コメントと同じ記法の列は全てを読む（整形仕様 8.4.6）
for (
	lang,
	opening,
	first,
	last,
	definition
) in ("go", "package p\n", "// F first\n", "// last\n", "func F() {}\n"), ("ruby", "", "# first\n", "# last\n", "def f\nend\n"):
	SELF_CHECK_PAIRS.extend(
		(
			lang,
			"通常コメントと同じ記法：" + label,
			opening + first + "\n" + last + definition,
			opening + candidate + definition,
			should_preserve
		) for label, candidate, should_preserve in (("全行の保持", first + last, True), ("先頭の脱落", last, False))
	)

# XML は定義の前の最後の記録を同期し，見出の中の記録を其の前へ置く（整形仕様 8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"見出の中の XML：" + label,
		"class A {\n/** <summary>First</summary> */\n[Attr]\n/** <summary>Last</summary> */\nvoid F(int x) {}\n}\n",
		"class A {\n" + candidate + "[Attr]\nvoid F(int x) {}\n}\n",
		should_preserve
	) for label, candidate, should_preserve in (
		(
			"定義の前の記録だけを同期",
			"/** <summary>Last</summary> */\n/**\n * <summary>First</summary>\n * <param name=\"x\"></param>\n */\n",
			True
		),
		("見出の中の記録を同期", "/** <summary>First</summary> */\n/**\n * <summary>Last</summary>\n * <param name=\"x\"></param>\n */\n", False),
		("２つの概要の統合", "/**\n * <summary>First Last</summary>\n * <param name=\"x\"></param>\n */\n", False)
	)
)

# Java は形式に依らず定義の前の最後の記録を同期し，其の後の通常コメントを統合する（整形仕様 8.4.4，8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"java",
		"後の Markdown の記録：" + label,
		"class A {\n/** Upper */\n/// Lower\n// Middle\nint f(int x) {return x;}\n}\n",
		"class A {\n/**\n * Upper\n */\n" + candidate + "int f(int x) {return x;}\n}\n",
		should_preserve
	) for label, candidate, should_preserve in (
		("間の通常コメントの統合", "/// Lower\n/// Middle\n/// @param x\n/// @return\n", True),
		("間の通常コメントの脱落", "/// Lower\n/// @param x\n/// @return\n", False)
	)
)

# 定義の前の XML へ其の後の通常コメントを統合し，見出の中の XML を前へ移す（整形仕様 8.4.4，8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"見出の中の XML と間の通常コメント：" + label,
		"class A {\n/** <summary>First</summary> */\n// Middle\n[Attr]\n/// <summary>Last</summary>\nint F(int x) {return x;}\n}\n",
		"class A {\n/// <summary>Last</summary>\n/**\n * <summary>First" + middle +
		"</summary>\n * <param name=\"x\"></param>\n * <returns></returns>\n */\n[Attr]\nint F(int x) {return x;}\n}\n",
		should_preserve
	) for label, middle, should_preserve in (("統合", "\n * Middle", True), ("脱落", "", False))
)

# Java の形式の異なる見出の中の記録は纏めずに同期する記録の前へ置き，同じ形式の物だけを纏める（整形仕様 8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"java",
		"形式の異なる見出の中の記録：" + label,
		"class A {\n" + source + "}\n",
		"class A {\n" + candidate + "}\n",
		should_preserve
	) for label, source, candidate, should_preserve in (
		("分離", "/// Alpha\n@Deprecated\n/** Beta */\nvoid f() {}\n", "/**\n * Beta\n */\n/// Alpha\n@Deprecated\nvoid f() {}\n", True),
		("異なる形式の統合", "/// Alpha\n@Deprecated\n/** Beta */\nvoid f() {}\n", "/// Alpha\n/// Beta\n@Deprecated\nvoid f() {}\n", False),
		("脱落", "/// Alpha\n@Deprecated\n/** Beta */\nvoid f() {}\n", "/// Alpha\n@Deprecated\nvoid f() {}\n", False),
		(
			"間の通常コメントの統合",
			"/// Alpha\n// Middle\n@Deprecated\n/** Beta */\nvoid f() {}\n",
			"/**\n * Beta\n */\n/// Alpha\n/// Middle\n@Deprecated\nvoid f() {}\n",
			True
		),
		(
			"同じ形式だけの統合",
			"/** Alpha */\n@Deprecated\n/// Beta\npublic\n/** Gamma */\nvoid f() {}\n",
			"/// Beta\n/**\n * Alpha\n * Gamma\n */\n@Deprecated\npublic\nvoid f() {}\n",
			True
		),
		(
			"見出の中の最後の記録の同期",
			"@Deprecated\n/// Beta\npublic\n/** Gamma */\nvoid f() {}\n",
			"/// Beta\n/**\n * Gamma\n */\n@Deprecated\npublic\nvoid f() {}\n",
			True
		)
	)
)

# 前のフィールドの行末の記録と，後続の定義の独立した XML の区別（整形仕様 8.1.1，8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"csharp",
		"行末の記録と定義の区別：" + label,
		"class A {\n\tint x; ///< field\n\t/** Default */\n\tpublic A() {}\n}\n",
		"class A {\n\tint x; " + tail + "\n\t/**\n\t * <summary></summary>\n\t * Default\n\t */\n\tpublic A() {}\n}\n",
		should_preserve
	) for label, tail, should_preserve in (("行末への配置", "// < field", True), ("行末の本文の変更", "// < other", False))
)

# 統合出来ない通常コメントと，見出から移すドキュメントの順（整形仕様 8.4.4~8.4.8）
definition: str = "@Deprecated public int fetch(int z) {return z;}\n}\n"

for lang, prefix, first, moved, last, items in (
	(
		"csharp",
		"[Obsolete]",
		"<summary>Amber</summary>",
		"<summary>Mango</summary>",
		"<summary>Plum</summary>",
		"<param name=\"z\"></param>\n * <returns></returns>"
	),
	("java", "@Deprecated", "Amber", "Mango", "Plum", "@param z\n * @return")
):
	head: str = "class C {\n"
	tail: str = definition.replace("@Deprecated", prefix)
	source: str = head + "/// " + first + "\n/** " + last + " */\n" + prefix + "\n/// " + moved + "\n" + tail[len(prefix) + 1:]
	record: str = "/**\n * " + last + "\n * " + items + "\n */\n"
	SELF_CHECK_PAIRS.extend(
		(lang, "所属と同期の行形式：" + label, source, head + "".join("/// " + line + "\n" for line in lines) + record + tail, ok) for label,
		lines,
		ok in
		(("隣接", (first, moved), True), ("脱落", (first,), False), ("重複", (first, moved, moved), False), ("交換", (moved, first), False))
	)

for plain, moved, last, tail, name in (
	("// {@link Foo\n", "Beta", "Alpha", "@Deprecated int f(int x) {return x;}\n}\n", "x"),
	("// Before\n// {@link Foo\n", "Beta", "Alpha", definition, "z"),
	("", "Mango", "Plum", definition, "z")
):
	source: str = "class C {\n/// " + last + "\n" + plain + "@Deprecated\n/** " + moved + " */\n" + tail[len("@Deprecated "):]
	record: str = "/**\n * " + moved + "\n */\n"
	synced: str = "/// " + last + "\n/// @param " + name + "\n/// @return\n"
	SELF_CHECK_PAIRS.extend(
		("java", "所属と同期の見出：" + label, source, "class C {\n" + candidate + synced + tail, ok) for label, candidate, ok in (
			("移動", plain + record, True),
			("見出の脱落", plain, False),
			("本文の変更", plain + record.replace(moved, "Other"), False),
			*(
				[("通常コメントの脱落", record, False), ("順の交換", record + plain, False), ("通常コメントの変更", plain.replace("Foo", "Bar") + record, False)] if
				plain else
				[]
			)
		)
	)

# 見出の最後のドキュメントより後の通常コメントの保持（整形仕様 8.4.4~8.4.6）
SELF_CHECK_PAIRS.extend(
	(
		"java",
		"所属と同期の通常コメント：" + label,
		"class C {\n/// Alpha\n@Deprecated\n/** Beta */\n// One\n// {@link Foo\npublic int fetch(int z) {return z;}\n}\n",
		"class C {\n/**\n * Beta\n */\n/// Alpha\n/// @param z\n/// @return\n" + plain + definition,
		should_preserve
	) for label, plain, should_preserve in (("原文の順", "// One\n// {@link Foo\n", True), ("交換", "// {@link Foo\n// One\n", False))
)

# 同期する記録の既存の項目と，明示型から補う項目（整形仕様 5.7.1, 8.4.2, 8.4.7）
upper: str = "/**\n * Upper\n * @return Result\n */\n"

for label, start, existing, required, body in (
	("推論出来ない戻値", upper, "", "", "auto f() {return g();}\n"),
	("後置の戻値型", upper, "", "\n * @return", "auto f() -> int {throw 1;}\n"),
	("ポインターの戻値", upper, "", "\n * @return", "void *f() {return nullptr;}\n"),
	("送出だけの定義の保持", upper, "\n * @return", "\n * @return", "int f(int x) {throw x;}\n"),
	("送出だけの定義の補完", upper, "", "\n * @return", "int f(int x) {throw x;}\n"),
	("上に無い項目の保持", "/** Upper */\n", "\n * @return", "\n * @return", "int f(int x) {return x;}\n"),
	("値を持たない式の返戻", "void g();\n" + upper, "", "", "void f() {return g();}\n"),
	("対応しない項目の保持", upper, "\n * @return", "\n * @return", "void f() {}\n")
):
	lower: str = "/**\n * Lower" + ("\n * @param x Data" if "int x" in body else "")
	source: str = start + lower + existing + "\n */\n" + body
	candidate: str = start + lower + required + "\n */\n" + body
	SELF_CHECK_PAIRS.extend(
		(
			("cpp", "所属と同期の戻値：" + label, source, candidate, True),
			(
				"cpp",
				"所属と同期の戻値：" + label + "の破壊",
				source,
				start + lower + "\n */\n" + body if required else candidate.replace("Lower", "Other"),
				False
			)
		)
	)

# 保持する記録に同名の項目が無い場合も，同期先へ仮引数の項目を補う（整形仕様 8.4.2）
SELF_CHECK_PAIRS.extend(
	(
		"cpp",
		"所属と同期の仮引数：" + label,
		"/** First */\n/** Last */\nvoid f(int x) {}\n",
		"/** First */\n/**\n * Last" + param + "\n */\nvoid f(int x) {}\n",
		should_preserve
	) for label, param, should_preserve in (("補完", "\n * @param x", True), ("補完漏れ", "", False))
)

# 公開のソースの標本で見付けた読み違いの，条文から作った候補と，其れを１箇所だけ壊した候補の正誤対（整形仕様 6.3, 6.6, 8.1~8.5）
SOURCE_READING_CASES: tuple[tuple[str, str, str, str, tuple[tuple[str, str, str], ...]], ...] = (
	(
		"python",
		"ジェネレーター式を渡す関数の返戻",
		"def alpha(beta):\n\tgamma(delta for delta in beta)\n\teta()\n",
		"def alpha(beta):\n\tgamma(delta for delta in beta)\n\teta()\n\treturn\n",
		(("文の脱落", "\teta()\n", ""), ("対象の変更", "in beta", "in eta"), ("文の前の返戻", "\teta()\n\treturn\n", "\treturn\n\teta()\n"))
	),
	(
		"c",
		"行末の数の後のカンマ",
		"/* alpha 1,\n   2 beta 3,456 */\nint a;\n",
		"// alpha 1,\n// 2 beta 3,456\nint a;\n",
		(("数の変更", "2 beta", "3 beta"), ("論理行の脱落", "// 2 beta 3,456\n", ""), ("数の中のカンマの脱落", "3,456", "3456"))
	),
	(
		"javascript",
		"最上位の文のブロックの中の不変の束縛",
		"if (alpha) {\n\tlet beta = {};\n\tgamma(beta);\n}\n",
		"if(alpha) {\n\tconst beta = {};\n\tgamma(beta);\n}\n",
		(("初期値の変更", "= {}", "= []"), ("名前の変更", "const beta", "const delta"))
	),
	(
		"javascript",
		"既定値を持つ分割代入の不変の束縛",
		"function alpha(beta) {\n\tlet { gamma = 1, delta } = beta;\n\teta(gamma, delta);\n}\n",
		"function alpha(beta) {\n\tconst { gamma = 1, delta } = beta;\n\teta(gamma, delta);\n}\n",
		(("既定値の変更", "gamma = 1", "gamma = 2"), ("既定値の脱落", "gamma = 1", "gamma"))
	),
	(
		"cpp",
		"値を返さない main の返戻",
		"void main() {\n\talpha();\n}\n",
		"void main() {\n\talpha();\n\treturn;\n}\n",
		(("値の返戻", "return;", "return 0;"), ("呼出の脱落", "\talpha();\n", ""))
	),
	(
		"cpp",
		"修飾名を並べた宣言の分割",
		"/** alpha */\nfloat Beta::one, Beta::two;\n",
		"/**\n * alpha\n */\nfloat Beta::one;\nfloat Beta::two;\n",
		(
			("型の変更", "float Beta::two", "double Beta::two"),
			("所属の変更", "Beta::two", "Delta::two"),
			("宣言の脱落", "float Beta::two;\n", ""),
			("ポインターへの変更", "float Beta::two", "float *Beta::two"),
			("ドキュメントの脱落", "/**\n * alpha\n */\n", "")
		)
	),
	(
		"swift",
		"処理系の語に無い一覧の語の後への項目の追加",
		"/// alpha\n/// - Example: beta\nfunc gamma(delta: Int) {\n\teta(delta)\n}\n",
		"/**\n * alpha\n * - Example: beta\n * - Parameter delta:\n */\nfunc gamma(delta: Int) {\n\teta(delta)\n\treturn\n}\n",
		(
			("仮引数の項目への変更", "- Example: beta", "- Parameter Example: beta"),
			("本文の変更", "Example: beta", "Example: eta"),
			("項目の脱落", " * - Example: beta\n", "")
		)
	),
	(
		"typescript",
		"前の通常コメントと仮引数の型のメンバーの説明の統合",
		"// alpha\nfunction beta({ one }: {\n\t/** gamma */\n\tone: string\n}) {\n\treturn one;\n}\n",
		"/**\n * alpha\n * gamma\n * @param one\n * @return\n */\nfunction beta({ one }: { one: string }) {\n\treturn one;\n}\n",
		(
			("前のコメントの脱落", " * alpha\n", ""),
			("メンバーの説明の脱落", " * gamma\n", ""),
			("前のコメントの重複", " * alpha\n", " * alpha\n * alpha\n"),
			("順の入替", " * alpha\n * gamma\n", " * gamma\n * alpha\n"),
			("本文の変更", " * gamma\n", " * delta\n")
		)
	),
	(
		"cpp",
		"修飾名の型を持つ宣言の分割",
		"Beta::Gamma one, two;\n",
		"Beta::Gamma one;\nBeta::Gamma two;\n",
		(("型の変更", "Gamma two", "Delta two"), ("宣言の脱落", "Beta::Gamma two;\n", ""))
	),
	(
		"rust",
		"self の呼出の返戻",
		"impl<T: Fn(u8) -> u8> Alpha for T {\n\tfn beta(&self, gamma: u8) -> u8 {\n\t\tself(gamma)\n\t}\n}\n",
		"impl<T: Fn(u8) -> u8> Alpha for T {\n\tfn beta(&self, gamma: u8) -> u8 {\n\t\treturn self(gamma);\n\t}\n}\n",
		(("実引数の変更", "self(gamma)", "self(1)"), ("値の脱落", "return self(gamma);", "self(gamma);"))
	),
	(
		"java",
		"型パターンの分岐と else の畳み",
		"class A {\n\tint f(Object o, boolean p) {\n\t\tif (p) {\n\t\t\tg();\n\t\t} else {\n\t\t\tif (o instanceof String s) {\n\t\t\t\th(s);\n\t\t\t} else {\n\t\t\t\tk();\n\t\t\t}\n\t\t}\n\t\treturn 1;\n\t}\n}\n",
		"class A {\n\tint f(Object o, boolean p) {\n\t\tif(p) g();\n\t\telse if(o instanceof String s) h(s);\n\t\telse k();\n\t\treturn 1;\n\t}\n}\n",
		(
			("else の脱落", "\t\telse k();\n", ""),
			("else の独立", "\t\telse if(o", "\t\tif(o"),
			("型の変更", "String s", "Integer s"),
			("実引数の変更", "h(s)", "h(o)")
		)
	),
	(
		"java",
		"否定した型パターンの分岐と後の文",
		"class A {\n\tint f(Object o, boolean p) {\n\t\tif (p) {\n\t\t\tif (!(o instanceof String s)) {\n\t\t\t\treturn 2;\n\t\t\t}\n\t\t\th(s);\n\t\t}\n\t\treturn 1;\n\t}\n}\n",
		"class A {\n\tint f(Object o, boolean p) {\n\t\tif(p) {\n\t\t\tif(!(o instanceof String s)) return 2;\n\t\t\th(s);\n\t\t}\n\t\treturn 1;\n\t}\n}\n",
		(("束縛を使う文の移動", "\t\t\th(s);\n\t\t}\n", "\t\t}\n\t\th(s);\n"), ("否定の脱落", "!(o instanceof String s)", "o instanceof String s"))
	),
	(
		"javascript",
		"終端を省いた文の行末コメントと補った波括弧",
		"if (alpha) return beta(function () { gamma(delta) }) // yes\nepsilon()\n",
		"if(alpha) {\n\treturn beta(\n\t\tfunction() {\n\t\t\tgamma(delta);\n\t\t}\n\t); // yes\n}\nepsilon();\n",
		(
			("コメントの脱落", " // yes", ""),
			("コメントの変更", "// yes", "// no"),
			("本体の終わりへの移動", "); // yes\n}", ");\n} // yes"),
			("後の文への移動", "); // yes\n}\nepsilon();", ");\n}\nepsilon(); // yes"),
			("無名関数の中への移動", "gamma(delta);\n\t\t}\n\t); // yes", "gamma(delta); // yes\n\t\t}\n\t);"),
			("実引数の変更", "gamma(delta)", "gamma(alpha)")
		)
	),
	(
		"javascript",
		"内側の同名の var・catch の仮引数・関数への書込と外側の束縛の不変指定",
		"function f(e) {\n\tlet alpha = e;\n\treturn function() {\n\t\t{\n\t\t\tvar alpha;\n\t\t}\n\t\talpha = 2;\n\t};\n}\nfunction g(e) {\n\tlet beta = e;\n\ttry {\n\t\th();\n\t} catch(beta) {\n\t\tbeta = 1;\n\t}\n\treturn beta;\n}\n",
		"function f(e) {\n\tconst alpha = e;\n\treturn function() {\n\t\t{\n\t\t\tvar alpha;\n\t\t}\n\t\talpha = 2;\n\t};\n}\nfunction g(e) {\n\tconst beta = e;\n\ttry {\n\t\th();\n\t} catch(beta) {\n\t\tbeta = 1;\n\t}\n\treturn beta;\n}\n",
		(("内側の宣言の脱落", "\t\t\tvar alpha;\n", ""), ("外側の値の変更", "const alpha = e", "const alpha = 2"), ("書込の脱落", "\t\tbeta = 1;\n", ""))
	),
	(
		"javascript",
		"除いた波括弧の末尾の独立コメントと内側の本体へ足した波括弧",
		"while(alpha) {\n\tif(beta) gamma(\n\t\t1,\n\t\t2\n\t);\n\t// yes\n}\ndelta();\nepsilon();\n",
		"while(alpha) if(beta) {\n\tgamma(\n\t\t1,\n\t\t2\n\t);\n}\n// yes\ndelta();\nepsilon();\n",
		(
			("コメントの脱落", "// yes\n", ""),
			("内側の本体の中への移動", "}\n// yes\n", "// yes\n}\n"),
			("後の文の後への移動", "// yes\ndelta();\n", "delta();\n// yes\n"),
			("コメントの変更", "// yes", "// no"),
			("文の本体の中への移動", "}\n// yes\ndelta();\n", "\tdelta();\n}\n// yes\n")
		)
	),
	(
		"cpp",
		"通らない腕の中のインクルードの後の定数の条件",
		"#if 0\n#include \"alpha.h\"\n#endif\n#if 0\nint beta;\n#endif\n#if 1\nint gamma;\n#else\n#include \"delta.h\"\n#endif\n#if 1\nint epsilon;\n#endif\n",
		"#if false\n#include \"alpha.h\"\n#endif\n#if false\nint beta;\n#endif\n#if true\nint gamma;\n#else\n#include \"delta.h\"\n#endif\n#if true\nint epsilon;\n#endif\n",
		(
			("条件の反転", "#if false\nint beta;", "#if true\nint beta;"),
			("条件の後の反転", "#if true\nint epsilon;", "#if false\nint epsilon;"),
			("インクルードの脱落", "#include \"alpha.h\"\n", "")
		)
	),
	(
		"cpp",
		"通る腕の中のインクルードの後の定数の条件",
		"#if 1\n#include \"alpha.h\"\n#endif\n#if 0\nint beta;\n#endif\n",
		"#if true\n#include \"alpha.h\"\n#endif\n#if 0\nint beta;\n#endif\n",
		(("未確定の名前への変更", "#if 0", "#if false"), ("条件の反転", "#if 0", "#if 1"))
	),
	(
		"cpp",
		"条件分岐で離れた else の後の返戻の補完",
		"void f(int a) {\n\tif (a == 1) {\n\t\tg();\n\t\tn();\n\t}\n#ifdef ALPHA\n\telse if (a == 2) {\n\t\th();\n\t\tn();\n\t}\n#endif\n\telse {\n\t\tm();\n\t\treturn;\n\t}\n}\n",
		"void f(int a) {\n\tif(a == 1) {\n\t\tg();\n\t\tn();\n\t}\n\t#ifdef ALPHA\n\telse if(a == 2) {\n\t\th();\n\t\tn();\n\t}\n\t#endif\n\telse {\n\t\tm();\n\t\treturn;\n\t}\n\treturn;\n}\n",
		(
			("腕の中の返戻の脱落", "\t\tm();\n\t\treturn;\n", "\t\tm();\n"),
			("文の脱落", "\t\th();\n", ""),
			("補完の後の文", "\treturn;\n}\n", "\treturn;\n\tm();\n}\n")
		)
	),
	(
		"javascript",
		"内側のブロックの let の外の書込と外側の束縛",
		"function f(e) {\n\tlet alpha = e;\n\treturn function() {\n\t\t{\n\t\t\tlet alpha;\n\t\t}\n\t\talpha = 2;\n\t};\n}\nfunction g(e) {\n\tlet beta = e;\n\ttry {\n\t\th();\n\t} catch(error) {\n\t\tbeta = 1;\n\t}\n\treturn beta;\n}\n",
		"function f(e) {\n\tlet alpha = e;\n\treturn function() {\n\t\t{\n\t\t\tlet alpha;\n\t\t}\n\t\talpha = 2;\n\t};\n}\nfunction g(e) {\n\tlet beta = e;\n\ttry {\n\t\th();\n\t} catch(error) {\n\t\tbeta = 1;\n\t}\n\treturn beta;\n}\n",
		(("書込の在る束縛の不変指定", "let alpha = e", "const alpha = e"), ("catch の中で書込む束縛の不変指定", "let beta = e", "const beta = e"))
	),
	(
		"java",
		"定数でないフィールドから作る局所変数の final",
		"class A {\n\tString alpha = \"x\";\n\tboolean f() {\n\t\tString beta = alpha;\n\t\treturn (beta + \"y\") == \"xy\";\n\t}\n}\n",
		"class A {\n\tString alpha = \"x\";\n\tboolean f() {\n\t\tfinal String beta = alpha;\n\t\treturn beta + \"y\" == \"xy\";\n\t}\n}\n",
		(("値の変更", "beta = alpha", "beta = \"x\""), ("比較の変更", "==", "!="))
	),
	(
		"java",
		"匿名クラスのメンバーと同じ名前の局所変数の final",
		"class A {\n\tvoid f() {\n\t\tint beta = g();\n\t\th(new B() {\n\t\t\tint beta = 1;\n\t\t\tvoid k() {\n\t\t\t\tbeta = 2;\n\t\t\t}\n\t\t});\n\t\tp(beta);\n\t}\n}\n",
		"class A {\n\tvoid f() {\n\t\tfinal int beta = g();\n\t\th(new B() {\n\t\t\tint beta = 1;\n\t\t\tvoid k() {\n\t\t\t\tbeta = 2;\n\t\t\t}\n\t\t});\n\t\tp(beta);\n\t}\n}\n",
		(("代入の在るメンバーの final", "\t\t\tint beta = 1;", "\t\t\tfinal int beta = 1;"), ("代入の脱落", "\t\t\t\tbeta = 2;\n", ""))
	),
	(
		"java",
		"説明へ統合する通常コメントの参照",
		"class A {\n\t/*\n\t * @see B#get(int)\n\t */\n\tint get(int rgb) {\n\t\treturn rgb;\n\t}\n}\n",
		"class A {\n\t/**\n\t *\n\t * @param rgb\n\t * @return\n\t * @see B#get(int)\n\t */\n\tint get(int rgb) {\n\t\treturn rgb;\n\t}\n}\n",
		(("参照の変更", "B#get", "B#set"), ("参照の脱落", "\t * @see B#get(int)\n", ""))
	),
	(
		"java",
		"空の本体のコメントと前の通常コメントの統合",
		"class A {\n\t/*\n\t * @see B#get\n\t */\n\tvoid get() {\n\t\t// one\n\t}\n}\n",
		"class A {\n\t/**\n\t *\n\t * @see B#get\n\t * one\n\t */\n\tvoid get() {}\n}\n",
		(("本体のコメントの脱落", "\t * one\n", ""), ("本文の変更", "one", "two"), ("参照の変更", "B#get", "B#set"))
	),
	(
		"java",
		"行を跨ぐ行内のコード",
		"abstract class A {\n\t/**\n\t * Alpha\n\t * @param first one\n\t * @param second can be {@code\n\t * null} when none\n\t */\n\tabstract void run(String first, String second);\n}\n",
		"abstract class A {\n\t/**\n\t * Alpha\n\t * @param first one\n\t * @param second can be {@code\n\t * null} when none\n\t */\n\tabstract void run(String first, String second);\n}\n",
		(("項目の説明の変更", "first one", "first two"), ("行の脱落", "\t * null} when none\n", ""), ("名前の変更", "@param second", "@param third"))
	),
	(
		"javascript",
		"外側の本体の最後の文に為る条件の本体の，除いた波括弧の行末コメント",
		"function f(a, b) {\n\tif(a) {\n\t\tone();\n\t\tif(b) {\n\t\t\ttwo();\n\t\t} // yes\n\t}\n\tthree();\n}\n",
		"function f(a, b) {\n\tif(a) {\n\t\tone();\n\t\tif(b) two(); // yes\n\t}\n\tthree();\n}\n",
		(
			("コメントの脱落", " // yes", ""),
			("本文の変更", "// yes", "// no"),
			("外側の閉じの行末への移動", " // yes\n\t}", "\n\t} // yes"),
			("前の文の行末への移動", "one();\n\t\tif(b) two(); // yes", "one(); // yes\n\t\tif(b) two();"),
			("後の文の行末への移動", " // yes\n\t}\n\tthree();", "\n\t}\n\tthree(); // yes")
		)
	),
	(
		"c",
		"マクロの本文の，行連結の間の１行のコメント",
		"int count;\n\n#define TEST(name) \\\n\tone(name); \\\n\t/* value */ \\\n\ttwo(name);\n",
		"int count;\n\n// value\n#define TEST(name) one(name); two(name);\n",
		(
			("コメントの脱落", "// value\n", ""),
			("本文の変更", "value", "volume"),
			("前の宣言の前への移動", "int count;\n\n// value\n", "// value\nint count;\n\n"),
			("呼出の脱落", " two(name);", "")
		)
	),
	(
		"javascript",
		"クォートの種類の変わる文字列の後の文中コメント",
		"var alpha = ['first' /* two */, second];\n",
		"var alpha = [\"first\" /* two */, second];\n",
		(
			("コメントの脱落", " /* two */", ""),
			("本文の変更", "/* two */", "/* ten */"),
			("後の要素への移動", " /* two */, second", ", second /* two */"),
			("前の要素の前への移動", "\"first\" /* two */", "/* two */ \"first\""),
			("文字列の変更", "\"first\"", "\"fast\"")
		)
	),
	(
		"javascript",
		"関数の本体の中のオブジェクトのメソッドのドキュメントの綴り",
		"(function() {\n\tvar alpha = {\n\t\t/**\n\t\t * one\n\t\t * @returns {remove}\n\t\t */\n\t\tremove: function remove() {\n\t\t\treturn this;\n\t\t},\n\t\tbeta: 1\n\t};\n})();\n",
		"(function() {\n\tvar alpha = {\n\t\t/**\n\t\t * one\n\t\t * @return {remove}\n\t\t */\n\t\tremove: function remove() {\n\t\t\treturn this;\n\t\t},\n\t\tbeta: 1\n\t};\n})();\n",
		(
			("項目の脱落", "\t\t * @return {remove}\n", ""),
			("型の変更", "{remove}", "{beta}"),
			("説明の脱落", "\t\t * one\n", ""),
			(
				"別のメンバーへの移動",
				"\t\t/**\n\t\t * one\n\t\t * @return {remove}\n\t\t */\n\t\tremove: function remove() {\n\t\t\treturn this;\n\t\t},\n",
				"\t\tremove: function remove() {\n\t\t\treturn this;\n\t\t},\n\t\t/**\n\t\t * one\n\t\t * @return {remove}\n\t\t */\n"
			)
		)
	),
	(
		"cpp",
		"残した到達しない返戻と，別の関数の許可変換",
		"void f(int a) {\n\tif (a == 1) {\n\t\tg();\n\t\treturn;\n\t} else {\n\t\th();\n\t\treturn;\n\t}\n\treturn;\n}\nvoid k(int a) {\n\tif (a) {\n\t\tm();\n\t}\n}\n",
		"void f(int a) {\n\tif(a == 1) {\n\t\tg();\n\t\treturn;\n\t} else {\n\t\th();\n\t\treturn;\n\t}\n\treturn;\n}\nvoid k(int a) {\n\tif(a) m();\n\treturn;\n}\n",
		(
			("前の返戻の脱落", "\t\tg();\n\t\treturn;\n", "\t\tg();\n"),
			("呼出の脱落", "\t\th();\n", ""),
			("返戻の前への移動", "\tif(a) m();\n\treturn;\n", "\treturn;\n\tif(a) m();\n")
		)
	),
	(
		"c",
		"名前の添字だけへ置換するマクロを使う式の括弧の除去",
		"#define P(x) table[(x)][x + 1]\nint one(int a) {\n\ta = 1 ^ (P(a) & 3);\n\treturn a;\n}\n",
		"#define P(x) table[(x)][x + 1]\nint one(int a) {\n\ta = 1 ^ P(a) & 3;\n\treturn a;\n}\n",
		(
			("演算子の変更", "& 3", "| 3"),
			("実引数の変更", "P(a)", "P(1)"),
			("置換の変更", "#define P(x) table[(x)][x + 1]\n", "#define P(x) table[(x)] | x\n")
		)
	),
	(
		"c",
		"括弧で包む置換のマクロの呼出だけへ置換するマクロを使う式の括弧の除去",
		"#define Q(x) ((x) | 4)\n#define P(x) Q((x))\nint one(int a) {\n\ta = 1 ^ (P(a) & 3);\n\treturn a;\n}\n",
		"#define Q(x) ((x) | 4)\n#define P(x) Q((x))\nint one(int a) {\n\ta = 1 ^ P(a) & 3;\n\treturn a;\n}\n",
		(
			("演算子の変更", "& 3", "| 3"),
			("実引数の変更", "P(a)", "P(1)"),
			("置換の変更", "#define Q(x) ((x) | 4)\n#define P(x) Q((x))\n", "#define Q(x) (x) | 4\n#define P(x) Q((x))\n")
		)
	),
	(
		"c",
		"仮引数でない１つの名前へ置換するマクロを使う式の括弧の除去",
		"#define P(x) NULL\nint one(int a) {\n\ta = 1 ^ (P(a) & 3);\n\treturn a;\n}\n",
		"#define P(x) NULL\nint one(int a) {\n\ta = 1 ^ P(a) & 3;\n\treturn a;\n}\n",
		(("演算子の変更", "& 3", "| 3"), ("実引数の変更", "P(a)", "P(1)"), ("置換の変更", "#define P(x) NULL\n", "#define P(x) x\n"))
	),
	(
		"cpp",
		"キャストした物への代入の左辺の括弧",
		"void f(double *a, int b) {\n\t((float &) a[2 * b]) /= b;\n\treturn;\n}\n",
		"void f(double *a, int b) {\n\t(float &)a[2 * b] /= b;\n\treturn;\n}\n",
		(
			("キャストの対象の変更", "(float &)a[2 * b] /= b", "(float &)(a[2 * b] /= b)"),
			("キャストの脱落", "(float &)", ""),
			("型の変更", "float", "long"),
			("演算子の変更", "/=", "=")
		)
	),
	(
		"cpp",
		"代入の値のキャストの括弧",
		"int f(double *a, int b) {\n\treturn (int) (a[b] = b);\n}\n",
		"int f(double *a, int b) {\n\treturn (int)(a[b] = b);\n}\n",
		(("括弧の除去", "(int)(a[b] = b)", "(int)a[b] = b"), ("値の変更", "= b)", "= 1)"))
	),
	(
		"c",
		"仮引数だけへ置換するマクロを使う式の括弧の保持",
		"#define P(x) x\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		"#define P(x) x\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		(("括弧の除去", "(P(a | 4) & 3)", "P(a | 4) & 3"),)
	),
	(
		"c",
		"仮引数の添字へ置換するマクロを使う式の括弧の保持",
		"#define P(x) x[0]\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		"#define P(x) x[0]\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		(("括弧の除去", "(P(a | 4) & 3)", "P(a | 4) & 3"),)
	),
	(
		"c",
		"仮引数の呼出へ置換するマクロを使う式の括弧の保持",
		"#define P(x) x(1)\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		"#define P(x) x(1)\nint one(int a) {\n\ta = 1 ^ (P(a | 4) & 3);\n\treturn a;\n}\n",
		(("括弧の除去", "(P(a | 4) & 3)", "P(a | 4) & 3"),)
	),
	(
		"cpp",
		"修飾名の前の型の語と，前置のマクロを持つ関数の返戻の補完",
		"template <typename A>\nINLINE void beta::one(const A &v) {\n\ttwo(v);\n\tthree();\n}\n",
		"template<typename A> INLINE void beta::one(const A &v) {\n\ttwo(v);\n\tthree();\n\treturn;\n}\n",
		(
			("マクロの脱落", "INLINE void", "void"),
			("所属の変更", "beta::one", "gamma::one"),
			("呼出の脱落", "\ttwo(v);\n", ""),
			("返戻の前への移動", "\tthree();\n\treturn;\n", "\treturn;\n\tthree();\n"),
			("値の返戻", "return;", "return 1;")
		)
	),
	(
		"cpp",
		"修飾名の前の値の型の語と，前置のマクロを持つ関数",
		"INLINE int beta::one(int v) {\n\ttwo(v);\n\tthree();\n}\n",
		"INLINE int beta::one(int v) {\n\ttwo(v);\n\tthree();\n}\n",
		(("値を返す関数の空の返戻", "\tthree();\n", "\tthree();\n\treturn;\n"),)
	),
	(
		"javascript",
		"空白を挟まずに区切子の後に続く記号を持つ独立コメントの，ドキュメントへの統合",
		"// one\n// can fetch no file:// URL, two\nfunction alpha() {\n\tbeta();\n\tgamma();\n}\n",
		"/**\n * one\n * can fetch no file: // URL, two\n */\nfunction alpha() {\n\tbeta();\n\tgamma();\n\treturn;\n}\n",
		(("記号の後の脱落", " // URL, two", ""), ("行の脱落", " * one\n", ""), ("本文の変更", "URL", "URI"), ("記号の前の変更", "file:", "files:"))
	),
	(
		"javascript",
		"畳んだメンバーの説明と説明対象自身のドキュメント",
		"/**\n * alpha\n * @type {Object}\n */\nconst alpha = {\n\t/** one */\n\tbeta: 1\n};\n",
		"/**\n * alpha\n * @type {Object}\n */\n// one\nconst alpha = { beta: 1 };\n",
		(("メンバーの説明の脱落", "// one\n", ""), ("メンバーの説明の変更", "one", "two"), ("型の変更", "{Object}", "{Array}"))
	),
	(
		"javascript",
		"畳んだメンバーのドキュメントの項目の順",
		"const alpha = {\n\t/**\n\t * @type {number}\n\t * @description one\n\t */\n\tbeta: 1,\n\t/**\n\t * @type {string}\n\t * @description two\n\t */\n\tgamma: 2\n};\n",
		"// @type {number}\n// @description one\n// @type {string}\n// @description two\nconst alpha = { beta: 1, gamma: 2 };\n",
		(
			("行の脱落", "// @type {string}\n", ""),
			(
				"説明の入替",
				"// @description one\n// @type {string}\n// @description two\n",
				"// @description two\n// @type {string}\n// @description one\n"
			),
			("本文の変更", "@description two", "@description three")
		)
	),
	(
		"javascript",
		"他の定義と同じ項目を持つ畳んだメンバーのドキュメント",
		"/**\n * eta\n * @since 1.0.0\n */\nfunction eta() {}\nconst alpha = {\n\t/**\n\t * one\n\t * @since 1.0.0\n\t */\n\tbeta: 1\n};\n",
		"/**\n * eta\n * @since 1.0.0\n */\nfunction eta() {}\n\n// one\n// @since 1.0.0\nconst alpha = { beta: 1 };\n",
		(("メンバーの項目の脱落", "// @since 1.0.0\n", ""), ("メンバーの説明の脱落", "// one\n", ""), ("他の定義の項目の脱落", " * @since 1.0.0\n", ""))
	),
	(
		"java",
		"見出の行末コメント",
		"class A { // one\n\tint alpha = 1;\n\tint beta = 2;\n}\n",
		"class A { // one\n\tint alpha = 1;\n\tint beta = 2;\n}\n",
		(("脱落", " // one", ""), ("本文の変更", "one", "two"), ("後のメンバーの行末への移動", "{ // one\n\tint alpha = 1;", "{\n\tint alpha = 1; // one"))
	),
	(
		"java",
		"メンバーの間の文中コメント",
		"class A {\n\tint alpha = 1; /* one */ int beta = 2;\n}\n",
		"class A {\n\tint alpha = 1;\n\t/* one */ int beta = 2;\n}\n",
		(("脱落", "/* one */ ", ""), ("独立行への変更", "/* one */ ", "// one\n\t"), ("前のメンバーの行末への移動", ";\n\t/* one */ int", "; // one\n\tint"))
	),
	(
		"javascript",
		"行頭のカンマの前の独立コメント",
		"var alpha = {\n\tbeta: 1\n\t// one\n\t, gamma: 2\n};\n",
		"var alpha = {\n\t// one\n\tbeta: 1,\n\tgamma: 2\n};\n",
		(
			("脱落", "\t// one\n", ""),
			("本文の変更", "one", "two"),
			("後の文への移動", "\t// one\n\tbeta: 1,\n\tgamma: 2\n};\n", "\tbeta: 1,\n\tgamma: 2\n};\n// one\n")
		)
	),
	(
		"kotlin",
		"見出の中の匿名オブジェクトの空の本体のコメント",
		"class Alpha(val beta: Beta) {\n\tconstructor() : this(\n\t\tbeta = object : Beta {\n\t\t\toverride fun gamma() {\n\t\t\t\t/* one */\n\t\t\t}\n\n\t\t\toverride fun delta() {\n\t\t\t\teta()\n\t\t\t}\n\t\t}\n\t)\n}\n",
		"class Alpha(val beta: Beta) {\n\t/**\n\t * one\n\t */\n\tconstructor() : this(\n\t\tbeta=object : Beta {\n\t\t\toverride fun gamma() {}\n\n\t\t\toverride fun delta() {\n\t\t\t\teta()\n\t\t\t}\n\t\t}\n\t)\n}\n",
		(("脱落", "\t/**\n\t * one\n\t */\n", ""), ("本文の変更", "one", "two"), ("呼出の脱落", "\t\t\t\teta()\n", ""))
	),
	(
		"kotlin",
		"仮引数の既定値の匿名オブジェクトの空の本体のコメント",
		"fun alpha(beta: Beta = object : Beta {\n\toverride fun gamma() {\n\t\t/* one */\n\t}\n}) {\n\teta(beta)\n}\n",
		"/**\n * one\n * @param beta\n */\nfun alpha(\n\tbeta: Beta = object : Beta {\n\t\toverride fun gamma() {}\n\t}\n) {\n\teta(beta)\n}\n",
		(
			("脱落", " * one\n", " *\n"),
			("本文の変更", "one", "two"),
			(
				"本体の先頭への移動",
				" * one\n * @param beta\n */\nfun alpha(\n\tbeta: Beta = object : Beta {\n\t\toverride fun gamma() {}\n\t}\n) {\n",
				" *\n * @param beta\n */\nfun alpha(\n\tbeta: Beta = object : Beta {\n\t\toverride fun gamma() {}\n\t}\n) {\n\t// one\n"
			)
		)
	),
	(
		"php",
		"PHPDoc に無い returns のタグ",
		"<?php\n/**\n * alpha\n * @param int $beta one\n * @returns $this\n * @throws E\n */\nfunction f($beta) {\n\treturn g();\n}\n",
		"<?php\n/**\n * alpha\n * @param int $beta one\n * @return\n * @throws E\n * @returns $this\n */\nfunction f($beta) {\n\treturn g();\n}\n",
		(("脱落", " * @returns $this\n", ""), ("本文の変更", "@returns $this", "@returns $that"), ("失敗条件の脱落", " * @throws E\n", ""))
	),
	(
		"php",
		"PHPDoc に無い brief のタグ",
		"<?php\n/**\n * @brief alpha\n * @param int $beta one\n */\nfunction f($beta) {\n\tg();\n}\n",
		"<?php\n/**\n *\n * @param int $beta one\n * @brief alpha\n */\nfunction f($beta) {\n\tg();\n}\n",
		(("脱落", " * @brief alpha\n", ""), ("本文の変更", "alpha", "gamma"), ("仮引数の説明の変更", "one", "two"))
	),
	(
		"php",
		"変数の記号で始まる最初の語を持つ仮引数の項目",
		"<?php\n/**\n * alpha\n * @param $|string $beta one\n * @param int $gamma two\n */\nfunction f($beta, $gamma) {\n\tg();\n}\n",
		"<?php\n/**\n * alpha\n * @param $beta\n * @param int $gamma two\n * @param $|string $beta one\n */\nfunction f($beta, $gamma) {\n\tg();\n}\n",
		(("脱落", " * @param $|string $beta one\n", ""), ("説明の変更", "one", "three"), ("他の項目の説明の脱落", "$gamma two", "$gamma"))
	),
	(
		"java",
		"波括弧の無い本体の行末コメント",
		"class A {\n\tvoid f() {\n\t\tif (alpha)\n\t\t\tbeta(); // one\n\t\tgamma();\n\t}\n}\n",
		"class A {\n\tvoid f() {\n\t\tif(alpha) {\n\t\t\tbeta(); // one\n\t\t}\n\t\tgamma();\n\t}\n}\n",
		(
			("脱落", " // one", ""),
			("制御構文の後への移動", "beta(); // one\n\t\t}", "beta();\n\t\t} // one"),
			("後の文への移動", " // one\n\t\t}\n\t\tgamma();", "\n\t\t}\n\t\tgamma(); // one")
		)
	),
	(
		"java",
		"波括弧を除く本体の見出の行末コメント",
		"class A {\n\tvoid f() {\n\t\tif (alpha\n\t\t\t&& beta) { // one\n\t\t\tgamma();\n\t\t}\n\t\tdelta();\n\t}\n}\n",
		"class A {\n\tvoid f() {\n\t\tif(\n\t\t\talpha && beta\n\t\t) gamma(); // one\n\t\tdelta();\n\t}\n}\n",
		(
			("脱落", " // one", ""),
			("条件の行への移動", "beta\n\t\t) gamma(); // one", "beta // one\n\t\t) gamma();"),
			("後の文への移動", " // one\n\t\tdelta();", "\n\t\tdelta(); // one")
		)
	),
	(
		"java",
		"波括弧を除く拡張 for の見出の行末コメント",
		"class A {\n\tvoid f() {\n\t\tfor (String alpha : g(\n\t\t\t\"b\",\n\t\t\t\"c\")) { // one\n\t\t\th(alpha);\n\t\t}\n\t\tdelta();\n\t}\n}\n",
		"class A {\n\tvoid f() {\n\t\tfor(\n\t\t\tString alpha : g(\"b\", \"c\")\n\t\t) h(alpha); // one\n\t\tdelta();\n\t}\n}\n",
		(("脱落", " // one", ""), ("条件の行への移動", "\"c\")\n\t\t) h(alpha); // one", "\"c\") // one\n\t\t) h(alpha);"))
	),
	(
		"python",
		"無条件の反復の見出の行末コメント",
		"while True:  # one\n\talpha()\n\tbeta()\n",
		"while True: # one\n\talpha()\n\tbeta()\n",
		(("脱落", " # one", ""), ("本体の文への移動", " # one\n\talpha()", "\n\talpha() # one"))
	),
	(
		"javascript",
		"タグで始まるドキュメント記法の本文",
		"function alpha() {\n\t/**<b>one</b> */\n\tbeta();\n\tgamma();\n}\n",
		"function alpha() {\n\t// <b>one</b>\n\tbeta();\n\tgamma();\n}\n",
		(
			("開始の山括弧の脱落", "// <b>", "// b>"),
			("脱落", "\t// <b>one</b>\n", ""),
			("後の文への移動", "\t// <b>one</b>\n\tbeta();\n", "\tbeta();\n\t// <b>one</b>\n")
		)
	),
	(
		"go",
		"関数の直前の積んだディレクティブ",
		"package a\n\n//go:norace\n//go:noinline\nfunc alpha() int {\n\treturn 1\n}\n",
		"package a\n\n// alpha\n//go:norace\n//go:noinline\nfunc alpha() int {\n\treturn 1\n}\n",
		(
			("脱落", "//go:norace\n", ""),
			("本文の変更", "noinline", "nosplit"),
			("宣言の後への移動", "//go:noinline\nfunc alpha() int {\n\treturn 1\n}\n", "func alpha() int {\n\treturn 1\n}\n//go:noinline\n")
		)
	),
	(
		"rust",
		"属性を持つ関数の空の本体のコメント",
		"#[test]\nfn alpha() {\n\t// one\n}\n\n#[test]\nfn beta() {\n\tgamma();\n}\n",
		"/**\n * one\n */\n#[test]\nfn alpha() {}\n\n/**\n *\n */\n#[test]\nfn beta() {\n\tgamma();\n}\n",
		(
			("脱落", " * one\n", " *\n"),
			("本文の変更", "one", "two"),
			("後の関数への移動", " * one\n */\n#[test]\nfn alpha() {}\n\n/**\n *\n", " *\n */\n#[test]\nfn alpha() {}\n\n/**\n * one\n")
		)
	),
	(
		"javascript",
		"公開する宣言の畳んだメンバーの説明",
		"export const alpha = {\n\t/** one */\n\tbeta: 1\n};\nfunction gamma() {\n\tdelta();\n\treturn;\n}\n",
		"// one\nexport const alpha = { beta: 1 };\nfunction gamma() {\n\tdelta();\n\treturn;\n}\n",
		(
			("脱落", "// one\n", ""),
			("本文の変更", "one", "two"),
			("後の文への移動", "// one\nexport const alpha = { beta: 1 };\n", "export const alpha = { beta: 1 };\n// one\n")
		)
	),
	(
		"javascript",
		"説明の中の疑問符の連なりの後の空白",
		"/**\n * alpha ??  beta\n */\nfunction alpha() {\n\tgamma();\n\treturn;\n}\n",
		"/**\n * alpha??\n * beta\n */\nfunction alpha() {\n\tgamma();\n\treturn;\n}\n",
		(("疑問符の脱落", "??", "?"), ("本文の変更", "beta", "delta"), ("行の脱落", " * beta\n", ""))
	),
	(
		"c",
		"全ての腕が定義する閉じた条件分岐のマクロ",
		"#include <stdio.h>\n#ifndef ALPHA\n#define BETA(a) (gamma[(a)&0x7f])\n#else\n#define BETA(a) (gamma[delta[a]&0x7f])\n#endif\nint zeta(int n) {\n\tif ((n == 0) && (BETA(n) == 2)) return 1;\n\treturn 0;\n}\n",
		"#include <stdio.h>\n#ifndef ALPHA\n#define BETA(a) (gamma[(a)&0x7f])\n#else\n#define BETA(a) (gamma[delta[a]&0x7f])\n#endif\nint zeta(int n) {\n\tif(n == 0 && BETA(n) == 2) return 1;\n\treturn 0;\n}\n",
		(("結合の変更", "n == 0 && BETA(n) == 2", "n == (0 && BETA(n)) == 2"), ("置換の変更", "delta[a]", "delta[0]"))
	),
	(
		"cpp",
		"型引数に関数の型を持つ単一文の本体",
		"void alpha(int args) {\n\tif (eta) {\n\t\tBox<R(Args)>::beta(args);\n\t} else {\n\t\ttheta();\n\t}\n}\n",
		"void alpha(int args) {\n\tif(eta) Box<R(Args)>::beta(args);\n\telse theta();\n\treturn;\n}\n",
		(("型の変更", "R(Args)", "R()"), ("文の移動", "else theta();", "theta();"), ("文の脱落", " Box<R(Args)>::beta(args);", ";"))
	),
	(
		"javascript",
		"説明へ統合する括弧の中の疑問符と点",
		"// alpha {\n// beta?.gamma\n// }\nfunction delta() {\n\teta();\n}\n",
		"/**\n * alpha {\n * beta? .gamma\n * }\n */\nfunction delta() {\n\teta();\n\treturn;\n}\n",
		(("疑問符の脱落", "beta? .", "beta ."), ("点の脱落", "? .gamma", "? gamma"), ("行の脱落", " * beta? .gamma\n", ""))
	),
	(
		"csharp",
		"畳んだ初期値の中のコメントを持つフィールド",
		"class Alpha {\n\t// one\n\treadonly Pool<Beta> Gamma = new Pool<Beta>(\n\t\t// two\n\t\t() => new Beta(),\n\t\t// three\n\t\t32\n\t);\n\tint delta;\n}\n",
		"class Alpha {\n\t// one\n\t// two\n\t// three\n\treadonly Pool<Beta> Gamma = new Pool<Beta>(() => new Beta(), 32);\n\tint delta;\n}\n",
		(
			("脱落", "\t// two\n", ""),
			("本文の変更", "three", "four"),
			(
				"後のフィールドへの移動",
				"\t// three\n\treadonly Pool<Beta> Gamma = new Pool<Beta>(() => new Beta(), 32);\n",
				"\treadonly Pool<Beta> Gamma = new Pool<Beta>(() => new Beta(), 32);\n\t// three\n"
			),
			("複製", "// two", "// two\n\t// two")
		)
	),
	(
		"javascript",
		"囲みの記号を持つ複数行の通常コメントから分けた行コメント",
		"/*\n * alpha.js\n * ~~~~~~~~\n *\n * .beta contains gamma.  This adds.\n * :delta: one, two.\n */\nzeta();\n",
		"// alpha.js\n// ~~~~~~~~\n// .beta contains gamma.  This adds.\n// :delta: one, two.\nzeta();\n",
		(
			("行の脱落", "// :delta: one, two.\n", ""),
			("本文の変更", "gamma", "theta"),
			("囲みの記号の脱落", "// ~~~~~~~~\n", ""),
			("後の文の後への移動", "// :delta: one, two.\nzeta();\n", "zeta();\n// :delta: one, two.\n")
		)
	),
	(
		"java",
		"畳んだ列挙の，説明対象の無いドキュメントの記法",
		"enum Alpha {\n\t/** one */\n\tBETA(\"\"),\n\t/** two */\n\tGAMMA(\"\")\n\t/** three */\n}\nclass Delta {\n\tint epsilon;\n}\n",
		"// one\n// two\n// three\nenum Alpha { BETA(\"\"), GAMMA(\"\") }\n\nclass Delta {\n\tint epsilon;\n}\n",
		(
			("脱落", "// three\n", ""),
			("本文の変更", "three", "four"),
			("後の型への移動", "// three\nenum Alpha { BETA(\"\"), GAMMA(\"\") }\n\n", "enum Alpha { BETA(\"\"), GAMMA(\"\") }\n\n// three\n")
		)
	),
	(
		"go",
		"ドキュメントとする行コメントの本文の積んだ記号",
		"package a\n\n// alpha:// beta\nfunc delta() {\n\teta()\n}\n",
		"package a\n\n// alpha: // beta\nfunc delta() {\n\teta()\n}\n",
		(("脱落", "// alpha: // beta\n", ""), ("本文の変更", "beta", "gamma"), ("本文の一部の脱落", ": // beta", ""))
	),
	(
		"scss",
		"記録を跨ぐ括弧の中の句点",
		"// alpha (beta. gamma\n\n// delta) eta. zeta\n$a: 1;\n",
		"// alpha (beta gamma\n// delta) eta\n// zeta\n$a: 1;\n",
		(("脱落", "// delta) eta\n", ""), ("本文の変更", "gamma", "omega"), ("宣言の後への移動", "// zeta\n$a: 1;\n", "$a: 1;\n// zeta\n"))
	),
	(
		"tsx",
		"既定の公開の関数の見出のコメント",
		"export default function alpha({\n\tbeta,\n\t// one\n}: Props) {\n\treturn beta;\n}\n",
		"/**\n * one\n * @param beta\n * @return\n */\nexport default function alpha({ beta }: Props) {\n\treturn beta;\n}\n",
		(("脱落", " * one\n", " *\n"), ("本文の変更", "one", "two"), ("仮引数の変更", "{ beta }", "{ gamma }"))
	),
	(
		"swift",
		"仮引数の一覧のインデントの無い継続行",
		"/// Alpha\n///\n/// - Parameters:\n///   - beta: one\n///   - gamma: two at the\n/// three.\n///   - delta: four\n/// - Returns: five\nfunc alpha(beta: Int, gamma: Int, delta: Int) -> Int {\n\treturn beta\n}\n",
		"/**\n * Alpha\n * - Parameter beta: one\n * - Parameter gamma: two at the\n * three\n * - Parameter delta: four\n * - Returns: five\n */\nfunc alpha(beta: Int, gamma: Int, delta: Int) -> Int {\n\treturn beta\n}\n",
		(
			("継続行の脱落", " * three\n", ""),
			("後の項目の脱落", "delta: four", "delta:"),
			("説明の変更", "four", "six"),
			("戻値の説明の脱落", "Returns: five", "Returns:")
		)
	),
	(
		"swift",
		"戻値の型を省く非同期の関数のドキュメント",
		"/// Load.\nfunc d(filename: String) async {\n\te()\n}\n",
		"/**\n * Load\n * - Parameter filename:\n */\nfunc d(filename: String) async {\n\te()\n\treturn\n}\n",
		(("概要の脱落", " * Load\n", " *\n"),)
	),
	(
		"swift",
		"ドキュメントを持つ束縛の並びの統合",
		"struct A {\n\tlet from: B?\n\tlet start: C\n\t/// One.\n\tstatic let slide = 0.35, total = 0.65\n}\n",
		"struct A {\n\tlet from: B?, start: C\n\t/**\n\t * One\n\t */\n\tstatic let slide = 0.35, total = 0.65\n}\n",
		(("脱落", "\t/**\n\t * One\n\t */\n", ""), ("本文の変更", "One", "Two"), ("初期値の変更", "0.65", "0.75"))
	)
)

for language, title, reading, kept, breaks in SOURCE_READING_CASES:
	SELF_CHECK_PAIRS.append((language, title, reading, kept, True))
	SELF_CHECK_PAIRS.extend(
		(language, title + "：" + label, reading, kept.replace(old, new, 1), False) for label, old, new in breaks
	)

# 再代入の在る束縛と，他のスクリプトと共有する最上位の束縛の不変指定の拒否（整形仕様 6.3）
SELF_CHECK_PAIRS.extend(
	(
		(
			"javascript",
			"ブロックの中の再代入の在る束縛の不変指定",
			"if(alpha) {\n\tlet beta = {};\n\tbeta = null;\n}\n",
			"if(alpha) {\n\tconst beta = {};\n\tbeta = null;\n}\n",
			False
		),
		("javascript", "最上位の束縛の不変指定", "let alpha = {};\nbeta(alpha);\n", "const alpha = {};\nbeta(alpha);\n", False),
		(
			"javascript",
			"既定値を持つ再代入の在る分割代入の不変指定",
			"function alpha(beta) {\n\tlet { gamma = 1 } = beta;\n\tgamma = 2;\n\teta(gamma);\n}\n",
			"function alpha(beta) {\n\tconst { gamma = 1 } = beta;\n\tgamma = 2;\n\teta(gamma);\n}\n",
			False
		),
		(
			"java",
			"定数と為る局所変数の final",
			"class A {\n\tboolean f() {\n\t\tString beta = \"x\";\n\t\treturn (beta + \"y\") == \"xy\";\n\t}\n}\n",
			"class A {\n\tboolean f() {\n\t\tfinal String beta = \"x\";\n\t\treturn beta + \"y\" == \"xy\";\n\t}\n}\n",
			False
		),
		(
			"java",
			"定数のフィールドから作る局所変数の final",
			"class A {\n\tfinal String alpha = \"x\";\n\tboolean f() {\n\t\tString beta = alpha;\n\t\treturn (beta + \"y\") == \"xy\";\n\t}\n}\n",
			"class A {\n\tfinal String alpha = \"x\";\n\tboolean f() {\n\t\tfinal String beta = alpha;\n\t\treturn beta + \"y\" == \"xy\";\n\t}\n}\n",
			False
		),
		(
			"java",
			"再代入の在る局所変数の final",
			"class A {\n\tvoid f() {\n\t\tint beta = g();\n\t\tbeta = 2;\n\t\tp(beta);\n\t}\n}\n",
			"class A {\n\tvoid f() {\n\t\tfinal int beta = g();\n\t\tbeta = 2;\n\t\tp(beta);\n\t}\n}\n",
			False
		)
	)
)

# 閉じた条件分岐の腕の１つが，結合の弱い演算子を括弧の外に持つ時の括弧の除去の拒否（整形仕様 6.4.4）と，本文を当てたドキュメントの後の通常コメントの脱落の拒否（整形仕様 8.6）
SELF_CHECK_PAIRS.extend(
	(
		(
			"c",
			"閉じた条件分岐の腕の置換で結合の変わる括弧の除去",
			"#include <stdio.h>\n#ifndef ALPHA\n#define BETA(a) (gamma[(a)&0x7f])\n#else\n#define BETA(a) gamma[a] || delta\n#endif\nint zeta(int n) {\n\tif ((n == 0) && (BETA(n))) return 1;\n\treturn 0;\n}\n",
			"#include <stdio.h>\n#ifndef ALPHA\n#define BETA(a) (gamma[(a)&0x7f])\n#else\n#define BETA(a) gamma[a] || delta\n#endif\nint zeta(int n) {\n\tif(n == 0 && BETA(n)) return 1;\n\treturn 0;\n}\n",
			False
		),
		(
			"swift",
			"仮引数の一覧を持つドキュメントの後の通常コメント",
			"/// Alpha\n/// - Parameters:\n///   - beta: one\nfunc alpha(beta: Int) {}\nfunc gamma() {\n\t// two\n\teta()\n}\n",
			"/**\n * Alpha\n * - Parameter beta: one\n */\nfunc alpha(beta: Int) {}\nfunc gamma() {\n\teta()\n}\n",
			False
		)
	)
)

# 前処理の条件の全体を包む括弧は後に結合する物が無く（整形仕様 6.4.4），説明の無い項目は空白の数に依らず同じ項目とする（整形仕様 8.1.2）
SELF_CHECK_PAIRS.extend(
	(
		(
			"c",
			"前処理の条件の全体を包む括弧の除去",
			"#include \"alpha.h\"\n#ifndef ALPHA\n#define ALPHA 1 || 2\n#endif\n#if (ALPHA == 1)\nint beta;\n#endif\n",
			"#include \"alpha.h\"\n#ifndef ALPHA\n#define ALPHA 1 || 2\n#endif\n#if ALPHA == 1\nint beta;\n#endif\n",
			True
		),
		(
			"c",
			"前処理の条件の中の，マクロの名前を包む括弧の除去",
			"#include \"alpha.h\"\n#ifndef ALPHA\n#define ALPHA 1 || 2\n#endif\n#if (ALPHA) == 1\nint beta;\n#endif\n",
			"#include \"alpha.h\"\n#ifndef ALPHA\n#define ALPHA 1 || 2\n#endif\n#if ALPHA == 1\nint beta;\n#endif\n",
			False
		),
		(
			"c",
			"宣言の前のドキュメントの，説明の無い項目の空白の数",
			"#include \"alpha.h\"\n/**\n * beta\n * @param  none\n * @return none\n */\nextern void gamma(void);\n",
			"#include \"alpha.h\"\n\n/**\n * beta\n * @param none\n * @return none\n */\nextern void gamma(void);\n",
			True
		),
		(
			"c",
			"宣言の前のドキュメントの，説明の無い項目の脱落",
			"#include \"alpha.h\"\n/**\n * beta\n * @param  none\n * @return none\n */\nextern void gamma(void);\n",
			"#include \"alpha.h\"\n\n/**\n * beta\n * @return none\n */\nextern void gamma(void);\n",
			False
		)
	)
)

# 行の装飾は物理行から読み（整形仕様 5.2），指示の在る原文の宣言も構造の照合と同じく読み，前のメンバーの記法は後の宣言の記法と別の記録とする（整形仕様 8.1.2）
SELF_CHECK_PAIRS.extend(
	(
		(
			"cpp",
			"行の終わりがバックスラッシュの囲みの，行の装飾",
			"/*\n alpha \\\n beta\n*/\n\n#define MSG(flag, fmt, ...) \\\n\tdo { \\\n\t\tif (flag) \\\n\t\t\tgamma(fmt, ##__VA_ARGS__); \\\n\t} while (0)\n",
			"/*\n * alpha \\\n * beta\n */\n#define MSG(flag, fmt, ...) do { if (flag) gamma(fmt, ##__VA_ARGS__); } while (0)\n",
			True
		),
		(
			"cpp",
			"行の終わりがバックスラッシュの囲みの，本文の字の追加",
			"/*\n alpha \\\n beta\n*/\n\n#define MSG(flag, fmt, ...) \\\n\tdo { \\\n\t\tif (flag) \\\n\t\t\tgamma(fmt, ##__VA_ARGS__); \\\n\t} while (0)\n",
			"/*\n * alpha \\\n * * beta\n */\n#define MSG(flag, fmt, ...) do { if (flag) gamma(fmt, ##__VA_ARGS__); } while (0)\n",
			False
		),
		(
			"cpp",
			"指示の在る原文の，関数へのポインターを受取る宣言のドキュメント",
			"#define BETA 1\n\n/**\n * termination\n */\nvoid alpha(void (*callback)(void));\n",
			"#define BETA 1\n\n/**\n * termination\n */\nvoid alpha(void (*callback)());\n",
			True
		),
		(
			"cpp",
			"指示の在る原文の，関数へのポインターを受取る宣言のドキュメントの本文の変更",
			"#define BETA 1\n\n/**\n * termination\n */\nvoid alpha(void (*callback)(void));\n",
			"#define BETA 1\n\n/**\n * beginning\n */\nvoid alpha(void (*callback)());\n",
			False
		),
		(
			"cpp",
			"前のメンバーの記法と後の宣言の記法",
			"class Alpha {\npublic:\n\tstatic int beta(int count);\n\t\t\t///< Split the text\n\n\t/// For memory\n\tstruct Gamma {\n\t\tint first;\n\t};\n};\n",
			"class Alpha {\npublic:\n\tstatic int beta(int count);\n\n\t///< Split the text\n\t/**\n\t * For memory\n\t */\n\tstruct Gamma {\n\t\tint first;\n\t};\n};\n",
			True
		),
		(
			"cpp",
			"前のメンバーの記法の説明の，後の宣言の説明への統合",
			"class Alpha {\npublic:\n\tstatic int beta(int count);\n\t\t\t///< Split the text\n\n\t/// For memory\n\tstruct Gamma {\n\t\tint first;\n\t};\n};\n",
			"class Alpha {\npublic:\n\tstatic int beta(int count);\n\n\t/**\n\t * Split the text\n\t * For memory\n\t */\n\tstruct Gamma {\n\t\tint first;\n\t};\n};\n",
			False
		)
	)
)

# 行内のコードは対応する閉波括弧で終わり（整形仕様 8.4），宣言の読みはストレージクラス指定子と囲むテンプレートに依らない（整形仕様 5.2，6.7）
SELF_CHECK_PAIRS.extend(
	(
		(
			"java",
			"行を跨ぐ行内のコードの中の，行頭のアノテーション",
			"class A {\n\t/**\n\t * Alpha:\n\t * <pre>{@code\n\t * record B(int c) {\n\t *     @One\n\t *     int d() {\n\t *         return c;\n\t *     }\n\t *\n\t *     @Two\n\t *     int e;\n\t * }\n\t * }</pre>\n\t *\n\t * @param beta the beta\n\t * @return the gamma\n\t */\n\tint alpha(int beta) {\n\t\treturn beta;\n\t}\n}\n",
			"class A {\n\t/**\n\t * Alpha:\n\t * <pre>{@code\n\t * record B(int c) {\n\t * @One\n\t * int d() {\n\t * return c;\n\t * }\n\t * @Two\n\t * int e;\n\t * }\n\t * }</pre>\n\t * @param beta the beta\n\t * @return the gamma\n\t */\n\tint alpha(int beta) {\n\t\treturn beta;\n\t}\n}\n",
			True
		),
		(
			"java",
			"行を跨ぐ行内のコードの中の，行頭のアノテーションの脱落",
			"class A {\n\t/**\n\t * Alpha:\n\t * <pre>{@code\n\t * record B(int c) {\n\t *     @One\n\t *     int d() {\n\t *         return c;\n\t *     }\n\t *\n\t *     @Two\n\t *     int e;\n\t * }\n\t * }</pre>\n\t *\n\t * @param beta the beta\n\t * @return the gamma\n\t */\n\tint alpha(int beta) {\n\t\treturn beta;\n\t}\n}\n",
			"class A {\n\t/**\n\t * Alpha:\n\t * <pre>{@code\n\t * record B(int c) {\n\t * @One\n\t * int d() {\n\t * return c;\n\t * }\n\t * int e;\n\t * }\n\t * }</pre>\n\t * @param beta the beta\n\t * @return the gamma\n\t */\n\tint alpha(int beta) {\n\t\treturn beta;\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"記憶域の指定を持つ，関数へのポインターを受取る宣言",
			"extern \"C\" {\nextern void alpha(void (*beta)(void));\n}\n",
			"extern \"C\" {\n\textern void alpha(void (*beta)());\n}\n",
			True
		),
		(
			"cpp",
			"記憶域の指定を持つ，関数へのポインターを受取る宣言の仮引数の変更",
			"extern \"C\" {\nextern void alpha(void (*beta)(void));\n}\n",
			"extern \"C\" {\n\textern void alpha(void (*beta)(int));\n}\n",
			False
		),
		(
			"cpp",
			"記憶域の指定の脱落",
			"extern \"C\" {\nextern void alpha(void (*beta)(void));\n}\n",
			"extern \"C\" {\n\t void alpha(void (*beta)());\n}\n",
			False
		),
		(
			"cpp",
			"テンプレートのクラスのメンバーの宣言の分割",
			"template<> class Alpha<int> {\n\t/// tables\n\tbool one, two;\n};\n",
			"template<> class Alpha<int> {\n\t/**\n\t * tables\n\t */\n\tbool one;\n\tbool two;\n};\n",
			True
		),
		(
			"cpp",
			"テンプレートのクラスのメンバーの宣言の分割と，説明の後の宣言への移動",
			"template<> class Alpha<int> {\n\t/// tables\n\tbool one, two;\n};\n",
			"template<> class Alpha<int> {\n\tbool one;\n\t/**\n\t * tables\n\t */\n\tbool two;\n};\n",
			False
		)
	)
)

# 区切子の後に密着した積んだ記号（整形仕様 8.3.2，8.5.5），説明対象の無い物（整形仕様 8.1.2），必ず通る腕の定義（整形仕様 5.7.2）の読み
SELF_CHECK_PAIRS.extend(
	(
		("cpp", "区切子の直後に密着した積んだ記号の前の空白", "int a; // one;// two\nint b;\n", "int a; // one; // two\nint b;\n", True),
		("cpp", "区切子の直後に密着した積んだ記号の後の論理行の脱落", "int a; // one;// two\nint b;\n", "int a; // one;\nint b;\n", False),
		("cpp", "区切子の直後に密着した積んだ記号の後の論理行の本文の変更", "int a; // one;// two\nint b;\n", "int a; // one; // ten\nint b;\n", False),
		("cpp", "区切子の直後に密着した積んだ記号の論理行の，後の文への移動", "int a; // one;// two\nint b;\n", "int a; // one;\nint b; // two\n", False),
		(
			"cpp",
			"定義の前の囲みのコメントの中の行コメントの記号",
			"/* one // two */\nvoid f() {\n\tg();\n}\n",
			"/**\n * one // two\n */\nvoid f() {\n\tg();\n}\n",
			True
		),
		(
			"cpp",
			"定義の前の囲みのコメントの中の行コメントの記号より後の脱落",
			"/* one // two */\nvoid f() {\n\tg();\n}\n",
			"/**\n * one\n */\nvoid f() {\n\tg();\n}\n",
			False
		),
		(
			"cpp",
			"定義の前の囲みのコメントの中の行コメントの記号の脱落",
			"/* one // two */\nvoid f() {\n\tg();\n}\n",
			"/**\n * one two\n */\nvoid f() {\n\tg();\n}\n",
			False
		),
		(
			"cpp",
			"別の腕を始める指示の前のドキュメント",
			"#ifndef A\nint a;\n/** one */\n#else\nint b;\n#endif\n",
			"#ifndef A\n\nint a;\n\n// one\n#else\n\nint b;\n\n#endif\n",
			True
		),
		(
			"cpp",
			"別の腕を始める指示の前のドキュメントの脱落",
			"#ifndef A\nint a;\n/** one */\n#else\nint b;\n#endif\n",
			"#ifndef A\n\nint a;\n\n#else\n\nint b;\n\n#endif\n",
			False
		),
		(
			"cpp",
			"別の腕を始める指示の前のドキュメントの，別の腕への移動",
			"#ifndef A\nint a;\n/** one */\n#else\nint b;\n#endif\n",
			"#ifndef A\n\nint a;\n\n#else\n\n// one\nint b;\n\n#endif\n",
			False
		),
		(
			"cpp",
			"条件の調べる名前の，腕の中の定義を使う式の括弧の除去",
			"#ifndef A\n#define A(b) 0\n#endif\nint c = (d && A(e)) || f;\n",
			"#ifndef A\n\n#define A(b) 0\n\n#endif\n\nint c = d && A(e) || f;\n",
			False
		),
		(
			"cpp",
			"必ず通る腕の中の，演算子を持つ定義を使う式の括弧の除去",
			"#ifndef A\n#define A(b) 0 || b\n#endif\nint c = (d && A(e)) || f;\n",
			"#ifndef A\n\n#define A(b) 0 || b\n\n#endif\n\nint c = d && A(e) || f;\n",
			False
		),
		(
			"cpp",
			"未読のインクルードの後の，条件分岐の腕の中の定義を使う式の括弧の除去",
			"#include \"z.h\"\n#ifndef A\n#define A(b) 0\n#endif\nint c = (d && A(e)) || f;\n",
			"#include \"z.h\"\n\n#ifndef A\n\n#define A(b) 0\n\n#endif\n\nint c = d && A(e) || f;\n",
			False
		),
		(
			"cpp",
			"制御構文の本体の宣言への波括弧の補完",
			"void f() {\n\tif(a) Lock b(c * 1);\n}\n",
			"void f() {\n\tif(a) {\n\t\tLock b(c * 1);\n\t}\n}\n",
			True
		),
		(
			"cpp",
			"制御構文の本体の宣言の，波括弧の補完に伴う値の変更",
			"void f() {\n\tif(a) Lock b(c * 1);\n}\n",
			"void f() {\n\tif(a) {\n\t\tLock b(c * 2);\n\t}\n}\n",
			False
		),
		(
			"cpp",
			"制御構文でない波括弧の中の宣言の，波括弧の除去",
			"void f() {\n\t{\n\t\tLock b(c * 1);\n\t}\n\tg();\n}\n",
			"void f() {\n\tLock b(c * 1);\n\tg();\n}\n",
			False
		),
		(
			"cpp",
			"条件付の指定子を持つコンストラクターの返戻の補完",
			"#if A\ninline\n#endif\nB::B() : c(1) {\n\td(2);\n}\n",
			"#if A\ninline\n#endif\nB::B() : c(1) {\n\td(2);\n\treturn;\n}\n",
			True
		),
		(
			"cpp",
			"条件付の指定子を持つ戻値の有る関数の返戻の補完",
			"#if A\ninline\n#endif\nint B::e() {\n\td(2);\n}\n",
			"#if A\ninline\n#endif\nint B::e() {\n\td(2);\n\treturn;\n}\n",
			False
		),
		(
			"cpp",
			"文字列化する実引数の中のコメントの両側の空白",
			"#define STR(x) #x\nconst char *s = STR(a/* b */+c);\n",
			"#define STR(x) #x\nconst char *s = STR(a /* b */ +c);\n",
			True
		),
		(
			"cpp",
			"文字列化する実引数の中の，コメントの無い位置の空白",
			"#define STR(x) #x\nconst char *s = STR(a/* b */+c);\n",
			"#define STR(x) #x\nconst char *s = STR(a /* b */ + c);\n",
			False
		)
	)
)
