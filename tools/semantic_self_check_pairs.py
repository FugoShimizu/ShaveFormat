#! /usr/bin/env python3
# 意味比較の自己検査が使う正誤対（言語キー，名前，入力，候補，保存されるか，入力が構文のエラーを含む事を意図するか（省略時は偽））
# 条文から手で作った期待であり，フォーマッターの出力から作らない
from __future__ import annotations

# 条文から定めた意味比較の正誤対（真は保存，偽は拒否）
SELF_CHECK_PAIRS: list[tuple[str, str, str, str, bool]|tuple[str, str, str, str, bool, bool]] = [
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
	(
		"html",
		"SVG の空白の保持",
		"<svg><text xml:space=\"preserve\">A  B</text></svg>",
		"<svg><text xml:space=\"preserve\">A B</text></svg>",
		False
	),
	("html", "空白保持本文", "<pre>Read   Return</pre>", "<pre>Read Return</pre>", False),
	("html", "コメント本文", "<!-- Read   Return -->", "<!-- Read Return -->", False),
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
	("go", "出力注記の変更", "package p\nfunc Example(){\n// Output: a\n}\n", "package p\nfunc Example(){\n// Output: b\n}\n", False),
	("rust", "初期化子の末尾値の破棄", "fn f(){let value={1;};}", "fn f(){let value={1};}", False),
	("rust", "クロージャの末尾値の破棄", "fn f(){let value=||{1;};}", "fn f(){let value=||{1};}", False),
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
	("css", "カスタム値の分離コメント", ".a{--x:a/**/b;}", ".a{--x:ab;}", False),
	("css", "空白を値に持つカスタムプロパティー", ".x{--x:  ;}", ".x{--x: ;}", False),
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
		("go", "文字と UTF8 のバイト", "package p\nvar x=\"\\xC3\\xA9\"", "package p\nvar x=\"Ã©\"", False),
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
			"通常コメントの XML に見える本文の改変",
			"class C {\n\tvoid Body() {\n\t// Body & <value>\n\t}\n}\n",
			"class C {\n\t/**\n\t * <summary>Body &amp; &lt;other&gt;</summary>\n\t */\n\tvoid Body() {}\n}\n",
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
		("swift", "末尾クロージャの所属の変更", "let a=f(g()){x in x}", "let a=f(g(){x in x})", False),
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
		("swift", "クロージャ内の脱出の追加", "func alpha(){run{print(1)}}", "func alpha(){run{print(1);return}}", False),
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
			"無名の幅の属性の所属",
			"struct Box{unsigned :1,[[maybe_unused]] [[deprecated]] :(1+1);};",
			"struct Box{unsigned:1;unsigned [[maybe_unused]] [[deprecated]]:1+1;};",
			True
		),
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
		("無名への名前の追加", "struct Box{unsigned :2,alpha:3;};", "struct Box{unsigned beta:2;unsigned alpha:3;};", False),
		("無名の幅の属性の移動", "struct Box{unsigned :1,[[maybe_unused]] :2;};", "struct Box{unsigned [[maybe_unused]]:1;unsigned:2;};", False),
		("無名の幅の属性の欠落", "struct Box{unsigned :1,[[maybe_unused]] :2;};", "struct Box{unsigned:1;unsigned:2;};", False)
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
			"出力注記の空行の変更",
			"package p\nfunc Example(){\n// Output: Alpha\n\n}\n",
			"package p\nfunc Example(){\n// Output: Alpha\n}\n",
			False
		),
		(
			"go",
			"有効な出力注記の内容の保護",
			"package p\nfunc Example(){\n// Output: Alpha. Beta.\n}\n",
			"package p\nfunc Example(){\n// Output: Alpha\n// Beta\n}\n",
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
			"括弧の中の積んだ記号を区切としない通常コメントの統合",
			"int g;\n\n// (Alpha // Beta) // Gamma\nvoid f() {}\n",
			"int g;\n\n/**\n * (Alpha // Beta)\n * Gamma\n */\nvoid f() {}\n",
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
			"記録を跨ぐ括弧の中の積んだ記号を区切としない通常コメントの統合",
			"int g;\n\n// (Alpha\n// Beta // Gamma)\n// Delta // Epsilon\nvoid f() {}\n",
			"int g;\n\n/**\n * (Alpha\n * Beta // Gamma)\n * Delta\n * Epsilon\n */\nvoid f() {}\n",
			True
		),
		(
			"cpp",
			"行頭の数式のコマンドを説明として纏める",
			"/*! \\f$alpha\\f$ */\n/** Beta */\nvoid f() {}\n",
			"/**\n * \\f$alpha\\f$\n * Beta\n */\nvoid f() {}\n",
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
	("'", "\"") for candidate, should_preserve in (("const alpha=\"ab\";", True), ("const alpha=\"a\\nb\";", False))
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
		("return ", ";")
	) for ending, should_preserve in (("die(1)", False),)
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
			"java",
			"条件から外へ伸びるパターン束縛",
			"class Box{void alpha(Object item){if(flag){if(!(item instanceof Box value))return;}use(item);}}",
			"class Box{void alpha(Object item){if(flag)if(!(item instanceof Box value))return;use(item);}}",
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

# 条件分岐の別の腕の定義（整形仕様 5.7.2），通常コメントの本文・種別・順と独立コメントの配置（整形仕様 8.1.2, 8.5.4, 8.6），纏めたドキュメントの説明と仮引数・戻値の項目の位置（整形仕様 8.4.4, 8.4.6, 8.4.9）の正誤対
SELF_CHECK_PAIRS.extend(
	[
		(
			"c",
			"到達する #if の腕の定義の同じ指示の #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#if OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#if OMEGA\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
			False
		),
		(
			"c",
			"#if defined の腕の定義の #else の腕の使用の隣の括弧の除去",
			"#define BETA 8 << 1\n#if defined(ALPHA)\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n#endif\n",
			"#define BETA 8 << 1\n#if defined(ALPHA)\n#undef BETA\n#define BETA 16\n#else\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n#endif\n",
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
			"纏めたドキュメントの説明の前置と節を始めるタグの後の概要",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/**\n * @brief Delta size\n * @addtogroup Alpha\n * @{\n * @defgroup Beta\n * @brief Gamma box\n * @{\n */\nvoid epsilon(void) {\n\tzeta();\n\treturn;\n}\n",
			True
		),
		(
			"c",
			"纏めたドキュメントの説明を前置しない並び",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/**\n * @addtogroup Alpha\n * @{\n * @defgroup Beta\n * @brief Gamma box\n * @{\n * @brief Delta size\n */\nvoid epsilon(void) {\n\tzeta();\n\treturn;\n}\n",
			False
		),
		(
			"c",
			"節を始めるタグの後の概要の説明への移動",
			"/** @addtogroup Alpha\n * @{\n */\n\n/** @defgroup Beta\n * @brief Gamma box\n * @{\n */\n\n/** @brief Delta size. */\nvoid epsilon(void) {\n\tzeta();\n}\n",
			"/**\n * @brief Delta size\n * @brief Gamma box\n * @addtogroup Alpha\n * @{\n * @defgroup Beta\n * @{\n */\nvoid epsilon(void) {\n\tzeta();\n\treturn;\n}\n",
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
			"到達しない枝だけで定義した名前の到達する使用の隣の括弧の除去",
			"#ifdef ALPHA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = ((count - 1) / BETA) + 1;\n\treturn size;\n}\n",
			"#ifdef ALPHA\n#define BETA 8 << 1\n#endif\nint gamma(int count) {\n\tint size = (count - 1) / BETA + 1;\n\treturn size;\n}\n",
			True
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
			"字のエスケープの後の語を持つドキュメントを纏めて同期する",
			"int g;\n\n/*! \\\\code alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/**\n * \\\\code alpha\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			True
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
			"行頭のインラインのコマンド（`\\ref`）で始まるドキュメントを原文の順で纏める（整形仕様 8.4.4, 8.4.6）",
			"int g;\n\n/*! \\ref Alpha is used */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * \\ref Alpha is used\n * Beta\n */\nvoid Xi() {}\n",
			True
		),
		(
			"cpp",
			"行頭のインラインのコマンド（`\\ref`）を項目の始まりと読み，後の説明を前へ移した候補",
			"int g;\n\n/*! \\ref Alpha is used */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * Beta\n * \\ref Alpha is used\n */\nvoid Xi() {}\n",
			False
		),
		(
			"cpp",
			"行頭のインラインのコマンド（`\\p`）で始まるドキュメントを原文の順で纏める（整形仕様 8.4.4, 8.4.6）",
			"int g;\n\n/*! \\p value is used */\n/** Beta */\nvoid Omicron() {}\n",
			"int g;\n\n/**\n * \\p value is used\n * Beta\n */\nvoid Omicron() {}\n",
			True
		),
		(
			"cpp",
			"行頭のインラインのコマンド（`\\p`）を項目の始まりと読み，後の説明を前へ移した候補",
			"int g;\n\n/*! \\p value is used */\n/** Beta */\nvoid Omicron() {}\n",
			"int g;\n\n/**\n * Beta\n * \\p value is used\n */\nvoid Omicron() {}\n",
			False
		),
		(
			"cpp",
			"説明の本文を示す `\\details` で始まるドキュメントを原文の順で纏める（整形仕様 8.4.4）",
			"int g;\n\n/*! \\details more */\n/** Beta */\nvoid Delta() {}\n",
			"int g;\n\n/**\n * \\details more\n * Beta\n */\nvoid Delta() {}\n",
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
			"地の文だけのドキュメントを纏めて同期する（整形仕様 8.4.6）",
			"int g;\n\n/*! plain alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/**\n * plain alpha\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			True
		),
		(
			"cpp",
			"地の文だけのドキュメントを纏めず，項目だけを寄せた候補",
			"int g;\n\n/*! plain alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * plain alpha\n */\n/**\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
		),
		(
			"cpp",
			"字のエスケープの後の語を持つドキュメントを纏めず，項目だけを寄せた候補",
			"int g;\n\n/*! \\\\code alpha */\n/**\n * Beta\n * @param b y\n * @param a x\n */\nvoid S(int a, int b) {}\n",
			"int g;\n\n/*!\n * \\\\code alpha\n */\n/**\n * Beta\n * @param a x\n * @param b y\n */\nvoid S(int a, int b) {}\n",
			False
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
			"外来内容の統合点（`foreignObject`）の中の HTML の `title` の中身のタグの空白を詰めた候補",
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
			"行頭の `\\include` を持つドキュメントを原文の順で纏める（Doxygen 1.18.0 は段落を分けない，整形仕様 8.4.4, 8.4.6）",
			"int g;\n\n/*! \\include ex.c */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * \\include ex.c\n * Beta\n */\nvoid Xi() {}\n",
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
			"行頭の `\\snippet` を持つドキュメントを原文の順で纏める（Doxygen 1.18.0 は段落を分けない，整形仕様 8.4.4, 8.4.6）",
			"int g;\n\n/*! \\snippet ex.c tag */\n/** Beta */\nvoid Xi() {}\n",
			"int g;\n\n/**\n * \\snippet ex.c tag\n * Beta\n */\nvoid Xi() {}\n",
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
			"トークンの境界を成す文中のコメント（整形仕様 5.3.3）を宣言の終わりに置く（整形仕様 8.6）",
			"a {\n\td: a /* c */-b;\n}\n",
			"a {\n\td: a -b /* c */;\n}\n",
			True
		),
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
			"トークンの境界を成す文中のコメントを，宣言を終える区切の前に置く（整形仕様 5.3.3, 8.5.3）",
			"a {\n\tmargin: 1px/* c */-2px;\n}\n",
			"a {\n\tmargin: 1px/**/-2px /* c */;\n}\n",
			True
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
		("scss", "前に空白の在る符号の後へ空白を足した候補（整形仕様 5.3.3）", "$a: 1 -/* d */2;\n", "$a: 1 - /* d *//**/2;\n", False),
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
			"演算子に接したネストした囲みのコメント（Swift の囲みはネスト出来，tree-sitter-swift はエラーと読む）を，元の隙間へ空白と共に置く（整形仕様 8.5.3）",
			"let s = y +/* p /* n */ q */1\nlet t = s\n",
			"let s = y + /* p /* n */ q */ 1\nlet t = s\n",
			True,
			True
		),
		(
			"swift",
			"演算子に接したネストした囲みのコメントを除いた候補（tree-sitter-swift はネストした囲みをエラーと読む）",
			"let s = y +/* p /* n */ q */1\nlet t = s\n",
			"let s = y + 1\nlet t = s\n",
			False,
			True
		),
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
			"Doxygen が知らないコマンドの行を説明の本文とする統合（整形仕様 8.4.4, 8.4.8）",
			"/** First\n * @custom Hint\n */\n/** Second */\nvoid f() {}\n",
			"/**\n * First\n * @custom Hint\n * Second\n */\nvoid f() {}\n",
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
			"/**\n * \\note alpha\n * Beta\n */\nvoid f() {}\n",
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
			"c",
			"グループの記号だけを閉じないドキュメントの後の通常コメントの統合（整形仕様 8.4.4, 8.4.8）",
			"/**\n * @defgroup Alpha\n * @{\n */\n/* Gamma. */\nvoid beta(void) {}\n",
			"/**\n * Gamma\n * @defgroup Alpha\n * @{\n */\nvoid beta() {}\n",
			True
		),
		(
			"c",
			"グループの記号だけを閉じないドキュメントの後の通常コメントを節の後へ加えた候補（整形仕様 8.4.4）",
			"/**\n * @defgroup Alpha\n * @{\n */\n/* Gamma. */\nvoid beta(void) {}\n",
			"/**\n * @defgroup Alpha\n * @{\n * Gamma\n */\nvoid beta() {}\n",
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
			"閉じない波括弧の字を持つ読めるドキュメントを纏め，間の通常コメントを前に保つ（整形仕様 8.4.6, 8.4.8）",
			"/** Alpha { */\n// Gamma\n/** Beta */\nvoid f() {}\n",
			"// Gamma\n/**\n * Alpha {\n * Beta\n */\nvoid f() {}\n",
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
			"ドキュメントの間の通常コメントを纏めた物の前に保った候補",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"// Gamma\n/**\n * Beta\n * @addtogroup A\n * @{\n */\nvoid beta() {}\n",
			True
		),
		(
			"c",
			"ドキュメントの間の通常コメントを説明へ混ぜた候補",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"/**\n * Beta\n * Gamma\n * @addtogroup A\n * @{\n */\nvoid beta() {}\n",
			False
		),
		(
			"c",
			"ドキュメントの間の通常コメントを除いた候補",
			"/**\n * @addtogroup A\n * @{\n */\n/* Gamma. */\n/**\n * Beta.\n */\nvoid beta(void) {}\n",
			"/**\n * Beta\n * @addtogroup A\n * @{\n */\nvoid beta() {}\n",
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
			"コードの範囲に行内タグの始まりを持つ Markdown 形式のドキュメントの纏め",
			"class A {\n\t/// Use `{@link` here.\n\t// note\n\t/// b\n\tvoid f() {}\n}\n",
			"class A {\n\t// note\n\t/// Use `{@link` here\n\t/// b\n\tvoid f() {}\n}\n",
			True
		),
		(
			"javascript",
			"行内タグの外の閉じない波括弧を持つドキュメントの纏め",
			"/** a { x */\n// note\n/** b */\nfunction f() {}\n",
			"// note\n/**\n * a { x\n * b\n */\nfunction f() {}\n",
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
		("javascript", "前にコードの無い区切だけの行の行末コメントを次の文の行末へ移した候補", "; // k\nb();\n", "b(); // k\n", False),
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
		("javascript", "前にコードの無い区切だけの行の，置ける位置の無い行末コメントの除去", "; // k\nb();\n", "b();\n", True),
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
		)
	]
)
