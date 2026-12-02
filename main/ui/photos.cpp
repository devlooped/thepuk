#include "photos.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#include <dirent.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "httpc.h"
#include "jpeg_enc.h"
#include "png_stream.h"
#include "src/libs/tjpgd/tjpgd.h"

namespace photos {

bool open_storage(const std::string& dir, std::string* out_dir);
bool storage_has_room(size_t bytes);
void erase_storage(const std::string& dir);

namespace {

const char* TAG = "photos";
// A JPEG is decoded from memory, so its download is held whole (the app's are ~200 KB); a PNG decodes as it
// downloads (png_stream.h), at any size: Grok Bot serves 1024 px PNGs of 1-2 MB.
constexpr size_t MAX_JPEG = 4 * 1024 * 1024;
// Saved pictures are JPEG (format 3): ~10-20 KB at IMG_SIZE instead of ~98 KB of RGB565, so the 448 KB "photos"
// partition keeps about 25. Quality 85 looks the same on the round screen.
constexpr int JPEG_QUALITY = 85;
constexpr size_t MAX_SAVED_JPEG = 256 * 1024;

struct Entry {
    std::string key;  // version (or url when the server gives none): a different one means a new picture
    lv_image_dsc_t* img = nullptr;
};
std::map<std::string, Entry> s_cache;  // by agentId; LVGL lock
constexpr const char* LOCAL = "\x01local";  // key of a picture from put(): syncs leave it alone

std::string key_of(const Want& w) { return w.version.empty() ? w.url : w.version; }
bool is_upload(const std::string& key) { return key.compare(0, strlen(UPLOAD_KEY), UPLOAD_KEY) == 0; }

uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) { return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)); }

size_t image_bytes(int n) { return (size_t)n * n * 3; }

// A round n x n RGB565A8 image (LVGL's layout: n*n RGB565 pixels, then n*n alpha bytes), the pixels left to fill, the
// alpha a circle with a 1 px soft edge. 147 KB at IMG_SIZE (ARGB8888 took 196); the screen is 16-bit anyway.
lv_image_dsc_t* new_image(int n) {
    const size_t px = (size_t)n * n;
    uint8_t* data = (uint8_t*)heap_caps_malloc(image_bytes(n), MALLOC_CAP_SPIRAM);
    if (!data) return nullptr;
    auto* d = (lv_image_dsc_t*)calloc(1, sizeof(lv_image_dsc_t));
    if (!d) {
        heap_caps_free(data);
        return nullptr;
    }
    uint8_t* alpha = data + px * 2;
    const float rad = n / 2.0f;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            const float dx = x + 0.5f - rad, dy = y + 0.5f - rad;
            const float a = std::clamp(rad - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
            alpha[(size_t)y * n + x] = (uint8_t)(a * 255.0f + 0.5f);
        }
    }
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565A8;
    d->header.w = n;
    d->header.h = n;
    d->header.stride = n * 2;  // of the RGB565 plane
    d->data_size = (uint32_t)image_bytes(n);
    d->data = data;
    return d;
}

uint16_t* pixels(const lv_image_dsc_t* img) { return (uint16_t*)img->data; }

// ---- saved pictures --------------------------------------------------------------------------------------------
// One file per bot and kind, named by a hash of its agent id: <hash>.px for its service's picture, <hash>.up for one
// uploaded on the setup page. "GPPH", u8 format 3, u16 size, u16 agent id length, u16 key length, u16 owner length,
// the id, the key, the owner (the assistant whose bot it is, provider.h id), then the image's colour plane as a JPEG
// of size x size (jpeg_enc.h), to the end of the file. The round alpha is made again on load. Format 2 had the same
// header and the size x size RGB565 pixels (little endian) raw: those are read at boot and saved again as JPEG, in
// place. Format 1 (before owners and uploads) had no owner, and was named by the id's first 16 letters and digits:
// those are read once, at boot, and saved again by the first sync that wants them. On the puck they live in the
// "photos" SPIFFS partition (448 KB, about 25 pictures; more on a puck still on an older table).

std::string s_dir;  // "" = nothing is saved

// What's saved, so the setup page's polls and each sync don't open every file: path -> what its header says.
struct Saved {
    std::string agent_id, key, owner;
};
std::map<std::string, Saved> s_saved;
std::mutex s_saved_mu;

constexpr const char* SERVICE = ".px";
constexpr const char* UPLOADED = ".up";

std::string file_for(const std::string& agent_id, const char* ext) {
    uint64_t h = 1469598103934665603ull;  // FNV-1a: two agents whose ids start alike still get files of their own
    for (unsigned char c : agent_id) h = (h ^ c) * 1099511628211ull;
    char n[20];
    snprintf(n, sizeof n, "%016llx", (unsigned long long)h);
    return s_dir + "/" + n + ext;
}

bool ends_with(const std::string& s, const char* tail) {
    const size_t n = strlen(tail);
    return s.size() > n && s.compare(s.size() - n, n, tail) == 0;
}

void put_u16(std::string& s, uint16_t v) {
    s += (char)(v & 0xFF);
    s += (char)(v >> 8);
}
uint16_t get_u16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }

bool room_for(size_t bytes) { return storage_has_room(bytes); }

void forget_file(const std::string& path) {
    remove(path.c_str());
    std::lock_guard<std::mutex> l(s_saved_mu);
    s_saved.erase(path);
}

bool save(const std::string& path, const Saved& what, const lv_image_dsc_t* img) {
    if (s_dir.empty() || !img) return false;
    const int n = (int)img->header.w;
    std::string jpg;
    if (!jpeg::encode_rgb565(pixels(img), n, n, JPEG_QUALITY, &jpg)) return false;
    std::string head = "GPPH";
    head += (char)3;
    put_u16(head, (uint16_t)n);
    put_u16(head, (uint16_t)what.agent_id.size());
    put_u16(head, (uint16_t)what.key.size());
    put_u16(head, (uint16_t)what.owner.size());
    head += what.agent_id;
    head += what.key;
    head += what.owner;
    forget_file(path);  // the old picture's space counts as free
    if (!room_for(head.size() + jpg.size())) {
        ESP_LOGW(TAG, "%s: no room to save the picture", what.agent_id.c_str());
        return false;
    }
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok =
        fwrite(head.data(), 1, head.size(), f) == head.size() && fwrite(jpg.data(), 1, jpg.size(), f) == jpg.size();
    fclose(f);
    if (!ok) {
        remove(path.c_str());
        ESP_LOGW(TAG, "%s: saving the picture failed", what.agent_id.c_str());
        return false;
    }
    ESP_LOGI(TAG, "%s: picture saved (%u KB)", what.agent_id.c_str(), (unsigned)((jpg.size() + 1023) / 1024));
    std::lock_guard<std::mutex> l(s_saved_mu);
    s_saved[path] = what;
    return true;
}

lv_image_dsc_t* decode_jpeg(const std::string& bytes, int size);

// Reads a saved picture's header: false if the file isn't one. *n: its size; *format: 1, 2 or 3.
bool read_header(FILE* f, int* n, Saved* s, int* format) {
    uint8_t h[13];
    if (fread(h, 1, 11, f) != 11 || memcmp(h, "GPPH", 4) || h[4] < 1 || h[4] > 3) return false;
    *format = h[4];
    if (*format >= 2 && fread(h + 11, 1, 2, f) != 2) return false;
    *n = get_u16(h + 5);
    const int il = get_u16(h + 7), kl = get_u16(h + 9), ol = *format >= 2 ? get_u16(h + 11) : 0;
    if (*n <= 0 || *n > 1024 || il > 256 || kl > 4096 || ol > 64) return false;
    s->agent_id.assign(il, '\0');
    s->key.assign(kl, '\0');
    s->owner.assign(ol, '\0');
    return fread(&s->agent_id[0], 1, il, f) == (size_t)il && fread(&s->key[0], 1, kl, f) == (size_t)kl &&
           fread(&s->owner[0], 1, ol, f) == (size_t)ol;
}

enum class Load { Ok, NotPicture, NoMemory };

// Reads one saved picture: its header into *s, and its pixels into *img when img is given.
Load load_file(const std::string& path, Saved* s, lv_image_dsc_t** img, int* format = nullptr) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return Load::NotPicture;
    int n = 0, fmt = 0;
    Load r = Load::NotPicture;
    if (read_header(f, &n, s, &fmt)) {
        if (format) *format = fmt;
        if (!img) {
            r = Load::Ok;
        } else if (fmt == 3) {
            // The rest of the file is the JPEG.
            std::string jpg;
            char buf[1024];
            size_t got;
            while ((got = fread(buf, 1, sizeof buf, f)) > 0 && jpg.size() <= MAX_SAVED_JPEG) jpg.append(buf, got);
            lv_image_dsc_t* im = jpg.size() <= MAX_SAVED_JPEG ? decode_jpeg(jpg, n) : nullptr;
            if (im && (int)im->header.w == n) {
                *img = im;
                r = Load::Ok;
            } else {
                if (im) free_image(im);
                r = im ? Load::NotPicture : (jpg.empty() ? Load::NotPicture : Load::NoMemory);
            }
        } else if (lv_image_dsc_t* im = new_image(n); !im) {
            r = Load::NoMemory;
        } else if (fread((void*)im->data, 1, (size_t)n * n * 2, f) == (size_t)n * n * 2 && fgetc(f) == EOF) {
            *img = im;
            r = Load::Ok;
        } else {
            free_image(im);
        }
    }
    fclose(f);
    return r;
}

// The bot's saved picture at path if it's that bot's, with that key ("" = any key), else nullptr.
lv_image_dsc_t* load_saved(const std::string& path, const std::string& agent_id, const std::string& key) {
    if (s_dir.empty()) return nullptr;
    {
        std::lock_guard<std::mutex> l(s_saved_mu);
        auto it = s_saved.find(path);
        if (it == s_saved.end() || it->second.agent_id != agent_id || (!key.empty() && it->second.key != key))
            return nullptr;
    }
    Saved s;
    lv_image_dsc_t* img = nullptr;
    return load_file(path, &s, &img) == Load::Ok && s.agent_id == agent_id ? img : nullptr;
}

bool has_upload(const std::string& agent_id) {
    if (s_dir.empty()) return false;
    std::lock_guard<std::mutex> l(s_saved_mu);
    return s_saved.count(file_for(agent_id, UPLOADED)) > 0;
}

// Removes the owner's saved pictures its bots no longer have, and the uploads of its bots that are gone.
void forget_others(const std::string& owner, const std::vector<Want>& wanted) {
    if (s_dir.empty()) return;
    std::set<std::string> keep, bots;
    for (const auto& w : wanted) {
        bots.insert(w.agent_id);
        if (!w.url.empty()) keep.insert(file_for(w.agent_id, SERVICE));
    }
    std::vector<std::string> gone;
    {
        std::lock_guard<std::mutex> l(s_saved_mu);
        for (const auto& [path, s] : s_saved) {
            if (s.owner != owner) continue;  // another assistant's
            if (ends_with(path, UPLOADED) ? !bots.count(s.agent_id) : !keep.count(path)) gone.push_back(path);
        }
    }
    for (const auto& path : gone) {
        ESP_LOGI(TAG, "%s: saved picture deleted", path.c_str());
        forget_file(path);
    }
}

// ---- decoding ----------------------------------------------------------------------------------------------------

// Area average of the centre square crop (side s at ox, oy) into a round n x n image, BAND rows of cells at a time:
// a PNG's rows come in order, and a JPEG's MCU rows (16 pixels high at most) too. 112 KB at IMG_SIZE; the whole grid
// took 784.
struct Acc {
    static constexpr int BAND = 32;
    int n = 0, s = 0, ox = 0, oy = 0, base = 0;  // base: the first row of cells still open
    uint32_t* sum = nullptr;                      // BAND x n cells of r, g, b, count
    lv_image_dsc_t* img = nullptr;

    bool init(int w, int h, int size) {
        s = std::min(w, h);
        n = std::min(size, s);  // never upscale here: drawing scales it anyway
        ox = (w - s) / 2;
        oy = (h - s) / 2;
        if (n <= 0) return false;
        sum = (uint32_t*)heap_caps_calloc((size_t)BAND * n * 4, sizeof(uint32_t), MALLOC_CAP_SPIRAM);
        img = new_image(n);
        return sum && img;
    }
    void add(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
        x -= ox;
        y -= oy;
        if (x < 0 || y < 0 || x >= s || y >= s) return;
        const int cy = y * n / s;
        if (cy < base) return;
        while (cy >= base + BAND) close_row();
        uint32_t* c = sum + ((size_t)(cy % BAND) * n + (x * n / s)) * 4;
        c[0] += r;
        c[1] += g;
        c[2] += b;
        c[3]++;
    }
    void close_row() {
        uint32_t* row = sum + (size_t)(base % BAND) * n * 4;
        uint16_t* px = pixels(img) + (size_t)base * n;
        for (int x = 0; x < n; x++) {
            const uint32_t* c = row + x * 4;
            const uint32_t k = std::max<uint32_t>(1, c[3]);
            px[x] = rgb565((uint8_t)(c[0] / k), (uint8_t)(c[1] / k), (uint8_t)(c[2] / k));
        }
        memset(row, 0, (size_t)n * 4 * sizeof(uint32_t));
        base++;
    }
    lv_image_dsc_t* finish() {
        while (base < n) close_row();
        lv_image_dsc_t* out = img;
        img = nullptr;
        return out;
    }
    ~Acc() {
        heap_caps_free(sum);
        free_image(img);
    }
};

struct JpegIn {
    const uint8_t* data;
    size_t len, pos;
    Acc* acc;
};

size_t jpeg_in(JDEC* jd, uint8_t* buf, size_t n) {
    auto* in = (JpegIn*)jd->device;
    n = std::min(n, in->len - in->pos);
    if (buf) memcpy(buf, in->data + in->pos, n);
    in->pos += n;
    return n;
}

int jpeg_out(JDEC* jd, void* bitmap, JRECT* r) {
    auto* in = (JpegIn*)jd->device;
    const uint8_t* p = (const uint8_t*)bitmap;  // 3 bytes a pixel, B G R in LVGL's copy of TJpgDec (JD_FORMAT 0)
    for (int y = r->top; y <= r->bottom; y++)
        for (int x = r->left; x <= r->right; x++, p += 3) in->acc->add(x, y, p[2], p[1], p[0]);
    return 1;
}

lv_image_dsc_t* decode_jpeg(const std::string& bytes, int size) {
    constexpr size_t POOL = 8192;
    void* pool = malloc(POOL);
    if (!pool) return nullptr;
    Acc acc;
    JpegIn in{(const uint8_t*)bytes.data(), bytes.size(), 0, &acc};
    JDEC jd;
    lv_image_dsc_t* out = nullptr;
    JRESULT rc = jd_prepare(&jd, jpeg_in, pool, POOL, &in);
    if (rc == JDR_OK && acc.init(jd.width, jd.height, size)) {
        rc = jd_decomp(&jd, jpeg_out, 0);
        if (rc == JDR_OK) out = acc.finish();
    }
    if (rc != JDR_OK) ESP_LOGW(TAG, "jpeg: error %d", (int)rc);  // 8 = progressive, not supported
    free(pool);
    return out;
}

// Takes a picture's bytes as they arrive and makes the round image: a PNG row by row as it comes, a JPEG once it's
// all in. what: names it in the log.
class Decoder {
public:
    Decoder(int size, std::string what) : size_(size), what_(std::move(what)) {}

    // False when it can't go on (not a picture, broken, no memory): feed no more. length: Content-Length, or -1.
    bool feed(const char* d, size_t n, long long length = -1) {
        if (kind_ == Kind::Unknown) {
            const size_t k = std::min(n, (size_t)8 - head_.size());
            head_.append(d, k);
            d += k;
            n -= k;
            if (head_.size() < 8) return true;
            if (!start() || !push(head_.data(), head_.size(), length)) return false;
        }
        return push(d, n, length);
    }

    lv_image_dsc_t* finish() {
        if (kind_ == Kind::Unknown && (!start() || !push(head_.data(), head_.size(), -1))) return nullptr;
        if (kind_ == Kind::Jpeg) return decode_jpeg(jpeg_, size_);
        if (kind_ != Kind::Png) return nullptr;
        if (!png_->finish()) {
            ESP_LOGW(TAG, "%s: png: %s", what_.c_str(), png_->error().c_str());
            return nullptr;
        }
        return acc_->finish();
    }

private:
    enum class Kind { Unknown, Png, Jpeg, Bad };

    bool start() {
        const auto* h = (const uint8_t*)head_.data();
        if (png::Stream::is_png(h, head_.size())) {
            kind_ = Kind::Png;
            acc_.reset(new Acc);
            png_.reset(new png::Stream(
                [this](int w, int h) {
                    w_ = w;
                    if (acc_->init(w, h, size_)) return true;
                    ESP_LOGW(TAG, "%s: no memory for a %d px picture", what_.c_str(), std::min(size_, std::min(w, h)));
                    return false;
                },
                [this](int y, const uint8_t* rgba) {
                    for (int x = 0; x < w_; x++, rgba += 4) {
                        const unsigned a = rgba[3];  // over the black screen
                        acc_->add(x, y, (uint8_t)(rgba[0] * a / 255), (uint8_t)(rgba[1] * a / 255),
                                  (uint8_t)(rgba[2] * a / 255));
                    }
                }));
            return true;
        }
        if (head_.size() >= 3 && h[0] == 0xFF && h[1] == 0xD8) {
            kind_ = Kind::Jpeg;
            return true;
        }
        ESP_LOGW(TAG, "%s: not a PNG or JPEG", what_.c_str());
        kind_ = Kind::Bad;
        return false;
    }

    bool push(const char* d, size_t n, long long length) {
        if (!n) return kind_ != Kind::Bad;
        if (kind_ == Kind::Png && !png_->feed((const uint8_t*)d, n)) {
            if (png_->error() != "stopped") ESP_LOGW(TAG, "%s: png: %s", what_.c_str(), png_->error().c_str());
            kind_ = Kind::Bad;
        } else if (kind_ == Kind::Jpeg && !httpc::append(&jpeg_, d, n, MAX_JPEG, length, what_)) {
            kind_ = Kind::Bad;
        }
        return kind_ != Kind::Bad;
    }

    int size_, w_ = 0;  // w_: the PNG's width
    std::string what_;
    Kind kind_ = Kind::Unknown;
    std::string head_;  // the first 8 bytes, which say the format
    std::unique_ptr<Acc> acc_;
    std::unique_ptr<png::Stream> png_;
    std::string jpeg_;
};

std::map<std::string, Fetcher>& fetchers() {
    static std::map<std::string, Fetcher> m;
    return m;
}

lv_image_dsc_t* download(const Want& w) {
    const int64_t t0 = esp_timer_get_time();
    // A picture an assistant hands over itself (set_fetcher): its scheme names who.
    const size_t colon = w.url.find(':');
    if (colon != std::string::npos && w.url.compare(0, 4, "http") != 0) {
        auto f = fetchers().find(w.url.substr(0, colon));
        if (f == fetchers().end()) {
            ESP_LOGW(TAG, "%s: no one hands over %s pictures", w.agent_id.c_str(), w.url.substr(0, colon).c_str());
            return nullptr;
        }
        std::string bytes;
        if (!f->second(w.url, &bytes)) return nullptr;
        lv_image_dsc_t* img = decode(bytes, IMG_SIZE);
        if (img)
            ESP_LOGI(TAG, "%s: %u KB handed over -> %d px in %d ms", w.agent_id.c_str(), (unsigned)(bytes.size() / 1024),
                     (int)img->header.w, (int)((esp_timer_get_time() - t0) / 1000));
        return img;
    }
    httpc::Request req;
    req.url = w.url;
    httpc::Response resp;
    Decoder dec(IMG_SIZE, w.agent_id);
    size_t got = 0;
    bool stopped = false;  // by the decoder, which said why
    const int st = httpc::perform(req, &resp, [&](const char* d, size_t n) {
        if (resp.status != 200) return false;
        got += n;
        if (dec.feed(d, n, resp.length)) return true;
        stopped = true;
        return false;
    });
    if (resp.status != 200 || st != 200) {
        if (!stopped) ESP_LOGW(TAG, "%s: download failed (%d)", w.agent_id.c_str(), resp.status ? resp.status : st);
        return nullptr;
    }
    lv_image_dsc_t* img = dec.finish();
    if (img)
        ESP_LOGI(TAG, "%s: %u KB %s -> %d px in %d ms", w.agent_id.c_str(), (unsigned)(got / 1024),
                 resp.content_type.c_str(), (int)img->header.w, (int)((esp_timer_get_time() - t0) / 1000));
    return img;
}

}  // namespace

lv_image_dsc_t* decode(const std::string& bytes, int size) {
    Decoder dec(size, "picture");
    dec.feed(bytes.data(), bytes.size(), (long long)bytes.size());
    return dec.finish();
}

void free_image(lv_image_dsc_t* img) {
    if (!img) return;
    heap_caps_free((void*)img->data);
    free(img);
}

namespace {

// Puts img in memory as the bot's picture (the old one stays up until then). LVGL lock held.
void show(const std::string& agent_id, const std::string& key, lv_image_dsc_t* img) {
    auto it = s_cache.find(agent_id);
    if (it != s_cache.end()) free_image(it->second.img);
    s_cache[agent_id] = Entry{key, img};
    lv_obj_invalidate(lv_screen_active());
}

}  // namespace

void sync(const std::string& owner, const std::vector<Want>& wanted, bool shown_now) {
    // The pictures shown: the first MAX_SHOWN bots that have one (uploaded or from their service), in roster order.
    std::vector<const Want*> shown;
    int with_picture = 0;
    for (const auto& w : wanted) {
        if (w.url.empty() && !has_upload(w.agent_id)) continue;
        with_picture++;
        if ((int)shown.size() < MAX_SHOWN) shown.push_back(&w);
    }
    if (shown_now && with_picture > MAX_SHOWN)
        ESP_LOGW(TAG, "%d bots have a picture: the first %d show it, the others their shape (memory)", with_picture,
                 MAX_SHOWN);
    auto is_shown = [&](const std::string& id) {
        return std::any_of(shown.begin(), shown.end(), [&](const Want* w) { return w->agent_id == id; });
    };

    // First drop what isn't shown any more (another assistant's too: it isn't on the screen), so its memory is free
    // for the downloads.
    std::map<std::string, std::string> have;  // agentId -> key, of the pictures that stay
    if (shown_now) {
        board::LvLock lk;
        bool changed = false;
        for (auto it = s_cache.begin(); it != s_cache.end();) {
            if (it->second.key == LOCAL || is_shown(it->first)) {
                have[it->first] = it->second.key;
                ++it;
                continue;
            }
            ESP_LOGI(TAG, "%s: picture dropped", it->first.c_str());
            free_image(it->second.img);
            it = s_cache.erase(it);
            changed = true;
        }
        if (changed) lv_obj_invalidate(lv_screen_active());
    }
    forget_others(owner, wanted);  // files outside the lock: the screen doesn't wait on flash

    // Then each new or changed one: an upload from flash; a service's picture from flash if it was saved before (shown
    // again after others went), else downloaded. Not shown: only what isn't saved yet is downloaded, and saved.
    for (const Want& w : wanted) {
        if (!shown_now && w.url.empty()) continue;
        const bool on = shown_now && is_shown(w.agent_id);
        if (shown_now && !on) continue;
        auto h = have.find(w.agent_id);
        if (has_upload(w.agent_id)) {  // it wins over the service's picture, which isn't downloaded
            if (!on || (h != have.end() && (is_upload(h->second) || h->second == LOCAL))) continue;
            Saved s;
            lv_image_dsc_t* img = nullptr;
            if (load_file(file_for(w.agent_id, UPLOADED), &s, &img) != Load::Ok) continue;
            board::LvLock lk;
            show(w.agent_id, s.key, img);
            continue;
        }
        const std::string key = key_of(w), path = file_for(w.agent_id, SERVICE);
        const Saved what{w.agent_id, key, owner};
        if (h != have.end() && (h->second == key || h->second == LOCAL)) {
            // In memory already. Read from a format-1 file at boot: saved again, with its owner.
            bool saved;
            {
                std::lock_guard<std::mutex> l(s_saved_mu);
                saved = s_saved.count(path) > 0;
            }
            if (!saved && h->second == key) {
                board::LvLock lk;
                auto it = s_cache.find(w.agent_id);
                if (it != s_cache.end()) save(path, what, it->second.img);  // a flash write under the lock: once
            }
            continue;
        }
        lv_image_dsc_t* img = load_saved(path, w.agent_id, key);
        if (img && !on) {  // saved already, and not for the screen
            free_image(img);
            continue;
        }
        if (!img) {
            img = download(w);
            save(path, what, img);
        }
        if (!img) continue;
        if (!on) {
            free_image(img);
            continue;
        }
        board::LvLock lk;
        show(w.agent_id, key, img);
    }

    size_t n = 0, bytes = 0;
    {
        board::LvLock lk;
        for (const auto& [id, e] : s_cache) n++, bytes += e.img->data_size;
    }
    ESP_LOGI(TAG, "%s: %u pictures in memory (%u KB); PSRAM %u KB free, largest block %u KB", owner.c_str(),
             (unsigned)n, (unsigned)(bytes / 1024), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
}

void init(const std::string& dir) {
    if (!open_storage(dir, &s_dir)) return;
    DIR* d = opendir(s_dir.c_str());
    if (!d) return;
    std::vector<std::string> files;
    while (dirent* de = readdir(d)) {
        const std::string name = de->d_name;
        if (ends_with(name, SERVICE) || ends_with(name, UPLOADED)) files.push_back(s_dir + "/" + name);
    }
    closedir(d);
    // Uploads first: they win over a service's picture of the same bot.
    std::stable_partition(files.begin(), files.end(), [](const std::string& p) { return ends_with(p, UPLOADED); });
    // What each file is; and up to MAX_SHOWN of them in memory, any of them, so pictures show before the network is
    // up; the first sync picks the right ones (the files of the others stay).
    int loaded = 0;
    for (const auto& path : files) {
        Saved s;
        lv_image_dsc_t* img = nullptr;
        int format = 0;
        const bool load = loaded < MAX_SHOWN;
        const Load r = load_file(path, &s, load ? &img : nullptr, &format);
        if (r == Load::NotPicture) {
            ESP_LOGW(TAG, "%s is not a saved picture: removed", path.c_str());
            remove(path.c_str());
            continue;
        }
        if (format == 1 || path != file_for(s.agent_id, ends_with(path, UPLOADED) ? UPLOADED : SERVICE)) {
            remove(path.c_str());  // format 1: kept in memory, and saved again by the first sync that wants it
            if (!img) continue;
        } else if (format == 2) {
            // Raw RGB565 (before JPEG): saved again as JPEG, in place, so the space it frees is there for the others.
            // An upload can't be fetched again, so it is read whole even when it isn't shown.
            lv_image_dsc_t* im = img;
            if (!im) load_file(path, &s, &im);
            if (!im) {
                std::lock_guard<std::mutex> l(s_saved_mu);
                s_saved[path] = s;  // no memory to convert it now: left raw, it still loads
            } else if (!save(path, s, im)) {
                ESP_LOGW(TAG, "%s: couldn't be saved again as JPEG", path.c_str());  // the next sync fetches it again
            }
            if (im && im != img) free_image(im);
        } else {
            std::lock_guard<std::mutex> l(s_saved_mu);
            s_saved[path] = s;
        }
        if (!img) continue;
        board::LvLock lk;
        if (s_cache.count(s.agent_id)) {  // its upload is in already
            free_image(img);
            continue;
        }
        s_cache[s.agent_id] = Entry{s.key, img};
        loaded++;
    }
    ESP_LOGI(TAG, "%d of %u saved pictures loaded", loaded, (unsigned)files.size());
}

bool can_save() { return !s_dir.empty(); }

void erase() {
    if (s_dir.empty()) return;
    const std::string dir = s_dir;
    s_dir.clear();
    {
        std::lock_guard<std::mutex> l(s_saved_mu);
        s_saved.clear();
    }
    erase_storage(dir);
}

bool upload(const std::string& owner, const std::string& agent_id, const std::string& bytes, std::string* err) {
    if (s_dir.empty()) {
        *err = "This puck has no room for pictures yet: flash it over USB once";
        return false;
    }
    lv_image_dsc_t* img = decode(bytes, IMG_SIZE);
    if (!img) {
        *err = "The puck can't read this picture";
        return false;
    }
    uint32_t h = 2166136261u;  // the key changes with the picture: the setup page asks for the new one
    for (unsigned char c : bytes) h = (h ^ c) * 16777619u;
    char k[16];
    snprintf(k, sizeof k, "%08x", (unsigned)h);
    const std::string key = std::string(UPLOAD_KEY) + k;
    if (!save(file_for(agent_id, UPLOADED), Saved{agent_id, key, owner}, img)) {
        free_image(img);
        *err = "No room on the puck for another picture";
        return false;
    }
    ESP_LOGI(TAG, "%s: picture uploaded (%u KB, %d px)", agent_id.c_str(), (unsigned)(bytes.size() / 1024),
             (int)img->header.w);
    board::LvLock lk;
    show(agent_id, key, img);
    return true;
}

bool remove_upload(const std::string& agent_id) {
    if (s_dir.empty()) return false;
    const std::string path = file_for(agent_id, UPLOADED);
    bool had;
    {
        std::lock_guard<std::mutex> l(s_saved_mu);
        had = s_saved.count(path) > 0;
    }
    forget_file(path);
    board::LvLock lk;
    auto it = s_cache.find(agent_id);
    if (it != s_cache.end() && is_upload(it->second.key)) {
        free_image(it->second.img);
        s_cache.erase(it);
        lv_obj_invalidate(lv_screen_active());
        had = true;
    }
    if (had) ESP_LOGI(TAG, "%s: uploaded picture removed", agent_id.c_str());
    return had;
}

std::map<std::string, std::string> keys() {
    std::map<std::string, std::string> out;
    {
        std::lock_guard<std::mutex> l(s_saved_mu);
        for (const auto& [path, s] : s_saved)  // an upload wins over the service's picture
            if (!out.count(s.agent_id) || is_upload(s.key)) out[s.agent_id] = s.key;
    }
    board::LvLock lk;
    for (const auto& [id, e] : s_cache) out[id] = e.key;  // what the screen shows
    return out;
}

namespace {

std::string bmp_of(const lv_image_dsc_t* img) {
    std::string out;
    const int n = (int)img->header.w;
    const uint32_t row = (uint32_t)n * 3, pad = (4 - row % 4) % 4, size = 54 + (row + pad) * n;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < size + 64 * 1024) return out;  // no abort for a preview
    out.reserve(size);
    auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) out += (char)((v >> (8 * i)) & 0xFF); };
    auto u16 = [&](uint16_t v) { out += (char)(v & 0xFF); out += (char)(v >> 8); };
    out += "BM";
    u32(size); u32(0); u32(54);
    u32(40); u32((uint32_t)n); u32((uint32_t)n); u16(1); u16(24); u32(0); u32(size - 54);
    u32(2835); u32(2835); u32(0); u32(0);
    for (int y = n - 1; y >= 0; y--) {  // bottom-up, B G R
        const uint16_t* p = pixels(img) + (size_t)y * n;
        for (int x = 0; x < n; x++) {
            const uint16_t v = p[x];
            out += (char)((v & 0x1F) * 255 / 31);
            out += (char)(((v >> 5) & 0x3F) * 255 / 63);
            out += (char)(((v >> 11) & 0x1F) * 255 / 31);
        }
        out.append(pad, '\0');
    }
    return out;
}

}  // namespace

std::string bmp(const std::string& agent_id) {
    {
        board::LvLock lk;
        if (const lv_image_dsc_t* img = get(agent_id)) return bmp_of(img);
    }
    // Not in memory (another assistant's bot, or past MAX_SHOWN): from flash, the upload first.
    if (s_dir.empty()) return "";
    for (const char* ext : {UPLOADED, SERVICE}) {
        lv_image_dsc_t* img = load_saved(file_for(agent_id, ext), agent_id, "");
        if (!img) continue;
        std::string out = bmp_of(img);
        free_image(img);
        return out;
    }
    return "";
}

void set_fetcher(const std::string& scheme, Fetcher f) { fetchers()[scheme] = f; }

bool fetch(const std::string& url, std::string* bytes) {
    const size_t colon = url.find(':');
    auto f = colon == std::string::npos ? fetchers().end() : fetchers().find(url.substr(0, colon));
    return f != fetchers().end() && f->second(url, bytes);
}

bool put(const std::string& agent_id, const std::string& bytes) {
    lv_image_dsc_t* img = decode(bytes, IMG_SIZE);
    if (!img) return false;
    show(agent_id, LOCAL, img);
    return true;
}

const lv_image_dsc_t* get(const std::string& agent_id) {
    auto it = s_cache.find(agent_id);
    return it == s_cache.end() ? nullptr : it->second.img;
}

bool show_saved(const std::string& agent_id) {
    {
        board::LvLock lk;
        if (get(agent_id)) return true;
    }
    if (s_dir.empty()) return false;
    for (const char* ext : {UPLOADED, SERVICE}) {
        Saved saved;
        lv_image_dsc_t* img = nullptr;
        if (load_file(file_for(agent_id, ext), &saved, &img) != Load::Ok || !img) continue;
        board::LvLock lk;
        show(agent_id, saved.key, img);
        return true;
    }
    return false;
}

}  // namespace photos
