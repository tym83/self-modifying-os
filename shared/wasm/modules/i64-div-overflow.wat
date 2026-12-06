;; Integer arithmetic trap.
;; Expected: test() -> trap integer-overflow.
(module (func (export "test") (drop (i64.div_s (i64.const -9223372036854775808) (i64.const -1)))))
