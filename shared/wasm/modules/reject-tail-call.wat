;; Excluded feature: tail-call; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func $f (result i32) (i32.const 1)) (func (export "test") (result i32) (return_call $f)))
