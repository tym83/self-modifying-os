;; 64 frames each retain 128 runtime i64 operands: 65536 live value bytes, plus bookkeeping.
;; Expected: test(64, 1) -> ok 8192:i64.
(module
  (func $stack (export "test") (param $n i32) (param $value i64) (result i64)
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value local.get $value
    local.get $n
    i32.const 1
    i32.gt_u
    if (result i64)
      local.get $n
      i32.const 1
      i32.sub
      local.get $value
      call $stack
    else
      i64.const 0
    end
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
    i64.add i64.add i64.add i64.add i64.add i64.add i64.add i64.add
  ))
