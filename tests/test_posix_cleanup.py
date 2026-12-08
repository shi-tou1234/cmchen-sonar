"""Exercise cross-volume recycle using temporary source and home directories."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    if sys.platform != "linux":
        return
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as home_dir:
        home = Path(home_dir)
        alternate = Path("/dev/shm")
        assert alternate.exists() and alternate.stat().st_dev != home.stat().st_dev
        with tempfile.TemporaryDirectory(dir=alternate) as source_dir:
            source = Path(source_dir)
            env = {**os.environ, "HOME": str(home)}

            def recycle(path):
                return subprocess.run(
                    [str(binary), "--trash", str(path)], env=env, capture_output=True, timeout=15,
                )

            trash = home / ".local/share/Trash/files"
            tree = source / "complete"
            (tree / "nested").mkdir(parents=True)
            (tree / "nested" / "data").write_bytes(b"retained data")
            os.link(tree / "nested" / "data", tree / "second-name")
            (tree / "link").symlink_to("nested/data")
            result = recycle(tree)
            assert result.returncode == 0, result
            assert not tree.exists()
            assert (trash / tree.name / "nested" / "data").read_bytes() == b"retained data"
            assert (trash / tree.name / "second-name").read_bytes() == b"retained data"
            assert (trash / tree.name / "link").is_symlink()

            incomplete = source / "incomplete"
            incomplete.mkdir()
            (incomplete / "data").write_bytes(b"keep original")
            os.mkfifo(incomplete / "unsupported")
            result = recycle(incomplete)
            assert result.returncode != 0, result
            assert (incomplete / "data").read_bytes() == b"keep original"
            assert not (trash / incomplete.name).exists()
            assert not list(trash.glob(".sonar-*"))
    print("POSIX cleanup PASS")


if __name__ == "__main__":
    main()
