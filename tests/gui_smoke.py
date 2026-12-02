import os
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

binary = str(Path(sys.argv[1]).resolve())
wine = "--wine" in sys.argv[2:]
with tempfile.TemporaryDirectory(prefix="zedit-gui-") as root:
    archive = Path(root) / "sample.zip"
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
        z.writestr("first.txt", b"one\ntwo\n")
        z.writestr("second.txt", b"second\n")
        z.writestr("binary.bin", bytes(range(256)))
        for i in range(10):
            z.writestr(f"cache-{i}.txt", f"cache fixture {i}\n".encode())
    if not wine:
        nested = Path(root) / "nested" / "nested.ZIP"
        nested.parent.mkdir()
        with zipfile.ZipFile(nested, "w", compression=zipfile.ZIP_DEFLATED) as z:
            z.writestr("notes.txt", b"\xef\xbb\xbfneedle\r\nneedle\r\n")
            z.writestr("binary.bin", b"needle\x00")
        stale = Path(root) / "stale.zip"
        with zipfile.ZipFile(stale, "w") as z:
            z.writestr("notes.txt", b"needle\n")
    env = os.environ.copy()
    if wine:
        env["WINEPREFIX"] = str(Path(root) / "wine")
        env["WINEDEBUG"] = "-all"
        env["WINEDLLOVERRIDES"] = "winemenubuilder.exe=d;mscoree,mshtml=d"
        windows_path = "Z:" + str(archive).replace("/", "\\")
        command = ["wine", binary, windows_path]
    else:
        command = [binary, str(archive)]
        if "--native-text-view" in sys.argv[2:]:
            command.append("--native-text-view")
    try:
        subprocess.run(command, env=env, check=True, timeout=60)
    finally:
        if wine:
            subprocess.run(["wineserver", "-k"], env=env, check=False, timeout=15)
    with zipfile.ZipFile(archive) as z:
        assert z.testzip() is None
        assert z.read("first.txt") == "one\ntwo\n追加\n".encode()
        assert z.read("second.txt") == b"second\n"
        assert z.read("binary.bin") == bytes(range(256))
    if not wine:
        with zipfile.ZipFile(nested) as z:
            assert z.testzip() is None
            assert z.read("notes.txt") == "\ufeff東京\r\n東京\r\n".encode()
            assert z.read("binary.bin") == b"needle\x00"
        with zipfile.ZipFile(stale) as z:
            assert z.read("notes.txt") == b"changed externally\n"
    print(("Win32 (Wine)" if wine else "GTK") + " GUI smoke: passed")
