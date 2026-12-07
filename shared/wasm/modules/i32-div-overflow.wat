;; Integer arithmetic trap.
;; Expected: test() -> trap integer-overflow.
(module (func (export "test") (drop (i32.div_s (i32.const -2147483648) (i32.const -1)))))
