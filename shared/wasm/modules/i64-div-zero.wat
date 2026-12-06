;; Integer arithmetic trap.
;; Expected: test() -> trap integer-divide-by-zero.
(module (func (export "test") (drop (i64.div_u (i64.const 1) (i64.const 0)))))
