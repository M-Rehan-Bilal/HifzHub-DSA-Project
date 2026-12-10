"""Build data/ayahs.bin from the supplied, UTF-8 Juz Amma text."""

from pathlib import Path
import struct

DATA = Path(__file__).resolve().parents[1] / "data"
BISMILLAH = (
    "بِسْمِ ٱللَّهِ ٱلرَّحْمَـٰنِ ٱلرَّحِيمِ ",
    "بِّسْمِ ٱللَّهِ ٱلرَّحْمَـٰنِ ٱلرَّحِيمِ ",
)
MARKS = (
    "\u064b\u064c\u064d\u064e\u064f\u0650\u0651\u0652\u0653\u0654\u0655\u0670"
    "\u06d6\u06d7\u06d8\u06d9\u06da\u06db\u06dc\u06df\u06e0\u06e1\u06e2\u06e3"
    "\u06e4\u06e5\u06e6\u06e7\u06e8\u06ea\u06eb\u06ec\u06ed\u0640"
)
NORMALIZE = str.maketrans({
    **dict.fromkeys(MARKS),
    "أ": "ا", "إ": "ا", "آ": "ا", "ٱ": "ا", "ى": "ي",
})
DISPLAY_BYTES = 384
NORMALIZED_BYTES = 256
RECORD = struct.Struct(f"<HBB{DISPLAY_BYTES}s{NORMALIZED_BYTES}s")


def build():
    records = []
    for line in (DATA / "juz_amma.txt").read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        gid, surah, ayah, text = line.split("|", 3)
        gid, surah, ayah = map(int, (gid, surah, ayah))
        if gid != len(records) or not 78 <= surah <= 114 or not 1 <= ayah <= 46:
            raise ValueError(f"Invalid ayah identifiers on record {gid}")

        # The source puts the prefatory Bismillah before ayah 1 of each Surah.
        # Keep the numbered ayah and its original harakat in the display field.
        if ayah == 1:
            for prefix in BISMILLAH:
                if text.startswith(prefix):
                    text = text[len(prefix):]
                    break

        display = text.encode("utf-8")
        normalized = " ".join(text.translate(NORMALIZE).split()).encode("utf-8")
        if not 0 < len(display) < DISPLAY_BYTES or not 0 < len(normalized) < NORMALIZED_BYTES:
            raise ValueError(f"Ayah {gid} is empty or exceeds the UTF-8 field size")
        records.append(RECORD.pack(gid, surah, ayah, display, normalized))

    if len(records) != 564:
        raise ValueError(f"Expected 564 ayat, got {len(records)}")
    header = struct.pack("<4sIQ", b"HFZH", 2, len(records))
    (DATA / "ayahs.bin").write_bytes(header + b"".join(records))
    print(f"Wrote {len(records)} ayat to data/ayahs.bin")


if __name__ == "__main__":
    build()
