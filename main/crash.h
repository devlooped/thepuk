#pragma once

// The last crash, kept across the restart that follows it (doc/crash.md).
//
// A crash (a panic, an interrupt or task watchdog, a brownout) restarts the puck. Three things survive the restart:
// - the core dump ESP-IDF writes to the "coredump" partition (one: the last crash overwrites it);
// - the log lines from before it, in a ring in memory that a restart keeps and a power cut clears;
// - what the puck was doing (the assistant, a call open, uptime, the heap's low points) and which firmware it was, in
//   RTC memory: the firmware that reads them may be another (an update that crashes before it is confirmed).
// On the next start, init() puts them together into one record, saved with the puck's settings, and keeps a short
// summary of the last 8 crashes. Nothing here sends anything: an extension can (ext::on_crash, read_dump()).
//
// Off the puck (the simulator, hosted builds) every call is a no-op: no record, no dump, never safe mode.

#include <cstddef>
#include <string>

namespace crash {

// The first line of app_main: every log line also goes into the ring, so it holds the start-up's lines too.
void init_log();

// After settings::init(): after a crash, writes its record (returns true then), and counts quick crashes.
bool init();

// Three crashes in a row, each within 60 s of starting: this run starts with no assistant, only the setup page and
// USB, so it stays up long enough to send the report. A firmware not yet confirmed (an update on probation) is left
// to the bootloader's rollback instead. A normal restart or a power cut ends it.
bool safe_mode();

// What the puck is doing, for the record of a crash: the assistant in use, and a call open (the app's tick).
void note(const char* provider, bool call_open);
// Light sleep: pauses the 1 Hz context refresh timer while sleeping, refreshes and resumes on wake.
void set_dozing(bool on);

// The last crash's record as JSON, "" if there is none: when, why, where (task, PC, backtrace, the panic's reason),
// what the puck was doing, and the log lines from before it. `sent` says whether mark_sent() was called since.
std::string record();
// The last 8 crashes, newest first, as a JSON array of short summaries (a crash loop shows even when one dump is kept).
std::string history();
bool unsent();  // a record not yet sent

// Only the verified core dump belonging to this record. Zero if absent, stale or damaged.
size_t dump_size();
bool read_dump(size_t offset, void* buf, size_t len);
// Mark the record sent. Pass false for a record sent alone to leave unrelated flash contents intact.
void mark_sent(bool erase_dump = true);
// Adds a field of the extension's own to the last crash's record, or replaces it ("" removes it): what it needs to
// see in the record wherever it's read, such as an id of the device. Not a secret: the record is stored as is and
// read back over USB. Keys the record has itself ("reason", "log" ...) are refused. False without a record.
bool annotate(const char* key, const std::string& value);

// The last `max` bytes of this run's log lines (a console, a page).
std::string log_tail(size_t max);

}  // namespace crash
