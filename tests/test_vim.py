"""Dispatch and real Vim ZIP-plugin integration, without a graphical display."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

BINARY = str(Path(sys.argv.pop(1)).resolve())
REAL_VIM = shutil.which("vim")


class VimTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="zedit-vim-")
        self.root = Path(self.temp.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.capture = self.root / "arguments.json"
        wrapper = self.bin / "vim"
        wrapper.write_text(
            "#!/usr/bin/python3\n"
            "import json, os, sys\n"
            "with open(os.environ['ZEDIT_VIM_CAPTURE'], 'w') as f:\n"
            "    json.dump(sys.argv[1:], f)\n"
            "if 'ZEDIT_REAL_VIM' in os.environ:\n"
            "    os.execv(os.environ['ZEDIT_REAL_VIM'], [os.environ['ZEDIT_REAL_VIM'],\n"
            "        '-N', '-u', 'NORC', '-U', 'NONE', '-i', 'NONE', '-n', '-es',\n"
            "        '-S', os.environ['ZEDIT_VIM_SCRIPT']] + sys.argv[1:])\n"
            "sys.exit(int(os.environ.get('ZEDIT_VIM_EXIT', '0')))\n"
        )
        wrapper.chmod(0o755)
        self.env = os.environ.copy()
        self.env.pop("DISPLAY", None)
        self.env.pop("WAYLAND_DISPLAY", None)
        self.env["HOME"] = str(self.root)
        self.env["PATH"] = str(self.bin) + os.pathsep + os.environ.get("PATH", "")
        self.env["ZEDIT_VIM_CAPTURE"] = str(self.capture)

    def tearDown(self):
        self.temp.cleanup()

    def run_zedit(self, *args, code=0):
        result = subprocess.run([BINARY, *map(str, args)], env=self.env,
                                capture_output=True, timeout=15)
        self.assertEqual(result.returncode, code, result.stderr.decode(errors="replace"))
        return result

    def test_terminal_dispatch_preserves_literal_filename(self):
        archive = self.root / "日本語 archive ; $.zip"
        self.run_zedit("--vim", archive)
        self.assertEqual(json.loads(self.capture.read_text()), ["--", str(archive)])

    def test_flag_after_archive_and_multiple_files(self):
        for flag in ("-v", "--vim"):
            with self.subTest(flag=flag):
                self.run_zedit("one.zip", flag, "two.zip")
                self.assertEqual(json.loads(self.capture.read_text()), ["--", "one.zip", "two.zip"])

    def test_option_terminator_preserves_dash_filenames(self):
        self.run_zedit("-v", "--", "-v", "--vim", "--help", "-h", "-odd.zip")
        self.assertEqual(json.loads(self.capture.read_text()),
                         ["--", "-v", "--vim", "--help", "-h", "-odd.zip"])

    def test_help_aliases_exit_without_launching_an_editor(self):
        help_text = self.run_zedit("--help").stdout
        for option in (b"Usage:", b"-h, --help", b"-t, --terminal", b"-v, --vim"):
            self.assertIn(option, help_text)
        for args in (("-h",), ("--vim", "--help"), ("-t", "-h")):
            result = self.run_zedit(*args)
            self.assertEqual(result.stdout, help_text)
            self.assertEqual(result.stderr, b"")
        self.assertFalse(self.capture.exists())

    def test_missing_archive_shows_usage_without_gui(self):
        for flag in ("-v", "--vim"):
            with self.subTest(flag=flag):
                result = self.run_zedit(flag, code=2)
                self.assertIn(b"-v|--vim", result.stderr)
                self.assertFalse(self.capture.exists())

    def test_missing_vim_returns_command_not_found(self):
        self.env["PATH"] = str(self.root / "missing-bin")
        result = self.run_zedit("--vim", "archive.zip", code=127)
        self.assertIn(b"cannot start vim", result.stderr)

    def test_vim_exit_status_is_preserved(self):
        self.env["ZEDIT_VIM_EXIT"] = "37"
        self.run_zedit("--vim", "archive.zip", code=37)

    @unittest.skipUnless(REAL_VIM and shutil.which("zip") and shutil.which("unzip"),
                         "Vim, zip and unzip are required")
    def test_real_vim_browse_read_edit_write(self):
        archive = self.root / "日本語 archive ; $.zip"
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as z:
            # zip.vim uses zip -u, whose timestamp resolution is two seconds.
            info = zipfile.ZipInfo("notes.txt", (2000, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, "original\n")
            z.writestr("binary.bin", bytes(range(256)))
        script = self.root / "edit.vim"
        errors = self.root / "vim-errors.txt"
        script.write_text(
            "set nomore nomodeline\n"
            "call assert_equal('zip', &filetype)\n"
            "call assert_true(search('^notes\\.txt$', 'w') > 0)\n"
            'execute "normal \\<CR>"\n'
            "call assert_equal(['original'], getline(1, '$'))\n"
            "call setline(1, ['edited 日本語', 'second line'])\n"
            "write\n"
            "call writefile(v:errors, $ZEDIT_VIM_ERRORS)\n"
            "if !empty(v:errors) | cquit | endif\n"
            "qa!\n"
        )
        self.env["ZEDIT_REAL_VIM"] = REAL_VIM
        self.env["ZEDIT_VIM_SCRIPT"] = str(script)
        self.env["ZEDIT_VIM_ERRORS"] = str(errors)
        result = subprocess.run([BINARY, "-v", str(archive)], env=self.env,
                                capture_output=True, timeout=20)
        detail = errors.read_text() if errors.exists() else result.stderr.decode(errors="replace")
        self.assertEqual(result.returncode, 0, detail)
        with zipfile.ZipFile(archive) as z:
            self.assertIsNone(z.testzip())
            self.assertEqual(z.read("notes.txt"), "edited 日本語\nsecond line\n".encode())
            self.assertEqual(z.read("binary.bin"), bytes(range(256)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
