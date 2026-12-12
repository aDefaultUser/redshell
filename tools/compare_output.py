#!/usr/bin/env python3
"""Compare complete offscreen display and audio recordings of two offline runs."""

import argparse
import re
import struct
from itertools import zip_longest
from pathlib import Path
from typing import BinaryIO


def displays(path: Path):
    with path.open(encoding="ascii") as file:
        if file.readline().rstrip("\n") != "retrace\twidth\theight\trgba_sha256":
            raise ValueError(f"{path}: invalid frame hash header")
        visible = False
        for index, line in enumerate(file, 1):
            fields = line.rstrip("\n").split("\t")
            if len(fields) != 4 or fields[0] != str(index):
                raise ValueError(f"{path}: expected retrace {index}")
            _, width, height, digest = fields
            if not visible and (width, height, digest) == ("0", "0", "-"):
                yield None
                continue
            if (not re.fullmatch("[1-9][0-9]*", width) or not re.fullmatch("[1-9][0-9]*", height)
                    or not re.fullmatch("[0-9a-f]{64}", digest)):
                raise ValueError(f"{path}: invalid display at retrace {index}")
            visible = True
            yield width, height, digest
        if not visible:
            raise ValueError(f"{path}: no displayed frames")


def compare_video(reference: Path, candidate: Path, retraces: int) -> int:
    missing = "missing"
    left_count = right_count = displayed = differences = 0
    first = ""
    pairs = zip_longest(displays(reference), displays(candidate), fillvalue=missing)
    for count, (left, right) in enumerate(pairs, 1):
        left_count += left != missing
        right_count += right != missing
        if left != right:
            if not differences:
                first = f"first display difference at retrace {count}: {left} vs {right}"
            differences += 1
        displayed += left is not None and left != missing
    errors = []
    if left_count != retraces or right_count != retraces:
        errors.append(f"expected {retraces} retraces, found {left_count} and {right_count}")
    if differences:
        label = "retrace" if differences == 1 else "retraces"
        errors.append(f"{differences} differing {label}, {first}")
    if errors:
        raise ValueError(". ".join(errors))
    return displayed


def audio_frames(file: BinaryIO) -> int:
    # Require the complete 44-byte PCM header written by runtime/src/wav.cpp.
    data_size = file.seek(0, 2) - 44
    if not 0 < data_size <= 0xFFFFFFFF - 36 or data_size % 4:
        raise ValueError(f"{file.name}: invalid WAV size for nonempty stereo PCM")
    file.seek(0)
    expected = struct.pack("<4sI8sIHHIIHH4sI", b"RIFF", data_size + 36, b"WAVEfmt ", 16,
                           1, 2, 32000, 128000, 4, 16, b"data", data_size)
    if file.read(44) != expected:
        raise ValueError(f"{file.name}: invalid 32 kHz 16-bit stereo WAV header or size")
    return data_size // 4


def compare_audio(reference: Path, candidate: Path) -> int:
    with reference.open("rb") as a, candidate.open("rb") as b:
        frames, other = audio_frames(a), audio_frames(b)
        if frames != other:
            raise ValueError(f"sample frame counts differ: {frames} vs {other}")
        position = 0
        while True:
            left, right = a.read(65536), b.read(65536)
            if left != right:
                offset = next(i for i, (x, y) in enumerate(zip_longest(left, right)) if x != y)
                raise ValueError(f"first audio difference at sample frame {position + offset // 4 + 1}")
            if not left:
                break
            position += len(left) // 4
    return frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path, help="directory containing video.tsv and test.wav")
    parser.add_argument("candidate", type=Path, help="directory containing video.tsv and test.wav")
    parser.add_argument("--frames", type=int, required=True, help="expected number of retraces")
    args = parser.parse_args()
    a, b = args.reference, args.candidate
    if a.resolve() == b.resolve():
        parser.exit(1, "Supply two different recording directories.\n")
    errors = []
    try:
        displayed = compare_video(a / "video.tsv", b / "video.tsv", args.frames)
        print(f"Video matched {args.frames} retraces and {displayed} display hashes")
    except (OSError, ValueError) as error:
        errors.append(f"Video comparison failed: {error}")
    try:
        samples = compare_audio(a / "test.wav", b / "test.wav")
        print(f"Audio matched {samples} stereo sample frames")
    except (OSError, ValueError) as error:
        errors.append(f"Audio comparison failed: {error}")
    if errors:
        parser.exit(1, "\n".join(errors) + "\n")


if __name__ == "__main__":
    main()
