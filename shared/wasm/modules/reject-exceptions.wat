;; Excluded feature: exceptions; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (tag $e) (func (export "test") (throw $e)))
