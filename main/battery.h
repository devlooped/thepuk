#pragma once
// Battery level from the battery voltage, the only thing the board measures (no fuel gauge, no current sense).
// Pure logic, no ESP-IDF: board.cpp feeds it a reading every few seconds (doc/hardware.md#battery).
//
// The voltage lies in three ways, and each one is handled here:
// - On battery, the load (screen, Wi-Fi, speaker) pulls it down for as long as it lasts: the level comes from the
//   highest reading of the last few minutes, the one closest to the resting voltage.
// - On the cable, the charge current pushes it up (the system then runs from USB, so the battery only sees the
//   charge): the jump measured when the cable goes in is taken off again, and once the charger holds the battery at
//   its full voltage the level creeps up with time instead.
// - The charger stops when the battery is full and the voltage stays high: that is 100%.
#include <cstdint>

namespace battery {

// Percent for a voltage, from the discharge curve. Below 2500 mV there is no battery: -1.
int percent_for_mv(int mv);

class Level {
public:
    // One reading: time (ms, monotonic), battery mV, and the charger's status pin (true = charging).
    // Returns the level to show, 0..100, or -1 without a battery.
    int update(int64_t now_ms, int mv, bool charging);
    int level() const { return shown_; }
    // The charger stopped with the battery full and its voltage still up: the cable is in, though the charger's pin
    // says "not charging".
    bool full() const { return full_; }

    // What survives a restart (an update, a crash): carried in memory the restart leaves alone (board.cpp), so a
    // puck that restarts on the cable keeps its level and the measured charge lift instead of guessing.
    struct Saved {
        int shown, jump_mv;
        bool full;
    };
    Saved save() const { return {shown_, jump_mv_, full_}; }
    void resume(const Saved& s);  // before the first update

private:
    static constexpr int WINDOW_N = 48;  // on-battery readings kept (4 min at one every 5 s)
    int64_t win_t_[WINDOW_N] = {};
    int win_mv_[WINDOW_N] = {};
    int win_len_ = 0, win_head_ = 0;
    int64_t settle_until_ = 0;  // after boot or unplugging: the level follows the readings both ways until then
    int settle_cap_ = 100;      // ...but never above what it showed before

    int shown_ = -1;
    bool was_charging_ = false;
    bool have_prev_ = false;
    int prev_mv_ = 0;
    int jump_mv_ = -1;              // how much the charge current lifts the voltage; -1: not measured yet
    int64_t off_since_ = 0;         // when the charger last stopped
    int64_t cv_since_ = -1;         // when the charger started holding the battery at full voltage
    int64_t last_creep_ = 0;
    bool full_ = false;             // the charger finished; holds 100% while the voltage stays up

    void window_add(int64_t now_ms, int mv);
    int window_max(int64_t now_ms) const;
};

}  // namespace battery
