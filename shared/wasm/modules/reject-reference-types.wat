;; Excluded feature: reference-types; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func (export "test") (result externref) (ref.null extern)))
