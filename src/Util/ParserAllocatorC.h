#pragma once

#include <stdlib.h>
#include <wctype.h>

// 外部スキャナーの libc への直接呼出も，実行時ライブラリーと同じ確保器へ渡す
extern void *(*ts_current_malloc)(size_t);
extern void *(*ts_current_calloc)(size_t, size_t);
extern void *(*ts_current_realloc)(void *, size_t);
extern void (*ts_current_free)(void *);

#define malloc ts_current_malloc
#define calloc ts_current_calloc
#define realloc ts_current_realloc
#define free ts_current_free

// 同じ名前を関数形式のマクロで定義する Windows の CRT の定義の取消
#undef iswupper
#undef iswlower
#undef iswalpha
#undef iswdigit
#undef iswalnum
#undef iswxdigit
#undef iswspace
#undef towupper

// 外部スキャナーの字の分類は，実行環境の C ライブラリーに依らず C ロケールの ASCII の分類に揃える（Windows の CRT は Unicode で分類し，同じ入力の構文木が環境で変わる為）
#define iswupper(Point) ((Point) >= 'A' && (Point) <= 'Z')
#define iswlower(Point) ((Point) >= 'a' && (Point) <= 'z')
#define iswalpha(Point) (iswupper(Point) || iswlower(Point))
#define iswdigit(Point) ((Point) >= '0' && (Point) <= '9')
#define iswalnum(Point) (iswalpha(Point) || iswdigit(Point))
#define iswxdigit(Point) (iswdigit(Point) || (Point) >= 'A' && (Point) <= 'F' || (Point) >= 'a' && (Point) <= 'f')
#define iswspace(Point) ((Point) == ' ' || (Point) >= '\t' && (Point) <= '\r')
#define towupper(Point) (iswlower(Point) ? (Point) - 'a' + 'A' : (Point))
