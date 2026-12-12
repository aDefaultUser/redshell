import subprocess
import sys
import tempfile
import unittest
import wave
from pathlib import Path

from compare_output import compare_audio, compare_video


def write_wav(path, frames):
    with wave.open(str(path), "wb") as out:
        out.setparams((2, 2, 32000, 0, "NONE", ""))
        out.writeframes(bytes(4 * frames))


class ComparisonTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.left, self.right = (Path(tmp.name) / name for name in ("a", "b"))
        self.header = "retrace\twidth\theight\trgba_sha256\n"
        self.empty = "1\t0\t0\t-\n"
        self.rows = self.header + self.empty + "2\t2\t1\t" + "a" * 64 + "\n"
        for path in (self.left, self.right):
            path.write_text(self.rows)

    def test_all_retraces_required(self):
        self.assertEqual(compare_video(self.left, self.right, 2), 1)
        with self.assertRaisesRegex(ValueError, "expected 3 retraces"):
            compare_video(self.left, self.right, 3)
        self.right.write_text(self.header + self.empty)
        with self.assertRaises(ValueError):
            compare_video(self.left, self.right, 2)

    def test_invalid_recordings_never_match(self):
        for content in (self.header, self.header + self.empty, self.rows[:-3], self.rows + self.empty,
                        self.rows + "3\t0\t0\t-\n", self.rows.replace("2\t2", "4\t2")):
            with self.subTest(content=content):
                self.left.write_text(content)
                self.right.write_text(content)
                with self.assertRaises(ValueError):
                    compare_video(self.left, self.right, len(content.splitlines()) - 1)

    def test_first_video_difference(self):
        for changed in (self.rows.replace("aa", "ab"), self.rows.replace("2\t2", "2\t3")):
            self.right.write_text(changed)
            with self.assertRaisesRegex(ValueError, "difference at retrace 2"):
                compare_video(self.left, self.right, 2)

    def test_checks_whole_recording_after_first_difference(self):
        third = "3\t2\t1\t" + "a" * 64 + "\n"
        self.left.write_text(self.rows + third)
        self.right.write_text((self.rows + third).replace("aa", "bb"))
        with self.assertRaisesRegex(ValueError, "2 differing retraces, first display difference at retrace 2"):
            compare_video(self.left, self.right, 3)
        self.right.write_text(self.rows.replace("aa", "bb"))
        with self.assertRaisesRegex(ValueError, "expected 3 retraces, found 3 and 2.*2 differing retraces"):
            compare_video(self.left, self.right, 3)
        self.right.write_text(self.rows.replace("aa", "bb") + "3\t2\t1\tgarbage\n")
        with self.assertRaisesRegex(ValueError, "invalid display at retrace 3"):
            compare_video(self.left, self.right, 3)

    def test_audio_payload_and_truncation(self):
        write_wav(self.left, 16385)
        data = self.left.read_bytes()
        self.right.write_bytes(data)
        self.assertEqual(compare_audio(self.left, self.right), 16385)
        self.right.write_bytes(data[:-1] + b"X")
        with self.assertRaisesRegex(ValueError, "sample frame 16385"):
            compare_audio(self.left, self.right)
        self.left.write_bytes(data[:-1])
        self.right.write_bytes(data[:-1])
        with self.assertRaisesRegex(ValueError, "size"):
            compare_audio(self.left, self.right)

    def test_rejects_noncanonical_wav_in_either_recording(self):
        write_wav(self.left, 2)
        data = self.left.read_bytes()
        for offset in (0, 4, 8, 12, 16, 20, 22, 24, 28, 32, 34, 36, 40):
            with self.subTest(offset=offset):
                broken = bytearray(data)
                broken[offset] ^= 1
                self.right.write_bytes(broken)
                for a, b in ((self.left, self.right), (self.right, self.left), (self.right, self.right)):
                    with self.assertRaisesRegex(ValueError, "WAV header"):
                        compare_audio(a, b)
        write_wav(self.right, 0)
        with self.assertRaisesRegex(ValueError, "size"):
            compare_audio(self.left, self.right)
        write_wav(self.right, 3)
        with self.assertRaisesRegex(ValueError, "sample frame counts"):
            compare_audio(self.left, self.right)

    def test_cli_checks_both_streams_independently(self):
        reference, candidate = self.left.parent / "reference", self.left.parent / "candidate"
        for directory in (reference, candidate):
            directory.mkdir()
            (directory / "video.tsv").write_text(self.rows)
            write_wav(directory / "test.wav", 2)
        script = Path(__file__).with_name("compare_output.py")
        command = [sys.executable, "-B", str(script), str(reference), str(candidate), "--frames", "2"]
        for video_ok, audio_ok in ((True, True), (False, True), (True, False), (False, False)):
            with self.subTest(video_ok=video_ok, audio_ok=audio_ok):
                (candidate / "video.tsv").write_text(self.rows if video_ok else self.rows.replace("aa", "bb"))
                write_wav(candidate / "test.wav", 2 if audio_ok else 3)
                result = subprocess.run(command, capture_output=True, text=True)
                self.assertEqual(result.returncode, 0 if video_ok and audio_ok else 1)
                output = result.stdout + result.stderr
                self.assertIn("Video matched" if video_ok else "difference at retrace 2", output)
                self.assertIn("Audio matched" if audio_ok else "sample frame counts differ", output)
