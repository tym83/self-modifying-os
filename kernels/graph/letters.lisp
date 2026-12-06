;;;; graph: the letter rings of shared/spec.md section 2, in Lisp.
;;;; Rings live in shared raw memory; letters are copied through per-CPU
;;;; raw buffers (tx/rx), never through the Lisp heap.

(defvar *rx-reason* 0)
(defvar *rx-lost* 0)

(defun tx-buf () (+ +tx-area+ (* #x2000 (cpu-field +cpu-slot+))))
(defun rx-buf () (+ +rx-area+ (* #x2000 (cpu-field +cpu-slot+))))

(defun ring (src dst) (+ +ring-base+ (* (+ (* src 3) dst) +ring-stride+)))
(defmacro hdr (r field) `(+ ,r +ring-hdr-offset+ ,field))
(defmacro cons-page (r field) `(+ ,r +ring-cons-offset+ ,field))

;;; ---- CRC32C (Castagnoli, reflected 0x82F63B78), table driven ----
(defun crc-init ()
  (dotimes (i 256)
    (let ((c i))
      (dotimes (k 8)
        (setq c (if (= (logand c 1) 1) (logxor (ash c -1) #x82F63B78) (ash c -1))))
      (%st (+ +crc-table+ (* 8 i)) c))))

(defun crc-bytes (crc addr n)
  ;; continues a CRC32C over N bytes at ADDR (crc32c(crc32c(0,a),b) = crc32c(0,a||b))
  (let ((c (logxor crc #xFFFFFFFF)) (i 0))
    (while (< i n)
      (setq c (logxor (%ld (+ +crc-table+ (* 8 (logand (logxor c (%ld8 (+ addr i))) 255)))) (ash c -8)))
      (setq i (+ i 1)))
    (logxor c #xFFFFFFFF)))

(defun rec-size (len) (logand (+ 32 len 63) -64))

(defun ring-magic-ok (r)
  (and (= (%ld32 (hdr r +so-ring-header-magic+)) +ring-magic-lo+)
       (= (%ld32 (+ (hdr r +so-ring-header-magic+) 4)) +ring-magic-hi+)))

(defun ring-copy-in (r pos dst nbytes)
  (let ((data (+ r +ring-data-offset+)) (i 0))
    (while (< i nbytes)
      (%st-obj (+ dst i) (%ld-obj (+ data (logand (+ pos i) (- +ring-data-size+ 1)))))
      (setq i (+ i 8)))))

(defun ring-copy-out (r pos src nbytes)
  (let ((data (+ r +ring-data-offset+)) (i 0))
    (while (< i nbytes)
      (%st-obj (+ data (logand (+ pos i) (- +ring-data-size+ 1))) (%ld-obj (+ src i)))
      (setq i (+ i 8)))))

;;; ---- sender side ----
(defun ring-sender-init (r src dst)
  (unless (and (ring-magic-ok r)
               (= (%ld8 (hdr r +so-ring-header-src+)) src)
               (= (%ld8 (hdr r +so-ring-header-dst+)) dst))
    (%st8 (hdr r +so-ring-header-src+) src)
    (%st8 (hdr r +so-ring-header-dst+) dst)
    (%st (hdr r +so-ring-header-head+) 0)
    (%st (hdr r +so-ring-header-next-seq+) 1)
    (%st32 (hdr r +so-ring-header-reset-ack+) 0)
    (%st32 (hdr r +so-ring-header-waiting+) 0)
    (%st (hdr r +so-ring-header-full-events+) 0)
    (%st32 (hdr r +so-ring-header-epoch+) 1)
    (%fence)
    (%st32 (hdr r +so-ring-header-magic+) +ring-magic-lo+)
    (%st32 (+ (hdr r +so-ring-header-magic+) 4) +ring-magic-hi+)))

(defun ring-space (r)
  (let ((used (- (%ld (hdr r +so-ring-header-head+)) (%ld (cons-page r +so-ring-consumer-tail+)))))
    (if (or (/= (%ld32 (cons-page r +so-ring-consumer-epoch+)) (%ld32 (hdr r +so-ring-header-epoch+)))
            (> used +ring-data-size+)
            (< used 0))
        0
        (- +ring-data-size+ used))))

(defun ring-send (r src dst kind type len gen)
  ;; payload is already at (tx-buf) + 32; returns T when published, NIL when full
  (let ((need (rec-size len)))
    (if (and (< (ring-space r) need)
             (progn
               (%st (hdr r +so-ring-header-full-events+) (+ 1 (%ld (hdr r +so-ring-header-full-events+))))
               (%st32 (hdr r +so-ring-header-waiting+) 1)
               (%fence)
               (< (ring-space r) need)))
        nil
        (let ((tx (tx-buf))
              (head (%ld (hdr r +so-ring-header-head+)))
              (seq (%ld (hdr r +so-ring-header-next-seq+))))
          (%st16 (+ tx +so-letter-version+) +letter-version+)
          (%st8 (+ tx +so-letter-src+) src)
          (%st8 (+ tx +so-letter-dst+) dst)
          (%st8 (+ tx +so-letter-kind+) kind)
          (%st8 (+ tx +so-letter-pad0+) 0)
          (%st16 (+ tx +so-letter-type+) type)
          (%st32 (+ tx +so-letter-payload-len+) len)
          (%st32 (+ tx +so-letter-epoch+) (%ld32 (hdr r +so-ring-header-epoch+)))
          (%st (+ tx +so-letter-seq+) seq)
          (%st32 (+ tx +so-letter-crc+) 0)
          (%st32 (+ tx +so-letter-sender-gen+) gen)
          (%st32 (+ tx +so-letter-crc+) (crc-bytes (crc-bytes 0 tx 32) (+ tx 32) len))
          (ring-copy-out r head tx (logand (+ 32 len 7) -8))
          (%st (hdr r +so-ring-header-next-seq+) (+ seq 1))
          (%fence)
          (%st (hdr r +so-ring-header-head+) (+ head need))
          t))))

(defun ring-reset-poll (r)
  ;; sender side of the reset protocol: returns the new epoch, or 0
  (let ((req (%ld32 (cons-page r +so-ring-consumer-reset-req+)))
        (ep (%ld32 (hdr r +so-ring-header-epoch+))))
    (if (and (/= req 0) (= req ep))
        (let ((i 0) (data (+ r +ring-data-offset+)))
          (while (< i +ring-data-size+)
            (%st (+ data i) 0)
            (setq i (+ i 8)))
          (%st (hdr r +so-ring-header-head+) 0)
          (%st32 (hdr r +so-ring-header-reset-ack+) req)
          (%fence)
          (%st32 (hdr r +so-ring-header-epoch+) (+ req 1))
          (+ req 1))
        0)))

(defun ring-space-seen (r last-addr)
  ;; sender side of the full-ring rule; LAST-ADDR holds the last seen notice count
  (let ((n (%ld32 (cons-page r +so-ring-consumer-space-notices+))))
    (if (= n (%ld last-addr))
        nil
        (progn (%st last-addr n) (%st32 (hdr r +so-ring-header-waiting+) 0) t))))

(defun ring-scribble (r seed)
  ;; test mode: 256 random bytes published as one record at the head
  (when (>= (ring-space r) 256)
    (let ((head (%ld (hdr r +so-ring-header-head+))) (data (+ r +ring-data-offset+)) (i 0) (s seed))
      (while (< i 256)
        (setq s (logand (+ (* s 1103515245) 12345) #x7FFFFFFF))
        (%st8 (+ data (logand (+ head i) (- +ring-data-size+ 1))) (logand (ash s -16) 255))
        (setq i (+ i 1)))
      (%fence)
      (%st (hdr r +so-ring-header-head+) (+ head 256))
      t)))

;;; ---- receiver side ----
(defun ring-corrupt (r reason)
  (%st32 (cons-page r +so-ring-consumer-reset-req+) (%ld32 (cons-page r +so-ring-consumer-epoch+)))
  (setq *rx-reason* reason)
  2)

(defun ring-recv (r src dst)
  ;; 0 empty, 1 letter in (rx-buf), 2 corrupt (*rx-reason*), 3 resync
  (if (not (ring-magic-ok r))
      0
      (let ((he (%ld32 (hdr r +so-ring-header-epoch+)))
            (req (%ld32 (cons-page r +so-ring-consumer-reset-req+))))
        (cond
          ((and (/= req 0) (= he req)) 0)
          ((/= he (%ld32 (cons-page r +so-ring-consumer-epoch+)))
           (%st (cons-page r +so-ring-consumer-tail+) 0)
           (%st32 (cons-page r +so-ring-consumer-epoch+) he)
           (%st32 (cons-page r +so-ring-consumer-reset-req+) 0)
           (%st32 (cons-page r +so-ring-consumer-flags+)
                  (logior (%ld32 (cons-page r +so-ring-consumer-flags+)) +cons-f-resync+))
           (%st (cons-page r +so-ring-consumer-resets+) (+ 1 (%ld (cons-page r +so-ring-consumer-resets+))))
           3)
          (t
           (let* ((head (%ld (hdr r +so-ring-header-head+)))
                  (tail (%ld (cons-page r +so-ring-consumer-tail+)))
                  (avail (- head tail))
                  (rx (rx-buf)))
             (cond
               ((= avail 0) 0)
               ((or (> avail +ring-data-size+) (< avail 32)) (ring-corrupt r +corrupt-bad-header+))
               (t
                (ring-copy-in r tail rx 32)
                (let ((len (%ld32 (+ rx +so-letter-payload-len+))))
                  (cond
                    ((or (/= (%ld16 (+ rx +so-letter-version+)) +letter-version+)
                         (/= (%ld8 (+ rx +so-letter-src+)) src)
                         (/= (%ld8 (+ rx +so-letter-dst+)) dst)
                         (> len +letter-max-payload+)
                         (> (rec-size len) avail))
                     (ring-corrupt r +corrupt-bad-header+))
                    (t
                     (ring-copy-in r (+ tail 32) (+ rx 32) (logand (+ len 7) -8))
                     (let ((want (%ld32 (+ rx +so-letter-crc+))))
                       (%st32 (+ rx +so-letter-crc+) 0)
                       (let ((got (crc-bytes (crc-bytes 0 rx 32) (+ rx 32) len)))
                         (%st32 (+ rx +so-letter-crc+) want)
                         (cond
                           ((/= got want) (ring-corrupt r +corrupt-bad-crc+))
                           ((/= (%ld32 (+ rx +so-letter-epoch+)) he) (ring-corrupt r +corrupt-bad-header+))
                           (t (ring-accept r rx tail len))))))))))))))))

(defun ring-accept (r rx tail len)
  (let ((seq (%ld (+ rx +so-letter-seq+)))
        (last (%ld (cons-page r +so-ring-consumer-last-seq+)))
        (flags (%ld32 (cons-page r +so-ring-consumer-flags+))))
    (setq *rx-lost* 0)
    (cond
      ((/= (logand flags +cons-f-resync+) 0)
       (if (<= seq last)
           (ring-corrupt r +corrupt-bad-seq+)
           (progn
             (setq *rx-lost* (- seq last 1))
             (%st (cons-page r +so-ring-consumer-lost+) (+ *rx-lost* (%ld (cons-page r +so-ring-consumer-lost+))))
             (%st32 (cons-page r +so-ring-consumer-flags+) (logand flags (lognot +cons-f-resync+)))
             (ring-commit r seq tail len))))
      ((/= seq (+ last 1)) (ring-corrupt r +corrupt-bad-seq+))
      (t (ring-commit r seq tail len)))))

(defun ring-commit (r seq tail len)
  (%st (cons-page r +so-ring-consumer-last-seq+) seq)
  (%st (cons-page r +so-ring-consumer-received+) (+ 1 (%ld (cons-page r +so-ring-consumer-received+))))
  (%fence)
  (%st (cons-page r +so-ring-consumer-tail+) (+ tail (rec-size len)))
  1)

(defun ring-space-notice (r)
  ;; receiver side of the full-ring rule: T when the sender must be woken
  (if (= (%ld32 (hdr r +so-ring-header-waiting+)) 0)
      nil
      (progn
        (%st32 (cons-page r +so-ring-consumer-space-notices+)
               (+ 1 (%ld32 (cons-page r +so-ring-consumer-space-notices+))))
        t)))
