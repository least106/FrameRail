"""Build a short fixture or preserve the full sparse timeline with one real BlockGroup."""
import argparse
from pathlib import Path
import io
import shutil
import struct
import zlib


def vint(source, keep_marker):
    first = source.read(1)
    if not first or not first[0]:
        raise ValueError("Incomplete EBML element")
    length = 9 - first[0].bit_length()
    value = int.from_bytes(first + source.read(length - 1), "big")
    return value if keep_marker else value ^ (1 << (7 * length))


def children(source, end):
    while source.tell() < end:
        element = vint(source, True)
        length = vint(source, False)
        start = source.tell()
        if length > end - start:
            raise ValueError("Unsupported EBML size")
        yield element, start, length
        source.seek(start + length)


def encode(element, data):
    n = max(1, (len(data).bit_length()+6)//7)
    if len(data) == (1 << (7*n)) - 1:
        n += 1
    return (element.to_bytes((element.bit_length()+7)//8, "big") +
            ((1 << (7*n)) | len(data)).to_bytes(n, "big") + data)


def make(original, destination):
    result = bytearray()
    audio_seen = groups = clusters = 0
    with original.open("rb") as f:
        for tag, _, length in children(f, original.stat().st_size):
            if tag == 0x1A45DFA3:
                ebml = encode(tag, f.read(length))
            if tag != 0x18538067:
                continue
            segment_end = f.tell() + length
            for kind, start, size in children(f, segment_end):
                if kind == 0x1654AE6B:  # Tracks
                    result += encode(kind, f.read(size))
                elif kind == 0x1549A966:  # Info
                    info = bytearray()
                    for child, _, n in children(f, start+size):
                        data = f.read(n)
                        if child == 0x4489:  # Duration in the fixture's millisecond ticks
                            data = struct.pack(">d", 4000.0)
                        if child != 0xBF:
                            info += encode(child, data)
                    result += encode(kind, info)
                elif kind == 0x1F43B675:
                    cluster = bytearray()
                    finished = False
                    for child, _, n in children(f, start+size):
                        data = f.read(n)
                        if child == 0xE7 and int.from_bytes(data, "big") >= 4000:
                            finished = True
                            break
                        if child == 0xA3 and data[0] == 0x82:
                            audio_seen += 1
                            if audio_seen == 6:
                                data = data[:3] + bytes([data[3] & 0x0E]) + data[4:]
                                cluster += encode(0xA0, encode(0xA1, data))
                                groups += 1
                                continue
                        if child not in (0xBF, 0xA7, 0xAB):
                            cluster += encode(child, data)
                    if finished:
                        break
                    result += encode(kind, cluster)
                    clusters += 1
    if not clusters or groups != 1 or audio_seen < 16:
        raise ValueError("Input does not match the fixed 16-minute fixture")
    with destination.open("xb") as f:
        f.write(ebml + encode(0x18538067, result))


def replace_first_cluster(data):
    """Spend bytes from the optional CRC so subsequent clusters never move."""
    f = io.BytesIO(data)
    if f.read(2) != bytes.fromhex("bf84") or int.from_bytes(f.read(4), "little") != zlib.crc32(data[6:]):
        raise ValueError("Expected a CRC-protected FFmpeg cluster")
    seen = 0
    for tag, start, size in children(f, len(data)):
        if tag != 0xA3:
            continue
        block = f.read(size)
        if block[0] != 0x82:
            continue
        seen += 1
        if seen != 6:
            continue
        original = encode(tag, block)
        before = start + size - len(original)
        if data[before:start+size] != original:
            raise ValueError("Noncanonical SimpleBlock size")
        block = block[:3] + bytes([block[3] & 0x0e]) + block[4:]
        group = encode(0xA0, encode(0xA1, block))
        growth = len(group) - len(original)
        padding = encode(0xEC, bytes(6 - growth - 2))
        result = padding + data[6:before] + group + data[start+size:]
        if len(result) != len(data):
            raise ValueError("Cannot preserve cluster size")
        return result, before, growth
    raise ValueError("Missing sixth PCM block")


def fix_cues(data, cluster_position, group_position, growth):
    result = bytearray(data)
    f = io.BytesIO(data)
    for point, start, size in children(f, len(data)):
        if point != 0xBB:
            continue
        for positions, offset, length in children(f, start + size):
            if positions != 0xB7:
                continue
            fields = {k: (b, n, int.from_bytes(f.read(n), "big"))
                      for k, b, n in children(f, offset + length)}
            if fields[0xF1][2] != cluster_position or 0xF0 not in fields:
                continue
            at, n, value = fields[0xF0]
            if value <= group_position:
                result[at:at+n] = (value - growth).to_bytes(n, "big")
    if data[:2] != bytes.fromhex("bf84") or int.from_bytes(data[2:6], "little") != zlib.crc32(data[6:]):
        raise ValueError("Expected a CRC-protected cue table")
    result[2:6] = zlib.crc32(result[6:]).to_bytes(4, "little")
    return result


def full_replacements(src, size):
    for tag, base, segment_size in children(src, size):
        if tag != 0x18538067:
            continue
        header = base
        cluster = None
        for tag, start, length in children(src, base + segment_size):
            if tag == 0x1F43B675 and cluster is None:
                data, before, growth = replace_first_cluster(src.read(length))
                cluster = (header - base, before, growth)
                cluster_edit = (start, data)
            elif tag == 0x1C53BB6B and cluster:
                return cluster_edit, (start, fix_cues(src.read(length), *cluster))
            header = start + length
    raise ValueError("Missing cluster or seek cues in sparse fixture")


def make_full(original, destination):
    with original.open("rb") as src:
        edits = full_replacements(src, original.stat().st_size)
        src.seek(0)
        with destination.open("xb") as out:
            try:
                shutil.copyfileobj(src, out, 1024 * 1024)
                for offset, data in edits:
                    out.seek(offset)
                    out.write(data)
                out.flush()
            except OSError:
                out.close()
                destination.unlink()
                raise


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--full", action="store_true", help="preserve every packet, timestamp and cluster offset")
    args = parser.parse_args()
    (make_full if args.full else make)(args.source, args.destination)
