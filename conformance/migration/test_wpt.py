"""Offline checks for the WPT pilot's reference and tolerance rules."""
import unittest

from wpt import References, Unavailable, evaluate, rgb_delta


class ReferenceTest(unittest.TestCase):
    def test_chain_and_multiple_references(self):
        docs = {
            "root": References("<link rel=match href=a><link rel=match href=b>"
                               "<link rel=mismatch href=c><link rel=mismatch href=d>"),
            "a": References("<link rel=match href=e>"),
            **{key: References("") for key in "bcde"},
        }
        equal = {"a", "e"}

        def compare(_, target):
            return (0, 0) if target in equal else (1, 1)

        self.assertTrue(evaluate("root", docs, compare))
        equal.remove("e")
        self.assertFalse(evaluate("root", docs, compare))
        equal.add("b")
        self.assertTrue(evaluate("root", docs, compare))
        equal.add("d")
        self.assertFalse(evaluate("root", docs, compare))

    def test_error_never_counts_as_mismatch(self):
        docs = {"root": References("<link rel=mismatch href=a>"), "a": References("")}

        def reject(*_):
            raise Unavailable("rejected")

        with self.assertRaises(Unavailable):
            evaluate("root", docs, reject)
        docs["a"] = References("<link rel=match href=root>")
        with self.assertRaisesRegex(ValueError, "Cyclic"):
            evaluate("root", docs, lambda *_: (1, 1))

    def test_fuzzy_limits_and_reference_override(self):
        doc = References('<meta name=fuzzy content="maxDifference=1-3;totalPixels=0-4">'
                         '<meta name=fuzzy content="alt:2;3">')
        self.assertTrue(doc.accepts("ref", 3, 4))
        self.assertFalse(doc.accepts("ref", 0, 0))
        self.assertFalse(doc.accepts("ref", 1, 5))
        self.assertTrue(doc.accepts("alt", 2, 3))
        self.assertFalse(doc.accepts("alt", 1, 3))
        self.assertFalse(doc.accepts("alt", 2, 2))
        with self.assertRaises(ValueError):
            References('<meta name=fuzzy content="4-1;2">')

    def test_rgb_delta(self):
        result = rgb_delta(lambda x, y: (x, y, 12, 255),
                           lambda x, y: (x, 2*y, 12 + 3*x, 0), 2, 2)
        self.assertEqual(result, (3, 3))


if __name__ == "__main__":
    unittest.main()
