;; Overlap behaves like memmove; zero length at the boundary is legal.
;; Expected: right() -> ok 1701077858:i32.
;; Expected: left() -> ok 1701077858:i32.
;; Expected: empty() -> ok 1:i32.
;; Expected: source_oob() -> trap memory-out-of-bounds.
;; Expected: destination_oob() -> trap memory-out-of-bounds.
;; Expected: empty_oob() -> trap memory-out-of-bounds.
;; Expected: wrap_oob() -> trap memory-out-of-bounds.
(module
  (memory 1)
  (data (i32.const 0) "abcdef")
  (func (export "right") (result i32)
    (memory.copy (i32.const 1) (i32.const 0) (i32.const 5))
    (i32.load (i32.const 2)))
  (func (export "left") (result i32)
    (memory.copy (i32.const 0) (i32.const 1) (i32.const 5))
    (i32.load (i32.const 0)))
  (func (export "empty") (result i32)
    (memory.copy (i32.const 65536) (i32.const 65536) (i32.const 0))
    (i32.const 1))
  (func (export "source_oob")
    (memory.copy (i32.const 0) (i32.const 65535) (i32.const 2)))
  (func (export "destination_oob")
    (memory.copy (i32.const 65535) (i32.const 0) (i32.const 2)))
  (func (export "empty_oob")
    (memory.copy (i32.const 65537) (i32.const 0) (i32.const 0)))
  (func (export "wrap_oob")
    (memory.copy (i32.const -1) (i32.const 0) (i32.const 2))))
