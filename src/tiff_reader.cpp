#include "tiff_reader.h"

#include <cstdint>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <vector>

namespace uhdrtool {
namespace {

// ---- file slurp -------------------------------------------------------------

bool readWholeFile(const std::string& path, std::vector<uint8_t>& bytes,
                   std::string& error) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        error = "cannot open '" + path + "'";
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    if (size <= 0) {
        std::fclose(f);
        error = "'" + path + "' is empty or unreadable";
        return false;
    }
    std::fseek(f, 0, SEEK_SET);
    bytes.resize(static_cast<size_t>(size));
    size_t got = std::fread(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
    if (got != bytes.size()) {
        error = "short read on '" + path + "'";
        return false;
    }
    return true;
}

// ---- endian-aware little readers over an in-memory buffer -------------------

struct Reader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    bool big = false;  // byte order: MM (big-endian) vs II (little-endian)

    bool u16(size_t off, uint16_t& v) const {
        if (off + 2 > size) return false;
        v = big ? static_cast<uint16_t>((data[off] << 8) | data[off + 1])
                : static_cast<uint16_t>((data[off + 1] << 8) | data[off]);
        return true;
    }
    bool u32(size_t off, uint32_t& v) const {
        if (off + 4 > size) return false;
        if (big) {
            v = (uint32_t(data[off]) << 24) | (uint32_t(data[off + 1]) << 16) |
                (uint32_t(data[off + 2]) << 8) | uint32_t(data[off + 3]);
        } else {
            v = (uint32_t(data[off + 3]) << 24) | (uint32_t(data[off + 2]) << 16) |
                (uint32_t(data[off + 1]) << 8) | uint32_t(data[off]);
        }
        return true;
    }
    bool f32(size_t off, float& v) const {
        uint32_t bits;
        if (!u32(off, bits)) return false;
        std::memcpy(&v, &bits, 4);
        return true;
    }
};

// A single IFD entry, with its scalar values already resolved into u32s
// (StripOffsets/ByteCounts can be SHORT or LONG arrays; we promote both).
constexpr uint16_t kTypeShort = 3;
constexpr uint16_t kTypeLong = 4;

size_t typeSize(uint16_t type) {
    switch (type) {
        case 1:           // BYTE
        case 2:           // ASCII
        case 6:           // SBYTE
        case 7: return 1;  // UNDEFINED
        case 3:           // SHORT
        case 8: return 2;  // SSHORT
        case 4:           // LONG
        case 9:           // SLONG
        case 11: return 4; // FLOAT
        case 5:           // RATIONAL
        case 10:          // SRATIONAL
        case 12: return 8; // DOUBLE
        default: return 0;
    }
}

// Read all `count` values of an integer-typed (SHORT/LONG) tag into `out`.
bool readIntArray(const Reader& r, uint16_t type, uint32_t count,
                  size_t valueFieldOff, std::vector<uint32_t>& out) {
    size_t ts = typeSize(type);
    if (ts == 0 || (type != kTypeShort && type != kTypeLong)) return false;
    size_t total = ts * count;
    size_t base = valueFieldOff;
    if (total > 4) {  // values stored out-of-line at the offset in the value field
        uint32_t off;
        if (!r.u32(valueFieldOff, off)) return false;
        base = off;
    }
    out.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        if (type == kTypeShort) {
            uint16_t v;
            if (!r.u16(base + i * 2, v)) return false;
            out[i] = v;
        } else {
            uint32_t v;
            if (!r.u32(base + i * 4, v)) return false;
            out[i] = v;
        }
    }
    return true;
}

// ---- IEEE-754 float32 -> float16, round-to-nearest-even (matches numpy) -----

uint16_t floatToHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    uint32_t expBits = (x >> 23) & 0xffu;
    uint32_t mant = x & 0x7fffffu;

    if (expBits == 0xff) {                       // Inf / NaN
        return static_cast<uint16_t>(sign | (mant ? 0x7e00u : 0x7c00u));
    }
    int32_t exp = static_cast<int32_t>(expBits) - 127 + 15;
    if (exp >= 0x1f) {                           // overflow -> Inf
        return static_cast<uint16_t>(sign | 0x7c00u);
    }
    if (exp <= 0) {                              // subnormal or zero
        if (exp < -10) return static_cast<uint16_t>(sign);
        mant |= 0x800000u;                       // restore implicit leading 1
        uint32_t shift = static_cast<uint32_t>(14 - exp);
        uint32_t half = mant >> shift;
        uint32_t rem = mant & ((1u << shift) - 1);
        uint32_t halfway = 1u << (shift - 1);
        if (rem > halfway || (rem == halfway && (half & 1u))) ++half;
        return static_cast<uint16_t>(sign | half);
    }
    uint16_t half = static_cast<uint16_t>(sign | (uint32_t(exp) << 10) | (mant >> 13));
    uint32_t rem = mant & 0x1fffu;               // 13 dropped bits
    if (rem > 0x1000u || (rem == 0x1000u && (half & 1u))) ++half;  // carry ripples into exp
    return half;
}

constexpr uint16_t kHalfOne = 0x3c00;  // 1.0 in IEEE half

}  // namespace

namespace {

// What the reader needs from the first IFD.
struct TiffInfo {
    Reader r;
    uint32_t width = 0, height = 0;
    uint32_t compression = 1;       // default: none
    uint32_t samplesPerPixel = 1;
    uint32_t planarConfig = 1;      // default: chunky
    bool haveSubIFD = false;
    uint32_t sampleFormat = 1;      // default: unsigned integer
    std::vector<uint32_t> bitsPerSample;
    std::vector<uint32_t> stripOffsets;
    std::vector<uint32_t> stripByteCounts;
    std::vector<uint8_t> xmp;       // XMLPacket (700)
    uint32_t ifdOffset = 0;         // first IFD, for copying EXIF out of it
};

// ---- EXIF: copy the TIFF's metadata tags into a standalone Exif block --------
//
// In a TIFF, EXIF lives in the file's own IFD0 plus the Exif, GPS and Interop
// sub-IFDs it points to. AVIF stores EXIF as a separate TIFF-structured block, so
// those IFDs are copied into a new block, in the source byte order (values are
// copied as raw bytes), with every offset rewritten.

constexpr uint16_t kExifIfdTag = 34665, kGpsIfdTag = 34853, kInteropIfdTag = 40965;

// IFD0 tags that describe this file's pixels rather than the photo, or that are
// stored separately (XMP) or deliberately left out (Orientation: Lightroom's
// render is already upright, and AVIF has its own rotation boxes).
bool isImageStructureTag(uint16_t tag) {
    switch (tag) {
        case 254: case 255: case 256: case 257: case 258: case 259: case 262: case 266:
        case 273: case 274: case 277: case 278: case 279: case 280: case 281: case 284:
        case 317: case 322: case 323: case 324: case 325: case 330: case 338: case 339:
        case 340: case 341: case 700: case 33723: case 34377: case 34675:
            return true;
        default:
            return false;
    }
}

struct ExifEntry {
    uint16_t tag = 0, type = 0;
    uint32_t count = 0;
    std::vector<uint8_t> value;     // raw bytes in the source byte order
    std::vector<ExifEntry> child;   // entries of the sub-IFD this tag points to
    bool isPointer = false;
};

bool readExifIfd(const Reader& r, uint32_t off, bool top, int depth,
                 std::vector<ExifEntry>& out) {
    uint16_t n;
    if (depth > 3 || !r.u16(off, n) || n > 1000) return false;
    for (uint16_t i = 0; i < n; ++i) {
        const size_t at = size_t(off) + 2 + size_t(i) * 12;
        ExifEntry e;
        if (!r.u16(at, e.tag) || !r.u16(at + 2, e.type) || !r.u32(at + 4, e.count)) return false;
        if (top && isImageStructureTag(e.tag)) continue;
        if (e.tag == kExifIfdTag || e.tag == kGpsIfdTag || e.tag == kInteropIfdTag) {
            uint32_t childOff;
            if (!r.u32(at + 8, childOff) || !readExifIfd(r, childOff, false, depth + 1, e.child))
                continue;   // skip a broken sub-IFD rather than failing the export
            e.isPointer = true;
            e.type = 4;     // LONG
            e.count = 1;
            out.push_back(std::move(e));
            continue;
        }
        const size_t ts = typeSize(e.type);
        if (ts == 0) continue;
        const size_t len = ts * e.count;
        size_t src = at + 8;
        if (len > 4) {
            uint32_t valueOff;
            if (!r.u32(at + 8, valueOff)) return false;
            src = valueOff;
        }
        if (src + len > r.size) continue;
        e.value.assign(r.data + src, r.data + src + len);
        out.push_back(std::move(e));
    }
    return true;
}

struct ExifWriter {
    bool big = false;
    std::vector<uint8_t> buf;

    void put16(size_t at, uint16_t v) {
        buf[at] = big ? uint8_t(v >> 8) : uint8_t(v);
        buf[at + 1] = big ? uint8_t(v) : uint8_t(v >> 8);
    }
    void put32(size_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            buf[at + i] = uint8_t(v >> (big ? 24 - 8 * i : 8 * i));
        }
    }
    void align() { if (buf.size() & 1) buf.push_back(0); }

    // Appends the IFD and everything it points to; returns its offset.
    uint32_t write(std::vector<ExifEntry>& entries) {
        std::sort(entries.begin(), entries.end(),
                  [](const ExifEntry& a, const ExifEntry& b) { return a.tag < b.tag; });
        align();
        const size_t ifd = buf.size();
        buf.resize(ifd + 2 + entries.size() * 12 + 4, 0);
        put16(ifd, static_cast<uint16_t>(entries.size()));
        for (size_t i = 0; i < entries.size(); ++i) {
            ExifEntry& e = entries[i];
            const size_t at = ifd + 2 + i * 12;
            put16(at, e.tag);
            put16(at + 2, e.type);
            put32(at + 4, e.count);
            if (e.isPointer) continue;  // filled in below
            if (e.value.size() <= 4) {
                std::copy(e.value.begin(), e.value.end(), buf.begin() + at + 8);
            } else {
                align();
                put32(at + 8, static_cast<uint32_t>(buf.size()));
                buf.insert(buf.end(), e.value.begin(), e.value.end());
            }
        }
        for (size_t i = 0; i < entries.size(); ++i) {
            if (!entries[i].isPointer) continue;
            const uint32_t child = write(entries[i].child);
            put32(ifd + 2 + i * 12 + 8, child);
        }
        return static_cast<uint32_t>(ifd);
    }
};

// Empty if the TIFF has no EXIF worth copying.
std::vector<uint8_t> buildExif(const Reader& r, uint32_t ifdOffset) {
    std::vector<ExifEntry> entries;
    if (!readExifIfd(r, ifdOffset, true, 0, entries) || entries.empty()) return {};
    ExifWriter w;
    w.big = r.big;
    w.buf = {uint8_t(r.big ? 'M' : 'I'), uint8_t(r.big ? 'M' : 'I'), 0, 0, 0, 0, 0, 0};
    w.put16(2, 42);
    w.put32(4, w.write(entries));
    return w.buf;
}

// Copy the raw bytes of a BYTE/UNDEFINED tag, such as the XMP packet.
void readBlob(const Reader& r, uint16_t type, uint32_t count, size_t valueFieldOff,
              std::vector<uint8_t>& out) {
    if (typeSize(type) != 1 || count == 0) return;
    size_t base = valueFieldOff;
    if (count > 4) {
        uint32_t off;
        if (!r.u32(valueFieldOff, off)) return;
        base = off;
    }
    if (base + count > r.size) return;
    out.assign(r.data + base, r.data + base + count);
}

bool parseTiff(const std::vector<uint8_t>& bytes, TiffInfo& t, std::string& error) {
    Reader& r = t.r;
    r.data = bytes.data();
    r.size = bytes.size();

    if (r.size < 8) { error = "not a TIFF (file too small)"; return false; }
    if (bytes[0] == 'I' && bytes[1] == 'I') r.big = false;
    else if (bytes[0] == 'M' && bytes[1] == 'M') r.big = true;
    else { error = "not a TIFF (bad byte-order mark)"; return false; }

    uint16_t magic;
    if (!r.u16(2, magic) || magic != 42) { error = "not a TIFF (bad magic)"; return false; }

    uint32_t ifdOff;
    if (!r.u32(4, ifdOff)) { error = "truncated TIFF (no IFD offset)"; return false; }
    t.ifdOffset = ifdOff;

    uint16_t numEntries;
    if (!r.u16(ifdOff, numEntries)) { error = "truncated TIFF (no IFD)"; return false; }

    for (uint16_t e = 0; e < numEntries; ++e) {
        size_t entryOff = static_cast<size_t>(ifdOff) + 2 + size_t(e) * 12;
        uint16_t tag, type;
        uint32_t count;
        if (!r.u16(entryOff, tag) || !r.u16(entryOff + 2, type) ||
            !r.u32(entryOff + 4, count)) {
            error = "corrupt IFD entry";
            return false;
        }
        size_t valueField = entryOff + 8;

        auto scalar = [&](uint32_t& dst) {
            std::vector<uint32_t> v;
            if (readIntArray(r, type, count, valueField, v) && !v.empty()) dst = v[0];
        };

        switch (tag) {
            case 256: scalar(t.width); break;
            case 257: scalar(t.height); break;
            case 258: readIntArray(r, type, count, valueField, t.bitsPerSample); break;
            case 259: scalar(t.compression); break;
            case 273: readIntArray(r, type, count, valueField, t.stripOffsets); break;
            case 277: scalar(t.samplesPerPixel); break;
            case 279: readIntArray(r, type, count, valueField, t.stripByteCounts); break;
            case 284: scalar(t.planarConfig); break;
            case 330: t.haveSubIFD = true; break;  // SubIFD => gain map
            case 339: scalar(t.sampleFormat); break;
            case 700: readBlob(r, type, count, valueField, t.xmp); break;
            default: break;
        }
    }
    return true;
}

// Checks shared by both kinds of input.
bool checkLayout(const TiffInfo& t, std::string& error) {
    if (t.compression != 1) {
        error = "unsupported TIFF compression (" + std::to_string(t.compression) +
                "); expected uncompressed.";
        return false;
    }
    if (t.planarConfig != 1) {
        error = "unsupported planar TIFF; expected chunky (interleaved) pixels.";
        return false;
    }
    if (t.samplesPerPixel != 3 && t.samplesPerPixel != 4) {
        error = "unsupported sample count (" + std::to_string(t.samplesPerPixel) +
                "); expected RGB or RGBA.";
        return false;
    }
    if (t.width == 0 || t.height == 0) { error = "TIFF has zero dimensions"; return false; }
    if (t.stripOffsets.empty() || t.stripOffsets.size() != t.stripByteCounts.size()) {
        error = "TIFF strip table missing or inconsistent";
        return false;
    }
    return true;
}

}  // namespace

bool readDirectHdrTiff(const std::string& path, HdrImage& out, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readWholeFile(path, bytes, error)) return false;
    TiffInfo t;
    if (!parseTiff(bytes, t, error)) return false;
    const Reader& r = t.r;

    // ---- classify (per the hdr-tiff-reader spec) ----------------------------
    if (t.haveSubIFD) {
        error = "this TIFF has a SubIFD gain map (\"Maximize Compatibility\" was ON).\n"
                "Re-export with 32-bit float and \"Maximize Compatibility\" OFF.";
        return false;
    }
    if (t.sampleFormat != 3) {
        error = "expected a 32-bit float HDR TIFF; this file is not float.\n"
                "Re-export at 32 bits/component with HDR Output on.";
        return false;
    }
    for (uint32_t b : t.bitsPerSample) {
        if (b != 32) {
            error = "expected 32 bits/component float; got " + std::to_string(b) + ".\n"
                    "Re-export at 32 bits/component with HDR Output on.";
            return false;
        }
    }
    if (!checkLayout(t, error)) return false;

    // ---- decode uncompressed float32 strips into RGBA half ------------------
    const uint32_t width = t.width, height = t.height;
    const uint32_t spp = t.samplesPerPixel;
    const uint64_t expectedSamples = uint64_t(width) * height * spp;
    out.width = static_cast<int>(width);
    out.height = static_cast<int>(height);
    out.rgba_f16.assign(size_t(width) * height * 4, 0);

    uint64_t sampleIdx = 0;  // running index over R,G,B[,A] samples in row-major order
    for (size_t s = 0; s < t.stripOffsets.size(); ++s) {
        size_t off = t.stripOffsets[s];
        uint32_t nbytes = t.stripByteCounts[s];
        if (nbytes % 4 != 0) { error = "strip byte count not float-aligned"; return false; }
        uint32_t nfloats = nbytes / 4;
        if (off + nbytes > r.size) { error = "strip extends past end of file"; return false; }

        for (uint32_t i = 0; i < nfloats && sampleIdx < expectedSamples; ++i, ++sampleIdx) {
            float v;
            r.f32(off + i * 4, v);
            // Match the oracle's np.clip(img, 0, None): clip true negatives to 0,
            // but let NaN and overflow pass through to floatToHalf exactly as
            // numpy's astype(float16) does (real LR exports contain neither).
            if (v < 0.0f) v = 0.0f;
            uint32_t pixel = static_cast<uint32_t>(sampleIdx / spp);
            uint32_t chan = static_cast<uint32_t>(sampleIdx % spp);
            if (chan < 3) out.rgba_f16[size_t(pixel) * 4 + chan] = floatToHalf(v);
            // a 4th input sample (alpha), if any, is dropped; alpha is forced below
        }
    }

    if (sampleIdx != expectedSamples) {
        error = "TIFF pixel data is shorter than its declared dimensions";
        return false;
    }

    // Force alpha = 1.0 on every pixel (libultrahdr ignores it, oracle writes 1.0).
    for (size_t p = 0; p < size_t(width) * height; ++p) {
        out.rgba_f16[p * 4 + 3] = kHalfOne;
    }
    return true;
}

bool readSdrTiff16(const std::string& path, SdrImage& out, std::string& error) {
    std::vector<uint8_t> bytes;
    if (!readWholeFile(path, bytes, error)) return false;
    TiffInfo t;
    if (!parseTiff(bytes, t, error)) return false;
    const Reader& r = t.r;

    if (t.sampleFormat != 1) {
        error = "expected a 16-bit SDR TIFF; this file is floating point.";
        return false;
    }
    for (uint32_t b : t.bitsPerSample) {
        if (b != 16) {
            error = "expected 16 bits/component; got " + std::to_string(b) + ".";
            return false;
        }
    }
    if (!checkLayout(t, error)) return false;

    const uint32_t spp = t.samplesPerPixel;
    const uint64_t expectedSamples = uint64_t(t.width) * t.height * spp;
    out.width = static_cast<int>(t.width);
    out.height = static_cast<int>(t.height);
    out.rgb16.assign(size_t(t.width) * t.height * 3, 0);

    uint64_t sampleIdx = 0;
    for (size_t s = 0; s < t.stripOffsets.size(); ++s) {
        size_t off = t.stripOffsets[s];
        uint32_t nbytes = t.stripByteCounts[s];
        if (off + nbytes > r.size) { error = "strip extends past end of file"; return false; }
        for (uint32_t i = 0; i + 1 < nbytes && sampleIdx < expectedSamples; i += 2, ++sampleIdx) {
            uint16_t v;
            r.u16(off + i, v);
            uint64_t pixel = sampleIdx / spp;
            uint32_t chan = static_cast<uint32_t>(sampleIdx % spp);
            if (chan < 3) out.rgb16[size_t(pixel) * 3 + chan] = v;
        }
    }
    if (sampleIdx != expectedSamples) {
        error = "TIFF pixel data is shorter than its declared dimensions";
        return false;
    }
    out.xmp = std::move(t.xmp);
    out.exif = buildExif(r, t.ifdOffset);
    return true;
}

}  // namespace uhdrtool
