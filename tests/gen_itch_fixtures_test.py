"""Tests for scripts/gen-itch-fixtures.py.

1. LiveRefs (the O(log n) live-order index) agrees with the plain list it
   replaced under random add/remove, at every index.
2. The generator still reproduces the committed fixtures byte for byte, so the
   index change did not alter the output for the fixture seed.
3. Generation time scales linearly: 4x the orders must take well under 16x the
   time. The quadratic version took 21x from 10k to 40k orders (1.5 s to
   31.9 s), which stalled the 5M-order benchmark corpus on bare metal.

Run: python3 -I tests/gen_itch_fixtures_test.py (CTest does this).
"""

import importlib.util
import os
import random
import sys
import time
import unittest

sys.dont_write_bytecode = True  # keep scripts/ free of __pycache__
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
_spec = importlib.util.spec_from_file_location(
    "gen_itch_fixtures", os.path.join(ROOT, "scripts", "gen-itch-fixtures.py"))
gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gen)


class LiveRefsTest(unittest.TestCase):
    def test_matches_insertion_ordered_list(self):
        rng = random.Random(7)
        live, model, next_ref = gen.LiveRefs(), [], 1
        for step in range(20_000):
            if model and rng.random() < 0.45:
                ref = rng.choice(model)
                model.remove(ref)
                live.remove(ref)
            else:
                live.add(next_ref)
                model.append(next_ref)
                next_ref += rng.randrange(1, 8)
            self.assertEqual(len(live), len(model))
            if step % 97 == 0 or len(model) < 40:
                self.assertEqual([live[k] for k in range(len(live))], model)
        with self.assertRaises(IndexError):
            live[len(model)]
        with self.assertRaises(IndexError):
            live[-1]

    def test_rng_choice_draws_the_same_element(self):
        # rng.choice on LiveRefs must consume the RNG exactly as on a list.
        live, model = gen.LiveRefs(), []
        for ref in range(1, 1000, 3):
            live.add(ref)
            model.append(ref)
        for ref in model[::5]:
            live.remove(ref)
        model = [r for i, r in enumerate(model) if i % 5]
        a, b = random.Random(1), random.Random(1)
        for _ in range(500):
            self.assertEqual(a.choice(live), b.choice(model))


class GeneratorTest(unittest.TestCase):
    def test_reproduces_committed_fixtures(self):
        msgs = gen.build(20261214, 1500)
        with open(os.path.join(ROOT, "fixtures", "itch", "messages.hex")) as fh:
            hex_lines = fh.read().splitlines()
        with open(os.path.join(ROOT, "fixtures", "itch", "expected.txt")) as fe:
            expected = fe.read().splitlines()
        self.assertEqual([gen.encode(t, v).hex() for t, v in msgs], hex_lines)
        self.assertEqual([gen.expected_line(t, v) for t, v in msgs], expected)

    def test_scales_linearly(self):
        def best_of(n, reps=3):
            best = float("inf")
            for _ in range(reps):
                t0 = time.perf_counter()
                gen.build(20261214, n)
                best = min(best, time.perf_counter() - t0)
            return best

        small, large = best_of(10_000), best_of(40_000)
        ratio = large / small
        print(f"10k orders {small:.3f} s, 40k orders {large:.3f} s, ratio {ratio:.1f}",
              file=sys.stderr)
        # Linear is about 4x (n log n slightly more); quadratic was 21x.
        self.assertLess(ratio, 8.0)


if __name__ == "__main__":
    unittest.main()
