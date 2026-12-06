;; All persistent state is memory[0:8]: little-endian count and running sum.
;; No globals, table, imports, passive data, or start function. Steps use no event.
;; Expected: ok: checkpoint(3)=180388626435:i64; checkpoint(4)=300647710724:i64.
;; Restore all 65536 bytes after step 3 on another engine; step 4 returns 70,
;; and read_state()=300647710724:i64, equal to uninterrupted execution.
(module
  (memory (export "memory") 1 1)
  (func $init (export "amae_init") (result i32)
    (memory.fill (i32.const 0) (i32.const 0) (i32.const 65536))
    (i32.const 0))
  (func (export "amae_alloc") (param i32) (result i32) (i32.const 8))
  (func $step (export "amae_step") (param i32 i32) (result i32)
    (local $n i32) (local $sum i32)
    (local.set $n (i32.add (i32.load (i32.const 0)) (i32.const 1)))
    (local.set $sum (i32.add (i32.load (i32.const 4))
      (i32.mul (local.get $n) (i32.const 7))))
    (i32.store (i32.const 0) (local.get $n))
    (i32.store (i32.const 4) (local.get $sum))
    (local.get $sum))
  ;; Lossless compression for this fixture: verify every omitted byte is zero.
  (func $state (export "read_state") (result i64)
    (local $i i32)
    (local.set $i (i32.const 8))
    (loop $scan
      (if (i32.load8_u (local.get $i)) (then unreachable))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br_if $scan (i32.lt_u (local.get $i) (i32.const 65536))))
    (i64.load (i32.const 0)))
  (func (export "checkpoint") (param $n i32) (result i64)
    (drop (call $init))
    (block $done
      (loop $steps
        (br_if $done (i32.eqz (local.get $n)))
        (drop (call $step (i32.const 0) (i32.const 0)))
        (local.set $n (i32.sub (local.get $n) (i32.const 1)))
        (br $steps)))
    (call $state)))
