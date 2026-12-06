;; Canonical NaN arithmetic ignores sign; bitwise sign operations preserve payload exactly.
;; Expected: f32_canonical() -> ok 1:i32.
;; Expected: f64_canonical() -> ok 1:i32.
;; Expected: payload() -> ok 1:i32.
;; Expected: neg() -> ok 1:i32.
;; Expected: unordered() -> ok 1:i32.
(module
  (func (export "f32_canonical") (result i32)
    (i32.eq
      (i32.and (i32.reinterpret_f32 (f32.add (f32.const nan) (f32.const 1)))
        (i32.const 0x7fffffff)) (i32.const 0x7fc00000)))
  (func (export "f64_canonical") (result i32)
    (i64.eq
      (i64.and (i64.reinterpret_f64 (f64.add (f64.const nan) (f64.const 1)))
        (i64.const 0x7fffffffffffffff)) (i64.const 0x7ff8000000000000)))
  (func (export "payload") (result i32)
    (i32.eq (i32.reinterpret_f32 (f32.abs (f32.const -nan:0x412345)))
      (i32.const 0x7fc12345)))
  (func (export "neg") (result i32)
    (i64.eq (i64.reinterpret_f64 (f64.neg (f64.const nan:0x8000000001234)))
      (i64.const 0xfff8000000001234)))
  (func (export "unordered") (result i32)
    (i32.and (f32.ne (f32.const nan) (f32.const nan))
      (i32.eqz (f64.eq (f64.const nan) (f64.const nan))))))
