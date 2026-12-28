"""Build the Windows Lua module used by the DIY Base runtime."""

import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request


ROOT = Path(__file__).resolve().parent
LUA_ARCHIVE = "lua-5.4.7.tar.gz"
LUA_SHA256 = "9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--zig", default="zig")
    parser.add_argument("--lua-archive", type=Path)
    parser.add_argument("--output", type=Path, default=ROOT / "DIYBaseSlots.dll")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="DIYBase-native-") as temporary:
        folder = Path(temporary)
        archive = args.lua_archive or folder / LUA_ARCHIVE
        if args.lua_archive is None:
            with urllib.request.urlopen(f"https://www.lua.org/ftp/{LUA_ARCHIVE}", timeout=30) as source:
                with archive.open("wb") as destination:
                    shutil.copyfileobj(source, destination)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != LUA_SHA256:
            raise ValueError("Lua 5.4.7 source checksum mismatch")
        with tarfile.open(archive) as source:
            source.extractall(folder, filter="data")
        lua = folder / "lua-5.4.7" / "src"
        sources = sorted(path for path in lua.glob("l*.c") if path.name not in {"lua.c", "luac.c"})
        subprocess.run([args.zig, "cc", "-target", "x86_64-windows-gnu", "-O2", "-shared", "-I", str(lua),
                        str(ROOT / "DIYBaseSlots.c"), *map(str, sources), "-o", str(args.output.resolve())], check=True)


if __name__ == "__main__":
    main()
