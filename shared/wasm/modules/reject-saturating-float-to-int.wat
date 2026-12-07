;; Excluded feature: saturating-float-to-int; otherwise valid with that proposal enabled.
;; Expected: reject at validation/load.
(module (func (export "test") (result i32) (i32.trunc_sat_f32_s (f32.const nan))))
