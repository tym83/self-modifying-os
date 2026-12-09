;;; Host shim of the graph kernel's Lisp subset for the model measurement:
;;; the forms the kernel compiler has and plain Common Lisp lacks.
(defpackage :lk (:use :cl) (:shadow #:while))
(in-package :lk)
(defmacro while (test &body body) `(loop while ,test do (progn ,@body)))
(defun make-vector (n) (make-array n :initial-element nil))
(defun vector-length (v) (length v))
(defun check (name got want)
  (unless (equal got want)
    (format *error-output* "~a: got ~s, want ~s~%" name got want)
    (sb-ext:exit :code 1 :abort t)))
