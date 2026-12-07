;; Excluded feature: sign-extension; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func (export "test") (result i32) (i32.extend8_s (i32.const 255))))
