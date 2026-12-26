#include "crash.h"

#ifndef ESP_PLATFORM

// Off the puck: nothing to keep.
namespace crash {
void init_log() {}
bool init() { return false; }
bool safe_mode() { return false; }
void note(const char*, bool) {}
void set_dozing(bool) {}
std::string record() { return std::string(); }
std::string history() { return "[]"; }
bool unsent() { return false; }
size_t dump_size() { return 0; }
bool read_dump(size_t, void*, size_t) { return false; }
void mark_sent(bool) {}
bool annotate(const char*, const std::string&) { return false; }
std::string log_tail(size_t) { return std::string(); }
}  // namespace crash

#else

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_core_dump.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "nvs.h"
#include "settings.h"

static const char* TAG = "crash";

namespace {

constexpr const char* NS = "crash";          // NVS namespace: "last" (the record), "hist" (summaries), "dump" (seen)
constexpr size_t HISTORY = 8;                // summaries kept
constexpr size_t RECORD_LOG = 8 * 1024;      // log bytes in a record
constexpr uint32_t QUICK_S = 60;             // a crash this soon after starting counts toward safe mode
constexpr int QUICK_CRASHES = 3;             // ...and this many in a row start it

// ---- The log ring: in PSRAM that a restart keeps (CONFIG_SPIRAM_ALLOW_NOINIT_SEG_EXTERNAL_MEMORY) ----

constexpr uint32_t RING_MAGIC = 0x474F4C31;  // "LOG1"
constexpr size_t RING_SIZE = 16 * 1024;
constexpr size_t RING_LINE = 192;             // longer lines reach the console whole, and the ring cut

struct Ring {
    uint32_t magic;
    uint32_t head;   // bytes ever written; data[head % RING_SIZE] is the next
    uint32_t check;  // ~head: a ring that a power cut left as noise doesn't pass
    char data[RING_SIZE];
};
EXT_RAM_NOINIT_ATTR Ring s_ring;
uint32_t s_boot_head = 0;  // where this run's lines start
portMUX_TYPE s_ring_mux = portMUX_INITIALIZER_UNLOCKED;
vprintf_like_t s_prev_vprintf = nullptr;

bool s_ring_sync = false;  // esp_cache_msync() takes the ring (checked once, as it logs when it doesn't)

// PSRAM is reached through the cache, and a crash resets the chip without writing the cache back: the last lines
// before it would be lost (or old ones left in their place). So each line, and the head, go through to PSRAM now.
// Not from an interrupt (the sync takes a lock); this build runs code from PSRAM, so it is safe during flash writes.
void ring_sync(uint32_t at, size_t n) {
    if (!s_ring_sync || n == 0 || xPortInIsrContext()) return;
    constexpr int C2M = ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED;
    const size_t i = at % RING_SIZE, first = std::min(n, RING_SIZE - i);
    esp_cache_msync(&s_ring.data[i], first, C2M);
    if (first < n) esp_cache_msync(s_ring.data, n - first, C2M);
    esp_cache_msync(&s_ring, offsetof(Ring, data), C2M);
}

void ring_put(const char* s, size_t n) {
    portENTER_CRITICAL_SAFE(&s_ring_mux);
    const uint32_t at = s_ring.head;
    for (size_t i = 0; i < n; i++) s_ring.data[(at + i) % RING_SIZE] = s[i];
    s_ring.head += n;
    s_ring.check = ~s_ring.head;
    portEXIT_CRITICAL_SAFE(&s_ring_mux);
    ring_sync(at, n);
}

// The bytes written between two head positions, at most the last `max` of them (and of what the ring still holds).
std::string ring_get(uint32_t from, uint32_t to, size_t max) {
    std::string out;
    portENTER_CRITICAL_SAFE(&s_ring_mux);
    if (to > s_ring.head) to = s_ring.head;
    if (to - from > max) from = to - max;
    if (s_ring.head - from > RING_SIZE) from = s_ring.head - RING_SIZE;
    portEXIT_CRITICAL_SAFE(&s_ring_mux);
    if (from >= to) return out;
    out.resize(to - from);
    for (uint32_t at = from; at < to;) {  // in pieces, so interrupts are never held off long
        const uint32_t end = std::min<uint32_t>(to, at + 256);
        portENTER_CRITICAL_SAFE(&s_ring_mux);
        for (uint32_t i = at; i < end; i++) out[i - from] = s_ring.data[i % RING_SIZE];
        portEXIT_CRITICAL_SAFE(&s_ring_mux);
        at = end;
    }
    return out;
}

int log_vprintf(const char* fmt, va_list ap) {
    char line[RING_LINE];
    va_list copy;
    va_copy(copy, ap);
    const int n = vsnprintf(line, sizeof line, fmt, copy);
    va_end(copy);
    if (n < 0) return n;
    const size_t kept = std::min<size_t>((size_t)n, sizeof line - 1);
    ring_put(line, kept);
    if ((size_t)n < sizeof line) return (int)fwrite(line, 1, kept, stdout);
    return s_prev_vprintf ? s_prev_vprintf(fmt, ap) : vprintf(fmt, ap);
}

// ---- What the puck was doing: RTC memory, kept through a restart, not a power cut ----

constexpr uint32_t CTX_MAGIC = 0x43525832;  // "CRX2" (CRX1 had no version and elf: a firmware reads only its own layout)

struct Ctx {
    uint32_t magic;
    uint32_t uptime_s;
    uint32_t heap_min;   // internal RAM's lowest free, bytes
    uint32_t psram_min;  // PSRAM's
    char provider[16];
    uint8_t call;
    uint8_t quick;       // crashes in a row, each within QUICK_S of starting
    uint16_t pad;
    // Which firmware this is: the one that reads the context after a crash may be another (an update that crashes
    // before it is confirmed restarts into the previous firmware).
    char version[sizeof(esp_app_desc_t::version)];
    uint8_t elf[sizeof(esp_app_desc_t::app_elf_sha256)];
    uint32_t check;
};
RTC_NOINIT_ATTR Ctx s_ctx;

uint32_t ctx_check(const Ctx& c) {
    uint32_t h = 2166136261u;
    const auto* p = reinterpret_cast<const uint8_t*>(&c);
    for (size_t i = 0; i < offsetof(Ctx, check); i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

portMUX_TYPE s_ctx_mux = portMUX_INITIALIZER_UNLOCKED;

void ctx_seal() { s_ctx.check = ctx_check(s_ctx); }

void ctx_tick(void*) {
    const uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000);
    const uint32_t heap = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const uint32_t psram = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    portENTER_CRITICAL(&s_ctx_mux);
    s_ctx.uptime_s = up;
    s_ctx.heap_min = heap;
    s_ctx.psram_min = psram;
    ctx_seal();
    portEXIT_CRITICAL(&s_ctx_mux);
}

bool s_safe = false;

// ---- The record ----

const char* reason_name(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "task watchdog";
        case ESP_RST_WDT: return "watchdog";
        case ESP_RST_BROWNOUT: return "brownout";
        default: return nullptr;
    }
}

std::string hex(const uint8_t* b, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s(n * 2, '0');
    for (size_t i = 0; i < n; i++) s[2 * i] = d[b[i] >> 4], s[2 * i + 1] = d[b[i] & 15];
    return s;
}

std::string nvs_get(const char* key) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return std::string();
    size_t n = 0;
    std::string v;
    if (nvs_get_blob(h, key, nullptr, &n) == ESP_OK && n) {
        v.resize(n);
        if (nvs_get_blob(h, key, v.data(), &n) != ESP_OK) v.clear();
    }
    nvs_close(h);
    return v;
}

void nvs_put(const char* key, const std::string& v) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (v.empty()) nvs_erase_key(h, key);
    else nvs_set_blob(h, key, v.data(), v.size());
    nvs_commit(h);
    nvs_close(h);
}

struct Dump {
    size_t addr = 0, size = 0;
    std::string id;
};

// image_get checks only the size word. Check the format and checksum before asking IDF to walk the ELF.
Dump checked_dump() {
    Dump d;
    uint8_t sum[32], head[28];  // IDF's 24-byte header followed by the ELF magic
    if (esp_core_dump_image_get(&d.addr, &d.size) != ESP_OK || d.size < 24 + 52 + sizeof sum ||
        esp_flash_read(nullptr, head, d.addr, sizeof head) != ESP_OK ||
        head[4] != 3 || head[5] != 1 || memcmp(head + 24, "\x7f" "ELF", 4) != 0 ||
        esp_core_dump_image_check() != ESP_OK ||
        esp_flash_read(nullptr, sum, d.addr + d.size - sizeof sum, sizeof sum) != ESP_OK) return {};
    d.id = hex(sum, sizeof sum);
    return d;
}

// A rollback can leave the previous firmware reading a longer or shorter ELF hash.
bool same_elf(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    return n >= 8 && a.compare(0, n, b, 0, n) == 0;
}

std::string summary_elf(const esp_core_dump_summary_t& s) {
    const auto* p = reinterpret_cast<const char*>(s.app_elf_sha256);
    return std::string(p, strnlen(p, sizeof s.app_elf_sha256));
}

Dump record_dump() {
    cJSON* r = cJSON_Parse(crash::record().c_str());
    const char* why = cJSON_GetStringValue(cJSON_GetObjectItem(r, "reason"));
    const double size = cJSON_GetNumberValue(cJSON_GetObjectItem(r, "dump"));
    const bool eligible = why && strcmp(why, "brownout") != 0 && size > 0;
    const cJSON* checksum = cJSON_GetObjectItem(r, "dump_sha256");
    // Earlier records kept the checksum only in the separate "dump" blob.
    const std::string expected = checksum ? (cJSON_IsString(checksum) ? checksum->valuestring : "") : nvs_get("dump");
    const char* hash = cJSON_GetStringValue(cJSON_GetObjectItem(r, "elf_sha256"));
    const std::string elf = hash ? hash : "";
    cJSON_Delete(r);
    if (!eligible || expected.size() != 64) return {};
    Dump d = checked_dump();
    if (d.size != size || d.id != expected) return {};
    esp_core_dump_summary_t s{};
    if (esp_core_dump_get_summary(&s) != ESP_OK || !same_elf(elf, summary_elf(s))) return {};
    return d;
}

// A firmware that waits to be confirmed: if it crashes, the bootloader goes back to the previous one.
bool on_probation() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    return running && esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
}

void write_record(esp_reset_reason_t why, const Ctx* prev) {
    cJSON* r = cJSON_CreateObject();
    const uint32_t n = (uint32_t)atoi(nvs_get("n").c_str()) + 1;
    nvs_put("n", std::to_string(n));
    cJSON_AddNumberToObject(r, "n", n);
    cJSON_AddStringToObject(r, "reason", reason_name(why));
    // The firmware that crashed, as it noted itself; without its context (a power cut since), the one running.
    const esp_app_desc_t* app = esp_app_get_description();
    cJSON_AddStringToObject(r, "version", prev ? std::string(prev->version, strnlen(prev->version, sizeof prev->version)).c_str() : app->version);
    if (prev) {
        cJSON_AddNumberToObject(r, "uptime_s", prev->uptime_s);
        cJSON_AddStringToObject(r, "provider", std::string(prev->provider, strnlen(prev->provider, sizeof prev->provider)).c_str());
        cJSON_AddBoolToObject(r, "call", prev->call);
        cJSON_AddNumberToObject(r, "heap_min", prev->heap_min);
        cJSON_AddNumberToObject(r, "psram_min", prev->psram_min);
    }

    // The dump, if this crash wrote one (ESP-IDF writes nothing when it doesn't fit, and a brownout never does).
    const Dump d = checked_dump();
    const bool unseen = !d.id.empty() && d.id != nvs_get("dump");
    if (unseen) nvs_put("dump", d.id);
    const bool fresh = unseen && why != ESP_RST_BROWNOUT;
    esp_core_dump_summary_t* s = fresh ? (esp_core_dump_summary_t*)calloc(1, sizeof(esp_core_dump_summary_t)) : nullptr;
    std::string elf;
    if (s && esp_core_dump_get_summary(s) == ESP_OK) elf = summary_elf(*s);
    const bool matched = !elf.empty() && (!prev || same_elf(elf, hex(prev->elf, sizeof prev->elf)));
    if (matched) {
        cJSON_AddNumberToObject(r, "dump", (double)d.size);
        cJSON_AddStringToObject(r, "dump_sha256", d.id.c_str());
        cJSON_AddStringToObject(r, "task", std::string(s->exc_task, strnlen(s->exc_task, sizeof s->exc_task)).c_str());
        char pc[12];
        snprintf(pc, sizeof pc, "0x%08lx", (unsigned long)s->exc_pc);
        cJSON_AddStringToObject(r, "pc", pc);
        // A panic with a message (abort(), an assert, the task watchdog) says why itself; otherwise it was a CPU
        // exception, and its cause (EXCCAUSE: 20 is an instruction fetch from a bad address) and address say why.
        char why_text[200] = {};
        if (esp_core_dump_get_panic_reason(why_text, sizeof why_text) == ESP_OK && why_text[0]) {
            cJSON_AddStringToObject(r, "panic", why_text);
        } else {
            cJSON_AddNumberToObject(r, "cause", s->ex_info.exc_cause);
            snprintf(pc, sizeof pc, "0x%08lx", (unsigned long)s->ex_info.exc_vaddr);
            cJSON_AddStringToObject(r, "vaddr", pc);
        }
        cJSON* bt = cJSON_AddArrayToObject(r, "backtrace");
        for (uint32_t i = 0; i < s->exc_bt_info.depth && i < 16; i++) {
            snprintf(pc, sizeof pc, "0x%08lx", (unsigned long)s->exc_bt_info.bt[i]);
            cJSON_AddItemToArray(bt, cJSON_CreateString(pc));
        }
        if (s->exc_bt_info.corrupted) cJSON_AddBoolToObject(r, "backtrace_corrupted", true);
    } else {
        elf.clear();
        cJSON_AddNumberToObject(r, "dump", 0);
    }
    free(s);
    if (elf.empty()) elf = prev ? hex(prev->elf, sizeof prev->elf) : hex(app->app_elf_sha256, sizeof app->app_elf_sha256);
    cJSON_AddStringToObject(r, "elf_sha256", elf.c_str());
    cJSON_AddStringToObject(r, "log", ring_get(0, s_boot_head, RECORD_LOG).c_str());
    cJSON_AddBoolToObject(r, "sent", false);

    // The summary: the record without its log and backtrace, newest first, HISTORY kept.
    cJSON* sum = cJSON_Duplicate(r, true);
    for (const char* k : {"log", "backtrace", "backtrace_corrupted", "sent", "heap_min", "psram_min", "vaddr", "dump_sha256"})
        cJSON_DeleteItemFromObject(sum, k);
    cJSON* hist = cJSON_Parse(nvs_get("hist").c_str());
    if (!cJSON_IsArray(hist)) {
        cJSON_Delete(hist);
        hist = cJSON_CreateArray();
    }
    cJSON_InsertItemInArray(hist, 0, sum);
    while (cJSON_GetArraySize(hist) > (int)HISTORY) cJSON_DeleteItemFromArray(hist, HISTORY);

    char* rec = cJSON_PrintUnformatted(r);
    char* h = cJSON_PrintUnformatted(hist);
    if (rec) nvs_put("last", rec);
    if (h) nvs_put("hist", h);
    ESP_LOGW(TAG, "restarted after a crash (%s, #%lu): %s", reason_name(why), (unsigned long)n,
             matched ? "its core dump is kept" : "no core dump");
    cJSON_free(rec);
    cJSON_free(h);
    cJSON_Delete(r);
    cJSON_Delete(hist);
}

esp_timer_handle_t s_ctx_timer = nullptr;

}  // namespace

namespace crash {

void init_log() {
    const esp_reset_reason_t why = esp_reset_reason();
    if (why == ESP_RST_POWERON || s_ring.magic != RING_MAGIC || s_ring.check != ~s_ring.head) {
        s_ring.magic = RING_MAGIC;
        s_ring.head = 0;
        s_ring.check = ~0u;
    }
    s_boot_head = s_ring.head;
    s_ring_sync = esp_cache_msync(&s_ring, sizeof s_ring, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED) == ESP_OK;
    char mark[64];
    const int n = snprintf(mark, sizeof mark, "\n--- start (reset reason %d) ---\n", (int)why);
    ring_put(mark, (size_t)n);
    s_prev_vprintf = esp_log_set_vprintf(log_vprintf);
}

bool init() {
    const esp_reset_reason_t why = esp_reset_reason();
    const bool valid = s_ctx.magic == CTX_MAGIC && s_ctx.check == ctx_check(s_ctx);
    const Ctx prev = s_ctx;
    const bool crashed = reason_name(why) != nullptr;
    const esp_app_desc_t* app = esp_app_get_description();
    // The crash was this firmware's, not one of an update that restarted into this one.
    const bool own = !valid || strncmp(prev.version, app->version, sizeof prev.version) == 0;
    // Safe mode counts this firmware's panics and watchdogs (a brownout is the battery, which another restart doesn't
    // fix).
    const bool counts = crashed && why != ESP_RST_BROWNOUT && !on_probation() && own;
    uint8_t quick = 0;
    if (counts && valid && prev.uptime_s < QUICK_S) quick = (uint8_t)std::min(prev.quick + 1, 255);
    else if (counts && !valid) quick = 1;
    s_safe = quick >= QUICK_CRASHES;

    if (crashed) write_record(why, valid ? &prev : nullptr);
    if (s_safe) ESP_LOGE(TAG, "%d crashes in a row, each within %lu s of starting: safe mode, no assistant", quick,
                         (unsigned long)QUICK_S);

    memset(&s_ctx, 0, sizeof s_ctx);
    s_ctx.magic = CTX_MAGIC;
    s_ctx.quick = quick;
    memcpy(s_ctx.version, app->version, sizeof s_ctx.version);
    memcpy(s_ctx.elf, app->app_elf_sha256, sizeof s_ctx.elf);
    strncpy(s_ctx.provider, settings::get().provider.c_str(), sizeof s_ctx.provider);
    ctx_tick(nullptr);
    esp_timer_create_args_t a{};
    a.callback = ctx_tick;
    a.name = "crash_ctx";
    if (esp_timer_create(&a, &s_ctx_timer) == ESP_OK) esp_timer_start_periodic(s_ctx_timer, 1000000);
    return crashed;
}

bool safe_mode() { return s_safe; }

void note(const char* provider, bool call_open) {
    portENTER_CRITICAL(&s_ctx_mux);
    if (provider && strncmp(s_ctx.provider, provider, sizeof s_ctx.provider) != 0)
        strncpy(s_ctx.provider, provider, sizeof s_ctx.provider);
    s_ctx.call = call_open;
    ctx_seal();
    portEXIT_CRITICAL(&s_ctx_mux);
}

void set_dozing(bool on) {
    if (!s_ctx_timer) return;
    if (on) {
        esp_timer_stop(s_ctx_timer);
    } else {
        ctx_tick(nullptr);
        esp_timer_start_periodic(s_ctx_timer, 1000000);
    }
}

std::string record() { return nvs_get("last"); }

std::string history() {
    const std::string h = nvs_get("hist");
    return h.empty() ? std::string("[]") : h;
}

bool unsent() {
    cJSON* r = cJSON_Parse(record().c_str());
    const bool v = r && cJSON_IsFalse(cJSON_GetObjectItem(r, "sent"));
    cJSON_Delete(r);
    return v;
}

size_t dump_size() {
    return record_dump().size;
}

bool read_dump(size_t offset, void* buf, size_t len) {
    const Dump d = record_dump();
    if (!d.size || offset > d.size || len > d.size - offset) return false;
    return esp_flash_read(nullptr, buf, d.addr + offset, len) == ESP_OK;
}

void mark_sent(bool erase_dump) {
    if (erase_dump) esp_core_dump_image_erase();
    cJSON* r = cJSON_Parse(record().c_str());
    if (!r) return;
    cJSON_ReplaceItemInObject(r, "sent", cJSON_CreateTrue());
    if (char* s = cJSON_PrintUnformatted(r)) {
        nvs_put("last", s);
        cJSON_free(s);
    }
    cJSON_Delete(r);
}

bool annotate(const char* key, const std::string& value) {
    static const char* const OWN[] = {"n", "reason", "version", "uptime_s", "provider", "call", "heap_min", "psram_min",
                                      "dump", "dump_sha256", "task", "pc", "cause", "vaddr", "backtrace", "backtrace_corrupted",
                                      "panic", "elf_sha256", "log", "sent"};
    if (!key || !*key) return false;
    for (const char* k : OWN)
        if (strcmp(k, key) == 0) return false;
    cJSON* r = cJSON_Parse(record().c_str());
    if (!r) return false;
    cJSON_DeleteItemFromObject(r, key);
    if (!value.empty()) cJSON_AddStringToObject(r, key, value.c_str());
    if (char* s = cJSON_PrintUnformatted(r)) {
        nvs_put("last", s);
        cJSON_free(s);
    }
    cJSON_Delete(r);
    return true;
}

std::string log_tail(size_t max) { return ring_get(s_boot_head, UINT32_MAX, max); }

}  // namespace crash

#endif
