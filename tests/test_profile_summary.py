import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import profile_summary  # noqa: E402

LINES = [
    "[profile] 1.0 s at 1.04 guest s: 60.8 fields/s; guest code 26%, wait GPU at idle 5%, wait GPU at frame 0%, "
    "pacing sleep 66%, replaced calls 2.9%, events 0.2%, icbi 0.0%, overlay lookup 0.0%, code check 0.1%, "
    "registers 0.0%; fields over 20 ms 9, worst 41.6 ms; VI fields 61, swaps 29, new frames presented 17, "
    "shaders made 40; disc reads 12, 0.39 MB",
    "[profile]   12.83 M dispatches/s, 39 guest cycles each; poll skips 0, 0.00 guest s; most sampled guest pcs: "
    "0x800A1958 19% 0x800A1980 19% 0x800ABE88 10% 0x800ABE10 10%",
    "[native] foo",
    "[profile] 1.0 s at 2.04 guest s: 45.0 fields/s; guest code 90%, pacing sleep 0%; shaders made 2",
]


class ProfileSummaryTest(unittest.TestCase):
    def setUp(self):
        self.rows = profile_summary.parse_profile_lines(LINES)

    def test_windows_and_fields(self):
        self.assertEqual(len(self.rows), 2)
        first, second = self.rows
        self.assertEqual(first["guest_s"], "1.04")
        self.assertEqual(first["fields_per_s"], "60.8")
        self.assertEqual(first["shaders_made"], "40")
        self.assertEqual(first["disc_mb"], "0.39")
        self.assertEqual(first["mdispatch_per_s"], "12.83")
        self.assertEqual(first["top_pc"], "0x800A1958")
        # A window without its second line, and missing fields, give empty values.
        self.assertEqual(second["mdispatch_per_s"], "")
        self.assertEqual(second["worst_ms"], "")

    def test_summary(self):
        text = profile_summary.summary(self.rows)
        self.assertIn("windows: 2", text)
        self.assertIn("windows under 55 fields/s: 1 (at guest s 2.04)", text)
        self.assertIn("shaders made: 42", text)


if __name__ == "__main__":
    unittest.main()
