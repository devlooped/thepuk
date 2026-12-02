#pragma once

#include <map>
#include <string>
#include <vector>
#include "lvgl.h"

// Bots' pictures: downloaded from their service or uploaded, cropped to a circle, saved to flash and kept in PSRAM as
// round RGB565A8 images. A bot with a picture shows it inside a ring; one without keeps its shape.
//
// Each saved picture knows the assistant whose bot it is (provider.h id), so one assistant's sync never deletes
// another's. An uploaded picture wins over the service's, and only goes when it's removed or its agent leaves the puck.
namespace photos {

constexpr int IMG_SIZE = 224;  // rasterized diameter (the face is at most ~227 px: 208 x 1.09 while speaking)
// Pictures kept in memory, 147 KB each: those of the first MAX_SHOWN bots with one, in roster order. The others show
// their shape (their saved files stay). Of the 5.5 MB PSRAM heap the audio ring takes 2.1 MB and the app about 0.5;
// with 10 pictures (1.4 MB) 1.3 MB stays free (measured on the puck, 2026-11-26).
constexpr int MAX_SHOWN = 10;

struct Want {
    std::string agent_id;  // bot agentId
    std::string url;       // "" = no picture
    std::string version;   // changes with a new upload
};

// Loads the saved pictures (call once at boot, before the first sync). On ESP32-S3 pictures live in the "photos"
// flash partition and dir is ignored unless a custom storage backend uses it.
void init(const std::string& dir);

// Blocking (downloads and decodes; seconds on the puck). owner: the assistant whose whole roster `wanted` is.
// Deletes that assistant's saved pictures its bots no longer have (and the uploads of bots gone from it), downloads
// and saves the new or changed ones. shown: these are the bots on the screen (the assistant in use): their pictures
// are kept in memory, redrawing the screen for each, and the other assistants' are let go. Not shown: only flash.
// Any task except the LVGL one; takes the LVGL lock only to swap images.
void sync(const std::string& owner, const std::vector<Want>& wanted, bool shown);

// Whether pictures can be saved (the puck has its "photos" partition).
bool can_save();
// Erases every saved picture (the whole "photos" partition) and saves no more: for settings::factory_reset(), which
// restarts right after. The pictures on the screen stay until then.
void erase();
// A picture uploaded for an agent (PNG or baseline JPEG): decoded, saved and shown at once in place of its
// service's. Blocking (a decode); any task except the LVGL one. False and *err when it can't.
bool upload(const std::string& owner, const std::string& agent_id, const std::string& bytes, std::string* err);
// Takes the uploaded picture off (the service's comes back with the next sync). False if it had none.
bool remove_upload(const std::string& agent_id);
// The key of an uploaded picture starts with this (keys()).
constexpr const char* UPLOAD_KEY = "up:";

// The bot's picture, nullptr if it has none (or it isn't downloaded yet). Call with the LVGL lock held; valid until
// the next sync() swaps it, which also happens under the lock.
const lv_image_dsc_t* get(const std::string& agent_id);
// The bot's saved picture into memory, from flash (its upload first, else its service's), when it isn't there: no
// network. For the moment the puck switches to an assistant whose pictures left memory while another was on the
// screen: they show at once, not after the roster's next sync (which waits for the network, and may fail). False when
// none is saved. Reads a file and decodes a picture: not on the LVGL task.
bool show_saved(const std::string& agent_id);

// agentId -> picture key (changes with the picture) for every bot with a picture, in memory or saved (the assistants
// not in use too), for the setup page.
std::map<std::string, std::string> keys();
// The bot's picture as a 24-bit BMP (square; the page crops it round), "" if none. For GET /api/photo/<agentId>.
// Blocking (it may read flash); any task except the LVGL one.
std::string bmp(const std::string& agent_id);

// Decodes picture bytes and shows them for that bot right away, replacing any it had; later syncs leave it.
// Call with the LVGL lock held. False if the bytes aren't a picture it can decode.
bool put(const std::string& agent_id, const std::string& bytes);

// A picture address the store can't download itself ("<scheme>:..." that isn't http or https): sync asks the fetcher
// registered for its scheme for the bytes (PNG or baseline JPEG), on the sync's task. An assistant whose pictures come
// over its own connection registers one at startup. False: no picture this time (the next sync tries again).
using Fetcher = bool (*)(const std::string& url, std::string* bytes);
void set_fetcher(const std::string& scheme, Fetcher f);
// What sync does for such an address: the registered fetcher's bytes. False if none is registered or it fails. For tests.
bool fetch(const std::string& url, std::string* bytes);

// Decodes a PNG (not interlaced) or baseline JPEG into a round size x size RGB565A8 image (centre square crop, area
// averaged, anti-aliased edge). nullptr if it can't. Free with free_image(). Exposed for tests.
lv_image_dsc_t* decode(const std::string& bytes, int size);
void free_image(lv_image_dsc_t* img);

}  // namespace photos
