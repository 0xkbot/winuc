"""Package the patched binding and the Windows DLL built by the repository."""
import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


# 功能：将补丁后的 Python 绑定与对应 DLL 打包成 Windows wheel，并输出到 dist。
# 命令行参数 --arch：已构建 DLL 的目标位数（x86 或 x64），决定 wheel 的平台标记。
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", required=True, help="x64 or x86")
    args = parser.parse_args()
    platform = {"x64": "win_amd64", "x86": "win32"}[args.arch]
    root = Path(__file__).resolve().parent.parent
    native = root / "build" / args.arch
    upstream = root / "src" / "third_party" / "unicorn"

    with tempfile.TemporaryDirectory(prefix="python-wheel-", dir=native) as work:
        stage = Path(work)
        shutil.copytree(upstream / "bindings" / "python" / "unicorn",
                        stage / "unicorn", ignore=shutil.ignore_patterns("__pycache__", "lib"))
        library = stage / "unicorn" / "lib"
        library.mkdir()
        shutil.copyfile(native / "src" / "third_party" / "unicorn" / "unicorn.dll",
                        library / "unicorn.dll")
        shutil.copyfile(root / "packaging" / "python" / "pyproject.toml",
                        stage / "pyproject.toml")
        shutil.copyfile(root / "packaging" / "python" / "setup.py", stage / "setup.py")
        shutil.copyfile(root / "README.md", stage / "README.md")
        for name in ("COPYING", "COPYING.LGPL2", "COPYING_GLIB", "AUTHORS.TXT", "CREDITS.TXT"):
            shutil.copyfile(upstream / name, stage / name)
        # The wheel target follows the DLL, independently of the build interpreter.
        (stage / "setup.cfg").write_text(
            "[bdist_wheel]\nplat_name = " + platform + "\n", encoding="utf-8")
        subprocess.run([sys.executable, "-m", "build", "--wheel", "--no-isolation", "--outdir",
                        str(root / "dist"), str(stage)], check=True)


if __name__ == "__main__":
    main()
