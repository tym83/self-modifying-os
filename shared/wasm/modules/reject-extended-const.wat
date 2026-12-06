;; Excluded feature: extended-const; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (global i32 (i32.add (i32.const 1) (i32.const 2))) (func (export "test")))
