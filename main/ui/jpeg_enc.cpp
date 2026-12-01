// A small baseline JPEG encoder (jpeg_enc.h): RGB565 -> YCbCr 4:2:0 -> 8x8 DCT -> quantization -> Huffman, with the
// example tables of ITU-T T.81 Annex K. Written for the bots' pictures (photos.cpp); not tuned for speed (a 224 px
// picture is ~1200 blocks).

#include "jpeg_enc.h"

#include <math.h>
#include <string.h>

#include <algorithm>

namespace jpeg {
namespace {

const uint8_t ZIGZAG[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                            41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                            30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

const uint8_t Q_LUMA[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                            14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                            18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                            49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
const uint8_t Q_CHROMA[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
                              99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                              99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

const uint8_t DC_LUMA_BITS[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
const uint8_t DC_CHROMA_BITS[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
const uint8_t DC_VALS[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const uint8_t AC_LUMA_BITS[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
const uint8_t AC_LUMA_VALS[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14,
    0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09,
    0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65,
    0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9,
    0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca,
    0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea,
    0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
const uint8_t AC_CHROMA_BITS[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
const uint8_t AC_CHROMA_VALS[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32,
    0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16,
    0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39,
    0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64,
    0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86,
    0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8,
    0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9,
    0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

// A Huffman table as codes and lengths, by symbol.
struct Huff {
    uint16_t code[256];
    uint8_t len[256];
    void build(const uint8_t bits[16], const uint8_t* vals) {
        memset(len, 0, sizeof len);
        uint16_t c = 0;
        int k = 0;
        for (int l = 1; l <= 16; l++) {
            for (int i = 0; i < bits[l - 1]; i++, k++) {
                code[vals[k]] = c++;
                len[vals[k]] = (uint8_t)l;
            }
            c <<= 1;
        }
    }
};

struct Bits {
    std::string* out;
    uint32_t acc = 0;
    int n = 0;
    void put(uint32_t v, int l) {
        acc = (acc << l) | (v & ((1u << l) - 1));
        n += l;
        while (n >= 8) {
            const uint8_t b = (uint8_t)(acc >> (n - 8));
            out->push_back((char)b);
            if (b == 0xFF) out->push_back(0);  // byte stuffing
            n -= 8;
        }
    }
    void flush() {
        if (n > 0) put(0x7F, 8 - n);  // pad with ones
        acc = 0;
        n = 0;
    }
};

void u16(std::string* o, int v) {
    o->push_back((char)(v >> 8));
    o->push_back((char)(v & 0xFF));
}

void quant_table(const uint8_t base[64], int quality, uint8_t out[64]) {
    quality = std::clamp(quality, 1, 100);
    const int s = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    for (int i = 0; i < 64; i++) out[i] = (uint8_t)std::clamp((base[i] * s + 50) / 100, 1, 255);
}

float COS[8][8];  // COS[x][u] = C(u)/2 * cos((2x+1) u pi / 16)

void init_cos() {
    static bool done = false;
    if (done) return;
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            COS[x][u] = (u == 0 ? 0.70710678f : 1.0f) * 0.5f * cosf((2 * x + 1) * u * 3.14159265f / 16.0f);
    done = true;
}

// One 8x8 block (values -128..127, natural order) to quantized coefficients, natural order.
void dct_quant(const float in[64], const uint8_t q[64], int out[64]) {
    float tmp[64];
    for (int y = 0; y < 8; y++)
        for (int u = 0; u < 8; u++) {
            float s = 0;
            for (int x = 0; x < 8; x++) s += in[y * 8 + x] * COS[x][u];
            tmp[y * 8 + u] = s;
        }
    for (int u = 0; u < 8; u++)
        for (int v = 0; v < 8; v++) {
            float s = 0;
            for (int y = 0; y < 8; y++) s += tmp[y * 8 + u] * COS[y][v];
            out[v * 8 + u] = (int)lroundf(s / q[v * 8 + u]);
        }
}

int category(int v) {
    v = v < 0 ? -v : v;
    int c = 0;
    while (v) {
        c++;
        v >>= 1;
    }
    return c;
}

void encode_block(Bits& b, const int coef[64], int* pred, const Huff& dc, const Huff& ac) {
    const int diff = coef[0] - *pred;
    *pred = coef[0];
    int c = category(diff);
    b.put(dc.code[c], dc.len[c]);
    if (c) b.put(diff < 0 ? diff + (1 << c) - 1 : diff, c);
    int run = 0;
    for (int k = 1; k < 64; k++) {
        const int v = coef[ZIGZAG[k]];
        if (!v) {
            run++;
            continue;
        }
        while (run >= 16) {
            b.put(ac.code[0xF0], ac.len[0xF0]);
            run -= 16;
        }
        c = category(v);
        const int sym = (run << 4) | c;
        b.put(ac.code[sym], ac.len[sym]);
        b.put(v < 0 ? v + (1 << c) - 1 : v, c);
        run = 0;
    }
    if (run) b.put(ac.code[0x00], ac.len[0x00]);  // end of block
}

void dht(std::string* o, int cls_id, const uint8_t bits[16], const uint8_t* vals) {
    int n = 0;
    for (int i = 0; i < 16; i++) n += bits[i];
    o->push_back((char)cls_id);
    o->append((const char*)bits, 16);
    o->append((const char*)vals, n);
}

}  // namespace

bool encode_rgb565(const uint16_t* px, int w, int h, int quality, std::string* out) {
    if (!px || w <= 0 || h <= 0 || w > 65535 || h > 65535) return false;
    init_cos();
    uint8_t ql[64], qc[64];
    quant_table(Q_LUMA, quality, ql);
    quant_table(Q_CHROMA, quality, qc);
    static Huff hdl, hdc, hal, hac;
    static bool built = false;
    if (!built) {
        hdl.build(DC_LUMA_BITS, DC_VALS);
        hdc.build(DC_CHROMA_BITS, DC_VALS);
        hal.build(AC_LUMA_BITS, AC_LUMA_VALS);
        hac.build(AC_CHROMA_BITS, AC_CHROMA_VALS);
        built = true;
    }
    out->clear();
    out->reserve((size_t)w * h / 4);
    // SOI, APP0 (JFIF 1.1, no thumbnail)
    out->append("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00", 20);
    // DQT: both tables, zigzag order
    out->append("\xFF\xDB", 2);
    u16(out, 2 + 2 * 65);
    out->push_back(0x00);
    for (int k = 0; k < 64; k++) out->push_back((char)ql[ZIGZAG[k]]);
    out->push_back(0x01);
    for (int k = 0; k < 64; k++) out->push_back((char)qc[ZIGZAG[k]]);
    // SOF0: 8 bits, h x w, Y 2x2 with table 0, Cb and Cr 1x1 with table 1
    out->append("\xFF\xC0", 2);
    u16(out, 17);
    out->push_back(8);
    u16(out, h);
    u16(out, w);
    out->append("\x03\x01\x22\x00\x02\x11\x01\x03\x11\x01", 10);
    // DHT: the four standard tables
    std::string t;
    dht(&t, 0x00, DC_LUMA_BITS, DC_VALS);
    dht(&t, 0x10, AC_LUMA_BITS, AC_LUMA_VALS);
    dht(&t, 0x01, DC_CHROMA_BITS, DC_VALS);
    dht(&t, 0x11, AC_CHROMA_BITS, AC_CHROMA_VALS);
    out->append("\xFF\xC4", 2);
    u16(out, 2 + (int)t.size());
    out->append(t);
    // SOS
    out->append("\xFF\xDA\x00\x0C\x03\x01\x00\x02\x11\x03\x11\x00\x3F\x00", 14);

    auto rgb = [&](int x, int y, float* r, float* g, float* b) {
        x = std::min(x, w - 1);
        y = std::min(y, h - 1);
        const uint16_t v = px[(size_t)y * w + x];
        const int R = (v >> 11) & 0x1F, G = (v >> 5) & 0x3F, B = v & 0x1F;
        *r = (float)((R << 3) | (R >> 2));
        *g = (float)((G << 2) | (G >> 4));
        *b = (float)((B << 3) | (B >> 2));
    };
    Bits bits{out};
    int py = 0, pcb = 0, pcr = 0;
    float blk[64];
    int coef[64];
    for (int my = 0; my < h; my += 16) {
        for (int mx = 0; mx < w; mx += 16) {
            float cb[64] = {0}, cr[64] = {0};
            for (int by = 0; by < 2; by++) {
                for (int bx = 0; bx < 2; bx++) {
                    for (int y = 0; y < 8; y++) {
                        for (int x = 0; x < 8; x++) {
                            float r, g, b;
                            const int X = mx + bx * 8 + x, Y = my + by * 8 + y;
                            rgb(X, Y, &r, &g, &b);
                            blk[y * 8 + x] = 0.299f * r + 0.587f * g + 0.114f * b - 128.0f;
                            const int ci = ((by * 8 + y) / 2) * 8 + (bx * 8 + x) / 2;
                            cb[ci] += (-0.168736f * r - 0.331264f * g + 0.5f * b) * 0.25f;
                            cr[ci] += (0.5f * r - 0.418688f * g - 0.081312f * b) * 0.25f;
                        }
                    }
                    dct_quant(blk, ql, coef);
                    encode_block(bits, coef, &py, hdl, hal);
                }
            }
            dct_quant(cb, qc, coef);  // already centered: chroma is about 0 for grey (the +128 cancels the -128)
            encode_block(bits, coef, &pcb, hdc, hac);
            dct_quant(cr, qc, coef);
            encode_block(bits, coef, &pcr, hdc, hac);
        }
    }
    bits.flush();
    out->append("\xFF\xD9", 2);
    return true;
}

}  // namespace jpeg
