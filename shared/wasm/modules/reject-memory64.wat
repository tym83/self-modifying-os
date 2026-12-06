;; Excluded feature: memory64; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (memory i64 1) (func (export "test")))
