#include "battery.h"

#include <algorithm>

namespace battery {

namespace {

constexpr int64_t WINDOW_MS = 4 * 60 * 1000;  // on battery: the best reading of the last 4 minutes counts
constexpr int64_t SETTLE_MS = WINDOW_MS;      // after boot or unplugging, until the window has filled once
constexpr int RECOVER_PCT = 5;                // on battery the level only goes back up after a dip this large
constexpr int DEFAULT_JUMP_MV = 150;          // charge lift when the puck starts on the cable (nothing to measure)
constexpr int MAX_JUMP_MV = 400;
constexpr int64_t BLIP_MS = 60 * 1000;        // off the charger for less than this: the lift measured before holds
constexpr int CV_MV = 4160;                   // the charger holds the battery at 4.2 V for the last part
constexpr int64_t CREEP_MS = 2 * 60 * 1000;   // ...where the level goes up 1% every 2 minutes, to 99%
constexpr int FULL_MV = 4140;                 // charger stopped with the voltage still this high: full
constexpr int FULL_HOLD_MV = 4100;            // 100% holds until a load (the cable gone) pulls it below this
                                              // (on the cable a full battery settled at 4150 on the board)

}  // namespace

int percent_for_mv(int mv) {
    if (mv < 2500) return -1;
    static const int pts[][2] = {{3300, 0},  {3600, 10}, {3700, 25}, {3800, 50},
                                 {3900, 65}, {4000, 80}, {4100, 92}, {4200, 100}};
    constexpr int N = sizeof(pts) / sizeof(pts[0]);
    if (mv <= pts[0][0]) return 0;
    for (int i = 1; i < N; i++) {
        if (mv <= pts[i][0]) {
            const int dv = pts[i][0] - pts[i - 1][0];
            return pts[i - 1][1] + (mv - pts[i - 1][0]) * (pts[i][1] - pts[i - 1][1]) / dv;
        }
    }
    return 100;
}

void Level::window_add(int64_t now_ms, int mv) {
    win_t_[win_head_] = now_ms;
    win_mv_[win_head_] = mv;
    win_head_ = (win_head_ + 1) % WINDOW_N;
    if (win_len_ < WINDOW_N) win_len_++;
}

int Level::window_max(int64_t now_ms) const {
    int best = -1;
    for (int i = 0; i < win_len_; i++) {
        const int k = (win_head_ - 1 - i + WINDOW_N) % WINDOW_N;
        if (now_ms - win_t_[k] > WINDOW_MS) break;  // newest first: the rest is older
        best = std::max(best, win_mv_[k]);
    }
    return best;
}

void Level::resume(const Saved& s) {
    if (s.shown < 0 || s.shown > 100) return;
    shown_ = s.shown;
    jump_mv_ = (s.jump_mv >= 0 && s.jump_mv <= MAX_JUMP_MV) ? s.jump_mv : -1;
    full_ = s.full;
}

int Level::update(int64_t now_ms, int mv, bool charging) {
    if (percent_for_mv(mv) < 0) {  // no battery (or no reading): start over when one shows up
        *this = Level();
        return -1;
    }
    const bool first = !have_prev_;

    if (charging) {
        if (first) {
            if (jump_mv_ < 0) jump_mv_ = DEFAULT_JUMP_MV;
        } else if (!was_charging_) {
            // The cable just went in: the voltage rose by the charge lift (and the load moved to USB). Measured
            // against the best recent reading, the same one the on-battery level comes from. A blip off the
            // charger (the cable wiggled) keeps the old lift: the readings in between were still lifted.
            if (jump_mv_ < 0 || now_ms - off_since_ >= BLIP_MS) {
                const int base = win_len_ ? window_max(now_ms) : prev_mv_;
                jump_mv_ = std::clamp(mv - base, 0, MAX_JUMP_MV);
            }
            cv_since_ = -1;
        }
        int est = std::min(99, percent_for_mv(mv - jump_mv_));
        if (mv >= CV_MV) {
            if (cv_since_ < 0) cv_since_ = last_creep_ = now_ms;
            if (shown_ >= 0 && now_ms - last_creep_ >= CREEP_MS) {
                const int steps = (int)((now_ms - last_creep_) / CREEP_MS);
                last_creep_ += steps * CREEP_MS;
                est = std::max(est, std::min(99, shown_ + steps));
            }
        } else {
            cv_since_ = -1;
        }
        shown_ = full_ ? 100 : std::max(shown_, est);  // while charging the level never goes down
        win_len_ = 0;  // charging readings are no use to the on-battery window
    } else {
        if (first) {
            // Started off the charger, or on the cable with the charge done. After a restart the level settles
            // from where it was, never above it.
            full_ = mv >= FULL_MV || (full_ && mv >= FULL_HOLD_MV);
            settle_until_ = now_ms + SETTLE_MS;
            settle_cap_ = shown_ >= 0 ? shown_ : 100;
        } else if (was_charging_) {
            win_len_ = 0;
            off_since_ = now_ms;
            if (mv >= FULL_MV) {
                full_ = true;  // the charger stopped and nothing pulled the voltage down: done
            } else {
                full_ = false;  // unplugged: settle from where the charging level was, never above it
                settle_until_ = now_ms + SETTLE_MS;
                settle_cap_ = shown_;
            }
        }
        if (full_) {
            if (mv >= FULL_HOLD_MV) {
                shown_ = 100;
            } else {  // a load: the cable came out
                full_ = false;
                win_len_ = 0;
                settle_until_ = now_ms + SETTLE_MS;
                settle_cap_ = 100;
            }
        }
        if (!full_) {
            window_add(now_ms, mv);
            const int est = percent_for_mv(window_max(now_ms));
            if (now_ms < settle_until_) shown_ = std::min(settle_cap_, est);
            else if (est < shown_ || est >= shown_ + RECOVER_PCT) shown_ = est;
        }
    }

    was_charging_ = charging;
    have_prev_ = true;
    prev_mv_ = mv;
    return shown_;
}

}  // namespace battery
