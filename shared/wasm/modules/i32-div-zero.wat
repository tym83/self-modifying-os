;; Integer arithmetic trap.
;; Expected: test() -> trap integer-divide-by-zero.
(module (func (export "test") (drop (i32.div_s (i32.const 1) (i32.const 0)))))
