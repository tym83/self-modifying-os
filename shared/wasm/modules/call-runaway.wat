;; Unbounded non-tail recursion must trap with stack exhaustion, never a signal or timeout.
;; Expected: test() -> trap stack-exhaustion.
(module
  (func $recurse (export "test") (result i32)
    (i32.add (call $recurse) (i32.const 1))))
