"""ZIP interoperability checks against Python's independent zipfile/zlib implementations."""
import io
import os
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import warnings
import zipfile
import zlib

PROBE = str(Path(sys.argv.pop(1)).resolve())
TEXT = "ZIP の中を編集する。\n日本語 / café / 😀\n".encode()


def compressed_bytes(path, info):
    data = Path(path).read_bytes()
    off = info.header_offset
    name, extra = struct.unpack_from("<HH", data, off + 26)
    start = off + 30 + name + extra
    return data[start:start + info.compress_size]


def custom_zip(content, *, strategy=zlib.Z_DEFAULT_STRATEGY, level=6,
               descriptor=False, signature=True, encrypted=False, prefix=b"", raw=None):
    c = zlib.compressobj(level, zlib.DEFLATED, -15, 8, strategy)
    if raw is None:
        raw = c.compress(content) + c.flush()
    name = b"text.txt"
    crc = zlib.crc32(content)
    flags = (8 if descriptor else 0) | (1 if encrypted else 0)
    local = struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, flags, 8, 0, 0,
                        0 if descriptor else crc,
                        0 if descriptor else len(raw),
                        0 if descriptor else len(content), len(name), 0) + name + raw
    if descriptor:
        local += (struct.pack("<I", 0x08074B50) if signature else b"")
        local += struct.pack("<III", crc, len(raw), len(content))
    central = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, flags, 8,
                          0, 0, crc, len(raw), len(content), len(name), 0, 0,
                          0, 0, 0, len(prefix)) + name
    eocd = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, 1, 1,
                       len(central), len(prefix) + len(local), 0)
    return prefix + local + central + eocd


class ZipTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.source = self.root / "日本語 archive.zip"
        self.dest = self.root / "edited.zip"
        self.input = self.root / "input.txt"

    def tearDown(self):
        self.temp.cleanup()

    def probe(self, *args, ok=True):
        result = subprocess.run([PROBE, *map(str, args)],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        # A malformed input may return an error, but never crash or trip a sanitizer.
        self.assertIn(result.returncode, (0, 1), result.stderr.decode(errors="replace"))
        if ok:
            self.assertEqual(result.returncode, 0, result.stderr.decode(errors="replace"))
        else:
            self.assertEqual(result.returncode, 1, result.stdout)
        return result

    def fixture(self, compression=zipfile.ZIP_DEFLATED):
        with zipfile.ZipFile(self.source, "w", compression=compression) as z:
            z.comment = "archive comment コメント".encode()
            z.writestr("folder/", b"")
            info = zipfile.ZipInfo("folder/日本語.txt", (2024, 1, 2, 3, 4, 6))
            info.compress_type = compression
            info.external_attr = 0o100640 << 16
            info.comment = b"per-entry comment"
            info.extra = struct.pack("<HH4s", 0xCAFE, 4, b"test")
            z.writestr(info, TEXT)
            z.writestr("binary.bin", bytes(range(256)) * 100)
            z.writestr("empty.txt", b"")
            z.writestr("bom-crlf.txt", b"\xef\xbb\xbfalpha\r\nbeta\r\n")
            z.writestr("../literal-name.txt", b"not extracted")
            z.writestr("cr.txt", b"first\rsecond\r")
            z.writestr("lf.txt", b"one\ntwo\n")

    def replace(self, index, data, dest=None):
        self.input.write_bytes(data)
        return self.probe("replace", self.source, index, self.input, dest or self.dest)

    def test_read_stored_and_deflated_unicode(self):
        for method in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            with self.subTest(method=method):
                self.fixture(method)
                self.assertEqual(self.probe("dump", self.source, 1).stdout, TEXT)
                self.assertEqual(self.probe("dump", self.source, 3).stdout, b"")
                self.assertEqual(self.probe("dump", self.source, 4).stdout, b"alpha\nbeta\n")

    def test_edit_preserves_other_data_and_metadata(self):
        self.fixture()
        changed = "変更したテキスト\n".encode()
        self.replace(1, changed)
        with zipfile.ZipFile(self.source) as old, zipfile.ZipFile(self.dest) as new:
            self.assertIsNone(new.testzip())
            self.assertEqual(old.namelist(), new.namelist())
            self.assertEqual(old.comment, new.comment)
            for i, (before, after) in enumerate(zip(old.infolist(), new.infolist())):
                self.assertEqual(before.date_time, after.date_time)
                self.assertEqual(before.extra, after.extra)
                self.assertEqual(before.comment, after.comment)
                self.assertEqual(before.external_attr, after.external_attr)
                if i == 1:
                    self.assertEqual(new.read(after), changed)
                else:
                    self.assertEqual(old.read(before), new.read(after))
                    self.assertEqual(compressed_bytes(self.source, before),
                                     compressed_bytes(self.dest, after))
            self.assertEqual(new.read("../literal-name.txt"), b"not extracted")
        self.assertFalse((self.root.parent / "literal-name.txt").exists())

    def test_bom_and_newlines(self):
        self.fixture()
        for index, expected in (
            (4, b"\xef\xbb\xbfchanged\r\nnext\r\n"),
            (6, b"changed\rnext\r"),
            (7, b"changed\nnext\n"),
        ):
            with self.subTest(index=index):
                self.replace(index, b"changed\nnext\n")
                with zipfile.ZipFile(self.dest) as z:
                    self.assertEqual(z.read(z.infolist()[index]), expected)

    def test_binary_directory_and_out_of_range_are_read_only(self):
        self.fixture()
        for index in (0, 2, 100000):
            self.probe("dump", self.source, index, ok=False)
        with zipfile.ZipFile(self.source, "w") as z:
            z.writestr("shift-jis.txt", "日本語".encode("cp932"))
        self.probe("dump", self.source, 0, ok=False)

    def test_fixed_dynamic_and_uncompressed_deflate_blocks(self):
        cases = [
            (zlib.Z_DEFAULT_STRATEGY, 6, TEXT * 2000),
            (zlib.Z_FIXED, 6, TEXT * 2000),
            (zlib.Z_DEFAULT_STRATEGY, 0, TEXT * 2000),
            (zlib.Z_HUFFMAN_ONLY, 9, b"abcdefg" * 5000),
            (zlib.Z_RLE, 9, b"a" * 100000),
            (zlib.Z_DEFAULT_STRATEGY, 9, b""),
        ]
        for strategy, level, data in cases:
            with self.subTest(strategy=strategy, level=level):
                self.source.write_bytes(custom_zip(data, strategy=strategy, level=level))
                self.assertEqual(self.probe("dump", self.source, 0).stdout, data)

    def test_mixed_deflate_blocks_and_crc_tails(self):
        rng = random.Random(52)
        for strategy in (zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY):
            for length in (0, 1, 7, 8, 9, 15, 16, 17, 511, 4097, 32769):
                data = bytes(rng.randrange(32, 127) for _ in range(length))
                compressor = zlib.compressobj(6, zlib.DEFLATED, -15, 8, strategy)
                raw = b""
                split = length // 3
                for part in (data[:split], data[split:split * 2]):
                    raw += compressor.compress(part)
                    raw += compressor.flush(zlib.Z_SYNC_FLUSH)
                raw += compressor.compress(data[split * 2:]) + compressor.flush()
                self.source.write_bytes(custom_zip(data, raw=raw))
                self.assertEqual(self.probe("dump", self.source, 0).stdout, data)

    def test_long_huffman_codes_and_overlapping_matches(self):
        rng = random.Random(72)
        for distance in (1, 2, 3, 7, 16, 257):
            base = bytes(rng.randrange(32, 127) for _ in range(distance))
            data = base * 1000 + bytes(range(32, 127)) + b"a" * 200000
            self.source.write_bytes(custom_zip(data, level=9))
            self.assertEqual(self.probe("dump", self.source, 0).stdout, data)

    def test_data_descriptors_with_and_without_signature(self):
        for signature in (False, True):
            self.source.write_bytes(custom_zip(TEXT, descriptor=True, signature=signature))
            self.assertEqual(self.probe("dump", self.source, 0).stdout, TEXT)
            self.probe("copy", self.source, self.dest)
            self.assertEqual(self.dest.read_bytes(), self.source.read_bytes())
            self.replace(0, b"replacement\n")
            with zipfile.ZipFile(self.dest) as z:
                self.assertIsNone(z.testzip())
                self.assertEqual(z.read("text.txt"), b"replacement\n")
                self.assertEqual(z.infolist()[0].flag_bits & 8, 0)

    def test_encrypted_untouched_entry_is_copied_without_header_changes(self):
        # An opaque encrypted member need not be decoded to copy it.
        self.source.write_bytes(custom_zip(b"opaque", descriptor=True, encrypted=True))
        self.probe("dump", self.source, 0, ok=False)
        self.probe("copy", self.source, self.dest)
        self.assertEqual(self.dest.read_bytes(), self.source.read_bytes())

    def test_empty_archive_and_comment(self):
        with zipfile.ZipFile(self.source, "w") as z:
            z.comment = b"archive comment" * 100
        self.probe("copy", self.source, self.dest)
        self.assertEqual(self.dest.read_bytes(), self.source.read_bytes())
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual(z.namelist(), [])

    def test_eocd_signature_inside_comment_is_preserved(self):
        with zipfile.ZipFile(self.source, "w") as z:
            z.comment = b"PK\x05\x06 not an EOCD" * 100
        self.probe("copy", self.source, self.dest)
        self.assertEqual(self.dest.read_bytes(), self.source.read_bytes())

    def test_duplicate_names_keep_entry_identity(self):
        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            with zipfile.ZipFile(self.source, "w", compression=zipfile.ZIP_DEFLATED) as z:
                z.writestr("same.txt", b"first")
                z.writestr("same.txt", b"second")
        self.replace(1, b"changed")
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual([z.read(i) for i in z.infolist()], [b"first", b"changed"])

    def test_cp437_name_keeps_original_bytes_after_edit(self):
        self.source.write_bytes(custom_zip(TEXT).replace(b"text.txt", b"\x82est.txt"))
        self.replace(0, b"edited")
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual(z.read("éest.txt"), b"edited")
        self.assertEqual(self.dest.read_bytes().count(b"\x82est.txt"), 2)

    def test_prefix_is_preserved(self):
        prefix = b"MZ opaque self-extracting prefix\n" * 5
        self.source.write_bytes(custom_zip(TEXT, prefix=prefix))
        self.replace(0, b"changed")
        self.assertTrue(self.dest.read_bytes().startswith(prefix))
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual(z.read("text.txt"), b"changed")

    def test_zip64_local_headers_and_descriptors(self):
        class Streaming(io.BytesIO):
            def seek(self, *args):
                raise OSError("unseekable")

        for descriptor in (False, True):
            stream = Streaming() if descriptor else io.BytesIO()
            with zipfile.ZipFile(stream, "w", compression=zipfile.ZIP_DEFLATED) as z:
                with z.open("text.txt", "w", force_zip64=True) as member:
                    member.write(TEXT)
            source = stream.getvalue()
            for signature in ((True, False) if descriptor else (False,)):
                data = bytearray(source)
                if descriptor and not signature:
                    dd = data.index(b"PK\x07\x08")
                    del data[dd:dd + 4]
                    struct.pack_into("<I", data, len(data) - 6, data.index(b"PK\x01\x02"))
                self.source.write_bytes(data)
                self.assertEqual(self.probe("dump", self.source, 0).stdout, TEXT)
                self.probe("copy", self.source, self.dest)
                self.assertEqual(self.dest.read_bytes(), data)
                self.replace(0, b"edited\n")
                with zipfile.ZipFile(self.dest) as z:
                    self.assertEqual(z.read("text.txt"), b"edited\n")

    def test_zip64_member_count_and_last_edit(self):
        count = 65536
        with zipfile.ZipFile(self.source, "w") as z:
            for i in range(count):
                z.writestr(str(i), b"")
        self.replace(count - 1, b"last\n")
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual(len(z.infolist()), count)
            self.assertEqual(z.read("0"), b"")
            self.assertEqual(z.read(str(count - 1)), b"last\n")

    @unittest.skipUnless(os.name == "posix", "requires sparse file offsets")
    def test_sparse_zip64_offset(self):
        with self.source.open("w+b") as file:
            file.seek(2**32 + 123)
            with zipfile.ZipFile(file, "w") as z:
                z.writestr("tail.txt", TEXT)
        self.assertEqual(self.probe("dump", self.source, 0).stdout, TEXT)

    def test_zip64_central_sizes_offsets_and_extra_fields(self):
        with patch.object(zipfile, "ZIP64_LIMIT", 40):
            with zipfile.ZipFile(self.source, "w") as z:
                z.comment = b"archive"
                z.writestr("first", bytes(range(128)))
                info = zipfile.ZipInfo("second")
                info.extra = struct.pack("<HH4s", 0xCAFE, 4, b"data")
                info.comment = b"entry"
                z.writestr(info, TEXT * 4)
        self.replace(1, b"small")
        with zipfile.ZipFile(self.dest) as z:
            self.assertEqual(z.read("first"), bytes(range(128)))
            self.assertEqual(z.read("second"), b"small")
            self.assertIn(info.extra, z.getinfo("second").extra)
            self.assertEqual(z.getinfo("second").comment, b"entry")
            self.assertEqual(z.comment, b"archive")

    def test_invalid_zip64_locator_and_extra(self):
        with patch.object(zipfile, "ZIP64_LIMIT", 8):
            with zipfile.ZipFile(self.source, "w") as z:
                z.writestr("text.txt", TEXT)
        original = self.source.read_bytes()
        locator = original.rindex(b"PK\x06\x07")
        cd = original.index(b"PK\x01\x02")
        for offset, value, fmt in ((locator + 8, 2**63, "<Q"),
                                   (locator + 16, 2, "<I"),
                                   (cd + 46 + len("text.txt") + 2, 1, "<H")):
            data = bytearray(original)
            struct.pack_into(fmt, data, offset, value)
            self.source.write_bytes(data)
            self.probe("open", self.source, ok=False)

    def test_crc_and_deflate_corruption(self):
        good = custom_zip(TEXT * 100)
        for offset in (30 + len(b"text.txt"), 14):
            data = bytearray(good)
            data[offset] ^= 0xFF
            if offset == 14:
                # Change both local and central CRCs, so parsing still succeeds.
                cd = data.index(b"PK\x01\x02")
                data[cd + 16] ^= 0xFF
            self.source.write_bytes(data)
            self.probe("dump", self.source, 0, ok=False)

    def test_unsupported_method_and_large_text_rejected(self):
        original = custom_zip(TEXT)
        for local_offset, central_offset, value, fmt in (
            (8, 10, 99, "<H"),
            (22, 24, 32 * 1024 * 1024 + 1, "<I"),
        ):
            data = bytearray(original)
            cd = data.index(b"PK\x01\x02")
            struct.pack_into(fmt, data, local_offset, value)
            struct.pack_into(fmt, data, cd + central_offset, value)
            self.source.write_bytes(data)
            self.probe("dump", self.source, 0, ok=False)

    def test_source_conflict_never_overwrites(self):
        self.fixture()
        before = self.source.read_bytes()
        result = self.probe("conflict", self.source, self.dest, ok=False)
        self.assertIn(b"changed outside", result.stderr)
        self.assertEqual(self.source.read_bytes(), before + b"\0")
        self.assertFalse(self.dest.exists())

    @unittest.skipUnless(os.name == "posix", "uses POSIX nanosecond timestamps")
    def test_changed_source_with_restored_mtime(self):
        self.fixture()
        self.dest.write_bytes(b"existing destination")
        result = self.probe("same-size-conflict", self.source, self.dest, ok=False)
        self.assertIn(b"changed outside", result.stderr)
        self.assertEqual(self.dest.read_bytes(), b"existing destination")

    def test_failed_save_keeps_original_and_leaves_no_temp(self):
        self.fixture()
        before = self.source.read_bytes()
        self.probe("copy", self.source, self.root / "missing" / "out.zip", ok=False)
        self.assertEqual(self.source.read_bytes(), before)
        self.assertFalse(list(self.root.glob("*.zedit-*")))

    def test_streamed_rewrite_rolls_back_and_failed_save_can_retry(self):
        with zipfile.ZipFile(self.source, "w") as z:
            z.writestr("a", "first")
            z.writestr("b", "second")
        original = self.source.read_bytes()
        self.probe("abort-rewrite", self.source, ok=False)
        self.assertEqual(self.source.read_bytes(), original)
        self.assertFalse(list(self.root.glob("*.zedit-*")))
        self.dest.mkdir()
        self.probe("retry", self.source, self.dest)
        with zipfile.ZipFile(self.source) as z:
            self.assertEqual(z.read("a"), b"first edit")
            self.assertEqual(z.read("b"), b"second edit")
        self.assertFalse(list(self.root.glob("*.zedit-*")))

    def test_in_place_save_and_second_edit(self):
        self.fixture()
        self.replace(1, b"first edit\n", self.source)
        self.assertEqual(self.probe("dump", self.source, 1).stdout, b"first edit\n")
        self.replace(1, b"second edit\n", self.source)
        with zipfile.ZipFile(self.source) as z:
            self.assertIsNone(z.testzip())
            self.assertEqual(z.read(z.infolist()[1]), b"second edit\n")

    def test_malformed_headers_and_truncation(self):
        good = custom_zip(TEXT)
        for size in (0, 1, 21, 22, 29, len(good) - 1):
            self.source.write_bytes(good[:size])
            self.probe("open", self.source, ok=False)
        for offset in (good.index(b"PK\x01\x02"), len(good) - 22):
            data = bytearray(good)
            data[offset] ^= 0xFF
            self.source.write_bytes(data)
            self.probe("open", self.source, ok=False)

    def test_local_headers_are_checked_when_read_or_copied(self):
        self.source.write_bytes(b"x" + custom_zip(TEXT)[1:])
        self.probe("open", self.source)
        self.probe("dump", self.source, 0, ok=False)
        self.probe("copy", self.source, self.dest, ok=False)
        self.assertFalse(self.dest.exists())
        self.assertFalse(list(self.root.glob("*.zedit-*")))

    def test_mutated_inputs_do_not_crash(self):
        rng = random.Random(1)
        good = custom_zip(TEXT * 20)
        for _ in range(80):
            data = bytearray(good)
            for _ in range(rng.randint(1, 4)):
                data[rng.randrange(len(data))] = rng.randrange(256)
            self.source.write_bytes(data)
            result = subprocess.run([PROBE, "dump", str(self.source), "0"],
                                    stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertIn(result.returncode, (0, 1), result.stderr.decode(errors="replace"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
