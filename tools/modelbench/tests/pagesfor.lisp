(in-package :lk)
(dolist (c '((0 0) (1 1) (4095 1) (4096 1) (4097 2) (8192 2) (1000000 245)))
  (check (list 'pages-for (first c)) (pages-for (first c)) (second c)))
