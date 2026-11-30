#pragma once

// A PNG decoder that takes the file in pieces as it downloads and hands out its pixels a row at a time, so neither the
// file nor the full-size image is ever held: a 1024 px PNG of 2 MB decodes in about 50 KB (the 32 KB DEFLATE window,
// two rows, some input). Every colour type and bit depth; not interlaced (Adam7) pictures. No dependencies, so it
// builds and is tested on the PC as well (tools/pngtest).

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace png {

class Stream {
public:
    // header(w, h): once the size is known; false to stop. row(y, rgba): row y, w pixels of 8-bit R G B A.
    using HeaderFn = std::function<bool(int w, int h)>;
    using RowFn = std::function<void(int y, const uint8_t* rgba)>;

    Stream(HeaderFn header, RowFn row);
    ~Stream();

    // The next bytes of the file. False once it failed (error() says why) or stopped: feed no more.
    bool feed(const uint8_t* data, size_t len);
    // After the last bytes: true if every row came out.
    bool finish();
    const std::string& error() const;

    // "\x89PNG\r\n\x1a\n" at the start: the bytes are a PNG file.
    static bool is_png(const uint8_t* data, size_t len);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace png
