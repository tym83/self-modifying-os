;; Mutable exported i32 and i64 globals remain writable.
;; Expected: test() -> ok 18:i32.
(module
  (global $g (export "g") (mut i32) (i32.const 3))
  (global $h (export "h") (mut i64) (i64.const 4))
  (func (export "test") (result i32)
    (global.set $g (i32.add (global.get $g) (i32.const 5)))
    (global.set $h (i64.add (global.get $h) (i64.const 6)))
    (i32.add (global.get $g) (i32.wrap_i64 (global.get $h)))))
