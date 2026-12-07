;;;; graph: the interaction net (Lafont) and its lock-free machinery.
;;;;
;;;; Kernel state and kernel work are agents of one net. An agent has a
;;;; principal port and two auxiliary ports; two agents joined at their
;;;; principal ports form an active pair, and the kernel computes only by
;;;; rewriting active pairs. A rewrite touches only the two agents of its
;;;; pair, so pairs are independent: both CPUs of the partition take them
;;;; from one lock-free queue (Vyukov's bounded MPMC queue over compare-and-
;;;; swap). There are no threads and no locks.
;;;;
;;;; Agents live in a raw arena shared by both CPUs and are named by fixnum
;;;; indices, so an active pair crosses CPUs as two numbers and nothing of
;;;; either CPU's Lisp heap. Long-lived agents (the clock, outboxes, inboxes,
;;;; the shell, the supervisor) sit with their principal port on a named
;;;; free port of the net; connecting an agent to a named port forms the
;;;; active pair as soon as the long-lived agent is back on it.

(defconstant +nodes+ 16384)
(defconstant +node-bytes+ 128)
(defconstant +nil-node+ #xFFFFF)
(defconstant +idx-mask+ #xFFFFF)
(defconstant +qcap+ 4096)

;;; agent kinds
(defconstant +k-free+ 0)
(defconstant +k-clock+ 1)
(defconstant +k-tick+ 2)
(defconstant +k-outbox+ 3)
(defconstant +k-send+ 4)
(defconstant +k-inbox+ 5)
(defconstant +k-pull+ 6)
(defconstant +k-letter+ 7)
(defconstant +k-probe+ 8)
(defconstant +k-dup+ 9)
(defconstant +k-era+ 10)
(defconstant +k-shell+ 11)
(defconstant +k-line+ 12)
(defconstant +k-scribble+ 13)
(defconstant +k-supervisor+ 14)
(defconstant +k-takeover+ 15)
(defconstant +k-module+ 16)
(defconstant +k-module-step+ 17)

;;; named free ports
(defconstant +p-clock+ 0)
(defconstant +p-outbox+ 1)        ; + peer kernel id
(defconstant +p-inbox+ 4)         ; + peer kernel id
(defconstant +p-shell+ 7)
(defconstant +p-supervisor+ 8)
(defconstant +p-module+ 9)
(defconstant +nports+ 10)

;;; ---- agent fields ----
(defmacro node-addr (n) `(+ +arena+ (* ,n +node-bytes+)))
(defmacro node-kind (n) `(%ld (node-addr ,n)))
(defmacro node-aux (n i) `(%ld (+ (node-addr ,n) 8 (* 8 ,i))))
(defmacro node-d (n i) `(%ld (+ (node-addr ,n) 24 (* 8 ,i))))
(defmacro link (n) `(%ld (+ +links+ (* 8 ,n))))

;;; ---- Treiber stack of agent indices, ABA tag above bit 20 ----
(defun stack-push (head n)
  (let ((done nil))
    (while (not done)
      (let ((cur (%ld head)))
        (setf (link n) (logand cur +idx-mask+))
        (setq done (%cas head cur (logior (ash (logand (+ (ash cur -20) 1) #xFFFFFFFFFF) 20) n)))))))

(defun stack-pop (head)
  (let ((result -1))
    (while (< result 0)
      (let* ((cur (%ld head)) (top (logand cur +idx-mask+)))
        (if (= top +nil-node+)
            (setq result +nil-node+)
            (when (%cas head cur (logior (ash (logand (+ (ash cur -20) 1) #xFFFFFFFFFF) 20) (link top)))
              (setq result top)))))
    result))

(defun stack-empty (head) (= (logand (%ld head) +idx-mask+) +nil-node+))

;;; ---- arena ----
(defun arena-init ()
  (%st +free-head+ +nil-node+)
  (let ((i (- +nodes+ 1)))
    (while (>= i 0)
      (setf (node-kind i) +k-free+)
      (stack-push +free-head+ i)
      (setq i (- i 1))))
  (dotimes (p +nports+)
    (%st (+ +ports+ (* 16 p)) +nil-node+)
    (%st (+ +ports+ (* 16 p) 8) +nil-node+))
  (dotimes (i +qcap+)
    (%st (+ +queue+ (* 16 i)) i))
  (%st +queue-enq+ 0)
  (%st +queue-deq+ 0))

(defvar *agents-live* 0)

(defun new-agent (kind)
  (let ((n (stack-pop +free-head+)))
    (when (= n +nil-node+) (fatal "interaction net out of agents"))
    (setf (node-kind n) kind)
    (setf (node-aux n 0) +nil-node+)
    (setf (node-aux n 1) +nil-node+)
    (dotimes (i 13) (setf (node-d n i) 0))
    (setq *agents-live* (+ *agents-live* 1))
    n))

(defun free-agent (n)
  (setf (node-kind n) +k-free+)
  (setq *agents-live* (- *agents-live* 1))
  (stack-push +free-head+ n))

;;; ---- the active-pair queue (Vyukov bounded MPMC) ----
(defun push-pair (a b)
  (let ((v (logior a (ash b 20))) (done nil))
    (while (not done)
      (let* ((pos (%ld +queue-enq+))
             (cell (+ +queue+ (* 16 (logand pos (- +qcap+ 1)))))
             (seq (%ld cell)))
        (cond ((= seq pos)
               (when (%cas +queue-enq+ pos (+ pos 1))
                 (%st (+ cell 8) v)
                 (%fence)
                 (%st cell (+ pos 1))
                 (setq done t)))
              ((< seq pos) (fatal "active-pair queue full"))
              (t nil))))
    (wake-sibling)))

(defun pop-pair ()
  ;; returns the packed pair, or -1 when the queue is empty
  (let ((result -2))
    (while (= result -2)
      (let* ((pos (%ld +queue-deq+))
             (cell (+ +queue+ (* 16 (logand pos (- +qcap+ 1)))))
             (seq (%ld cell)))
        (cond ((= seq (+ pos 1))
               (when (%cas +queue-deq+ pos (+ pos 1))
                 (setq result (%ld (+ cell 8)))
                 (%fence)
                 (%st cell (+ pos +qcap+))))
              ((< seq (+ pos 1)) (setq result -1))
              (t nil))))
    result))

(defun queue-empty () (= (%ld +queue-enq+) (%ld +queue-deq+)))

;;; ---- named ports ----
(defmacro port-parked (p) `(+ +ports+ (* 16 ,p)))
(defmacro port-pending (p) `(+ +ports+ (* 16 ,p) 8))

(defun try-pair (p)
  (let ((go t))
    (while go
      (if (stack-empty (port-pending p))
          (setq go nil)
          (let ((a (%xchg (port-parked p) +nil-node+)))
            (if (= a +nil-node+)
                (setq go nil)
                (let ((m (stack-pop (port-pending p))))
                  (if (= m +nil-node+)
                      (%st (port-parked p) a)
                      (progn (push-pair a m) (setq go nil))))))))))

(defun connect (p n)
  (stack-push (port-pending p) n)
  (try-pair p))

(defun park (p a)
  (%xchg (port-parked p) a)
  (try-pair p))
