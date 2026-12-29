"""Host test of the reason the build service gives a refused candidate
(tools/build-service.py, first_error): the line the author's next candidate
is told, taken from the build logs scenario 15 produced."""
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


if __name__ == "__main__":
    unittest.main()
