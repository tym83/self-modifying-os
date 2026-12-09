(in-package :lk)
(dolist (n '(0 1 2 3 255 256 1023 #x5555 #x7fffffffffff))
  (check (list 'bit-count n) (bit-count n) (logcount n)))
