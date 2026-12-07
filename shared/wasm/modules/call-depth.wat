;; The exported recursive function itself is frame 1: argument 1023 means exactly 1024 frames.
;; Expected: test(1023) -> ok 1024:i32.
(module
  (func $depth (export "test") (param $remaining i32) (result i32)
    (if (result i32) (i32.eqz (local.get $remaining))
      (then (i32.const 1))
      (else (i32.add (i32.const 1)
        (call $depth (i32.sub (local.get $remaining) (i32.const 1))))))))
