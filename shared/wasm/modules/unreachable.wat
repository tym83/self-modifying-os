;; Executing unreachable traps.
;; Expected: test() -> trap unreachable.
(module (func (export "test") unreachable))
