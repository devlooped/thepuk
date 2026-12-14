#include "net.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include "cJSON.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "ext.h"
#include "mdns.h"
#include "portal.h"
#include "sdkconfig.h"
#include "settings.h"

static const char* TAG = "net";

namespace {

net::Callbacks s_cb{};
esp_netif_t* s_sta = nullptr;
esp_netif_t* s_ap = nullptr;
esp_timer_handle_t s_setup_timer = nullptr;
esp_timer_handle_t s_reboot_timer = nullptr;
esp_timer_handle_t s_setup_join_timer = nullptr;  // join_from_setup, once the page's reply has gone out
std::atomic<bool> s_started{false};    // the network stack is up (net::started())
std::atomic<bool> s_connected{false};
std::atomic<int> s_ap_clients{0};  // phones joined to the setup hotspot
std::atomic<int> s_rssi{0};        // last signal reading while joined, dBm (0: unknown)
std::atomic<int> s_rssi_avg{0};    // the joined access point's signal, averaged over the last ~20 s (0: unknown)
std::atomic<bool> s_setup{false};
std::atomic<bool> s_setup_auto{false};      // setup mode came from the no-Wi-Fi fallback, not from the user
std::atomic<bool> s_setup_close{false};     // join_from_setup: the hotspot closes on Wi-Fi, a phone on it or not
std::atomic<int64_t> s_setup_hold_until{0};  // ms; join_from_setup's hold: the hotspot stays until then (or released)
std::atomic<bool> s_ever_connected{false};  // a network joined since boot
std::atomic<int64_t> s_radio_awake_until{0};  // ms; keep_radio_awake()
std::atomic<bool> s_dozing{false};
std::mutex s_mdns_mu;
bool s_mdns_on = false;
esp_timer_handle_t s_rssi_timer = nullptr;
esp_timer_handle_t s_ps_timer = nullptr;
std::mutex s_ps_mu;
int s_ps_cur = 0;  // 0 none, 1 min modem, 2 max modem
int64_t s_ps_idle_since = 0;
bool s_sntp = false;
bool s_dns_running = false;
std::string s_ap_ssid;
char s_ip[16] = "";

void start_mdns() {
    std::lock_guard<std::mutex> lk(s_mdns_mu);
    if (s_mdns_on) return;
    if (mdns_init() == ESP_OK) {
        mdns_hostname_set("thepuk");
        mdns_instance_name_set("thepuk");
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
        s_mdns_on = true;
    }
}

void stop_mdns() {
    std::lock_guard<std::mutex> lk(s_mdns_mu);
    if (!s_mdns_on) return;
    mdns_free();
    s_mdns_on = false;
}

void notify() {
    if (s_cb.state_changed) s_cb.state_changed();
}

// ------------------------------------------------------------ captive DNS ---

void dns_task(void*) {
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock < 0 || bind(sock, (sockaddr*)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        if (sock >= 0) close(sock);
        s_dns_running = false;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    uint8_t buf[512];
    while (true) {
        sockaddr_in from{};
        socklen_t fl = sizeof(from);
        int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (sockaddr*)&from, &fl);
        if (n < 12) continue;
        // Find the end of the first question (QNAME + QTYPE + QCLASS).
        int p = 12;
        while (p < n && buf[p]) p += buf[p] + 1;
        p += 1;
        if (p + 4 > n) continue;
        const uint16_t qtype = (buf[p] << 8) | buf[p + 1];
        p += 4;
        buf[2] = 0x81;  // response, recursion desired
        buf[3] = 0x80;  // recursion available, no error
        buf[4] = 0;
        buf[5] = 1;     // QDCOUNT
        buf[6] = 0;
        buf[7] = qtype == 1 ? 1 : 0;  // answer A queries only
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        int len = p;
        if (qtype == 1) {
            const uint8_t ans[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 168, 4, 1};
            memcpy(buf + len, ans, sizeof(ans));
            len += sizeof(ans);
        }
        sendto(sock, buf, len, 0, (sockaddr*)&from, fl);
    }
}

// Its stack in PSRAM: the task stays for the rest of the boot, and 3 KB of internal RAM held from setup mode on left
// no room for a websocket task's 8 KB stack once a network joined (every wss:// connection failed until a restart).
void start_dns() {
    if (s_dns_running) return;
    s_dns_running = true;
    xTaskCreatePinnedToCoreWithCaps(dns_task, "dns", 3072, nullptr, 4, nullptr, tskNO_AFFINITY,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// ------------------------------------------------------------ reboot ---

void schedule_reboot() {
    if (!s_reboot_timer) {
        esp_timer_create_args_t a{};
        a.callback = [](void*) { esp_restart(); };
        a.name = "reboot";
        esp_timer_create(&a, &s_reboot_timer);
    }
    esp_timer_start_once(s_reboot_timer, 1500 * 1000);
}

// ----------------------------------------------------------------- Wi-Fi ---
//
// One task owns the station. When offline it scans and joins the strongest saved home network
// in range, else the strongest saved phone hotspot, else tries saved networks blind (hidden SSIDs).
// While on a hotspot it rescans every few minutes when the puck is idle and moves back to a home
// network as soon as one is in range, so the phone's data plan is only used when needed.
// On a link that stays very weak (below -85 dBm) it rescans as well, when idle, and moves to another saved
// network that is clearly stronger, a hotspot included: at -91 dBm a 50 KB page took 6-12 s.
//
// On a network with several access points (a mesh): when the joined one stays weak (below -75 dBm on average for a
// minute) it rescans, when idle, and moves to a clearly stronger access point of the same network. Two pucks 20 cm
// apart: one sat at -81..-85 dBm on the far unit of a two-unit mesh, the other at -72..-80 on the near one.
//
// 802.11v steering (the mesh moving the puck itself) stays off: the mesh moved a puck 2 s into setting up a call,
// which broke its TLS handshake ("Couldn't start the voice call"), and the station can't refuse a move.

constexpr int64_t CONNECT_TIMEOUT_MS = 20000;
constexpr int64_t ROAM_CHECK_MS = 5 * 60 * 1000;
constexpr int64_t ROAM_BUSY_RETRY_MS = 30 * 1000;
constexpr int64_t COOLDOWN_MS = 10 * 60 * 1000;
constexpr int MAX_FAILS = 3;
constexpr int ROAM_MIN_RSSI = -80;
constexpr int WEAK_RSSI = -85;           // below this the link is barely usable
constexpr int64_t WEAK_FOR_MS = 30000;   // ...for this long before looking for a better network
constexpr int WEAK_MARGIN_DB = 10;       // a better network must be this much stronger
constexpr int64_t LINK_POLL_MS = 10000;  // how often a joined link's signal is checked
constexpr int AP_WEAK_RSSI = -75;        // the joined access point's average below this...
constexpr int64_t AP_WEAK_FOR_MS = 60000;  // ...for this long: look for a stronger access point of the same network
constexpr int AP_MARGIN_DB = 5;          // which must be this much stronger than the average, over three scans
                                         // (seen: -87 on one mesh unit, -82 on the other, a puck 1 m from both)

struct Health {
    int fails = 0;
    int64_t cool_until = 0;
};

struct Seen {
    std::string ssid;
    int rssi;
    uint8_t bssid[6];
};

TaskHandle_t s_task = nullptr;
std::mutex s_mu;             // s_nets, s_dirty, s_cur_ssid, s_seen, s_join_req
std::mutex s_scan_mu;        // one scan at a time (manager or portal)
std::vector<WifiNet> s_nets; // copy of the saved list
bool s_dirty = false;
std::string s_cur_ssid;      // network being joined or joined
std::set<std::string> s_seen;  // the networks the last scan saw (networks())
std::string s_join_req;      // join_network: the saved network to move to ("": none)
std::string s_setup_join;    // join_from_setup: the same, when its timer fires
std::atomic<bool> s_look_req{false};  // look_for_networks
std::atomic<bool> s_sta_started{false};
std::atomic<bool> s_link_lost{false};  // a disconnect event arrived since the last attempt started
std::atomic<bool> s_aborted{false};    // the portal aborted the attempt to scan: not a failure

// Password check (the setup page's Join): the manager joins the network once, leaves, and picks as usual.
constexpr int64_t TEST_TIMEOUT_MS = 20000;
std::mutex s_test_mu;  // the four below
bool s_test_req = false;
WifiNet s_test_net;
std::string s_test_ssid, s_test_state, s_test_reason;
std::atomic<bool> s_testing{false};
std::atomic<bool> s_test_assoc{false};  // the 4-way handshake went through: the password is right
std::atomic<int> s_last_reason{0};      // reason code of the last disconnect

int64_t now_ms() { return esp_timer_get_time() / 1000; }

void wake() {
    if (s_task) xTaskNotifyGive(s_task);
}

// Visible networks, strongest first. Empty if the scan failed.
std::vector<Seen> scan_visible() {
    std::lock_guard<std::mutex> lk(s_scan_mu);
    std::vector<Seen> out;
    wifi_scan_config_t sc{};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return out;
    uint16_t n = 30;
    auto* recs = (wifi_ap_record_t*)calloc(n, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return out;
    }
    esp_wifi_scan_get_ap_records(&n, recs);
    for (int i = 0; i < n; i++) {
        if (!recs[i].ssid[0]) continue;
        Seen v{(const char*)recs[i].ssid, recs[i].rssi, {}};
        memcpy(v.bssid, recs[i].bssid, sizeof(v.bssid));
        out.push_back(v);
    }
    free(recs);
    std::lock_guard<std::mutex> lk2(s_mu);
    s_seen.clear();
    for (const auto& v : out) s_seen.insert(v.ssid);
    return out;
}

int rssi_of(const std::vector<Seen>& seen, const std::string& ssid) {
    for (const auto& v : seen)
        if (v.ssid == ssid) return v.rssi;  // records are sorted strongest first
    return INT32_MIN;
}

// Join w: its strongest access point, or the one given.
void begin_connect(const WifiNet& w, const uint8_t* bssid = nullptr) {
    wifi_config_t sta{};
    strlcpy((char*)sta.sta.ssid, w.ssid.c_str(), sizeof(sta.sta.ssid));
    strlcpy((char*)sta.sta.password, w.pass.c_str(), sizeof(sta.sta.password));
    sta.sta.threshold.authmode = w.pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    sta.sta.pmf_cfg.capable = true;
    sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    sta.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    // Beacons between wake-ups in deep idle (WIFI_PS_MAX_MODEM, see radio_ps): told to the AP when joining, so it
    // keeps our frames that long. 10 x ~102 ms = ~1 s. Unused in PS_NONE / PS_MIN_MODEM.
    sta.sta.listen_interval = 10;
    if (bssid) {
        sta.sta.bssid_set = true;
        memcpy(sta.sta.bssid, bssid, sizeof(sta.sta.bssid));
    }
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    {
        std::lock_guard<std::mutex> lk(s_mu);
        s_cur_ssid = w.ssid;
    }
    s_link_lost = false;
    s_aborted = false;
    if (bssid)
        ESP_LOGI(TAG, "joining %s at %02x:%02x", w.ssid.c_str(), bssid[4], bssid[5]);
    else
        ESP_LOGI(TAG, "joining %s%s", w.ssid.c_str(), w.hotspot ? " (hotspot)" : "");
    esp_wifi_connect();
}

// Drop the link on purpose and let the stray disconnect event land before the next attempt.
void drop_link() {
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(300));
    s_link_lost = false;
}

// Why a test join failed, from the disconnect reason. A wrong WPA2 password shows up as a handshake that never
// completes (15, 204) or an authentication failure (202, WPA3); a very weak link can look the same.
const char* test_outcome(int reason, std::string* detail) {
    switch (reason) {
        case WIFI_REASON_MIC_FAILURE:
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
        case WIFI_REASON_802_1X_AUTH_FAILED:
        case WIFI_REASON_AUTH_FAIL:
        case WIFI_REASON_HANDSHAKE_TIMEOUT:
            return "wrong_password";
        case WIFI_REASON_NO_AP_FOUND:
        case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
            return "not_found";
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
            *detail = "the network's security doesn't match (open, or a mode the puk doesn't support)";
            return "failed";
        default:
            *detail = "reason " + std::to_string(reason);
            return "failed";
    }
}

// A join the access point never answered, as opposed to one it refused: worth one more try.
bool unanswered(int reason) {
    return reason == WIFI_REASON_AUTH_EXPIRE || reason == WIFI_REASON_BEACON_TIMEOUT ||
           reason == WIFI_REASON_CONNECTION_FAIL;
}

// Join w the way the manager would, and leave again. Called on the Wi-Fi task with the station idle. A join that went
// unanswered is tried once more within the same 20 s: in setup mode the hotspot moves to the network's channel during
// the first one (seen on a fresh puck: "ap channel adjust", then reason 2 for a right password, and ok on the next).
void run_wifi_test(const WifiNet& w) {
    constexpr int64_t RETRY_ROOM_MS = 8000;  // what one more join needs at least
    s_testing = true;
    net::update_radio_ps();
    const int64_t start = now_ms();
    bool ok = false, lost = false;
    int reason = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        s_test_assoc = false;
        s_last_reason = 0;
        begin_connect(w);
        while (!s_test_assoc && !s_link_lost && now_ms() - start < TEST_TIMEOUT_MS) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
        ok = s_test_assoc;
        lost = s_link_lost;
        reason = s_last_reason;
        drop_link();
        if (ok || !lost || !unanswered(reason) || TEST_TIMEOUT_MS - (now_ms() - start) < RETRY_ROOM_MS) break;
        ESP_LOGI(TAG, "password check for %s: no answer (reason %d), once more", w.ssid.c_str(), reason);
    }
    s_testing = false;
    std::string detail;
    const char* state = ok ? "ok" : lost ? test_outcome(reason, &detail) : "failed";
    if (!ok && !lost) detail = "no answer in 20 s";
    ESP_LOGI(TAG, "password check for %s: %s%s%s", w.ssid.c_str(), state, detail.empty() ? "" : ", ", detail.c_str());
    std::lock_guard<std::mutex> lk(s_test_mu);
    s_test_state = state;
    s_test_reason = detail;
}

void wifi_task(void*) {
    std::vector<WifiNet> nets;
    std::map<std::string, Health> health;
    bool attempting = false, roam_attempt = false;
    bool ap_move = false;  // the attempt moves to another access point of the joined network
    WifiNet attempt;
    int64_t attempt_start = 0, next_try = 0, next_roam = 0;
    int64_t weak_since = 0, next_weak_check = 0;  // the joined link's signal stays below WEAK_RSSI
    int64_t ap_weak_since = 0, next_ap_check = 0; // the joined access point's average stays below AP_WEAK_RSSI
    bool was_connected = false;
    size_t rr = 0;     // round-robin cursor for blind attempts
    int round_fails = 0;
    std::string pinned;           // a network picked on the puck (join_network): no roaming away until the link drops
    bool picked_attempt = false;  // the attempt under way is to that network
    // Networks whose next try uses their previous password (WifiNet::prev): the saved one was just refused. A password
    // changed on the puck before the router's own keeps the puck online this way, and takes over once it joins.
    std::set<std::string> try_prev;

    while (true) {
        int64_t wait = -1;  // ms; -1 = until woken
        const int64_t now = now_ms();
        bool dirty;
        {
            std::lock_guard<std::mutex> lk(s_mu);
            dirty = s_dirty;
            s_dirty = false;
            if (dirty) nets = s_nets;
        }
        auto find = [&](const std::string& ssid) -> const WifiNet* {
            for (const auto& w : nets)
                if (w.ssid == ssid) return &w;
            return nullptr;
        };
        const bool connected = s_connected;
        // Leave the joined network for w (roaming); a failed try cools w down and the normal pick takes over.
        // With bssid: move to that access point of the joined network; a failed try just rejoins the network.
        auto roam_to = [&](const WifiNet& w, const uint8_t* bssid = nullptr) {
            uint8_t to[6];
            if (bssid) memcpy(to, bssid, sizeof(to));
            drop_link();
            attempt = w;
            roam_attempt = true;
            ap_move = bssid != nullptr;
            attempting = true;
            attempt_start = now_ms();
            begin_connect(attempt, bssid ? to : nullptr);
        };

        if (dirty) {
            health.clear();
            pinned.clear();
            const WifiNet* cur = find(attempt.ssid);
            // Joined with what is now the previous password: the link stays, and the new one is tried when it drops.
            const bool stale = !cur || (cur->pass != attempt.pass && (cur->prev.empty() || cur->prev != attempt.pass));
            if ((attempting || connected) && stale) {
                ESP_LOGI(TAG, "%s was changed or forgotten", attempt.ssid.c_str());
                picked_attempt = false;
                attempting = false;
                drop_link();
                next_try = 0;
                continue;
            }
            if (cur) attempt.hotspot = cur->hotspot;
            if (connected) next_roam = next_weak_check = now;  // a new home or better network may be in range
            if (!connected) next_try = 0;  // also right after an attempt under way, should it fail
        }

        {
            bool test = false;
            WifiNet t;
            {
                std::lock_guard<std::mutex> lk(s_test_mu);
                std::swap(test, s_test_req);
                t = s_test_net;
            }
            if (test) {
                // The page's request is answered on the link about to be dropped: let the reply go out first (without
                // this the page never got it: "httpd_sock_err: error in recv : 113").
                vTaskDelay(pdMS_TO_TICKS(1500));
                ESP_LOGI(TAG, "checking the password of %s%s", t.ssid.c_str(), connected ? " (leaving the network meanwhile)" : "");
                if (attempting || connected) {
                    attempting = false;
                    drop_link();
                }
                run_wifi_test(t);
                net::update_radio_ps();
                next_try = 0;  // back to the usual pick
                notify();
                continue;
            }
        }

        // A network picked on the puck (the settings' Wi-Fi page asked first): there now, and it stays.
        {
            std::string want;
            {
                std::lock_guard<std::mutex> lk(s_mu);
                want.swap(s_join_req);
            }
            const WifiNet* w = want.empty() ? nullptr : find(want);
            if (w && connected && !attempting && attempt.ssid == w->ssid) {
                pinned = w->ssid;  // already on it
            } else if (w) {
                ESP_LOGI(TAG, "picked on the puck: moving to %s", w->ssid.c_str());
                pinned = w->ssid;
                picked_attempt = true;
                roam_to(*w);
                continue;
            }
        }

        // The settings' Wi-Fi page wants to know what is in range: a scan, when nothing needs the radio.
        if (s_look_req.exchange(false) && connected && !attempting && !(s_cb.radio_busy && s_cb.radio_busy())) {
            scan_visible();
            notify();
        }

        if (attempting) {
            if (connected) {
                attempting = false;
                picked_attempt = false;
                try_prev.erase(attempt.ssid);
                if (const WifiNet* w = find(attempt.ssid); w && !w->prev.empty()) {
                    if (w->pass != attempt.pass) {
                        ESP_LOGW(TAG, "joined %s with its previous password: the new one is tried when the link drops", attempt.ssid.c_str());
                    } else if (s_cb.run_on_app) {  // the new one joined: the previous one goes
                        const std::string ssid = attempt.ssid, pass = attempt.pass;
                        s_cb.run_on_app([&] { settings::wifi_joined(ssid, pass); });
                        for (auto& n : nets)
                            if (n.ssid == ssid) n.prev.clear();
                        std::lock_guard<std::mutex> lk(s_mu);
                        for (auto& n : s_nets)
                            if (n.ssid == ssid) n.prev.clear();
                    }
                }
                health[attempt.ssid] = {};
                round_fails = 0;
                next_roam = now + ROAM_CHECK_MS;
                weak_since = next_weak_check = 0;
                ap_weak_since = 0;
                if (ap_move) next_ap_check = now + ROAM_CHECK_MS;  // no hopping back and forth
            } else if (s_link_lost || now - attempt_start >= CONNECT_TIMEOUT_MS) {
                attempting = false;
                if (!s_link_lost) drop_link();
                if (ap_move) next_ap_check = now + ROAM_CHECK_MS;  // not that access point again right away
                if (s_aborted) {
                    next_try = now + 2000;
                } else {
                    Health& h = health[attempt.ssid];
                    if (++h.fails >= MAX_FAILS || (roam_attempt && !ap_move)) {
                        h.fails = 0;
                        h.cool_until = now + COOLDOWN_MS;
                    }
                    ESP_LOGW(TAG, "could not join %s", attempt.ssid.c_str());
                    round_fails++;
                    // With a previous password, the next try of this network takes the other one of the two.
                    if (const WifiNet* w = find(attempt.ssid); w && !w->prev.empty() && !try_prev.erase(w->ssid)) try_prev.insert(w->ssid);
                }
                if (picked_attempt) {
                    pinned.clear();
                    picked_attempt = false;
                }
                s_link_lost = false;
            } else {
                wait = CONNECT_TIMEOUT_MS - (now - attempt_start);
            }
        }

        const int64_t hold = s_setup_hold_until.load();
        const bool held = hold && now_ms() < hold;
        if (!attempting && connected && s_setup && s_setup_auto && !held && (s_ap_clients == 0 || s_setup_close)) {
            // Setup mode only opened because no network joined after boot, or setup is done. Wi-Fi is back and no
            // phone is on the hotspot (after join_from_setup, a phone or not: its page is done): close it, or the
            // setup QR would stay and come back at every later drop (seen on the puck).
            ESP_LOGI(TAG, "Wi-Fi is back: leaving setup mode");
            esp_wifi_set_mode(WIFI_MODE_STA);
            s_setup = false;
            s_setup_auto = false;
            s_setup_close = false;
            s_setup_hold_until = 0;
            net::update_radio_ps();
            notify();
        }

        if (!attempting && connected && !s_dozing.load()) {
            was_connected = true;
            bool has_home = false;
            for (const auto& w : nets) has_home |= !w.hotspot;
            if (attempt.hotspot && has_home && attempt.ssid != pinned) {
                if (now >= next_roam) {
                    if (s_cb.busy && s_cb.busy()) {
                        next_roam = now + ROAM_BUSY_RETRY_MS;
                    } else {
                        next_roam = now + ROAM_CHECK_MS;
                        const auto seen = scan_visible();
                        const WifiNet* home = nullptr;
                        int best = ROAM_MIN_RSSI - 1;
                        for (const auto& w : nets) {
                            const int r = rssi_of(seen, w.ssid);
                            if (!w.hotspot && r > best && health[w.ssid].cool_until <= now_ms()) {
                                best = r;
                                home = &w;
                            }
                        }
                        if (home) {
                            ESP_LOGI(TAG, "home network %s in range, leaving hotspot", home->ssid.c_str());
                            roam_to(*home);
                            continue;
                        }
                    }
                }
                wait = std::max<int64_t>(0, next_roam - now_ms());
            }

            // One scan serves both checks below when they fall due together.
            std::vector<Seen> seen;
            bool scanned = false;
            auto scan_once = [&]() -> const std::vector<Seen>& {
                if (!scanned) seen = scan_visible(), scanned = true;
                return seen;
            };

            // The joined access point stays weak: move to a clearly stronger access point of the same network, if any
            // (another unit of a mesh). The average, as single readings swing by +-8 dB on a weak link.
            const int avg = s_rssi_avg;
            if (avg == 0 || avg >= AP_WEAK_RSSI) {
                ap_weak_since = 0;
            } else {
                if (!ap_weak_since) ap_weak_since = now;
                if (now - ap_weak_since >= AP_WEAK_FOR_MS && now >= next_ap_check) {
                    if (s_cb.busy && s_cb.busy()) {
                        next_ap_check = now + ROAM_BUSY_RETRY_MS;
                    } else {
                        next_ap_check = now + ROAM_CHECK_MS;
                        wifi_ap_record_t cur{};
                        const Seen* best = nullptr;
                        if (esp_wifi_sta_get_ap_info(&cur) == ESP_OK) {
                            for (const auto& v : scan_once())
                                if (v.ssid == attempt.ssid && memcmp(v.bssid, cur.bssid, sizeof(v.bssid)) != 0 &&
                                    (!best || v.rssi > best->rssi))
                                    best = &v;
                        }
                        int mean = best ? best->rssi : 0;
                        uint8_t to[6] = {};
                        if (best) memcpy(to, best->bssid, sizeof(to));
                        if (best && best->rssi >= avg + 2) {
                            // Worth a closer look: two more scans, as one reading swings by +-8 dB (missing: -100).
                            int sum = best->rssi;
                            for (int k = 0; k < 2; k++) {
                                int r = -100;
                                for (const auto& v : scan_visible())
                                    if (memcmp(v.bssid, to, sizeof(to)) == 0) r = v.rssi;
                                sum += r;
                            }
                            mean = sum / 3;
                        }
                        if (best && mean >= avg + AP_MARGIN_DB && !(s_cb.busy && s_cb.busy())) {
                            ESP_LOGI(TAG, "signal %d dBm on %s (%02x:%02x), moving to its access point %02x:%02x (%d dBm)",
                                     avg, attempt.ssid.c_str(), cur.bssid[4], cur.bssid[5], to[4], to[5], mean);
                            roam_to(attempt, to);
                            continue;
                        }
                        if (best)
                            ESP_LOGI(TAG, "signal %d dBm on %s, its other access points are no stronger (best %d dBm)", avg,
                                     attempt.ssid.c_str(), mean);
                        else
                            next_ap_check = now + 6 * ROAM_CHECK_MS;  // a single access point: no need to keep scanning
                    }
                }
            }

            // A link that stays very weak: move to a clearly stronger other saved network, if any. (Another access
            // point of the joined network is the check above.)
            const int sig = s_rssi;
            if (sig == 0 || sig >= WEAK_RSSI || attempt.ssid == pinned) {
                weak_since = 0;
            } else {
                if (!weak_since) weak_since = now;
                if (now - weak_since >= WEAK_FOR_MS && now >= next_weak_check) {
                    if (s_cb.busy && s_cb.busy()) {
                        next_weak_check = now + ROAM_BUSY_RETRY_MS;
                    } else {
                        next_weak_check = now + ROAM_CHECK_MS;
                        scan_once();
                        const int bar = std::max(ROAM_MIN_RSSI, sig + WEAK_MARGIN_DB);
                        const WifiNet *home = nullptr, *hot = nullptr;
                        int best_home = bar - 1, best_hot = bar - 1;
                        for (const auto& w : nets) {
                            const int r = rssi_of(seen, w.ssid);
                            if (w.ssid == attempt.ssid || health[w.ssid].cool_until > now_ms()) continue;
                            if (!w.hotspot && r > best_home) best_home = r, home = &w;
                            if (w.hotspot && r > best_hot) best_hot = r, hot = &w;
                        }
                        // Both clear the bar: a home network beats a hotspot, as when joining.
                        const WifiNet* better = home ? home : hot;
                        if (better) {
                            ESP_LOGI(TAG, "signal %d dBm on %s, moving to %s (%d dBm)", sig, attempt.ssid.c_str(),
                                     better->ssid.c_str(), home ? best_home : best_hot);
                            roam_to(*better);
                            continue;
                        }
                        ESP_LOGI(TAG, "signal %d dBm on %s, nothing stronger in range", sig, attempt.ssid.c_str());
                    }
                }
            }
            int64_t poll = weak_since ? std::max<int64_t>(1000, std::max(weak_since + WEAK_FOR_MS, next_weak_check) - now_ms())
                                      : LINK_POLL_MS;
            if (ap_weak_since)
                poll = std::min(poll, std::max<int64_t>(1000, std::max(ap_weak_since + AP_WEAK_FOR_MS, next_ap_check) - now_ms()));
            wait = wait < 0 ? poll : std::min(wait, poll);
        }

        if (!attempting && !s_connected && s_sta_started && !nets.empty()) {
            if (was_connected) {
                was_connected = false;
                pinned.clear();
                next_try = std::max(next_try, now + 1000);
            }
            if (now_ms() < next_try) {
                wait = next_try - now_ms();
            } else {
                const auto seen = scan_visible();
                const int64_t t = now_ms();
                const WifiNet* pick = nullptr;
                int best_home = INT32_MIN, best_hot = INT32_MIN;
                const WifiNet *home = nullptr, *hot = nullptr;
                for (const auto& w : nets) {
                    if (health[w.ssid].cool_until > t) continue;
                    const int r = rssi_of(seen, w.ssid);
                    if (r == INT32_MIN) continue;
                    if (!w.hotspot && r > best_home) best_home = r, home = &w;
                    if (w.hotspot && r > best_hot) best_hot = r, hot = &w;
                }
                pick = home ? home : hot;
                bool blind = !pick;
                if (!pick) {
                    // Nothing saved is visible: it may be hidden or the scan failed. Try in turn.
                    for (size_t k = 0; k < nets.size() && !pick; k++) {
                        const WifiNet& w = nets[(rr + k) % nets.size()];
                        if (health[w.ssid].cool_until <= t) {
                            pick = &w;
                            rr = (rr + k + 1) % nets.size();
                        }
                    }
                }
                if (!pick) {
                    pick = &nets[rr % nets.size()];  // everything is cooling down
                    rr = (rr + 1) % nets.size();
                }
                attempt = *pick;
                if (try_prev.count(attempt.ssid) && !attempt.prev.empty()) {
                    ESP_LOGI(TAG, "%s: with its previous password this time", attempt.ssid.c_str());
                    attempt.pass = attempt.prev;
                }
                roam_attempt = ap_move = false;
                attempting = true;
                attempt_start = t;
                begin_connect(attempt);
                // Pace the next attempt: quick while a saved network is in range, backing off when
                // nothing is. In setup mode stay slow so the portal AP is not pulled off its channel.
                const int backoff_s = std::min(30, 1 << std::min(round_fails, 5));
                next_try = t + (s_setup ? 30000 : blind ? backoff_s * 1000 : 1000);
                wait = CONNECT_TIMEOUT_MS;
            }
        }

        // A held hotspot (join_from_setup) closes when its hold ends: look again then.
        if (const int64_t h = s_setup_hold_until.load(), left = h - now_ms(); h && s_setup && left > 0) {
            wait = wait < 0 ? left : std::min(wait, left);
        }
        ulTaskNotifyTake(pdTRUE, wait < 0 ? portMAX_DELAY : pdMS_TO_TICKS(std::max<int64_t>(wait, 10)));
    }
}

void on_wifi(void*, esp_event_base_t base, int32_t id, void* data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        s_sta_started = true;
        wake();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        if (s_testing) {
            s_test_assoc = true;
            wake();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (data) s_last_reason = ((wifi_event_sta_disconnected_t*)data)->reason;
        bool was = s_connected.exchange(false);
        s_ip[0] = 0;
        s_link_lost = true;
        if (was) notify();
        wake();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        s_ap_clients++;
        notify();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        if (s_ap_clients > 0) s_ap_clients--;
        notify();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (s_testing) return;  // a password check: it leaves again at once
        auto* ev = (ip_event_got_ip_t*)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "connected, ip %s", s_ip);
        s_connected = true;
        s_ever_connected = true;
        if (!s_sntp) {
            esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            esp_netif_sntp_init(&sc);
            s_sntp = true;
            if (!s_dozing.load()) start_mdns();
        }
        wake();
        notify();
    }
}

void configure_ap() {
    wifi_config_t ap{};
    strlcpy((char*)ap.ap.ssid, s_ap_ssid.c_str(), sizeof(ap.ap.ssid));
    ap.ap.ssid_len = s_ap_ssid.size();
    const std::string pw = net::ap_password();
    strlcpy((char*)ap.ap.password, pw.c_str(), sizeof(ap.ap.password));
    ap.ap.authmode = pw.size() >= 8 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    esp_wifi_set_config(WIFI_IF_AP, &ap);
}

}  // namespace

namespace net {

void apply_timezone(const std::string& tz) {
    setenv("TZ", tz.empty() ? "UTC0" : tz.c_str(), 1);
    tzset();
}

void update_radio_ps() {
    constexpr int64_t DEEP_IDLE_MS = 60 * 1000;
    std::lock_guard<std::mutex> lk(s_ps_mu);
    const int64_t now = now_ms();
    const int64_t awake_until = s_radio_awake_until.load();
    const bool dozing = s_dozing.load();
    const bool busy = s_setup || s_testing || (s_cb.radio_busy && s_cb.radio_busy());
    const bool awake = busy || now < awake_until;
    if (awake) s_ps_idle_since = 0;
    else if (s_ps_idle_since == 0) s_ps_idle_since = now;
    const int want = awake ? 0 : (dozing || now - s_ps_idle_since >= DEEP_IDLE_MS ? 2 : 1);  // 0 none, 1 min, 2 max
    if (want != s_ps_cur) {
        static const wifi_ps_type_t PS_MODE[] = {WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM};
        static const char* const NAME[] = {"fully awake", "saving power (idle)", "saving more power (deep idle)"};
        if (esp_wifi_set_ps(PS_MODE[want]) == ESP_OK) {
            s_ps_cur = want;
            ESP_LOGI(TAG, "radio %s", NAME[want]);
        }
    }
    if (s_ps_timer) {
        esp_timer_stop(s_ps_timer);
        int64_t next_ms = -1;
        if (awake && !busy && now < awake_until) next_ms = awake_until - now;
        else if (!awake && want == 1 && !dozing) next_ms = DEEP_IDLE_MS - (now - s_ps_idle_since);
        if (next_ms > 0) esp_timer_start_once(s_ps_timer, (uint64_t)std::max<int64_t>(next_ms, 50) * 1000ULL);
    }
}

void set_dozing(bool on) {
    if (s_dozing.exchange(on) == on) return;
    if (on) {
        if (s_rssi_timer) esp_timer_stop(s_rssi_timer);
        stop_mdns();
    } else {
        if (s_sntp) start_mdns();
        if (s_rssi_timer) esp_timer_start_periodic(s_rssi_timer, 5ULL * 1000000ULL);
        wake();
    }
    update_radio_ps();
}

void start(bool setup, const Callbacks& cb) {
    s_cb = cb;
    apply_timezone(settings::get().tz);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_started = true;  // lwIP's task and the event loop: sockets can be opened from here on
    s_sta = esp_netif_create_default_wifi_sta();
    s_ap = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta, "thepuk");

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    char name[32];
    snprintf(name, sizeof(name), "thepuk-%02X%02X", mac[4], mac[5]);
    s_ap_ssid = name;

    constexpr uint32_t INT_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr uint32_t DMA_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "mem [before wifi_init]: internal free %u B (largest %u B), dma free %u B (largest %u B)",
             (unsigned)heap_caps_get_free_size(INT_CAPS), (unsigned)heap_caps_get_largest_free_block(INT_CAPS),
             (unsigned)heap_caps_get_free_size(DMA_CAPS), (unsigned)heap_caps_get_largest_free_block(DMA_CAPS));
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_LOGI(TAG, "mem [after wifi_init]: internal free %u B (largest %u B), dma free %u B (largest %u B)",
             (unsigned)heap_caps_get_free_size(INT_CAPS), (unsigned)heap_caps_get_largest_free_block(INT_CAPS),
             (unsigned)heap_caps_get_free_size(DMA_CAPS), (unsigned)heap_caps_get_largest_free_block(DMA_CAPS));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, nullptr);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, nullptr);

    const Settings& s = settings::get();
    {
        std::lock_guard<std::mutex> lk(s_mu);
        s_nets = s.wifis;
        s_dirty = true;
    }
    s_setup = setup || s.wifis.empty();
    ESP_ERROR_CHECK(esp_wifi_set_mode(s_setup ? WIFI_MODE_APSTA : WIFI_MODE_STA));
    if (s_setup) configure_ap();
    // Its stack in PSRAM (internal RAM is what runs out: app.cpp's app task).
    xTaskCreatePinnedToCoreWithCaps(wifi_task, "wifi_mgr", 4096, nullptr, 5, &s_task, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    {
        // Signal every 5 s while joined (logged every 10 s): a weak link (around -80 dBm) explains slow or broken
        // calls, and the screen shows it. Paused during light sleep (set_dozing).
        esp_timer_create_args_t ra{};
        ra.callback = [](void*) {
            static int n = 0;
            static uint8_t last_bssid[6];
            wifi_ap_record_t ap{};
            if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                s_rssi = ap.rssi;
                // Average per access point: a new one (roaming) starts over.
                const int avg = s_rssi_avg;
                s_rssi_avg = avg == 0 || memcmp(last_bssid, ap.bssid, sizeof(last_bssid)) ? ap.rssi : (3 * avg + ap.rssi) / 4;
                memcpy(last_bssid, ap.bssid, sizeof(last_bssid));
                if (n++ % 2 == 0)
                    ESP_LOGI(TAG, "signal %d dBm, average %d (%02x:%02x)", ap.rssi, s_rssi_avg.load(), ap.bssid[4], ap.bssid[5]);
            } else {
                s_rssi = s_rssi_avg = 0;
            }
        };
        ra.name = "rssi_log";
        if (esp_timer_create(&ra, &s_rssi_timer) == ESP_OK) esp_timer_start_periodic(s_rssi_timer, 5ULL * 1000000ULL);
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    // Event-driven Wi-Fi modem sleep: PS_NONE while busy or within keep_radio_awake(), PS_MIN_MODEM when idle, and
    // PS_MAX_MODEM after 60 s idle or immediately when dozing (no periodic polling timer).
    esp_wifi_set_ps(WIFI_PS_NONE);
    {
        esp_timer_create_args_t pa{};
        pa.callback = [](void*) { update_radio_ps(); };
        pa.name = "radio_ps";
        esp_timer_create(&pa, &s_ps_timer);
        s_radio_awake_until = now_ms() + 15000;  // the first sync after boot at full speed
        update_radio_ps();
    }
    // 20 MHz channels only: a voice call needs well under 1 Mbps, and a 40 MHz channel takes twice the noise, which
    // counts at the edge of range (a puck at -87 dBm on a 40 MHz link stalled its uplink for 13-30 s at a time).
    if (esp_err_t e = esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW_HT20); e != ESP_OK)
        ESP_LOGW(TAG, "20 MHz channels: %s", esp_err_to_name(e));
    portal::start(s_cb);
    if (s_setup) {
        start_dns();
    } else {
        // No saved network reachable for a minute after boot: open the setup portal as well. It closes again once a
        // network joins (unless a phone is on the hotspot), in the Wi-Fi task.
        esp_timer_create_args_t sa{};
        sa.callback = [](void*) {
            // Only when nothing joined since boot: a drop that happens to be under way at 60 s (seen on the puck)
            // is the Wi-Fi manager's job, not setup's.
            if (s_connected || s_ever_connected) return;
            s_setup_auto = true;
            enter_setup();
        };
        sa.name = "setup_fallback";
        esp_timer_create(&sa, &s_setup_timer);
        esp_timer_start_once(s_setup_timer, 60ULL * 1000000ULL);
    }
    notify();
}

void enter_setup() {
    if (s_setup.exchange(true)) {
        s_setup_auto = false;  // asked for (BOOT held): it stays
        return;
    }
    ESP_LOGI(TAG, "entering setup mode (%s)", s_ap_ssid.c_str());
    s_setup_close = false;
    s_setup_hold_until = 0;
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    configure_ap();
    start_dns();
    update_radio_ps();
    notify();
}

bool setup_mode() { return s_setup; }
void release_setup() {
    if (s_setup_hold_until.exchange(0)) wake();
}
void setup_done() {
    if (s_setup) s_setup_auto = true;  // the Wi-Fi task closes the hotspot once a network has joined
}
bool started() { return s_started; }
bool connected() { return s_connected; }
int ap_clients() { return s_ap_clients; }
int rssi() { return s_connected ? s_rssi.load() : 0; }
int rssi_avg() { return s_connected ? s_rssi_avg.load() : 0; }
bool time_valid() { return time(nullptr) > 1700000000; }
std::string ip() { return s_connected ? std::string(s_ip) : std::string(); }
std::string ssid() {
    if (!s_connected) return {};
    std::lock_guard<std::mutex> lk(s_mu);
    return s_cur_ssid;
}

void wifi_changed() {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        s_nets = settings::get().wifis;
        s_dirty = true;
    }
    wake();
}

std::vector<std::string> networks() {
    std::vector<std::string> out;
    const bool joined = s_connected;
    std::lock_guard<std::mutex> lk(s_mu);
    for (const auto& w : s_nets)
        if (s_seen.count(w.ssid) || (joined && w.ssid == s_cur_ssid)) out.push_back(w.ssid);
    return out;
}

void look_for_networks() {
    s_look_req = true;
    wake();
}

bool join_network(const std::string& ssid) {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        bool saved = false;
        for (const auto& w : s_nets) saved |= w.ssid == ssid;
        if (!saved) return false;
        s_join_req = ssid;
    }
    wake();
    return true;
}

bool join_from_setup(const std::string& ssid, bool hold) {
    {
        std::lock_guard<std::mutex> lk(s_mu);
        bool saved = false;
        for (const auto& w : s_nets) saved |= w.ssid == ssid;
        if (!saved) return false;
        s_setup_join = ssid;
    }
    s_setup_hold_until = hold ? now_ms() + SETUP_HOLD_MS : 0;
    if (!s_setup_join_timer) {
        esp_timer_create_args_t a{};
        a.callback = [](void*) {
            std::string to;
            {
                std::lock_guard<std::mutex> lk(s_mu);
                to.swap(s_setup_join);
            }
            if (to.empty()) return;
            if (s_setup) {
                s_setup_auto = true;
                s_setup_close = true;
            }
            join_network(to);
        };
        a.name = "setup_join";
        if (esp_timer_create(&a, &s_setup_join_timer) != ESP_OK) return false;
    }
    esp_timer_stop(s_setup_join_timer);
    esp_timer_start_once(s_setup_join_timer, 1500 * 1000);  // the page's reply goes out on the hotspot first
    return true;
}

std::string ap_ssid() { return s_ap_ssid; }
std::string ap_password() { return settings::setup_password(); }
std::string setup_url() { return {}; }

void keep_radio_awake(int seconds) {
    const int64_t until = now_ms() + seconds * 1000LL;
    if (until > s_radio_awake_until) s_radio_awake_until = until;
    update_radio_ps();
}

bool radio_kept_awake() { return s_setup || s_testing || now_ms() < s_radio_awake_until; }

void reboot_soon() {
    ext::on_wifi_down();
    schedule_reboot();
}

std::string scan_json() {
    if (s_testing) return "";  // a scan would abort the password check
    std::unique_lock<std::mutex> lk(s_scan_mu);
    wifi_scan_config_t sc{};
    sc.show_hidden = false;
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 4 && err != ESP_OK; i++) {
        err = esp_wifi_scan_start(&sc, true);
        if (err == ESP_ERR_WIFI_STATE && !s_connected) {
            // The station is mid-connect, which blocks scans. Abort the attempt; the manager
            // retries shortly and does not count this as a failure.
            s_aborted = true;
            esp_wifi_disconnect();
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan start: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    if (err != ESP_OK) return "";
    uint16_t n = 30;
    wifi_ap_record_t* recs = (wifi_ap_record_t*)calloc(n, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return "";
    }
    esp_wifi_scan_get_ap_records(&n, recs);
    {
        std::lock_guard<std::mutex> lk2(s_mu);
        s_seen.clear();
        for (int i = 0; i < n; i++)
            if (recs[i].ssid[0]) s_seen.insert((const char*)recs[i].ssid);
    }
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < n; i++) {
        const char* ssid = (const char*)recs[i].ssid;
        if (!*ssid) continue;
        bool dup = false;
        for (int j = 0; j < i && !dup; j++) dup = !strcmp((const char*)recs[j].ssid, ssid);
        if (dup) continue;
        cJSON* o = cJSON_CreateObject();
        if (!cJSON_AddStringToObject(o, "ssid", ssid)) {  // out of memory: leave this one out
            cJSON_Delete(o);
            continue;
        }
        cJSON_AddNumberToObject(o, "rssi", recs[i].rssi);
        cJSON_AddBoolToObject(o, "secure", recs[i].authmode != WIFI_AUTH_OPEN);
        cJSON_AddItemToArray(arr, o);
    }
    free(recs);
    lk.unlock();
    wake();
    char* txt = cJSON_PrintUnformatted(arr);
    std::string out = txt ? txt : "[]";
    cJSON_free(txt);
    cJSON_Delete(arr);
    return out;
}

bool test_wifi(const std::string& ssid, const std::string& pass, std::string* err) {
    if (s_cb.busy && s_cb.busy()) {
        *err = "The puk is in a conversation. Try again when it's done.";
        return false;
    }
    std::lock_guard<std::mutex> lk(s_test_mu);
    if (s_test_req || s_testing) {
        *err = "Already checking a network.";
        return false;
    }
    s_test_req = true;
    s_test_net = {ssid, pass, false};
    s_test_ssid = ssid;
    s_test_state = "testing";
    s_test_reason.clear();
    wake();
    return true;
}

std::string wifi_test_json() {
    std::lock_guard<std::mutex> lk(s_test_mu);
    if (s_test_state.empty()) return "null";
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ssid", s_test_ssid.c_str());
    cJSON_AddStringToObject(o, "state", s_test_state.c_str());
    cJSON_AddStringToObject(o, "reason", s_test_reason.c_str());
    char* txt = cJSON_PrintUnformatted(o);
    std::string out = txt ? txt : "null";
    cJSON_free(txt);
    cJSON_Delete(o);
    return out;
}

}  // namespace net
