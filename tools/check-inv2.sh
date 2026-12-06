#!/bin/sh
# Invariant 2 (design section 6.7): only the accepted handoff code may send
# INIT/SIPI, write IA32_APIC_BASE or use VMX/SVM/GETSEC. See check_inv2.py.
exec python3 "$(dirname "$0")/check_inv2.py" "$@"
