"""Drive zedit's normal executable through a real POSIX pseudo-terminal."""
import fcntl
import os
from pathlib import Path
import pty
import select
import signal
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest
import zipfile

PROGRAM = str(Path(sys.argv.pop(1)).resolve())
ENV = dict(os.environ, TERM="xterm-256color", LC_ALL="C.UTF-8")
for key in ("DISPLAY", "WAYLAND_DISPLAY"):
    ENV.pop(key, None)

ESC = b"\x1b"
F2, F3, F4 = ESC + b"OQ", ESC + b"OR", ESC + b"OS"
F5, F6, F7, F8, F9, F10 = [ESC + b"[" + str(n).encode() + b"~" for n in (15, 17, 18, 19, 20, 21)]
UP, DOWN, HOME, END = [ESC + b"[" + code for code in (b"A", b"B", b"H", b"F")]


def ctrl(letter):
    return bytes([ord(letter.upper()) - 64])


def paste(value):
    return ESC + b"[200~" + value.encode() + ESC + b"[201~"


def mouse(x, y, code=0, release=False):
    return f"\x1b[<{code};{x+1};{y+1}{'m' if release else 'M'}".encode()


class Terminal:
    def __init__(self, cwd, *args):
        self.master, self.slave = pty.openpty()
        self.original = termios.tcgetattr(self.slave)
        self.size(100, 24)
        self.data = b""
        self.child = subprocess.Popen([PROGRAM, *args], cwd=cwd, env=ENV,
                                      stdin=self.slave, stdout=self.slave, stderr=self.slave)
        self.expect(b"\x1b[?1049h")
        self.expect("Entries (")

    def size(self, width, height):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", height, width, 0, 0))

    def read(self, timeout):
        if select.select([self.master], [], [], max(0, timeout))[0]:
            self.data += os.read(self.master, 65536)
            return True
        return False

    def expect(self, value):
        marker = value.encode() if isinstance(value, str) else value
        deadline = time.monotonic() + 8
        while marker not in self.data:
            if self.child.poll() is not None or time.monotonic() >= deadline:
                raise AssertionError(f"missing {marker!r}, exit={self.child.poll()}, tail={self.data[-1700:]!r}")
            self.read(min(0.1, deadline - time.monotonic()))
        self.data = self.data.split(marker, 1)[1]

    def key(self, keys, expected=None):
        while self.read(0):
            pass
        self.data = b""
        os.write(self.master, keys)
        if expected is not None:
            self.expect(expected)

    def finish(self):
        self.expect(b"\x1b[?1049l")
        assert self.child.wait(timeout=4) == 0
        assert termios.tcgetattr(self.slave) == self.original

    def close(self):
        if self.child.poll() is None:
            self.child.terminate()
            try:
                self.child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.child.kill()
                self.child.wait()
        os.close(self.master)
        os.close(self.slave)


class TerminalTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.path = self.root / "元 file.zip"
        with zipfile.ZipFile(self.path, "w", zipfile.ZIP_DEFLATED) as z:
            z.comment = "書庫".encode()
            z.writestr("dir/", b"")
            z.writestr("一.txt", b"\xef\xbb\xbf" + "日本 needle\r\n二行".encode())
            item = zipfile.ZipInfo("two.txt", (2020, 1, 2, 3, 4, 6))
            item.comment = b"keep"
            z.writestr(item, "two needle needle\n")
            z.writestr("raw.bin", b"\x00\xffneedle")
        self.original = self.path.read_bytes()

    def ui(self, *args):
        ui = Terminal(self.root, *args)
        self.addCleanup(ui.close)
        return ui

    def members(self, path):
        with zipfile.ZipFile(path) as z:
            self.assertIsNone(z.testzip())
            return [z.read(info) for info in z.infolist()]

    def test_editor_panes_selection_undo_save_as(self):
        ui = self.ui("-t", self.path)
        ui.expect("日本 needle")
        ui.key(ESC + b"[1;5F" + paste("\r\n追記"), "追記")
        ui.key(F5 + DOWN + b"\r" + ctrl("a") + paste("編集"), "編集")
        ui.key(ctrl("d"), "編集")
        ui.key(ctrl("z") + ctrl("y") + F5 + DOWN, "Read only | ")
        ui.key(F2, "Save ZIP As")
        ui.key(b"\r", "Overwrite the selected ZIP?")
        ui.key(ESC, "Entries (")
        target = self.root / "保存 copy.zip"
        ui.key(F2, "Save ZIP As")
        ui.key(paste(str(target)) + b"\r", "Saved ")
        ui.key(ctrl("q"))
        ui.finish()
        self.assertEqual(self.path.read_bytes(), self.original)
        self.assertEqual(self.members(target), [b"", b"\xef\xbb\xbf" + "日本 needle\r\n二行\r\n追記".encode(),
                                               "編集\n編集".encode(), b"\x00\xffneedle"])
        with zipfile.ZipFile(target) as z:
            self.assertEqual(z.comment, "書庫".encode())
            self.assertEqual(z.getinfo("two.txt").comment, b"keep")

    def test_open_dirty_prompt_and_resize(self):
        ui = self.ui("--terminal")
        ui.key(ctrl("o"), "Path: ")
        ui.key(paste(str(self.path)) + b"\r", "日本 needle")
        ui.size(52, 12)
        ui.child.send_signal(signal.SIGWINCH)
        ui.expect("Entries (4)")
        ui.key(paste("変更"), "変更")
        ui.key(ctrl("q"), "Save changes")
        ui.key(ESC, "変更")
        ui.key(ctrl("o"), "Path: ")
        ui.key(paste(str(self.path)) + b"\r", "Save changes")
        ui.key(b"d", "日本 needle")
        ui.key(paste("先頭") + ctrl("q"), "Save changes")
        ui.key(b"s")
        ui.finish()
        self.assertEqual(self.members(self.path)[1], b"\xef\xbb\xbf" + "先頭日本 needle\r\n二行".encode())

    def test_find_replace_current_all_and_previous(self):
        ui = self.ui(self.path, "--terminal")
        ui.key(F4, "Replace: ")
        ui.key(paste("needle") + b"\t" + paste("東京") + F7, "Replaced one match")
        ui.key(F6 + F3, "Match in two.txt")
        ui.key(ESC + b"[1;2R", "Match in two.txt")
        ui.key(F8, "2 matches, 1 entries updated")
        ui.key(ESC, "^O Open")
        ui.key(ctrl("s"), "Saved ")
        ui.key(ctrl("q"))
        ui.finish()
        self.assertEqual(self.members(self.path)[1:3],
                         [b"\xef\xbb\xbf" + "日本 東京\r\n二行".encode(), "two 東京 東京\n".encode()])

    def test_mouse_clipboard_file_drop_and_read_only(self):
        ui = self.ui("-t")
        ui.key(paste(self.path.as_uri()), "日本 needle")
        # At 100 columns, the divider is at 25. Select two full-width characters.
        ui.key(mouse(26, 2), "UTF-8")
        ui.key(mouse(30, 2, 32) + mouse(30, 2, release=True) + ctrl("x"), b"\x1b]52;c;5pel5pys\x07")
        ui.key(ctrl("v") + ctrl("s"), "Saved ")
        ui.key(mouse(3, 5), "Read only | ")
        ui.key(mouse(3, 2), "Directory.")
        ui.key(ctrl("q"))
        ui.finish()
        self.assertEqual(self.members(self.path)[1], b"\xef\xbb\xbf" + "日本 needle\r\n二行".encode())

    def test_recursive_folder_preview_conflict_and_reload(self):
        nested = self.root / "subdir"
        nested.mkdir()
        other = nested / "other.ZIP"
        with zipfile.ZipFile(other, "w") as z:
            z.writestr("other.txt", "needle")
        (self.root / "link.zip").symlink_to(other)
        ui = self.ui("-t", self.path)
        ui.key(F4, "Replace: ")
        ui.key(paste("needle") + b"\t" + paste("新") + F9, "Choose a ZIP folder")
        ui.key(F2, "4 matches in 3 entries, 2 ZIPs")
        ui.key(ESC, "Entries (")
        ui.key(F10, "Choose a ZIP folder")
        ui.key(F2, "[Y] Replace and Save")
        ui.key(ESC, "Entries (")
        self.assertEqual(self.path.read_bytes(), self.original)
        ui.key(F10, "Choose a ZIP folder")
        ui.key(F2, "[Y] Replace and Save")
        with zipfile.ZipFile(other, "a") as z:
            z.writestr("added", "edited by another process")
        ui.key(b"y", "1 ZIPs saved, 1 errors")
        ui.expect("ZIP changed since preview")
        ui.key(ESC, "日本 新")
        ui.key(ctrl("q"))
        ui.finish()
        self.assertIn("新".encode(), self.members(self.path)[1])
        self.assertEqual(self.members(other), [b"needle", b"edited by another process"])

    def test_dirty_folder_and_save_conflict_keep_edits(self):
        ui = self.ui("-t", self.path)
        ui.key(paste("編集中") + F4, "Replace: ")
        ui.key(paste("needle") + b"\t" + paste("new") + F10, "Choose a ZIP folder")
        ui.key(F2, "[Y] Replace and Save")
        ui.key(b"y", "Save the open ZIP")
        self.assertEqual(self.path.read_bytes(), self.original)
        with zipfile.ZipFile(self.path, "a") as z:
            z.writestr("added", "external")
        ui.key(ctrl("s"), "changed")
        ui.key(ctrl("q"), "Save changes")
        ui.key(b"d")
        ui.finish()
        self.assertEqual(self.members(self.path)[-1], b"external")

    def test_zip64_last_entry_without_loading_others(self):
        many = self.root / "-many.zip"
        with zipfile.ZipFile(many, "w") as z:
            for i in range(65535):
                z.writestr(f"d{i}/", "")
            z.writestr("last.txt", "ZIP64 last")
        ui = self.ui("-t", "--", many.name)
        ui.expect("ZIP64 last")
        ui.key(F5 + HOME, "Directory.")
        ui.key(END + b"\r" + ctrl("a") + paste("last saved") + ctrl("s"), "Saved ")
        ui.key(ctrl("q"))
        ui.finish()
        with zipfile.ZipFile(many) as z:
            self.assertEqual(len(z.infolist()), 65536)
            self.assertEqual(z.read("last.txt"), b"last saved")

    def test_replace_current_entry_and_signal_restores_terminal(self):
        ui = self.ui("-t", self.path)
        ui.key(F4, "Replace: ")
        ui.key(paste("needle") + b"\t" + paste("猫") + F8, "1 replaced.")
        ui.key(ESC, "日本 猫")
        ui.key(ctrl("z"), "日本 needle")
        ui.key(ctrl("y"), "日本 猫")
        ui.key(ESC + b"OP", "zedit terminal help")
        ui.child.send_signal(signal.SIGTERM)
        ui.finish()
        self.assertEqual(self.path.read_bytes(), self.original)

    def test_large_folder_report_keeps_full_totals(self):
        folder = self.root / "many"
        folder.mkdir()
        with zipfile.ZipFile(folder / "more.zip", "w") as z:
            for i in range(1000):
                z.writestr(f"{i:04d}-" + "長" * 60 + ".txt", "hit")
        ui = self.ui("--terminal")
        ui.key(ctrl("f"), "Find: ")
        ui.key(paste("hit") + F9, "Choose a ZIP folder")
        ui.key(paste(str(folder)) + b"\r", "1000 matches in 1000 entries")
        ui.key(END, "Result list shortened.")
        ui.key(ESC, "Entries (")
        ui.key(ctrl("q"))
        ui.finish()

    def test_nonterminal_and_cli_errors(self):
        for args, message in ((["-t"], b"interactive terminal"),
                              (["--terminal", "a.zip", "b.zip"], b"Usage"),
                              (["--vim", "-t", "a.zip"], b"Usage")):
            proc = subprocess.run([PROGRAM, *args], env=ENV, stdin=subprocess.DEVNULL, capture_output=True)
            self.assertEqual(proc.returncode, 2)
            self.assertIn(message, proc.stderr)
            self.assertNotIn(b"Gtk-WARNING", proc.stderr)


if __name__ == "__main__":
    unittest.main(verbosity=2)
