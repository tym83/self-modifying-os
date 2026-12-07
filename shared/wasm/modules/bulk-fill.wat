;; Fill truncates to a byte and checks bounds even for zero length.
;; Expected: test() -> ok -1414812757:i32.
;; Expected: empty() -> ok 1:i32.
;; Expected: oob() -> trap memory-out-of-bounds.
;; Expected: empty_oob() -> trap memory-out-of-bounds.
;; Expected: wrap_oob() -> trap memory-out-of-bounds.
(module
  (memory 1)
  (func (export "test") (result i32)
    (memory.fill (i32.const 65532) (i32.const 0x1ab) (i32.const 4))
    (i32.load (i32.const 65532)))
  (func (export "empty") (result i32)
    (memory.fill (i32.const 65536) (i32.const 7) (i32.const 0))
    (i32.const 1))
  (func (export "oob")
    (memory.fill (i32.const 65535) (i32.const 7) (i32.const 2)))
  (func (export "empty_oob")
    (memory.fill (i32.const 65537) (i32.const 7) (i32.const 0)))
  (func (export "wrap_oob")
    (memory.fill (i32.const -1) (i32.const 7) (i32.const 2))))
