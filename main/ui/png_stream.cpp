#include "png_stream.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace png {
namespace {

// ------------------------------------------------------------------------------------------------ DEFLATE ---
// RFC 1951. Input comes in pieces. A step (a block header, one symbol and its copy, part of a stored block) only runs
// when LOOKAHEAD bytes are buffered or the input has ended, so no step ever runs out of input midway and nothing is
// resumed inside one: the largest, a dynamic block header, is under 600 bytes.

constexpr int MAX_BITS = 15;
constexpr int FAST_BITS = 9;
constexpr size_t LOOKAHEAD = 1024;
constexpr size_t SLICE = 4096;  // input taken at a time, and the most a stored block writes in one step
constexpr uint32_t WIN = 32768;

struct Huff {
    uint16_t count[MAX_BITS + 1];
    uint16_t sym[288];
    uint16_t fast[1 << FAST_BITS];  // (length << 9) | symbol for codes of up to FAST_BITS bits; 0 for longer ones

    // Canonical code from the code lengths; false if they're over-subscribed.
    bool build(const uint8_t* lens, int n) {
        memset(count, 0, sizeof(count));
        for (int i = 0; i < n; i++) count[lens[i]]++;
        count[0] = 0;
        int left = 1;
        for (int len = 1; len <= MAX_BITS; len++) {
            left = (left << 1) - count[len];
            if (left < 0) return false;
        }
        uint16_t offs[MAX_BITS + 2] = {};
        for (int len = 1; len <= MAX_BITS; len++) offs[len + 1] = offs[len] + count[len];
        for (int i = 0; i < n; i++)
            if (lens[i]) sym[offs[lens[i]]++] = (uint16_t)i;
        memset(fast, 0, sizeof(fast));
        uint16_t next[MAX_BITS + 1] = {};
        int code = 0;
        for (int len = 1; len <= MAX_BITS; len++) {
            code = (code + count[len - 1]) << 1;
            next[len] = (uint16_t)code;
        }
        for (int i = 0; i < n; i++) {
            const int l = lens[i];
            if (!l || l > FAST_BITS) {
                if (l) next[l]++;
                continue;
            }
            int c = next[l]++, rev = 0;
            for (int b = 0; b < l; b++, c >>= 1) rev = (rev << 1) | (c & 1);
            for (int j = rev; j < (1 << FAST_BITS); j += 1 << l) fast[j] = (uint16_t)((l << 9) | i);
        }
        return true;
    }
};

const uint16_t LBASE[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                            31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t DBASE[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                            193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

class Inflate {
public:
    using Out = std::function<void(const uint8_t*, size_t)>;
    explicit Inflate(Out out) : out_(std::move(out)) {}

    void push(const uint8_t* p, size_t n) {
        if (pos_) {
            in_.erase(in_.begin(), in_.begin() + (long)pos_);
            pos_ = 0;
        }
        in_.insert(in_.end(), p, p + n);
        run();
    }
    void end() {
        if (ended_) return;
        ended_ = true;
        run();
    }
    bool done() const { return st_ == St::Done; }
    bool failed() const { return st_ == St::Error; }
    const char* why() const { return why_; }

private:
    enum class St { Header, Stored, Codes, Done, Error };

    size_t avail() const { return in_.size() - pos_ + nbits_ / 8; }
    void need(int n) {
        while (nbits_ < n) {
            uint8_t b = 0;
            if (pos_ < in_.size()) b = in_[pos_++];
            else pad_++;  // past the end: zeros, so a last short code can still be looked up
            bits_ |= (uint64_t)b << nbits_;
            nbits_ += 8;
        }
    }
    uint32_t bits(int n) {
        if (!n) return 0;
        need(n);
        const uint32_t v = (uint32_t)(bits_ & ((1ull << n) - 1));
        bits_ >>= n;
        nbits_ -= n;
        return v;
    }
    int decode(const Huff& h) {
        need(MAX_BITS);
        if (const uint16_t e = h.fast[bits_ & ((1u << FAST_BITS) - 1)]) {
            bits_ >>= e >> 9;
            nbits_ -= e >> 9;
            return e & 511;
        }
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= MAX_BITS; len++) {
            code |= (int)bits(1);
            const int c = h.count[len];
            if (code - c < first) return h.sym[index + (code - first)];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
    void fail(const char* why) {
        st_ = St::Error;
        why_ = why;
    }
    void put(uint8_t b) { win_[w_++ & (WIN - 1)] = b; }
    void next_block() { st_ = last_ ? St::Done : St::Header; }

    bool dynamic() {
        const int nlen = (int)bits(5) + 257, ndist = (int)bits(5) + 1, ncode = (int)bits(4) + 4;
        if (nlen > 286 || ndist > 30) return false;
        static const uint8_t ORDER[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        uint8_t lens[320] = {};
        for (int i = 0; i < ncode; i++) lens[ORDER[i]] = (uint8_t)bits(3);
        if (!cl_.build(lens, 19)) return false;
        int i = 0;
        while (i < nlen + ndist) {
            const int s = decode(cl_);
            if (s < 0) return false;
            if (s < 16) {
                lens[i++] = (uint8_t)s;
                continue;
            }
            int rep;
            uint8_t v = 0;
            if (s == 16) {
                if (!i) return false;
                v = lens[i - 1];
                rep = 3 + (int)bits(2);
            } else if (s == 17) {
                rep = 3 + (int)bits(3);
            } else {
                rep = 11 + (int)bits(7);
            }
            if (i + rep > nlen + ndist) return false;
            while (rep--) lens[i++] = v;
        }
        if (!lens[256]) return false;
        return lit_.build(lens, nlen) && dist_.build(lens + nlen, ndist);
    }

    void step() {
        switch (st_) {
            case St::Header: {
                last_ = bits(1) != 0;
                const uint32_t type = bits(2);
                if (type == 0) {
                    const int r = nbits_ % 8;
                    bits_ >>= r;
                    nbits_ -= r;
                    const uint32_t len = bits(16), nlen = bits(16);
                    if ((len ^ 0xFFFF) != nlen) return fail("bad stored block");
                    stored_ = len;
                    if (stored_) st_ = St::Stored;
                    else next_block();
                } else if (type == 1) {
                    // The fixed codes, built here rather than kept in a static: internal RAM is scarce on the puck.
                    uint8_t l[288];
                    for (int i = 0; i < 288; i++) l[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
                    lit_.build(l, 288);
                    memset(l, 5, 30);
                    dist_.build(l, 30);
                    st_ = St::Codes;
                } else if (type == 2) {
                    if (!dynamic()) return fail("bad code lengths");
                    st_ = St::Codes;
                } else {
                    return fail("bad block type");
                }
                break;
            }
            case St::Stored: {
                const size_t k = std::min<size_t>({stored_, SLICE, avail()});
                if (!k) return fail("truncated");
                for (size_t i = 0; i < k; i++) put((uint8_t)bits(8));
                stored_ -= (uint32_t)k;
                if (!stored_) next_block();
                break;
            }
            case St::Codes: {
                int s = decode(lit_);
                if (s < 0) return fail("bad code");
                if (s < 256) {
                    put((uint8_t)s);
                } else if (s == 256) {
                    next_block();
                } else {
                    s -= 257;
                    if (s >= 29) return fail("bad length");
                    const uint32_t len = LBASE[s] + bits(LEXT[s]);
                    const int ds = decode(dist_);
                    if (ds < 0 || ds >= 30) return fail("bad distance");
                    const uint32_t dist = DBASE[ds] + bits(DEXT[ds]);
                    if (dist > w_) return fail("distance too far back");
                    for (uint32_t i = 0; i < len; i++, w_++) win_[w_ & (WIN - 1)] = win_[(w_ - dist) & (WIN - 1)];
                }
                break;
            }
            default:
                break;
        }
    }

    void flush() {
        while (emitted_ != w_) {
            const uint32_t at = emitted_ & (WIN - 1);
            const uint32_t n = std::min(w_ - emitted_, WIN - at);
            out_(win_ + at, n);
            emitted_ += n;
        }
    }

    void run() {
        while (st_ != St::Done && st_ != St::Error) {
            if (!ended_ && avail() < LOOKAHEAD) break;
            if (pad_ > 4) {
                fail("truncated");
                break;
            }
            step();
            if (w_ - emitted_ >= WIN / 2) flush();  // a step writes at most SLICE: nothing unread is overwritten
        }
        flush();
    }

    Out out_;
    std::vector<uint8_t> in_;
    size_t pos_ = 0, pad_ = 0;
    uint64_t bits_ = 0;
    int nbits_ = 0;
    bool ended_ = false, last_ = false;
    St st_ = St::Header;
    const char* why_ = "";
    uint32_t stored_ = 0;
    Huff lit_, dist_, cl_;
    uint8_t win_[WIN];
    uint32_t w_ = 0, emitted_ = 0;  // bytes written to the window, bytes handed out
};

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

const uint8_t SIG[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

}  // namespace

// ---------------------------------------------------------------------------------------------------- PNG ---

struct Stream::Impl {
    HeaderFn header;
    RowFn row;
    std::string err;
    enum class St { Sig, Head, Data, Crc, End, Fail } st = St::Sig;
    uint8_t head[8];
    size_t got = 0;
    uint32_t left = 0;
    char type[5] = {};
    std::vector<uint8_t> small;  // IHDR, PLTE, tRNS

    int w = 0, h = 0, depth = 0, ctype = 0, bpp = 1;
    size_t stride = 0;
    uint8_t pal[256][4] = {};
    int npal = 0;
    bool key = false;  // tRNS colour key (grey or RGB)
    uint16_t keyv[3] = {};
    std::vector<uint8_t> cur, prev, rgba;
    size_t rowpos = 0;
    int y = 0;
    std::unique_ptr<Inflate> z;
    uint8_t zhead[2];
    int zgot = 0;  // zlib header bytes seen

    bool fail(std::string why) {
        if (st != St::Fail) err = std::move(why);
        st = St::Fail;
        return false;
    }
    bool is(const char* t) const { return memcmp(type, t, 4) == 0; }

    bool ihdr() {
        if (small.size() != 13 || w) return fail("bad IHDR");
        const uint8_t* p = small.data();
        const uint32_t W = be32(p), H = be32(p + 4);
        depth = p[8];
        ctype = p[9];
        if (!W || !H || W > 16384 || H > 16384) return fail("size " + std::to_string(W) + "x" + std::to_string(H));
        if (p[10] || p[11]) return fail("unknown compression or filter method");
        if (p[12]) return fail("interlaced PNG (not supported)");
        const bool ok = (ctype == 0 && (depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16)) ||
                        (ctype == 3 && (depth == 1 || depth == 2 || depth == 4 || depth == 8)) ||
                        ((ctype == 2 || ctype == 4 || ctype == 6) && (depth == 8 || depth == 16));
        if (!ok) return fail("colour type " + std::to_string(ctype) + ", depth " + std::to_string(depth));
        w = (int)W;
        h = (int)H;
        const int channels = ctype == 2 ? 3 : ctype == 4 ? 2 : ctype == 6 ? 4 : 1;
        const int bits = channels * depth;
        bpp = std::max(1, bits / 8);
        stride = ((size_t)w * bits + 7) / 8;
        cur.assign(stride + 1, 0);
        prev.assign(stride + 1, 0);
        rgba.assign((size_t)w * 4, 0);
        z.reset(new Inflate([this](const uint8_t* d, size_t n) { bytes(d, n); }));
        if (header && !header(w, h)) return fail("stopped");
        return true;
    }
    void plte() {
        npal = (int)std::min<size_t>(256, small.size() / 3);
        for (int i = 0; i < npal; i++) {
            pal[i][0] = small[i * 3];
            pal[i][1] = small[i * 3 + 1];
            pal[i][2] = small[i * 3 + 2];
            pal[i][3] = 255;
        }
    }
    void trns() {
        const uint8_t* p = small.data();
        if (ctype == 3) {
            for (size_t i = 0; i < small.size() && i < 256; i++) pal[i][3] = p[i];
        } else if (ctype == 0 && small.size() >= 2) {
            key = true;
            keyv[0] = be16(p);
        } else if (ctype == 2 && small.size() >= 6) {
            key = true;
            for (int i = 0; i < 3; i++) keyv[i] = be16(p + 2 * i);
        }
    }

    bool chunk_end() {
        if (is("IHDR")) return ihdr();
        if (is("PLTE")) plte();
        else if (is("tRNS")) trns();
        return true;
    }

    bool idat(const uint8_t* d, size_t n) {
        if (!z) return fail("IDAT before IHDR");
        while (n && zgot < 2) {
            zhead[zgot++] = *d++;
            n--;
            if (zgot == 2 && ((zhead[0] & 0x0F) != 8 || (zhead[0] * 256 + zhead[1]) % 31 || (zhead[1] & 0x20)))
                return fail("bad zlib header");
        }
        while (n && !z->done()) {
            const size_t k = std::min(n, SLICE);
            z->push(d, k);
            d += k;
            n -= k;
            if (z->failed()) return fail(std::string("deflate: ") + z->why());
        }
        return st != St::Fail;
    }

    // Decompressed bytes: filter byte + stride per row.
    void bytes(const uint8_t* d, size_t n) {
        while (n && y < h && st != St::Fail) {
            const size_t k = std::min(n, stride + 1 - rowpos);
            memcpy(cur.data() + rowpos, d, k);
            rowpos += k;
            d += k;
            n -= k;
            if (rowpos == stride + 1) {
                rowpos = 0;
                emit_row();
            }
        }
    }

    static uint8_t paeth(int a, int b, int c) {
        const int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
        return (uint8_t)(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
    }

    void emit_row() {
        uint8_t* c = cur.data() + 1;
        const uint8_t* p = prev.data() + 1;
        const size_t n = stride;
        const size_t b = (size_t)bpp;
        switch (cur[0]) {
            case 0: break;
            case 1: for (size_t i = b; i < n; i++) c[i] = (uint8_t)(c[i] + c[i - b]); break;
            case 2: for (size_t i = 0; i < n; i++) c[i] = (uint8_t)(c[i] + p[i]); break;
            case 3:
                for (size_t i = 0; i < n; i++) c[i] = (uint8_t)(c[i] + (((i >= b ? c[i - b] : 0) + p[i]) >> 1));
                break;
            case 4:
                for (size_t i = 0; i < n; i++)
                    c[i] = (uint8_t)(c[i] + paeth(i >= b ? c[i - b] : 0, p[i], i >= b ? p[i - b] : 0));
                break;
            default: fail("bad filter " + std::to_string(cur[0])); return;
        }
        convert(c);
        if (row) row(y, rgba.data());
        y++;
        std::swap(cur, prev);
    }

    // Sample x of a row of 1, 2, 4 or 8-bit samples.
    int sample(const uint8_t* c, int x) const {
        if (depth == 8) return c[x];
        const size_t bit = (size_t)x * depth;
        return (c[bit >> 3] >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
    }

    void convert(const uint8_t* c) {
        uint8_t* o = rgba.data();
        const bool d16 = depth == 16;
        for (int x = 0; x < w; x++, o += 4) {
            switch (ctype) {
                case 0: {
                    const int v = d16 ? be16(c + 2 * x) : sample(c, x);
                    o[0] = o[1] = o[2] = (uint8_t)(d16 ? v >> 8 : depth == 8 ? v : v * 255 / ((1 << depth) - 1));
                    o[3] = key && v == keyv[0] ? 0 : 255;
                    break;
                }
                case 2: {
                    if (d16) {
                        const uint8_t* s = c + 6 * x;
                        o[0] = s[0], o[1] = s[2], o[2] = s[4];
                        o[3] = key && be16(s) == keyv[0] && be16(s + 2) == keyv[1] && be16(s + 4) == keyv[2] ? 0 : 255;
                    } else {
                        const uint8_t* s = c + 3 * x;
                        o[0] = s[0], o[1] = s[1], o[2] = s[2];
                        o[3] = key && s[0] == keyv[0] && s[1] == keyv[1] && s[2] == keyv[2] ? 0 : 255;
                    }
                    break;
                }
                case 3: {
                    const int i = sample(c, x);
                    if (i < npal) memcpy(o, pal[i], 4);
                    else o[0] = o[1] = o[2] = 0, o[3] = 255;
                    break;
                }
                case 4:
                    o[0] = o[1] = o[2] = d16 ? c[4 * x] : c[2 * x];
                    o[3] = d16 ? c[4 * x + 2] : c[2 * x + 1];
                    break;
                default:  // 6
                    if (d16) o[0] = c[8 * x], o[1] = c[8 * x + 2], o[2] = c[8 * x + 4], o[3] = c[8 * x + 6];
                    else memcpy(o, c + 4 * x, 4);
                    break;
            }
        }
    }
};

Stream::Stream(HeaderFn header, RowFn row) : d_(new Impl) {
    d_->header = std::move(header);
    d_->row = std::move(row);
}

Stream::~Stream() = default;

bool Stream::is_png(const uint8_t* data, size_t len) { return len >= 8 && memcmp(data, SIG, 8) == 0; }

const std::string& Stream::error() const { return d_->err; }

bool Stream::feed(const uint8_t* data, size_t len) {
    Impl& s = *d_;
    using St = Impl::St;
    while (len && s.st != St::Fail && s.st != St::End) {
        switch (s.st) {
            case St::Sig:
            case St::Head:
            case St::Crc: {
                const size_t want = s.st == St::Crc ? 4 : 8;
                const size_t k = std::min(len, want - s.got);
                memcpy(s.head + s.got, data, k);
                s.got += k;
                data += k;
                len -= k;
                if (s.got < want) break;
                s.got = 0;
                if (s.st == St::Sig) {
                    if (memcmp(s.head, SIG, 8)) return s.fail("not a PNG");
                    s.st = St::Head;
                } else if (s.st == St::Head) {
                    s.left = be32(s.head);
                    memcpy(s.type, s.head + 4, 4);
                    if (s.left > 0x7FFFFFFF) return s.fail("bad chunk length");
                    s.small.clear();
                    if (s.is("IEND")) {
                        if (s.z) s.z->end();
                        s.st = St::End;
                    } else {
                        s.st = s.left ? St::Data : St::Crc;
                        if (!s.left && !s.chunk_end()) return false;
                    }
                } else {
                    s.st = St::Head;  // the CRC isn't checked: the download is over TLS
                }
                break;
            }
            case St::Data: {
                const size_t k = std::min<size_t>(len, s.left);
                if (s.is("IDAT")) {
                    if (!s.idat(data, k)) return false;
                } else if (s.is("IHDR") || s.is("PLTE") || s.is("tRNS")) {
                    if (s.small.size() + k > 1024) return s.fail("chunk too large");
                    s.small.insert(s.small.end(), data, data + k);
                }
                data += k;
                len -= k;
                s.left -= (uint32_t)k;
                if (!s.left) {
                    if (!s.chunk_end()) return false;
                    s.st = St::Crc;
                }
                break;
            }
            default:
                break;
        }
    }
    return s.st != St::Fail;
}

bool Stream::finish() {
    Impl& s = *d_;
    if (s.st == Impl::St::Fail) return false;
    if (s.z) s.z->end();
    if (s.z && s.z->failed()) return s.fail(std::string("deflate: ") + s.z->why());
    if (!s.w) return s.fail("no IHDR");
    if (s.y < s.h) return s.fail("ends after " + std::to_string(s.y) + " of " + std::to_string(s.h) + " rows");
    return true;
}

}  // namespace png
