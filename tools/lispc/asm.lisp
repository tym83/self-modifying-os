;;;; x86-64 assembler of the Lisp kernel compiler.
;;;;
;;;; Encodes the small instruction subset the compiler and the hand-written
;;;; stubs use. Code goes into a byte buffer; labels are symbols or strings
;;;; resolved at the end, with rel32 (branches, calls, RIP-relative) and
;;;; abs64 (immediate addresses) fixups. Memory operands are
;;;; (:mem base [index scale] disp) and always use a 32-bit displacement.

(in-package :lispc)

(defparameter +regs+
  '((:rax . 0) (:rcx . 1) (:rdx . 2) (:rbx . 3) (:rsp . 4) (:rbp . 5) (:rsi . 6) (:rdi . 7)
    (:r8 . 8) (:r9 . 9) (:r10 . 10) (:r11 . 11) (:r12 . 12) (:r13 . 13) (:r14 . 14) (:r15 . 15)))

(defun reg (r)
  (or (cdr (assoc r +regs+)) (error "asm: unknown register ~S" r)))

(defstruct (buf (:constructor make-buf ()))
  (bytes (make-array 4096 :element-type '(unsigned-byte 8) :adjustable t :fill-pointer 0))
  (labels (make-hash-table :test 'equal))
  (fixups '()))

(defvar *buf*)

(defun pos () (fill-pointer (buf-bytes *buf*)))
(defun emit (&rest bytes) (dolist (b bytes) (vector-push-extend (ldb (byte 8 0) b) (buf-bytes *buf*))))
(defun emit-n (value n) (dotimes (i n) (emit (ldb (byte 8 (* 8 i)) value))))
(defun emit32 (v) (emit-n v 4))
(defun emit64 (v) (emit-n v 8))

(defun label (name)
  (when (gethash name (buf-labels *buf*))
    (error "asm: label ~S defined twice" name))
  (setf (gethash name (buf-labels *buf*)) (pos)))

(defun fixup (kind name)
  ;; kind :rel32 (relative to the end of the 4-byte field) or :abs64
  (push (list kind (pos) name) (buf-fixups *buf*))
  (ecase kind (:rel32 (emit32 0)) (:abs64 (emit64 0))))

;;; ---- operand encoding ----

(defun rex (w r x b &optional force)
  (let ((v (logior (if w 8 0) (if (> r 7) 4 0) (if (> x 7) 2 0) (if (> b 7) 1 0))))
    (when (or (/= v 0) force) (emit (logior #x40 v)))))

(defun mem-p (op) (and (consp op) (eq (car op) :mem)))

(defun parse-mem (op)
  ;; (:mem base disp) or (:mem base index scale disp)
  (destructuring-bind (base &rest rest) (cdr op)
    (if (= (length rest) 1)
        (values (reg base) nil 1 (first rest))
        (values (reg base) (reg (first rest)) (second rest) (third rest)))))

(defun modrm-mem (regfield op)
  (multiple-value-bind (base index scale disp) (parse-mem op)
    (let ((ss (ecase scale (1 0) (2 1) (4 2) (8 3))))
      (cond (index
             (emit (logior #x84 (ash (logand regfield 7) 3)))
             (emit (logior (ash ss 6) (ash (logand index 7) 3) (logand base 7))))
            ((= (logand base 7) 4)
             (emit (logior #x84 (ash (logand regfield 7) 3)))
             (emit #x24))
            (t (emit (logior #x80 (ash (logand regfield 7) 3) (logand base 7)))))
      (emit32 (ldb (byte 32 0) disp)))))

(defun mem-rex (w regfield op &optional force)
  (multiple-value-bind (base index) (parse-mem op)
    (rex w regfield (or index 0) base force)))

(defun op-rm (w opcodes regfield rm)
  "Emit REX, opcode bytes and ModRM for register-or-memory operand RM."
  (if (mem-p rm)
      (progn (mem-rex w regfield rm) (apply #'emit opcodes) (modrm-mem regfield rm))
      (let ((r (reg rm)))
        (rex w regfield 0 r)
        (apply #'emit opcodes)
        (emit (logior #xC0 (ash (logand regfield 7) 3) (logand r 7))))))

;;; ---- instructions ----

(defun ins (op &rest a)
  (ecase op
    (:mov (let ((d (first a)) (s (second a)))
            (cond ((and (keywordp d) (integerp s))
                   (if (<= 0 s #xFFFFFFFF)
                       (progn (rex nil 0 0 (reg d)) (emit (+ #xB8 (logand (reg d) 7))) (emit32 s))
                       (progn (rex t 0 0 (reg d)) (emit (+ #xB8 (logand (reg d) 7))) (emit64 s))))
                  ((and (keywordp d) (keywordp s)) (op-rm t '(#x89) (reg s) d))
                  ((keywordp d) (op-rm t '(#x8B) (reg d) s))
                  ((integerp s) (op-rm t '(#xC7) 0 d) (emit32 (ldb (byte 32 0) s)))
                  (t (op-rm t '(#x89) (reg s) d)))))
    (:mov-label (let ((d (first a))) ; mov reg, imm64 address of label + addend
                  (rex t 0 0 (reg d)) (emit (+ #xB8 (logand (reg d) 7)))
                  (fixup :abs64 (second a))))
    (:mov32 (let ((d (first a)) (s (second a))) ; 32-bit load/store, loads zero-extend
              (if (keywordp d) (op-rm nil '(#x8B) (reg d) s) (op-rm nil '(#x89) (reg s) d))))
    (:mov16 (emit #x66) (op-rm nil '(#x89) (reg (second a)) (first a)))
    (:mov8 (op-rm nil '(#x88) (reg (second a)) (first a)))
    (:movzx8 (op-rm nil '(#x0F #xB6) (reg (first a)) (second a)))
    (:movzx16 (op-rm nil '(#x0F #xB7) (reg (first a)) (second a)))
    (:movsxd (op-rm t '(#x63) (reg (first a)) (second a)))
    (:lea (op-rm t '(#x8D) (reg (first a)) (second a)))
    (:lea-rip (let ((d (reg (first a))))
                (rex t d 0 0) (emit #x8D (logior #x05 (ash (logand d 7) 3)))
                (fixup :rel32 (second a))))
    ((:add :or :and :sub :xor :cmp)
     (let ((code (ecase op (:add 0) (:or 1) (:and 4) (:sub 5) (:xor 6) (:cmp 7)))
           (d (first a)) (s (second a)))
       (if (integerp s)
           (progn (op-rm t '(#x81) code d) (emit32 (ldb (byte 32 0) s)))
           (op-rm t (list (+ 1 (* 8 code))) (reg s) d))))
    (:test (if (integerp (second a))
               (progn (op-rm t '(#xF7) 0 (first a)) (emit32 (second a)))
               (op-rm t '(#x85) (reg (second a)) (first a))))
    (:imul (op-rm t '(#x0F #xAF) (reg (first a)) (second a)))
    ((:shl :shr :sar)
     (let ((code (ecase op (:shl 4) (:shr 5) (:sar 7))))
       (if (eq (second a) :cl)
           (op-rm t '(#xD3) code (first a))
           (progn (op-rm t '(#xC1) code (first a)) (emit (second a))))))
    (:not (op-rm t '(#xF7) 2 (first a)))
    (:neg (op-rm t '(#xF7) 3 (first a)))
    (:idiv (op-rm t '(#xF7) 7 (first a)))
    (:cqo (emit #x48 #x99))
    (:cmov (op-rm t (list #x0F (+ #x40 (cc (first a)))) (reg (second a)) (third a)))
    (:jmp (emit #xE9) (fixup :rel32 (first a)))
    (:jcc (emit #x0F (+ #x80 (cc (first a)))) (fixup :rel32 (second a)))
    (:call (emit #xE8) (fixup :rel32 (first a)))
    (:call-reg (op-rm nil '(#xFF) 2 (first a)))
    (:ret (emit #xC3))
    (:push (if (integerp (first a))
               (progn (emit #x68) (emit32 (first a)))
               (let ((r (reg (first a)))) (rex nil 0 0 r) (emit (+ #x50 (logand r 7))))))
    (:pop (let ((r (reg (first a)))) (rex nil 0 0 r) (emit (+ #x58 (logand r 7)))))
    (:lock-cmpxchg (emit #xF0) (op-rm t '(#x0F #xB1) (reg (second a)) (first a)))
    (:xchg (op-rm t '(#x87) (reg (second a)) (first a)))
    (:lock-xadd (emit #xF0) (op-rm t '(#x0F #xC1) (reg (second a)) (first a)))
    (:lock-inc (emit #xF0) (op-rm t '(#xFF) 0 (first a)))
    (:in8 (emit #xEC))
    (:in32 (emit #xED))
    (:out8 (emit #xEE))
    (:out32 (emit #xEF))
    (:cli (emit #xFA))
    (:sti (emit #xFB))
    (:hlt (emit #xF4))
    (:pause (emit #xF3 #x90))
    (:mfence (emit #x0F #xAE #xF0))
    (:iretq (emit #x48 #xCF))
    (:retfq (emit #x48 #xCB))
    (:mov-to-cr (op-rm nil '(#x0F #x22) (first a) (second a)))   ; (:mov-to-cr crN reg)
    (:mov-from-cr (op-rm nil '(#x0F #x20) (second a) (first a))) ; (:mov-from-cr reg crN)
    (:lgdt (op-rm nil '(#x0F #x01) 2 (first a)))
    (:lidt (op-rm nil '(#x0F #x01) 3 (first a)))
    (:invlpg (op-rm nil '(#x0F #x01) 7 (first a)))
    (:mov-to-seg (op-rm nil '(#x8E) (first a) (second a)))       ; (:mov-to-seg sreg-number reg)
    (:label (label (first a)))
    (:align (loop until (zerop (mod (pos) (first a))) do (emit #x90)))
    (:bytes (apply #'emit a))))

(defun cc (c)
  (ecase c (:o 0) (:b 2) (:ae 3) (:e 4) (:ne 5) (:be 6) (:a 7) (:s 8) (:l #xC) (:ge #xD) (:le #xE) (:g #xF)))

(defun resolve (buf base extern)
  "Patch fixups. BASE is the load address of the buffer; EXTERN maps names
outside the buffer to absolute addresses."
  (let ((bytes (buf-bytes buf)))
    (flet ((addr (name)
             (multiple-value-bind (off found) (gethash name (buf-labels buf))
               (cond (found (+ base off))
                     ((gethash name extern))
                     (t (error "asm: undefined label ~S" name)))))
           (put (at value n)
             (dotimes (i n) (setf (aref bytes (+ at i)) (ldb (byte 8 (* 8 i)) value)))))
      (dolist (f (buf-fixups buf))
        (destructuring-bind (kind at name) f
          (let ((target (addr name)))
            (ecase kind
              (:rel32 (let ((rel (- target (+ base at 4))))
                        (unless (<= (- (expt 2 31)) rel (1- (expt 2 31)))
                          (error "asm: branch to ~S out of range" name))
                        (put at (ldb (byte 32 0) rel) 4)))
              (:abs64 (put at target 8)))))))
    bytes))
