;; Excluded feature: threads; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (memory 1 1 shared) (func (export "test") (result i32) (i32.atomic.load (i32.const 0))))
