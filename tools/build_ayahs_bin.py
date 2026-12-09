import struct

BISMILLAH_1 = "بِسْمِ ٱللَّهِ ٱلرَّحْمَـٰنِ ٱلرَّحِيمِ "
BISMILLAH_2 = "بِّسْمِ ٱللَّهِ ٱلرَّحْمَـٰنِ ٱلرَّحِيمِ "

MARKS_TO_REMOVE = (
    "\u064b\u064c\u064d\u064e\u064f\u0650\u0651\u0652\u0653\u0654\u0655\u0670"
    "\u06d6\u06d7\u06d8\u06d9\u06da\u06db\u06dc\u06df\u06e0\u06e1\u06e2\u06e3"
    "\u06e4\u06e5\u06e6\u06e7\u06e8\u06ea\u06eb\u06ec\u06ed\u0640"
)

TEXT_BUF = 256

def normalize_arabic(text):
    clean_chars = []
    for ch in text:
        if ch in MARKS_TO_REMOVE:
            continue
        if ch in ("أ", "إ", "آ", "ٱ"):
            clean_chars.append("ا")
        elif ch == "ى":
            clean_chars.append("ي")
        else:
            clean_chars.append(ch)
    return " ".join("".join(clean_chars).split())

records = []
with open("data/juz_amma.txt", "r", encoding="utf-8") as f:
    for line in f:
        line = line.strip()
        if not line:
            continue

        gid_str, surah_str, ayah_str, text = line.split("|", 3)
        gid = int(gid_str)
        surah = int(surah_str)
        ayah = int(ayah_str)

        if ayah == 1:
            if text.startswith(BISMILLAH_1):
                text = text[len(BISMILLAH_1):]
            elif text.startswith(BISMILLAH_2):
                text = text[len(BISMILLAH_2):]

        norm_bytes = normalize_arabic(text).encode("utf-8")
        records.append((gid, surah, ayah, norm_bytes))

with open("data/ayahs.bin", "wb") as out:
    # 16-byte header: "HFZH", version 1, count 564
    out.write(struct.pack("<4sIQ", b"HFZH", 1, len(records)))

    # 2 + 1 + 1 + 256 = 260 bytes per record
    record_format = f"<HBB{TEXT_BUF}s"
    for gid, surah, ayah, norm_bytes in records:
        out.write(struct.pack(record_format, gid, surah, ayah, norm_bytes))

print(f"Done. Wrote {len(records)} normalized ayahs to data/ayahs.bin ({16 + len(records) * 260} bytes).")