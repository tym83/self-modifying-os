;; MVP funcref table remains legal; wrong indirect signature must trap.
;; Expected: test() -> trap indirect-call-type-mismatch.
(module
  (type $want (func (result i32)))
  (table 1 funcref)
  (func $actual (result i64) (i64.const 0))
  (elem (i32.const 0) $actual)
  (func (export "test") (result i32)
    (call_indirect (type $want) (i32.const 0))))
