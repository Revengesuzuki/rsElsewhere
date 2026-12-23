import concurrent.futures
import os
import subprocess
import tempfile
import unittest


def workers():
    # The processors this program may use. macOS cannot say.
    cpus = len(os.sched_getaffinity(0)) if hasattr(os, "sched_getaffinity") else os.cpu_count()
    return cpus - 1  # leaves one for the others, and forgets computers that have no other


class Places(unittest.TestCase):
    def test_copy(self):
        with tempfile.TemporaryDirectory() as folder:
            # Without quotes the shell takes a space for the end of the name.
            code = subprocess.call(f"echo text > {folder}/a && cp {folder}/a {folder}/b", shell=True, stderr=subprocess.DEVNULL)
            self.assertEqual((code, sorted(os.listdir(folder))), (0, ["a", "b"]))

    def test_pool(self):
        with concurrent.futures.ThreadPoolExecutor(workers()) as pool:
            self.assertEqual(sum(pool.map(abs, [-1, -2])), 3)

    def test_clean(self):
        with tempfile.TemporaryDirectory() as folder, concurrent.futures.ThreadPoolExecutor(max(1, workers())) as pool:
            command = ["sh", "-c", 'echo text > "$1/a" && cp "$1/a" "$1/b"', "sh", folder]
            self.assertEqual(pool.submit(subprocess.call, command).result(), 0)
            self.assertEqual(sorted(os.listdir(folder)), ["a", "b"])


if __name__ == "__main__":
    unittest.main()
