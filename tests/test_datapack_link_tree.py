"""Tests for the data pack's bounded parallel hard-link/copy pass."""
import tempfile
import unittest
from pathlib import Path

from porter import datapack


class LinkTree(unittest.TestCase):
    def test_nested_tree_contents_and_counts(self):
        with tempfile.TemporaryDirectory() as t:
            src, dst = Path(t, "source"), Path(t, "pack")
            expected = {}
            for i in range(37):
                rel = Path(f"folder-{i % 5}") / f"sub-{i % 3}" / f"file-{i}.bin"
                data = (f"file {i}\n".encode("utf-8")) * (i + 1)
                path = src / rel
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(data)
                expected[rel.as_posix()] = data

            count, size = datapack.link_tree(src, dst)
            self.assertEqual(count, len(expected))
            self.assertEqual(size, sum(map(len, expected.values())))
            self.assertEqual(
                {p.relative_to(dst).as_posix(): p.read_bytes() for p in dst.rglob("*") if p.is_file()},
                expected,
            )


if __name__ == "__main__":
    unittest.main()
