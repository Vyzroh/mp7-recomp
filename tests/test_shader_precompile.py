"""MP7NativeHost --precompile-shaders, the shader seed merge, the stamp and stale cache files.

The Null-renderer tests need only the built host. The GPU tests (Vulkan) compile real pipelines
and need MP7_GPU_TESTS=1.
"""
import importlib.util
import os
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

try:
    from test_native_host_startup import HOST, REPO_ROOT, manifest_config_ini
except ImportError:  # run as tests.test_shader_precompile
    from tests.test_native_host_startup import HOST, REPO_ROOT, manifest_config_ini

_spec = importlib.util.spec_from_file_location("merge_shader_seed", REPO_ROOT / "tools" / "merge_shader_seed.py")
merge_shader_seed = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(merge_shader_seed)

UID = "GP7E01.uidcache"
UBER = "GP7E01.uberuidcache"


def write_list(path: Path, name: str, records, version=merge_shader_seed.VERSION, torn=b""):
    magic, size = merge_shader_seed.LISTS[name]
    path.parent.mkdir(parents=True, exist_ok=True)
    body = b"".join(bytes([r]) * size for r in records)
    path.write_bytes(struct.pack("<II", magic, version) + body + torn)


def read_records(path: Path, name: str):
    magic, size = merge_shader_seed.LISTS[name]
    return [r[0] for r in merge_shader_seed.read_list(path, magic, size)]


class MergeToolTest(unittest.TestCase):
    def test_union_in_first_seen_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_list(root / "a" / "Cache" / UID, UID, [1, 2, 3], torn=b"x" * 10)
            write_list(root / "b" / "Cache" / UID, UID, [3, 4])
            write_list(root / "b" / "Cache" / UBER, UBER, [7])
            write_list(root / "c" / "Cache" / UID, UID, [9], version=7)  # other format: ignored
            counts = merge_shader_seed.merge(root / "seed", [root / "a", root / "b", root / "c"])
            self.assertEqual(counts, {UID: 4, UBER: 1})
            self.assertEqual(read_records(root / "seed" / UID, UID), [1, 2, 3, 4])
            self.assertEqual(read_records(root / "seed" / UBER, UBER), [7])


@unittest.skipUnless(HOST.is_file(), "MP7NativeHost is not built")
class PrecompileNullTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = Path(self._tmp.name)
        self.user = self.root / "data"
        self.user.mkdir()
        (self.user / "config.ini").write_text(manifest_config_ini(), encoding="utf-8")

    def run_host(self, *args):
        return subprocess.run([str(HOST), *map(str, args)], capture_output=True, text=True, timeout=120)

    def test_needs_user_dir(self):
        result = self.run_host("--precompile-shaders", "--video", "Null")
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("--precompile-shaders needs --user-dir", result.stderr)

    # The lists hold structs as MSVC lays them out; a GCC or Clang host ignores such a seed.
    @unittest.skipUnless(os.name == "nt", "the test's record sizes are MSVC's")
    def test_runs_without_game_and_merges_seed(self):
        seed = self.root / "seed"
        write_list(seed / UID, UID, [1, 2, 3])
        write_list(seed / UBER, UBER, [5])
        write_list(self.user / "Cache" / UID, UID, [2, 8], torn=b"y" * 3)
        result = self.run_host("--precompile-shaders", "--video", "Null", "--user-dir", self.user,
                               "--shader-seed", seed)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("progress 0.000 Preparing shaders (Null)", result.stdout)
        self.assertIn("progress 1.000 Shaders ready", result.stdout)
        self.assertIn("2 new pipelines (4 known), 1 new uber pipelines (1 known)", result.stdout)
        self.assertEqual(read_records(self.user / "Cache" / UID, UID), [2, 8, 1, 3])
        self.assertEqual(read_records(self.user / "Cache" / UBER, UBER), [5])
        # Record sizes the host reports match the merge tool's.
        self.assertIn("records %d and %d bytes" % (merge_shader_seed.LISTS[UID][1], merge_shader_seed.LISTS[UBER][1]),
                      result.stdout)
        # A second merge adds nothing.
        again = self.run_host("--precompile-shaders", "--video", "Null", "--user-dir", self.user,
                              "--shader-seed", seed)
        self.assertIn("0 new pipelines (4 known), 0 new uber pipelines (1 known)", again.stdout)


@unittest.skipUnless(HOST.is_file() and os.environ.get("MP7_GPU_TESTS") == "1",
                     "needs the built host, a GPU and MP7_GPU_TESTS=1")
class PrecompileVulkanTest(unittest.TestCase):
    def test_stamp_and_stale_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            user = Path(tmp) / "data"
            shaders = user / "Cache" / "Shaders"
            shaders.mkdir(parents=True)
            (user / "config.ini").write_text(manifest_config_ini(), encoding="utf-8")
            stale = shaders / "Vulkan-specialized-ps-GP7E01-DEADBEEF.cache"
            other_api = shaders / "D3D-uber-ps-DEADBEEF.cache"
            stale.write_bytes(b"old")
            other_api.write_bytes(b"other backend")

            def run():
                return subprocess.run([str(HOST), "--precompile-shaders", "--video", "Vulkan",
                                       "--user-dir", str(user)], capture_output=True, text=True, timeout=600)

            first = run()
            self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
            self.assertIn("[shaders] Vulkan cache first use", first.stdout)
            self.assertIn("removed 1 stale files", first.stdout)
            self.assertFalse(stale.exists())
            self.assertTrue(other_api.exists())  # another API's files stay
            stamp = (shaders / "gp7-shaders.txt").read_text(encoding="utf-8")
            self.assertIn("backend=Vulkan\tapi=Vulkan\thost_config=", stamp)
            self.assertTrue(any(shaders.glob("Vulkan-Pipeline-*.cache")))

            second = run()
            self.assertIn("[shaders] Vulkan cache unchanged", second.stdout)

            # A different GPU or driver in the stamp: reported as changed and rewritten.
            (shaders / "gp7-shaders.txt").write_text(stamp.replace("pipeline cache ", "pipeline cache 00"),
                                                    encoding="utf-8")
            third = run()
            self.assertIn("[shaders] Vulkan cache changed, pipelines rebuilt", third.stdout)
            self.assertEqual((shaders / "gp7-shaders.txt").read_text(encoding="utf-8"), stamp)


if __name__ == "__main__":
    unittest.main()
