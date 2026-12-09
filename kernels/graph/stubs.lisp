;;;; graph: the only hand-written machine code of the kernel: the entry from
;;;; the handoff trampoline, interrupt entry and exit, and the segment
;;;; reload after LGDT. Written in the instruction syntax of tools/lispc/asm.lisp.

;;; ELF entry. The trampoline passes RDI = boot info, RSI = CPU slot, RDX = APIC ID.
;;; A CPU whose boot info names memory outside the partition is the model CPU
;;; (shared/machine/models.h): it takes slot 3, never another CPU's slot.
(defasm _start 0
  (:cli)
  (:mov :rax (:mem :rdi 32)) (:mov :rcx +part-base+) (:cmp :rax :rcx) (:jcc :e "start.own")
  (:mov :rsi 3)
  (:label "start.own")
  (:mov :rax :rsi) (:shl :rax 12) (:mov :r14 +cpu-area+) (:add :r14 :rax)
  (:mov :rax :rsi) (:shl :rax 20) (:mov :r15 +vstack-area+) (:add :r15 :rax)
  (:mov (:mem :r14 56) :r15)
  (:mov-from-cr :rax 0) (:and :rax -13) (:or :rax 2) (:mov-to-cr 0 :rax)
  (:mov-from-cr :rax 4) (:or :rax #x600) (:mov-to-cr 4 :rax)
  (:bytes #xDB #xE3)
  (:mov :rax #x1F80) (:mov32 (:mem :r14 120) :rax)
  (:bytes #x41 #x0F #xAE #x96 #x78 0 0 0)
  (:mov :rax :rdi) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
  (:mov :rax :rsi) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
  (:mov :rax :rdx) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
  (:xor :r13 :r13)
  (:call kernel-entry)
  (:label "start.halt") (:cli) (:hlt) (:jmp "start.halt"))

;;; Load the GDT at the address in the argument and reload all segments.
(defasm load-gdt 1
  (:mov :rax (:mem :r15 -8)) (:sar :rax 1) (:lgdt (:mem :rax 0))
  (:push 8) (:lea-rip :rcx "load-gdt.reload") (:push :rcx) (:retfq)
  (:label "load-gdt.reload")
  (:mov :rax 16) (:mov-to-seg 3 :rax) (:mov-to-seg 0 :rax) (:mov-to-seg 2 :rax)
  (:xor :rax :rax) (:mov-to-seg 4 :rax) (:mov-to-seg 5 :rax)
  (:sub :r15 8) (:mov :rax 7) (:ret))

;;; Interrupts count inputs; the timer also publishes liveness during module
;;; calls, but only while the main loop has done its heartbeat step within
;;; WEDGE_TICKS ticks (spec section 3): a wedged loop falls silent.
(defmacro define-counter-isr (name counter)
  `(defasm ,name 0
     (:push :rax) (:push :rcx) (:push :rdx) (:push :rsi) (:push :rdi)
     (:push :r8) (:push :r9) (:push :r10) (:push :r11)
     (:mov :rax ,counter) (:lock-inc (:mem :rax 0))
     ,@(when (eq name 'isr-timer)
         `((:mov :rax (:mem :rax 0)) (:mov :r8 :rax) (:xor :rdx :rdx) (:mov :rcx +tick-hz+) (:idiv :rcx)
           (:cmp :rdx 0) (:jcc :ne "isr-timer.beat-done")
           (:mov :rcx +hb-step-word+) (:mov :rcx (:mem :rcx 0)) (:sub :r8 :rcx)
           (:cmp :r8 +wedge-ticks+) (:jcc :g "isr-timer.beat-done")
           (:mov :rax ,(+ +status-base+ (* +self+ 4096) +so-status-beat+))
           (:lock-inc (:mem :rax 0)) (:label "isr-timer.beat-done")))
     (:mov-label :rax (:handoff . +handoff-fn-lapic-eoi+)) (:call-reg :rax)
     (:pop :r11) (:pop :r10) (:pop :r9) (:pop :r8)
     (:pop :rdi) (:pop :rsi) (:pop :rdx) (:pop :rcx) (:pop :rax)
     (:iretq)))

(define-counter-isr isr-timer +ctr-timer+)
(define-counter-isr isr-letter +ctr-letter+)
(define-counter-isr isr-wake +ctr-wake+)
(defasm isr-spurious 0 (:iretq))

;;; CPU exceptions: report through Lisp and stop.
(defmacro define-exception-stubs ()
  `(progn
     ,@(loop for v from 0 below 32
             collect `(defasm ,(intern (format nil "EXC-~D" v)) 0
                        ,@(unless (member v '(8 10 11 12 13 14 17 21 29 30)) '((:push 0)))
                        (:push ,v)
                        (:jmp "exc-common")))
     (defasm exc-entry 0
       (:label "exc-common")
       (:mov :rax (:mem :rsp 0)) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
       (:mov :rax (:mem :rsp 8)) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
       (:mov :rax (:mem :rsp 16)) (:shl :rax 1) (:mov (:mem :r15 0) :rax) (:add :r15 8)
       (:call exception-handler)
       (:label "exc.halt") (:cli) (:hlt) (:jmp "exc.halt"))))

(define-exception-stubs)

(defmacro install-exception-gates ()
  `(progn ,@(loop for v from 0 below 32
                  collect `(set-gate ,v (%label-addr ,(intern (format nil "EXC-~D" v)))))))

;;; One word inside the loaded image: the first CPU sets it when the second
;;; may start. The handoff loads a fresh image on every start, so a restarted
;;; generation never sees the value its predecessor left.
(defasm release-cell 0
  (:align 8) (:label "release.word") (:bytes 0 0 0 0 0 0 0 0))
