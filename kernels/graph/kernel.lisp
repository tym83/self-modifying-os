;;;; graph: boot, page tables, interrupts, the rewrite rules of the net, the
;;;; reduction loop of both CPUs, and the successor's takeover.
;;;;
;;;; The same sources build graph (kernel 1) and the interim graph-b (kernel 2,
;;;; shared/spec.md section 13); +SELF+ and +PART-BASE+ come from the compiler.
(defconstant +ticks-word+ (+ +shared-state+ 0))     ; clock ticks, written by CPU slot 0
(defconstant +idle-words+ (+ +shared-state+ 64))    ; per CPU slot: halted waiting for work
(defconstant +pull-words+ (+ +shared-state+ 128))   ; per peer: a pull agent is on its way
(defconstant +hears-words+ (+ +shared-state+ 192))  ; per peer: heard within SILENCE_BEATS
(defconstant +view-words+ (+ +shared-state+ 256))   ; per peer: its last heartbeat `hears`
(defconstant +sent-words+ (+ +shared-state+ 320))   ; per peer: letters sent
(defconstant +recv-words+ (+ +shared-state+ 384))   ; per peer: letters received
(defconstant +stream-words+ (+ +shared-state+ 448)) ; per peer: stream letters received
(defconstant +corrupt-words+ (+ +shared-state+ 576)) ; per peer: corruptions detected
(defconstant +notice-words+ (+ +shared-state+ 640)) ; per peer: space notices acted on
(defconstant +taken-word+ (+ +shared-state+ 512))   ; takeovers done
(defconstant +send-kick+ 0)
;; a letter of the protocol module or the machinery, prepared on the C side
(defconstant +send-machine+ 100)

(defmacro ptable-field (off) `(+ +ptable-addr+ ,off))
(defmacro part (k field) `(+ +ptable-addr+ +so-ptable-parts+ (* ,k +sizeof-so-partition+) ,field))
(defmacro status (k field) `(+ +status-base+ (* ,k #x1000) ,field))
(defmacro word (base k) `(%ld (+ ,base (* 8 ,k))))

(defun peer-name (k)
  (cond ((= k 0) "time") ((= k 1) "graph") (t "graph-b")))

;;; the two other kernels, in kernel-ID order
(defun peer-a () (if (= +self+ 0) 1 0))
(defun peer-b () (if (= +self+ 2) 1 2))

(defun part-running (k) (= (%ld8 (part k +so-partition-state+)) +part-running+))
(defun wake-apic (k) (%ld8 (part k +so-partition-wake-apic+)))
(defun send-ipi (apic vec) (%handoff +handoff-fn-send-ipi+ apic vec 0))

;;; ---- direct UART output for exceptions (no per-CPU state needed) ----
(defun uart-hex (n)
  (when (>= n 16) (uart-hex (ash n -4)))
  (let ((d (logand n 15))) (uart-putc (if (< d 10) (+ 48 d) (+ 87 d)))))

(defun exception-handler (vec err rip)
  (uart-string "EXCEPTION kernel=graph vec=")
  (uart-hex vec)
  (uart-string " err=")
  (uart-hex err)
  (uart-string " rip=")
  (uart-hex rip)
  (uart-string " cr2=")
  (uart-hex (%read-cr2))
  (uart-putc 13)
  (uart-putc 10)
  (%halt-forever))

;;; ---- descriptor tables ----
(defun set-gate (vec addr)
  (let ((g (+ +idt+ (* 16 vec))))
    (%st16 g (logand addr #xFFFF))
    (%st16 (+ g 2) 8)
    (%st8 (+ g 4) 0)
    (%st8 (+ g 5) #x8E)
    (%st16 (+ g 6) (logand (ash addr -16) #xFFFF))
    (%st32 (+ g 8) (ash addr -32))
    (%st32 (+ g 12) 0)))

(defun tables-build ()
  (%st +gdt+ 0)
  (%st (+ +gdt+ 8) #x00AF9A000000FFFF)
  (%st (+ +gdt+ 16) #x00CF92000000FFFF)
  (%st16 +gdtr+ 23)
  (%st (+ +gdtr+ 2) +gdt+)
  (dotimes (i 512) (%st (+ +idt+ (* 8 i)) 0))
  (install-exception-gates)
  (set-gate +vec-timer+ (%label-addr isr-timer))
  (set-gate +vec-letter+ (%label-addr isr-letter))
  (set-gate +vec-wake+ (%label-addr isr-wake))
  (set-gate +vec-spurious+ (%label-addr isr-spurious))
  (%st16 +idtr+ 4095)
  (%st (+ +idtr+ 2) +idt+))

(defun tables-load ()
  (load-gdt +gdtr+)
  (%lidt +idtr+))

;;; ---- page tables from the partition table ----
(defun pt-alloc ()
  (let ((p (%ld (+ +shared-state+ 1024))))
    (when (>= p +pt-pool-end+) (fatal "page-table pool exhausted"))
    (%st (+ +shared-state+ 1024) (+ p 4096))
    (dotimes (i 512) (%st (+ p (* 8 i)) 0))
    p))

(defun pt-next (table idx)
  (let ((e (+ table (* 8 idx))))
    (when (= (logand (%ld e) 1) 0) (%st e (logior (pt-alloc) 3)))
    (logand (%ld e) #xFFFFFFFFFF000)))

(defun pte-4k (pa)
  (let* ((pdpt (pt-next (%ld (+ +shared-state+ 1032)) (logand (ash pa -39) 511)))
         (pd (pt-next pdpt (logand (ash pa -30) 511)))
         (pt (pt-next pd (logand (ash pa -21) 511))))
    (+ pt (* 8 (logand (ash pa -12) 511)))))

(defun paging-build ()
  (%st (+ +shared-state+ 1024) +pt-pool+)
  (%st (+ +shared-state+ 1032) (pt-alloc))
  (let* ((pml4 (%ld (+ +shared-state+ 1032)))
         (base (%ld (part +self+ +so-partition-base+)))
         (end (+ base (%ld (part +self+ +so-partition-size+))))
         (a base))
    (while (< a end)
      (let* ((pdpt (pt-next pml4 (logand (ash a -39) 511)))
             (pd (pt-next pdpt (logand (ash a -30) 511))))
        (%st (+ pd (* 8 (logand (ash a -21) 511))) (logior a #x83)))
      (setq a (+ a #x200000)))
    (dotimes (i (%ld8 (ptable-field +so-ptable-nregion+)))
      (let* ((r (+ +ptable-addr+ +so-ptable-regions+ (* i +sizeof-so-region+)))
             (type (%ld32 (+ r +so-region-type+)))
             (writer (%ld8 (+ r +so-region-writer+)))
             (readers (%ld8 (+ r +so-region-readers+)))
             (w (if (= type +region-ptable+)
                    (= (%ld8 (ptable-field +so-ptable-leader+)) +self+)
                    (or (= writer +self+) (= writer +kernel-all+))))
             (rd (or w (/= (logand readers (ash 1 +self+)) 0) (= type +region-ptable+)))
             (flags (logior 1 (if w 2 0) (if (or (= type +region-lapic+) (= type +region-device+)) #x18 0)))
             (rb (%ld (+ r +so-region-base+)))
             (re (+ rb (%ld (+ r +so-region-size+)))))
        ;; the own partition is already mapped with 2 MiB pages above; the
        ;; model slot is mapped by its holder while it holds it
        (when (and rd (/= type +region-model+) (not (and (>= rb base) (<= re end))))
          (while (< rb re)
            (%st (pte-4k rb) (logior rb flags))
            (setq rb (+ rb 4096))))))))

(defun paging-load ()
  (%write-cr0 (logior (%read-cr0) #x10000))
  (%write-cr3 (%ld (+ +shared-state+ 1032))))

;;; ---- LAPIC timer calibration against the ACPI PM timer ----
(defun pm-port ()
  (let ((port 0))
    (dotimes (i (%ld8 (ptable-field +so-ptable-ndevice+)))
      (let ((d (+ +ptable-addr+ +so-ptable-devices+ (* i +sizeof-so-device+))))
        (when (= (%ld32 (+ d +so-device-type+)) +dev-pmtimer+)
          (setq port (%ld16 (+ d +so-device-port+))))))
    port))

(defun lapic-calibrate ()
  (let ((pm (pm-port)))
    (%handoff +handoff-fn-lapic-timer+ (logior +vec-timer+ #x10000) #xFFFFFFFF 0)
    (let ((start (logand (%inl pm) #xFFFFFF))
          (c0 (logand (%handoff +handoff-fn-lapic-timer-count+ 0 0 0) #xFFFFFFFF)))
      (while (< (logand (- (%inl pm) start) #xFFFFFF) (truncate 3579545 20)) (%pause))
      (let ((c1 (logand (%handoff +handoff-fn-lapic-timer-count+ 0 0 0) #xFFFFFFFF)))
        (%handoff +handoff-fn-lapic-timer+ (logior +vec-timer+ #x10000) 0 0)
        (* 20 (logand (- c0 c1) #xFFFFFFFF))))))

;;; ---- the rewrite rules ----
;;; A rule returns a list of actions, each (op x y):
;;;   1 pair x y     2 connect port x, agent y     3 park agent y on port x     4 free agent x
(defun act-pair (a b) (list 1 a b))
(defun act-connect (p n) (list 2 p n))
(defun act-park (p n) (list 3 p n))
(defun act-free (n) (list 4 n 0))

(defun apply-actions (l)
  (while l
    (let* ((a (car l)) (op (car a)) (x (car (cdr a))) (y (car (cdr (cdr a)))))
      (cond ((= op 1) (push-pair x y))
            ((= op 2) (connect x y))
            ((= op 3) (park x y))
            (t (free-agent x))))
    (setq l (cdr l))))

(defun make-send (type a b)
  (let ((s (new-agent +k-send+)))
    (setf (node-d s 0) type)
    (setf (node-d s 1) a)
    (setf (node-d s 2) b)
    s))

;;; clock ⋈ tick: the clock advances; outboxes get a kick, and once a second
;;; heartbeats and a probe that a duplicator copies to both inboxes.
(defun rule-clock-tick (clock tick)
  (let ((now (node-d tick 0)) (acts (list (act-free tick) (act-park +p-clock+ clock))))
    (setf (node-d clock 0) now)
    (dotimes (k 3)
      (when (and (/= k +self+) (part-running k))
        (setq acts (cons (act-connect (+ +p-outbox+ k) (make-send +send-kick+ now 0)) acts))))
    (when (= (rem now +tick-hz+) 0)
      (let ((beat (+ 1 (node-d clock 1))))
        (setf (node-d clock 1) beat)
        ;; the heartbeat step: the timer interrupt advances the status beat
        ;; word only while this step keeps happening (spec section 3)
        (%st +hb-step-word+ (%ld +ctr-timer+))
        (dotimes (k 3)
          (when (and (/= k +self+) (part-running k))
            (setq acts (cons (act-connect (+ +p-outbox+ k) (make-send +type-heartbeat+ beat (hears-mask))) acts))))
        (let ((probe (new-agent +k-probe+)) (dup (new-agent +k-dup+)))
          (setf (node-d probe 0) now)
          (setf (node-aux dup 0) (+ +p-inbox+ (peer-a)))
          (setf (node-aux dup 1) (+ +p-inbox+ (peer-b)))
          (setq acts (cons (act-pair probe dup) acts)))
        (report-second clock now beat)))
    acts))

(defun hears-mask ()
  (logior (ash 1 +self+)
          (if (= (word +hears-words+ (peer-a)) 1) (ash 1 (peer-a)) 0)
          (if (= (word +hears-words+ (peer-b)) 1) (ash 1 (peer-b)) 0)))

(defun out-hears (h)
  (let ((first t))
    (dotimes (k 3)
      (when (/= (logand h (ash 1 k)) 0)
        (unless first (out-char 44))
        (setq first nil)
        (out-str (peer-name k))))))

(defun report-second (clock now beat)
  (let ((h (hears-mask)))
    (%st32 (status +self+ +so-status-hears+) h)
    (out-str "HB kernel=") (out-str (self-name)) (out-str " t=") (out-dec (truncate now +tick-hz+))
    (out-str " beat=") (out-dec beat) (out-str " hears=") (out-hears h) (out-end)
    (say "STAT kernel=graph t=" (truncate now +tick-hz+)
         " recv_time=" (word +recv-words+ 0) " sent_time=" (word +sent-words+ 0)
         " stream_time=" (word +stream-words+ 0)
         " seq_time=" (%ld (cons-page (ring 0 +self+) +so-ring-consumer-last-seq+))
         " gcs=" (total-gcs) " heap_live=" (cpu-field +cpu-copied+))))

(defun total-gcs ()
  (+ (%ld (+ +cpu-area+ +cpu-gcs+)) (%ld (+ +cpu-area+ +cpu-size+ +cpu-gcs+))))

;;; dup ⋈ x: copy x to both auxiliary ports.  era ⋈ x: both disappear.
(defun rule-dup (x dup)
  (let ((y (new-agent (node-kind x))))
    (dotimes (i 13) (setf (node-d y i) (node-d x i)))
    (list (act-connect (node-aux dup 0) x) (act-connect (node-aux dup 1) y) (act-free dup))))

(defun rule-era (x era) (list (act-free x) (act-free era)))

;;; outbox ⋈ send: the sender side of one ring.
(defun fill-data (len seq)
  (let ((p (+ (tx-buf) 32)))
    (dotimes (i len) (%st8 (+ p i) (logand (+ seq i) 255)))))

(defun outbox-send (k type len)
  (let ((r (ring +self+ k)))
    (when (ring-send r +self+ k +letter-kind-system+ type len +generation+)
      (%st (+ +sent-words+ (* 8 k)) (+ 1 (word +sent-words+ k)))
      t)))

(defun rule-outbox-send (outbox send)
  (let* ((k (node-d outbox 0)) (r (ring +self+ k)) (type (node-d send 0)) (tx (+ (tx-buf) 32)))
    (if (not (part-running k))
        (progn
          (when (= type +send-machine+) (wasm-work 20 (node-d send 1)))
          (list (act-pair send (new-agent +k-era+)) (act-park (+ +p-outbox+ k) outbox)))
        (progn
          (cond
            ((= type +send-kick+)
             (let ((ep (ring-reset-poll r)))
               (when (> ep 0) (say "RESET kernel=graph ring=graph->" (:str (peer-name k)) " epoch=" ep)))
             (ring-space-seen r (+ (node-addr outbox) 24 (* 8 3)))
             (let ((go t))
               (while (and go (< (node-d outbox 1) +data-letters+))
                 (fill-data +data-payload+ (%ld (hdr r +so-ring-header-next-seq+)))
                 (if (outbox-send k +type-data+ +data-payload+)
                     (progn
                       (setf (node-d outbox 1) (+ 1 (node-d outbox 1)))
                       (when (= (node-d outbox 1) +data-letters+)
                         (say "SENT from=graph to=" (:str (peer-name k)) " data=" (node-d outbox 1)
                              " full_waits=" (node-d outbox 4))))
                     (progn (setf (node-d outbox 4) (+ 1 (node-d outbox 4))) (setq go nil))))
               (when (= (node-d outbox 1) +data-letters+)
                 (let ((n 0))
                   (while (and (< n 4) (< (node-d outbox 2) (node-d send 1)))
                     (%st tx (node-d outbox 2))
                     (if (outbox-send k +type-stream+ 8)
                         (setf (node-d outbox 2) (+ 1 (node-d outbox 2)))
                         (setq n 4))
                     (setq n (+ n 1)))))))
            ((= type +type-heartbeat+)
             (%st (+ tx +so-heartbeat-beat+) (node-d send 1))
             (%st32 (+ tx +so-heartbeat-hears+) (node-d send 2))
             (%st32 (+ tx +so-heartbeat-generation+) +generation+)
             (outbox-send k +type-heartbeat+ +sizeof-so-heartbeat+))
            ((= type +type-boot+)
             (outbox-send k +type-boot+ 0))
            ((= type +send-machine+)
             ;; machine letter record: state, to, kind, type, len, then the bytes
             (let* ((p (node-d send 1)) (len (%ld32 (+ p 16))) (i 0))
               (while (< i len)
                 (%st-obj (+ tx i) (%ld-obj (+ p 20 i)))
                 (setq i (+ i 8)))
               (if (ring-send r +self+ k (%ld32 (+ p 8)) (%ld32 (+ p 12)) len +generation+)
                   (progn (%st (+ +sent-words+ (* 8 k)) (+ 1 (word +sent-words+ k)))
                          (wasm-work 20 p))
                   (wasm-work 21 p))))
            ((= type +type-corrupt+)
             ;; d1 = ring source, d2 = reason | epoch << 8, d3 = last good seq
             (%st8 (+ tx +so-corrupt-report-ring-src+) (node-d send 1))
             (%st8 (+ tx +so-corrupt-report-ring-dst+) +self+)
             (%st8 (+ tx +so-corrupt-report-reason+) (logand (node-d send 2) 255))
             (%st8 (+ tx +so-corrupt-report-pad0+) 0)
             (%st32 (+ tx +so-corrupt-report-epoch+) (ash (node-d send 2) -8))
             (%st (+ tx +so-corrupt-report-seq+) (node-d send 3))
             (outbox-send k +type-corrupt+ +sizeof-so-corrupt-report+)))
          (send-ipi (wake-apic k) +vec-letter+)
          (list (act-free send) (act-park (+ +p-outbox+ k) outbox))))))

(defun min2 (a b) (if (< a b) a b))

;;; outbox ⋈ scribble: the corruption test writes random bytes into this ring.
(defun rule-outbox-scribble (outbox scr)
  (let ((k (node-d outbox 0)))
    (when (ring-scribble (ring +self+ k) (node-d scr 0))
      (say "SCRIBBLE kernel=graph ring=graph->" (:str (peer-name k)) " bytes=256"))
    (send-ipi (wake-apic k) +vec-letter+)
    (list (act-free scr) (act-park (+ +p-outbox+ k) outbox))))

;;; inbox ⋈ pull: one step of draining a ring. A letter becomes an agent
;;; that meets the inbox again; an empty ring parks the inbox.
(defun rule-inbox-pull (inbox pull)
  (let* ((k (node-d inbox 0)) (r (ring k +self+)) (st (ring-recv r k +self+)))
    (cond
      ((= st 1)
       (let ((l (new-agent +k-letter+)) (rx (rx-buf)))
         (setf (node-d l 0) (%ld16 (+ rx +so-letter-type+)))
         (setf (node-d l 1) (%ld (+ rx +so-letter-seq+)))
         (setf (node-d l 2) (%ld8 (+ rx +so-letter-kind+)))
         (setf (node-d l 3) (%ld32 (+ rx +so-letter-sender-gen+)))
         (setf (node-d l 4) *rx-lost*)
         (let ((type (node-d l 0)) (p (+ rx 32)))
           (cond
             ((= type +type-data+)
              (let ((ok (if (= (%ld32 (+ rx +so-letter-payload-len+)) +data-payload+) 1 0)) (seq (node-d l 1)))
                (dotimes (i +data-payload+)
                  (when (/= (%ld8 (+ p i)) (logand (+ seq i) 255)) (setq ok 0)))
                (setf (node-d l 5) ok)))
             ((= type +type-heartbeat+)
              (setf (node-d l 5) (%ld (+ p +so-heartbeat-beat+)))
              (setf (node-d l 6) (%ld32 (+ p +so-heartbeat-hears+)))
              (setf (node-d l 7) (%ld32 (+ p +so-heartbeat-generation+))))
             ((= type +type-corrupt+)
              (setf (node-d l 5) (%ld8 (+ p +so-corrupt-report-ring-src+)))
              (setf (node-d l 6) (%ld8 (+ p +so-corrupt-report-ring-dst+)))
              (setf (node-d l 7) (%ld8 (+ p +so-corrupt-report-reason+)))
              (setf (node-d l 8) (%ld32 (+ p +so-corrupt-report-epoch+)))
              (setf (node-d l 9) (%ld (+ p +so-corrupt-report-seq+))))))
         ;; letters for the protocol module and the machinery go to the C side
         (when (or (= (node-d l 2) +letter-kind-protocol+)
                   (= (node-d l 0) +type-machine-req+) (= (node-d l 0) +type-machine-ans+))
           (wasm-work 19 rx))
         (setf (node-d inbox 10) (+ 1 (node-d inbox 10)))
         (list (act-free pull) (act-pair inbox l))))
      ((= st 3)
       (say "RESYNC kernel=graph ring=" (:str (peer-name k)) "->graph epoch=" (%ld32 (cons-page r +so-ring-consumer-epoch+)))
       (list (act-pair inbox pull)))
      ((= st 2)
       (let* ((third (- 3 k +self+))
              (to (if (part-running third) third k))
              (ep (%ld32 (cons-page r +so-ring-consumer-epoch+))))
         (%st (+ +corrupt-words+ (* 8 k)) (+ 1 (word +corrupt-words+ k)))
         (say "CORRUPT kernel=graph ring=" (:str (peer-name k)) "->graph reason=" *rx-reason* " epoch=" ep
              " report_to=" (:str (peer-name to)))
         (send-ipi (wake-apic k) +vec-letter+)
         (let ((s (make-send +type-corrupt+ k (logior *rx-reason* (ash ep 8)))))
           (setf (node-d s 3) (%ld (cons-page r +so-ring-consumer-last-seq+)))
           (%st (+ +pull-words+ (* 8 k)) 0)
           (list (act-free pull) (act-connect (+ +p-outbox+ to) s) (act-park (+ +p-inbox+ k) inbox)))))
      (t
       (when (and (> (node-d inbox 10) 0) (ring-space-notice r))
         (send-ipi (wake-apic k) +vec-letter+))
       (setf (node-d inbox 10) 0)
       (%st (+ +pull-words+ (* 8 k)) 0)
       (list (act-free pull) (act-park (+ +p-inbox+ k) inbox))))))

;;; inbox ⋈ letter: the receiver's state absorbs one letter.
;;; inbox fields: d0 peer, d1 letters, d2 data, d3 data_bad, d4 stream,
;;; d5 tick of last heartbeat, d7 last beat word, d8 tick it changed,
;;; d9 reports, d10 consumed since last space notice, d11 takeover started
(defun rule-inbox-letter (inbox l)
  (let ((k (node-d inbox 0)) (type (node-d l 0)) (now (%ld +ticks-word+)))
    (setf (node-d inbox 1) (+ 1 (node-d inbox 1)))
    (%st (+ +recv-words+ (* 8 k)) (node-d inbox 1))
    (when (> (node-d l 4) 0)
      (say "LOST kernel=graph ring=" (:str (peer-name k)) "->graph letters=" (node-d l 4)))
    (cond
      ((= type +type-data+)
       (setf (node-d inbox 2) (+ 1 (node-d inbox 2)))
       (when (= (node-d l 5) 0) (setf (node-d inbox 3) (+ 1 (node-d inbox 3))))
       (when (= (node-d inbox 2) +data-letters+)
         (say "LETTERS from=" (:str (peer-name k)) " to=graph data=" (node-d inbox 2) " bad=" (node-d inbox 3)
              " corrupt=" (word +corrupt-words+ k))))
      ((= type +type-stream+)
       (setf (node-d inbox 4) (+ 1 (node-d inbox 4)))
       (%st (+ +stream-words+ (* 8 k)) (node-d inbox 4)))
      ((= type +type-heartbeat+)
       (setf (node-d inbox 5) now)
       (%st (+ +view-words+ (* 8 k)) (node-d l 6)))
      ((= type +type-corrupt+)
       (setf (node-d inbox 9) (+ 1 (node-d inbox 9)))
       (say "REPORT kernel=graph from=" (:str (peer-name k)) " ring=" (:str (peer-name (node-d l 5))) "->"
            (:str (peer-name (node-d l 6))) " reason=" (node-d l 7) " epoch=" (node-d l 8) " seq=" (node-d l 9)))
      ((= type +type-boot+)
       (say "PEER kernel=graph peer=" (:str (peer-name k)) " gen=" (node-d l 3) " booted")))
    (list (act-free l) (act-pair inbox (new-agent +k-pull+)))))

;;; inbox ⋈ probe: once a second, is the peer alive on either path? The
;;; successor takes the machine when the leader is silent on both paths and
;;; the third kernel does not hear it either. The third kernel's view counts
;;; only while it runs and is itself heard; otherwise the successor decides
;;; alone on its own two paths (spec section 3).
(defun peer-name-or-self (k) (if (= k +self+) (self-name) (peer-name k)))

;;; A planned lead switch (spec section 9): the old leader names the new one
;;; in the table. The copy follows the table, so a kernel stopped for its
;;; round by the new leader is not taken for a silent leader; when the new
;;; leader is this kernel, it takes write access to the table and the disk.
(defun ptable-follow ()
  (let ((live (%ld8 (ptable-field +so-ptable-leader+))))
    (when (and (/= live (%ld8 (+ +ptable-copy+ +so-ptable-leader+)))
               (= (%ld32 (ptable-field +so-ptable-magic+)) (%ld32 (+ +ptable-copy+ +so-ptable-magic+))))
      (dotimes (i (truncate +sizeof-so-ptable+ 4))
        (%st32 (+ +ptable-copy+ (* 4 i)) (%ld32 (+ +ptable-addr+ (* 4 i)))))
      (say "LEAD kernel=graph table names leader=" (:str (peer-name-or-self live)) " successor="
           (:str (peer-name-or-self (%ld8 (+ +ptable-copy+ +so-ptable-successor+)))))
      (when (= live +self+)
        (%st (pte-4k +ptable-addr+) (logior +ptable-addr+ 3))
        (%invlpg +ptable-addr+)
        (wasm-work 23 0)))))

(defun rule-inbox-probe (inbox probe)
  (ptable-follow)
  (let* ((k (node-d inbox 0)) (now (node-d probe 0)) (limit (* +silence-beats+ +tick-hz+))
         (w (%ld (status k +so-status-beat+)))
         ;; a leader that beats but answers no forwarded request for long
         ;; (the machinery's deaf rule) counts as silent: it is replaced
         (deaf (and (= k (%ld8 (+ +ptable-copy+ +so-ptable-leader+))) (/= (wasm-work 24 0) 0)))
         (acts (list (act-free probe) (act-park (+ +p-inbox+ k) inbox))))
    (when (/= w (node-d inbox 7))
      (setf (node-d inbox 7) w)
      (setf (node-d inbox 8) now))
    (let ((letter-ok (and (not deaf) (< (- now (node-d inbox 5)) limit)))
          (word-ok (and (not deaf) (< (- now (node-d inbox 8)) limit))))
      (%st (+ +hears-words+ (* 8 k)) (if (and (part-running k) (or letter-ok word-ok)) 1 0))
      (cond
        ((or letter-ok word-ok (not (part-running k)))
         (setf (node-d inbox 11) 0))
        ((and (= k (%ld8 (+ +ptable-copy+ +so-ptable-leader+)))
              (= +self+ (%ld8 (+ +ptable-copy+ +so-ptable-successor+)))
              (= (node-d inbox 11) 0))
         (let* ((third (- 3 k +self+))
                (empty (= (%ld8 (part third +so-partition-state+)) +part-empty+))
                (q-alive (and (part-running third) (= (word +hears-words+ third) 1)))
                (confirmed (or (not q-alive) (= (logand (word +view-words+ third) (ash 1 k)) 0))))
           (when confirmed
             (setf (node-d inbox 11) 1)
             (say "SILENT kernel=graph peer=" (:str (peer-name k)) " letter_age=" (- now (node-d inbox 5))
                  " word_age=" (- now (node-d inbox 8))
                  (:str (cond (empty " confirmation=skipped-third-partition-empty")
                              (q-alive " confirmation=third")
                              (t " confirmation=skipped-third-silent")))
                  (:str (if deaf " leader=deaf" "")))
             (let ((t1 (new-agent +k-takeover+)))
               (setf (node-d t1 0) k)
               (setq acts (cons (act-connect +p-supervisor+ t1) acts))))))))
    acts))

;;; shell ⋈ line: one command line typed on COM2. The first CPU assembles
;;; the characters of a line in raw memory (characters must keep their order,
;;; which agents meeting at a port do not promise) and hands the finished
;;; line to the net as one agent; the rule turns it into a list of words in
;;; this CPU's heap and then into actions.
(defconstant +cmd-max+ 80)
(defconstant +line-len-word+ (+ +shared-state+ #x7F8))
(defconstant +halt-word+ (+ +shared-state+ 520))    ; the shell's halt: every CPU stops
(defconstant +line-buf+ (+ +shared-state+ #x800))
(defun line-text-addr (line) (+ (node-addr line) 32))

(defun split-words (addr n)
  ;; list of words, each word a list of character codes
  (let ((words nil) (cur nil) (i (- n 1)))
    (while (>= i 0)
      (let ((c (%ld8 (+ addr i))))
        (if (= c 32)
            (when cur (setq words (cons cur words)) (setq cur nil))
            (setq cur (cons c cur))))
      (setq i (- i 1)))
    (when cur (setq words (cons cur words)))
    words))

(defun word-is (w s)
  (let ((i 0) (ok t))
    (while (and ok (< i (vector-length s)))
      (if (and w (= (car w) (schar s i)))
          (setq w (cdr w))
          (setq ok nil))
      (setq i (+ i 1)))
    (and ok (null w))))

(defun rule-shell-line (shell line)
  (let ((words (split-words (line-text-addr line) (node-d line 0)))
        (acts (list (act-free line) (act-park +p-shell+ shell))))
    (cond
      ((null words) nil)
      ((and (word-is (car words) "corrupt") (cdr words))
       (let ((k (cond ((word-is (car (cdr words)) "graph") +kernel-graph+)
                      ((or (word-is (car (cdr words)) "graph-b") (word-is (car (cdr words)) "table")) +kernel-table+)
                      (t +kernel-time+)))
             (s (new-agent +k-scribble+)))
         (setf (node-d s 0) (+ 12345 (%ld +ticks-word+)))
         (setq acts (cons (act-connect (+ +p-outbox+ k) s) acts))))
      ((word-is (car words) "halt")
       ;; a test of the successor's takeover, as time's shell has it: every
       ;; CPU of the kernel stops with interrupts masked, so the beat stops
       (say "HALT kernel=" (:str (self-name)) " ticks=" (%ld +ticks-word+))
       (%st +halt-word+ 1))
      ((word-is (car words) "ptrap")
       ;; a test of the protocol module's recovery: its next step faults
       (say "PTRAP kernel=" (:str (self-name)) " the protocol module's next step faults")
       (wasm-work 25 0))
      ((word-is (car words) "stat")
       (say "STATE kernel=graph ticks=" (%ld +ticks-word+) " gcs=" (total-gcs)
            " agents_on_this_cpu=" *agents-live*))
      (t (say "SHELL kernel=graph unknown command")))
    acts))

(defun serial-poll ()
  ;; first CPU only: collect typed characters; a finished line becomes an agent
  (let ((c (uart-getc)))
    (while (>= c 0)
      (let ((n (%ld +line-len-word+)))
        (if (or (= c 10) (= c 13))
            (when (> n 0)
              (let ((line (new-agent +k-line+)))
                (setf (node-d line 0) n)
                (dotimes (i n) (%st8 (+ (line-text-addr line) i) (%ld8 (+ +line-buf+ i))))
                (%st +line-len-word+ 0)
                (connect +p-shell+ line)))
            (when (< n +cmd-max+)
              (%st8 (+ +line-buf+ n) c)
              (%st +line-len-word+ (+ n 1)))))
      (setq c (uart-getc)))))

;;; supervisor ⋈ takeover: the successor stops the silent leader's CPUs and
;;; restarts it from the image store in its own partition, using its private
;;; copy of the partition table; it then becomes the leader.
(defun find-image (kernel gen)
  (let ((found -1))
    (dotimes (i (%ld8 (+ +ptable-copy+ +so-ptable-nimage+)))
      (let ((im (+ +ptable-copy+ +so-ptable-images+ (* i +sizeof-so-image+))))
        (when (and (= (%ld8 (+ im +so-image-kernel+)) kernel) (= (%ld32 (+ im +so-image-generation+)) gen))
          (setq found im))))
    found))

(defun ptable-seal ()
  (%st (ptable-field +so-ptable-change+) (+ 1 (%ld (ptable-field +so-ptable-change+))))
  (%st32 (ptable-field +so-ptable-crc+) 0)
  (%st32 (ptable-field +so-ptable-crc+) (crc-bytes 0 +ptable-addr+ +sizeof-so-ptable+)))

;;; The handoff calls block a CPU with interrupts off for up to 10 s, so the
;;; takeover runs on the second CPU while the first keeps injecting clock
;;; ticks and sending heartbeats (spec section 3).
(defun rule-supervisor-takeover (sup tk)
  (if (= (cpu-field +cpu-slot+) 0)
      (progn (wake-sibling) (list (act-pair sup tk)))
      (takeover sup tk)))

(defun takeover (sup tk)
  (let* ((k (node-d tk 0))
         (p (+ +ptable-copy+ +so-ptable-parts+ (* k +sizeof-so-partition+)))
         (gen (%ld32 (+ p +so-partition-generation+)))
         (im (find-image k gen))
         (q (+ +req-area+ (* #x1000 (cpu-field +cpu-slot+))))
         (ncpus (%ld8 (+ p +so-partition-ncpus+))))
    (if (< im 0)
        (say "TAKEOVER kernel=graph peer=" (:str (peer-name k)) " failed: no image")
        (progn
          (dotimes (i (truncate +sizeof-so-handoff-req+ 8)) (%st (+ q (* 8 i)) 0))
          (%st32 (+ q +so-handoff-req-kernel+) k)
          (%st (+ q +so-handoff-req-part-base+) (%ld (+ p +so-partition-base+)))
          (%st (+ q +so-handoff-req-part-size+) (%ld (+ p +so-partition-size+)))
          (%st (+ q +so-handoff-req-image-addr+) (%ld (+ im +so-image-base+)))
          (%st (+ q +so-handoff-req-image-size+) (%ld (+ im +so-image-size+)))
          (%st (+ q +so-handoff-req-tramp-page+) (+ +tramp-base+ (* #x1000 k)))
          (%st (+ q +so-handoff-req-park-page+) +park-page+)
          (%st (+ q +so-handoff-req-scratch+) (+ +part-base+ +part-scratch-offset+))
          (%st32 (+ q +so-handoff-req-pmtimer-port+) (pm-port))
          (%st32 (+ q +so-handoff-req-bsp-apic+) (%ld8 (+ +ptable-copy+ +so-ptable-bsp-apic+)))
          (%st32 (+ q +so-handoff-req-ncpus+) ncpus)
          (%st32 (+ q +so-handoff-req-generation+) gen)
          (%st32 (+ q +so-handoff-req-reason+) +boot-by-successor+)
          (%st32 (+ q +so-handoff-req-starter+) +self+)
          (dotimes (i ncpus)
            (%st32 (+ q +so-handoff-req-apic-ids+ (* 4 i)) (%ld8 (+ p +so-partition-apic-ids+ i))))
          (%st (+ q +so-handoff-req-ptable+) +ptable-addr+)
          ;; the successor becomes the leader: it may now write the partition table
          (%st (pte-4k +ptable-addr+) (logior +ptable-addr+ 3))
          (%invlpg +ptable-addr+)
          (dotimes (i (truncate +sizeof-so-ptable+ 4))
            (%st32 (+ +ptable-addr+ (* 4 i)) (%ld32 (+ +ptable-copy+ (* 4 i)))))
          (%st8 (part k +so-partition-state+) +part-stopped+)
          (%st8 (ptable-field +so-ptable-leader+) +self+)
          (%st8 (+ +ptable-addr+ +so-ptable-regions+ +so-region-writer+) +self+)
          (%st8 (ptable-field +so-ptable-successor+) k)
          (ptable-seal)
          (say "TAKEOVER kernel=graph peer=" (:str (peer-name k)) " stop cpus=" ncpus)
          (let ((stop (%handoff +handoff-fn-stop-cpus+ q 0 0)))
            (say "TAKEOVER kernel=graph stop rc=" stop)
            (if (< stop 0)
                ;; the CPUs may still run: claim nothing and start nothing
                (say "TAKEOVER kernel=graph peer=" (:str (peer-name k)) " stop failed, no claim")
                (takeover-start k q gen)))))
    (list (act-free tk) (act-park +p-supervisor+ sup))))

(defun takeover-start (k q gen)
          ;; the stop succeeded: only now may this kernel claim the module checkpoint
          (wasm-work 4 (* (%ld +ticks-word+) 100000000))
          (let ((rc (%handoff +handoff-fn-start-partition+ q 0 0)))
            (when (= rc (%ld32 (+ q +so-handoff-req-ncpus+)))
              (%st8 (part k +so-partition-state+) +part-running+)
              (%st32 (part k +so-partition-boots+) (+ 1 (%ld32 (part k +so-partition-boots+)))))
            (ptable-seal)
            (dotimes (i (truncate +sizeof-so-ptable+ 4))
              (%st32 (+ +ptable-copy+ (* 4 i)) (%ld32 (+ +ptable-addr+ (* 4 i)))))
            (%st +taken-word+ (+ 1 (%ld +taken-word+)))
            ;; the new leader owns the lineage disk and records the lead change
            (wasm-work 22 k)
            (say "TAKEOVER kernel=graph peer=" (:str (peer-name k)) " gen=" gen " start rc=" rc
                 " leader=" (:str (self-name)) " successor=" (:str (peer-name k)))))

;;; ---- one rewrite ----
(defun reduce-pair (a b)
  (when (> (node-kind a) (node-kind b))
    (let ((x a)) (setq a b) (setq b x)))
  (let ((ka (node-kind a)) (kb (node-kind b)))
    (apply-actions
     (cond
       ((= kb +k-dup+) (rule-dup a b))
       ((= kb +k-era+) (rule-era a b))
       ((and (= ka +k-clock+) (= kb +k-tick+)) (rule-clock-tick a b))
       ((and (= ka +k-outbox+) (= kb +k-send+)) (rule-outbox-send a b))
       ((and (= ka +k-outbox+) (= kb +k-scribble+)) (rule-outbox-scribble a b))
       ((and (= ka +k-inbox+) (= kb +k-pull+)) (rule-inbox-pull a b))
       ((and (= ka +k-inbox+) (= kb +k-letter+)) (rule-inbox-letter a b))
       ((and (= ka +k-inbox+) (= kb +k-probe+)) (rule-inbox-probe a b))
       ((and (= ka +k-shell+) (= kb +k-line+)) (rule-shell-line a b))
       ((and (= ka +k-supervisor+) (= kb +k-takeover+)) (rule-supervisor-takeover a b))
       ((and (= ka +k-module+) (= kb +k-module-step+)) (rule-module-step a b))
       (t (say "RULE kernel=graph no rule for kinds " ka " and " kb)
          (list (act-free a) (act-free b)))))))

;;; ---- reduction loop of both CPUs ----
(defun wake-sibling ()
  (let ((other (- 1 (cpu-field +cpu-slot+))))
    (when (= (word +idle-words+ other) 1)
      (send-ipi (%ld8 (part +self+ (+ +so-partition-apic-ids+ other))) +vec-wake+))))

(defun inject-pulls ()
  (dotimes (k 3)
    (when (and (/= k +self+) (%cas (+ +pull-words+ (* 8 k)) 0 1))
      (connect (+ +p-inbox+ k) (new-agent +k-pull+)))
    ;; full-ring rule: a waiting outbox whose receiver has made room is kicked
    ;; at once instead of at the next clock tick
    (let ((r (ring +self+ k)))
      (when (and (/= k +self+)
                 (/= (%ld32 (hdr r +so-ring-header-waiting+)) 0)
                 (/= (%ld32 (cons-page r +so-ring-consumer-space-notices+)) (word +notice-words+ k)))
        (%st (+ +notice-words+ (* 8 k)) (%ld32 (cons-page r +so-ring-consumer-space-notices+)))
        (connect (+ +p-outbox+ k) (make-send +send-kick+ (%ld +ticks-word+) 0))))))

;;; The protocol module and the machinery run once per tick on the first CPU;
;;; their letters leave through the outboxes like every other letter.
(defun machine-tick (now)
  (wasm-work 17 (* now 100000000))
  (let ((p (wasm-work 18 0)))
    (while (/= p 0)
      (connect (+ +p-outbox+ (%ld32 (+ p 4))) (make-send +send-machine+ p 0))
      (setq p (wasm-work 18 0)))))

(defun main-loop (slot)
  (let ((seen-timer (%ld +ctr-timer+)) (seen-letter (%ld +ctr-letter+)))
    (while t
      (%cli)
      (when (/= (%ld +halt-word+) 0)
        (when (= slot 0) (log-drain))
        (%halt-forever))
      (let ((did nil))
        (when (= slot 0)
          (let ((tm (%ld +ctr-timer+)) (lt (%ld +ctr-letter+)))
            (when (or (/= seen-letter lt) (/= seen-timer tm))
              (setq seen-letter lt)
              (inject-pulls))
            (while (< seen-timer tm)
              (setq seen-timer (+ seen-timer 1))
              (let ((now (+ 1 (%ld +ticks-word+))) (tick (new-agent +k-tick+)))
                (%st +ticks-word+ now)
                (setf (node-d tick 0) now)
                (connect +p-clock+ tick)
                (dotimes (i 10)
                  (let ((step (new-agent +k-module-step+)))
                    (setf (node-d step 0) (* now 100000000))
                    (connect +p-module+ step)))
                (machine-tick now))
              (setq did t)))
          (serial-poll))
        (let ((n 0))
          (while (< n 64)
            (let ((p (pop-pair)))
              (if (< p 0)
                  (setq n 64)
                  (progn
                    (reduce-pair (logand p +idx-mask+) (ash p -20))
                    (setq did t)
                    (setq n (+ n 1)))))))
        (when (= slot 0) (log-drain))
        (unless did
          (%st (+ +idle-words+ (* 8 slot)) 1)
          (when (queue-empty) (%wait-irq))
          (%st (+ +idle-words+ (* 8 slot)) 0))))))

;;; ---- boot ----
(defun park-new (port kind peer)
  (let ((a (new-agent kind)))
    (setf (node-d a 0) peer)
    (park port a)))

(defun print-cpus ()
  (out-dec (%ld8 (part +self+ +so-partition-apic-ids+)))
  (dotimes (i (- (%ld8 (part +self+ +so-partition-ncpus+)) 1))
    (out-char 44)
    (out-dec (%ld8 (+ (part +self+ +so-partition-apic-ids+) i 1)))))

(defun kernel-entry (bootinfo slot apic)
  (setf (cpu-field +cpu-slot+) slot)
  (setf (cpu-field +cpu-apic+) apic)
  (heap-init slot)
  (init-globals)
  (when (= slot 2)
    ;; a model CPU started with a whole-partition restart has no role here
    (%halt-forever))
  (if (= slot 0)
      (boot-first-cpu bootinfo)
      (progn
        (while (= (%ld (%label-addr "release.word")) 0) (%pause))
        (tables-load)
        (paging-load)
        (when (= slot 1) (%handoff +handoff-fn-lapic-enable+ 0 0 0))))
  (if (= slot 3)
      (wasm-work 40 0) ; the model CPU runs the models' C code and never comes back
      (main-loop slot)))

(defun boot-first-cpu (bootinfo)
  (dotimes (i 128) (%st (+ +shared-state+ 64 (* 8 i)) 0))
  (%st +line-len-word+ 0)
  (uart-init)
  (log-init)
  (crc-init)
  (tables-build)
  (tables-load)
  (paging-build)
  (paging-load)
  (pages-init)
  (pages-check)
  (wasm-init)
  (%handoff +handoff-fn-lapic-enable+ 0 0 0)
  (dotimes (i (truncate +sizeof-so-ptable+ 4))
    (%st32 (+ +ptable-copy+ (* 4 i)) (%ld32 (+ +ptable-addr+ (* 4 i)))))
  (arena-init)
  ;; status page: the beat word keeps counting across generations
  (%st32 (status +self+ +so-status-magic+) +status-magic-lo+)
  (%st32 (+ (status +self+ +so-status-magic+) 4) +status-magic-hi+)
  (%st32 (status +self+ +so-status-kernel+) +self+)
  (%st32 (status +self+ +so-status-generation+) +generation+)
  (%st32 (status +self+ +so-status-state+) +state-running+)
  (dotimes (k 3)
    (unless (= k +self+) (ring-sender-init (ring +self+ k) +self+ k)))
  (park-new +p-clock+ +k-clock+ 0)
  (dotimes (k 3)
    (unless (= k +self+)
      (park-new (+ +p-outbox+ k) +k-outbox+ k)
      (park-new (+ +p-inbox+ k) +k-inbox+ k)))
  (park-new +p-shell+ +k-shell+ 0)
  (park-new +p-supervisor+ +k-supervisor+ 0)
  (park-new +p-module+ +k-module+ 0)
  (out-str "BOOT kernel=graph gen=")
  (out-dec +generation+)
  (out-str " cpus=")
  (print-cpus)
  (out-str " mem=")
  (out-hex (%ld (part +self+ +so-partition-base+)))
  (out-char 45)
  (out-hex (+ (%ld (part +self+ +so-partition-base+)) (%ld (part +self+ +so-partition-size+))))
  (out-str " reason=")
  (out-str (if (= (%ld32 (+ bootinfo +so-bootinfo-reason+)) +boot-by-leader+) "leader" "successor"))
  (out-str " starter=")
  (out-dec (%ld32 (+ bootinfo +so-bootinfo-starter+)))
  (out-str " lang=lisp")
  (out-end)
  (let ((r (ring +kernel-time+ +self+)))
    (say "RESUME kernel=graph ring=time->" (:str (self-name)) " last_seq=" (%ld (cons-page r +so-ring-consumer-last-seq+))
         " epoch=" (%ld32 (cons-page r +so-ring-consumer-epoch+))))
  (dotimes (k 3)
    (when (and (/= k +self+) (part-running k))
      (connect (+ +p-outbox+ k) (make-send +type-boot+ 0 0))))
  (let ((tps (lapic-calibrate)))
    (say "TIMER kernel=graph lapic_ticks_per_s=" tps)
    (%handoff +handoff-fn-lapic-timer+ +vec-timer+ (truncate tps +tick-hz+) 1))
  (wasm-work 16 (* (%ld +ticks-word+) 100000000))
  (log-drain)
  (%st (%label-addr "release.word") 1))
