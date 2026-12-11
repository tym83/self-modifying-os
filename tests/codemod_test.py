"""Host test of the code extraction of tools/modelbench/code.py (the rules of
the in-kernel candidate path): Lisp answers with prose around the code."""
import os
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "modelbench"))
import code as codemod  # noqa: E402

DEFUN = "(defun min2 (a b)\n  (if (< a b) a b))"


def lisp(answer):
    return codemod.clean_block(codemod.code_block(answer, ("lisp", "lisp")), "lisp")


class LispExtraction(unittest.TestCase):
    def test_fenced_block_with_trailing_prose(self):
        a = "Here it is:\n```lisp\n" + DEFUN + "\nThis returns the smaller number (a and b).\n```\n"
        self.assertEqual(lisp(a), DEFUN + "\n")

    def test_prose_after_code_in_one_block(self):
        a = "```lisp\n" + DEFUN + "\n\nExplanation: min2 compares (a < b) and returns one.\n```"
        self.assertEqual(lisp(a), DEFUN + "\n")

    def test_no_fence(self):
        a = "Sure, I will write it.\n" + DEFUN + "\nHope this helps (really)!"
        self.assertEqual(lisp(a), DEFUN + "\n")

    def test_unclosed_fence_and_cut_off_form(self):
        a = "```lisp\n" + DEFUN + "\n(defun other (x)\n  (if x"
        self.assertEqual(lisp(a), DEFUN + "\n")

    def test_strings_comments_and_characters(self):
        d = '(defun f (x)\n  ; a ) in a comment\n  (g "a ) b \\" (" #\\( x))'
        self.assertEqual(lisp("text\n" + d + "\nmore ) text"), d + "\n")

    def test_block_comment(self):
        d = "(defun f (x) #| ) |# x)"
        self.assertEqual(lisp(d + " trailing"), d + "\n")

    def test_several_definitions_and_example_calls_dropped(self):
        a = "```lisp\n" + DEFUN + "\n(defun h (x) x)\n(print (min2 1 2))\n```"
        self.assertEqual(lisp(a), DEFUN + "\n\n(defun h (x) x)\n")

    def test_prose_block_before_code_block(self):
        a = "```\nI think so (maybe\n```\n```lisp\n" + DEFUN + "\n```"
        self.assertEqual(lisp(a), DEFUN + "\n")

    def test_pure_prose_is_kept_as_is(self):
        a = "I cannot do that."
        self.assertEqual(lisp(a), a)
        self.assertEqual(codemod.defined_names(lisp(a), "lisp"), [])

    def test_names_found_after_extraction(self):
        self.assertEqual(codemod.defined_names(lisp("blah\n" + DEFUN + "\nblah"), "lisp"), ["min2"])


class CKeepsBehaviour(unittest.TestCase):
    def test_fenced_c(self):
        body = "int f(int x)\n{\n    return x;\n}"
        a = "```c\n" + body + "\n```\nNotes."
        got = codemod.clean_block(codemod.code_block(a, ("c", "c")), "c")
        self.assertEqual(got, body + "\n")


if __name__ == "__main__":
    unittest.main()
