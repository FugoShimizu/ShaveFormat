; 行幅の要約の合成と，合法形の判定の最後の接続を手で転記したモデル
; 転記した定義のファイル・名前と，コメントと空白を除いたトークンの列の SHA-256
; src/Core/LineBreaker.cpp WidthSummary dacc0dc7abb0f0321500861e79c2363b369d8a465076dc65f38e10f603d2229c
; src/Core/LineBreaker.cpp Join 0c6883dba7d6cb0f20cadf2541bc928f9072d65bde315797d8a7df7a76efc72a
; src/Core/LineBreaker.cpp Line 1e2920ba6b5accd0f6a2f28e22f8016a9975679479992fd4f527eb830b4f7be2
; src/Core/LineBreaker.cpp Edge 74357093051fef44202b03e224d735a366cf032aac51280be9c1d82de84f1f75
; src/Core/LineBreaker.cpp Fits db9e8d715ba7acb4a17cae96730f173262d03a7d7b67b344960547f63270d238
; 幅は 2^32 未満の非負整数で表し，加算は 32 ビットの符号無整数の桁あふれ迄表す
; unsat の問合せは反例が無い事，sat の問合せは例が在る事を示す
(set-logic ALL)
(define-fun lim () Int 4294967296)
(define-fun u32 ((x Int)) Bool (and (<= 0 x) (< x lim)))
(define-fun add32 ((x Int) (y Int)) Int
  (let ((s (+ x y))) (ite (< s lim) s (- s lim))))
(define-fun imax ((x Int) (y Int)) Int (ite (>= x y) x y))
; 項目の順は Head, Tail, Max, HasNewline, HasBreak
(declare-datatypes () ((Summary (mk (h Int) (t Int) (m Int) (nl Bool) (br Bool)))))
(define-fun typed ((x Summary)) Bool (and (u32 (h x)) (u32 (t x)) (u32 (m x))))
(define-fun line ((w Int)) Summary (mk w w w false false))
(define-fun edge ((p Int) (q Int) (k Bool)) Summary (mk p q 0 true k))
(define-fun join ((x Summary) (y Summary)) Summary
  (mk (add32 (h x) (ite (nl x) 0 (h y)))
      (add32 (ite (nl y) 0 (t x)) (t y))
      (imax (imax (m x) (m y)) (add32 (t x) (h y)))
      (or (nl x) (nl y)) (or (br x) (br y))))
; Edge の Max は前後の行の幅に依らず０である為，Max が Head・Tail 以上である事は仮定しない
(define-fun inv ((x Summary)) Bool
  (and (typed x) (=> (not (nl x)) (= (h x) (t x)))))
(define-fun safe ((x Summary) (y Summary)) Bool
  (and (< (+ (h x) (ite (nl x) 0 (h y))) lim)
       (< (+ (ite (nl y) 0 (t x)) (t y)) lim)
       (< (+ (t x) (h y)) lim)))
(declare-const a Summary)
(declare-const b Summary)
(declare-const c Summary)
(declare-const l Int)
(declare-const r Int)
(declare-const k Bool)
(define-fun pre () Bool
  (and (inv a) (inv b) (inv c)
       (safe a b) (safe (join a b) c)
       (safe b c) (safe a (join b c))))
(define-fun fitsPre () Bool
  (and (u32 l) (u32 r) (inv b) (not (br b))
       (safe (line l) b) (safe (join (line l) b) (line r))))
(echo "結合則と Fits の接続の前提を共に満たす要約の例が在る")
(push)
(assert (and pre fitsPre (= a (line l)) (= c (line r)) (nl b) (> l 0) (> r 0)))
(check-sat)
(pop)
(echo "Line と Edge の要約は，改行が無ければ Head と Tail が等しい")
(push)
(assert (and (u32 l) (u32 r)))
(assert (not (and (inv (line l)) (inv (edge l r k)))))
(check-sat)
(pop)
(echo "Join は，改行が無ければ Head と Tail が等しい性質を保つ")
(push)
(assert (and (inv a) (inv b) (not (inv (join a b)))))
(check-sat)
(pop)
(echo "幅の和が 32 ビットに収まるなら，Join は５つの項目の全てで結合則を満たす")
(push)
(assert pre)
(assert (distinct (join (join a b) c) (join a (join b c))))
(check-sat)
(pop)
(echo "左右の文脈と中央の要約が正しく，幅の和が 32 ビットに収まるなら，Fits の接続の Max は接続した各行の幅の最大に等しい")
(push)
(assert fitsPre)
(assert (distinct (m (join (join (line l) b) (line r)))
  (imax (m b) (ite (nl b) (imax (+ l (h b)) (+ (t b) r)) (+ l (h b) r)))))
(check-sat)
(pop)
(echo "幅の和が 32 ビットを超えると，Join の Max が結合の順で変わる例が在る")
(push)
(assert (= a (line 1)))
(assert (= b (line 1)))
(assert (= c (line 4294967294)))
(assert (distinct (join (join a b) c) (join a (join b c))))
(assert (= (m (join (join a b) c)) 4294967294))
(assert (= (m (join a (join b c))) 4294967295))
(check-sat)
(pop)
