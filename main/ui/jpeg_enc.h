#pragma once

// A small baseline JPEG encoder (JFIF, 8-bit, YCbCr 4:2:0, the standard tables of ITU-T T.81 Annex K), for saving the
// bots' pictures compressed (photos.cpp): a 224 px avatar is ~98 KB as RGB565 and ~10-20 KB as JPEG. What it writes,
// the puck's TJpgDec reads (baseline, Huffman, 2x2 luma sampling).

#include <stdint.h>

#include <string>

namespace jpeg {

// RGB565 pixels (native byte order, w x h, row by row) as a JPEG at quality 1-100 (85: indistinguishable on the round
// screen). False only for an empty image.
bool encode_rgb565(const uint16_t* px, int w, int h, int quality, std::string* out);

}  // namespace jpeg
