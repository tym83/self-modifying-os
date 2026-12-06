;; Excluded feature: multi-memory; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (memory 1) (memory 1) (func (export "test")))
