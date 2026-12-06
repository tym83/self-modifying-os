;; Excluded feature: multi-value; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func (export "test") (result i32 i32) (i32.const 1) (i32.const 2)))
