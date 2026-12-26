# The last crash

When *the puk* crashes (a panic, a task stuck for 10 seconds, an interrupt watchdog, a brownout), it restarts. It
keeps what it needs to tell why across that restart, so the crash can be looked at later without a cable and a serial
monitor open at the time. The code is [main/crash.h](../main/crash.h) and [main/crash.cpp](../main/crash.cpp).

## What is kept

| What | Where | Lasts |
| --- | --- | --- |
| The core dump: every task's registers and stack, as an ELF with a SHA-256 checksum | the `coredump` partition (see [partitions.csv](../partitions.csv)) | until the next crash overwrites it, or it is sent |
| The last 16 KB of log lines | a ring in PSRAM that a restart doesn't clear | until a power cut |
| What the puk was doing: the assistant in use, a call open, uptime, the lowest free internal RAM and PSRAM, and which firmware it was (its version and its ELF's SHA-256) | RTC memory | until a power cut |
| One record of the last crash, and summaries of the last 8 | NVS, namespace `crash` | until the next crash, or a factory reset |

ESP-IDF writes the dump during the panic. The dump leaves out most of RAM: it wouldn't fit, and RAM holds every token
in use. If the dump still doesn't fit the partition, ESP-IDF writes nothing, and the record says `"dump": 0`.
Brownouts also have no dump. The firmware checks the image checksum before reading the ELF and records the
checksum as `dump_sha256` alongside the size. It checks both and the firmware's ELF hash again before returning
dump bytes. For older records it uses the checksum saved separately in the `crash` namespace under `dump`.

On the next start, `crash::init()` puts the rest together into the record:

```json
{"n":3,"reason":"panic","version":"1a2b3c4","uptime_s":412,"provider":"grok","call":true,
 "heap_min":20480,"psram_min":3145728,"dump":61440,"task":"bl_turn","pc":"0x42012345","cause":28,
 "vaddr":"0x00000004","backtrace":["0x42012345","0x42034567"],
 "elf_sha256":"9f86d0…","log":"I (401201) app: …","sent":false}
```

A CPU exception has its `cause` (EXCCAUSE: 28 is a load from a bad address, 20 an instruction fetch from one) and
`vaddr`; a panic with a message (`abort()`, an assert, the task watchdog) has `panic` instead.

`version` and `elf_sha256` name the firmware that crashed, which isn't always the one that writes the record: an
update that crashes before it is confirmed restarts into the previous firmware. So each firmware notes its own in RTC
memory, and the record takes them from there (the ELF's hash from the dump, when there is one). After a power cut that
note is gone, and the record names the firmware running. The ELF's hash is what decodes the dump:

```
idf.py coredump-info                          # over USB, with this build's ELF
esp-coredump info_corefile --core-format raw -c dump.bin build/thepuk.elf
```

The summaries are the record without its log and backtrace, newest first. One dump is kept, so a crash loop shows
in the summaries instead.

## Safe mode

Three crashes in a row, each within 60 seconds of starting, start the puk in safe mode: no assistant answers, and
none fetches its bots. The setup page and USB work, so the puk stays up long enough to look at the crash, and an
update can fix it. A normal restart or a power cut ends safe mode. Brownouts don't count (another restart doesn't fix
a flat battery), and neither does a firmware still on probation after an update over Wi-Fi: the bootloader goes back
to the previous firmware instead, and that crash doesn't count against the previous firmware either.

## For a firmware that embeds this one

Nothing is sent anywhere. An extension gets `ext::on_crash_recorded()` after a crash, at start-up, and reads the
record (`crash::record()`), the summaries (`crash::history()`) and the dump (`crash::dump_size()`,
`crash::read_dump()`). Once it has sent them, `crash::mark_sent()` erases the dump and marks the record sent.
For a record sent alone, `crash::mark_sent(false)` leaves the dump partition untouched. The extension can
add fields of its own to the record with `crash::annotate()` (an id of the device, say), so they travel with it
however it's read, over USB too.

`crash::log_tail()` returns this run's log lines, for a console or a page.

Off the puk (a simulator, a hosted build) every call does nothing.
