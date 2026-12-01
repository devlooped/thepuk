# Architecture

## Overview

thepuk is a C++17 ESP-IDF 5.5 application built on LVGL 9 for the Waveshare ESP32-S3-Touch-AMOLED-1.43C.

```
main/
  main.cpp             startup, NVS, secrets, settings, bots, providers, board, audio, app
  app.h / app.cpp      event-driven state machine (idle, listen, think, speak, sleep, notices)
  board.h / board.cpp  CO5300 QSPI AMOLED, CST820 touch, LVGL lock, power/sleep, ADC
  battery.h / .cpp     voltage filtering and charge-state estimation
  audio.h / audio.cpp  ES8311/ES7210 I2S 24 kHz duplex audio, VAD, playback queue
  echo.h / echo.cpp    acoustic echo cancellation using ES7210 hardware reference slot
  resample.h / .cpp    16 kHz ↔ 24 kHz resampler for AEC
  net.h / net.cpp      Wi-Fi station (up to 5 networks + hotspot priority), setup AP, DNS, mDNS
  portal.h / .cpp      embedded HTTP server and JSON API serving main/web/portal.html
  portal_peer_esp.cpp  peer IP/MAC tracking for setup-page activity
  settings.h / .cpp    persistent NVS settings + dynamic per-provider key/value store
  crash.h / .cpp       the last crash across a restart: core dump, log ring, record, safe mode (doc/crash.md)
  secret.h / .cpp      AES-256-GCM sealing of secrets in NVS
  secret_key_esp.cpp   ESP32-S3 hardware HMAC eFuse per-device sealing key
  bots.h / bots.cpp    per-provider bot roster storage and ordering
  botlink.h / .cpp     active-provider voice & event facade
  provider.h / .cpp    provider::Provider interface and registry
  httpc.h / httpc_esp.cpp  HTTPS client helper (mbedTLS + ESP cert bundle)
  ws.h / ws_esp.cpp    WebSocket client helper
  util.h               JSON, base64, SHA-256, and string utilities
  ext.h / ext_default.cpp  optional extension hooks (no-op defaults in standalone builds)
  ui/                  LVGL 9 UI: bot pages, Jarvis HUD, quick panel, settings drum, tutorial,
                       status tab, cached PNG photos (photos_store_esp.cpp), fonts
  web/portal.html      standalone on-device setup portal (embedded uncompressed)
providers/
  providers.cmake      compile-time provider registration list
  grok/                Grok Bot provider (device-code auth, roster sync, realtime voicecall,
                       tool task bridge, classic xAI STT/TTS fallback, Jarvis mode)
```

## Provider boundary

All assistant-specific code lives under `providers/<id>/` and implements `provider::Provider` (`main/provider.h`). Core firmware (`main/`) never includes provider headers directly — it discovers compiled-in providers through `provider::all()` / `provider::active()`.

Run `python tools/provider_boundary.py --strict` to verify that `main/` contains zero direct references to provider internals.

### Adding a new provider (e.g. Meta Muse)

1. Create `providers/<id>/` with a `provider.cpp` implementing `provider::Provider` (auth/linking, roster/bots, voice call session via `botlink`, optional custom settings and UI scene) and a `sources.cmake` listing its sources.
2. Register the directory and ID in `providers/providers.cmake` (or pass `THEPUK_PROVIDER_DIRS` / `THEPUK_PROVIDER_IDS` from CMake).
3. Core UI, audio capture/AEC, Wi-Fi, setup portal, and power management work automatically with the new provider.

## Audio pipeline

- **Hardware:** ES8311 DAC/amp + ES7210 4-slot TDM ADC at 24 kHz, 16-bit mono. Slot 0 is the primary mic; slot 1 is the board's electrical reference of the speaker output.
- **AEC:** `echo.cpp` resamples 24 kHz ↔ 16 kHz (`resample.cpp`) for ESP-SR acoustic echo cancellation so voice barge-in works while the speaker is active.
- **Voice calls:** `providers/grok/voicecall.cpp` streams 24 kHz PCM over TLS WebSocket directly to xAI realtime, feeding incoming audio into `audio::play()` and synced text into the word pill.

## Networking and setup

- **Multi-network Wi-Fi:** saves up to 5 credentials (sealed in NVS), preferring home networks over phone hotspots and periodically checking for home Wi-Fi when on a hotspot.
- **Setup portal:** `main/portal.cpp` serves `main/web/portal.html` and exposes `/api/state`, `/api/settings`, `/api/wifi/*`, `/api/bots`, `/api/account/<provider>`, and `/api/photo/<id>`.
- **Power saving:** modem sleep (`WIFI_PS_MIN_MODEM`) while idle; wakes radio automatically during voice calls, sign-in, and active setup-page browsing.
