"""Host test of the build service's handling of model answers
(tools/build-service.py): the reason a refused candidate is given
(first_error, on build logs of scenario 15) and the first definition of a
repeated defun (first_definitions)."""
import importlib.util
import os
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("build_service", os.path.join(HERE, "..", "tools", "build-service.py"))
bs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bs)

LISPC = """sbcl --script tools/lispc/main.lisp kernels/graph/runtime.lisp kernels/graph/kernel.lisp
lispc: call to undefined function MIN (in toplevel)
make: *** [Makefile:121: build/graph-g2.elf] Error 1
"""
GCC = """gcc -O2 -c kernels/time/wasm_lib.c -o build/time/wasm_lib.o
kernels/time/wasm_lib.c: In function 'memmove':
kernels/time/wasm_lib.c:40:33: error: comparison of unsigned expression in '>= 0' is always true [-Werror=type-limits]
   40 |         for (usize i = n - 1; i >= 0; i--) {
      |                                 ^~
cc1: all warnings being treated as errors
make: *** [Makefile:88: build/time/wasm_lib.o] Error 1
"""


class FirstError(unittest.TestCase):
    def test_lispc(self):
        self.assertEqual(bs.first_error(LISPC), "lispc: call to undefined function MIN (in toplevel)")

    def test_gcc_without_the_path(self):
        self.assertEqual(bs.first_error(GCC), "error: comparison of unsigned expression in '>= 0' is always true "
                         "[-Werror=type-limits]")

    def test_no_message(self):
        self.assertEqual(bs.first_error("make: *** [Makefile:1: x] Error 2\n"), "the build failed without a message")


class FirstDefinitions(unittest.TestCase):
    def test_repeated_defun_kept_once(self):
        d = "(defun peer-b () (if (= +self+ 2) 1 2))"
        self.assertEqual(bs.first_definitions("\n\n".join([d] * 14) + "\n", "lisp"), d + "\n")

    def test_helper_and_function_stay(self):
        b = "(defun helper (x) x)\n\n(defun min2 (a b) (if (< a b) a b))\n"
        self.assertEqual(bs.first_definitions(b, "lisp"), b)

    def test_c_untouched(self):
        self.assertEqual(bs.first_definitions("int f(void) { return 0; }\n", "c"), "int f(void) { return 0; }\n")


if __name__ == "__main__":
    unittest.main()
