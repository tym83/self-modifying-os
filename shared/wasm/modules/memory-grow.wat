;; Start-time page limit is supplied by the host; original module has no declared maximum.
;; Expected: test(2) -> ok 1:i32.
;; Expected: test(3) -> ok 1:i32.
(module
  (memory (export "memory") 1)
  (func (export "test") (param $limit i32) (result i32)
    (local $old i32)
    (local.set $old (memory.grow (i32.sub (local.get $limit) (i32.const 1))))
    (i32.and
      (i32.and (i32.eq (local.get $old) (i32.const 1))
        (i32.eq (memory.size) (local.get $limit)))
      (i32.and
        (i32.eq (memory.grow (i32.const 1)) (i32.const -1))
        (i32.and (i32.eq (memory.grow (i32.const 0)) (local.get $limit))
          (i32.and (i32.eq (memory.grow (i32.const -1)) (i32.const -1))
            (i32.eq (memory.size) (local.get $limit))))))))
