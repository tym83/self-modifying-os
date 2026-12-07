;; Load/store crossing the page and unsigned address wrap must trap.
;; Expected: load() -> trap memory-out-of-bounds.
;; Expected: store() -> trap memory-out-of-bounds.
;; Expected: wrap() -> trap memory-out-of-bounds.
(module
  (memory 1)
  (func (export "load") (drop (i32.load (i32.const 65533))))
  (func (export "store") (i64.store (i32.const 65529) (i64.const 1)))
  (func (export "wrap") (drop (i32.load offset=4 (i32.const -1)))))
