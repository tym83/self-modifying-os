;; Passive data, required DataCount, repeated drop and init after drop.
;; Expected: test() -> ok 1145258561:i32.
;; Expected: source_oob() -> trap memory-out-of-bounds.
;; Expected: destination_oob() -> trap memory-out-of-bounds.
;; Expected: dropped() -> trap memory-out-of-bounds.
;; Expected: empty_source_oob() -> trap memory-out-of-bounds.
;; Expected: empty_destination_oob() -> trap memory-out-of-bounds.
(module
  (memory 1)
  (data $bytes "ABCD")
  (func (export "test") (result i32)
    (memory.init $bytes (i32.const 65532) (i32.const 0) (i32.const 4))
    (data.drop $bytes)
    (data.drop $bytes)
    (memory.init $bytes (i32.const 65536) (i32.const 0) (i32.const 0))
    (i32.load (i32.const 65532)))
  (func (export "source_oob")
    (memory.init $bytes (i32.const 0) (i32.const 3) (i32.const 2)))
  (func (export "destination_oob")
    (memory.init $bytes (i32.const 65535) (i32.const 0) (i32.const 2)))
  (func (export "dropped")
    (data.drop $bytes)
    (memory.init $bytes (i32.const 0) (i32.const 0) (i32.const 1)))
  (func (export "empty_source_oob")
    (data.drop $bytes)
    (memory.init $bytes (i32.const 0) (i32.const 1) (i32.const 0)))
  (func (export "empty_destination_oob")
    (memory.init $bytes (i32.const 65537) (i32.const 0) (i32.const 0))))
