;; Excluded feature: simd; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func (export "test") (result v128) (v128.const i32x4 0 0 0 0)))
