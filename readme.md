<p align="center">
  <img src="doc/media/logo.svg" alt="the puk" width="256">
</p>

<p align="center">
  <a href="osmfeula.txt"><img src="https://img.shields.io/badge/EULA-OSMF-blue?labelColor=black&color=C9FF30" alt="EULA"></a>
  <a href="license.txt"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="License"></a>
</p>

**Open-source ESP32-S3 voice puk firmware, which we affectionately call the puk.** Built with ESP-IDF 5.5 and LVGL 9 for an off-the-shelf round AMOLED ESP32-S3 board: swipe to pick a bot, tap to talk, and it answers out loud in its own voice while the words stream on screen.

Part of **[open puk](https://puk.bot/open/)**, the puk's open-source side: this firmware and [thepuk for Android](https://github.com/devlooped/thepuk-android), which runs the same code on a tablet, a TV or a photo frame you already have.

This repository is the open core of the puk, with Grok built in. The puk itself lives at [puk.bot](https://puk.bot): there you can see it in use, buy the board it runs on, and install it from your browser without building anything. That version also works with ChatGPT, Claude and Muse.

<p align="center">
  <img src="doc/media/jarvis.png" width="220" alt="Jarvis mode: one chief bot behind a HUD ring">
  <img src="doc/media/bot.png" width="220" alt="A bot with its own avatar shape and colour">
</p>

> [!IMPORTANT]
> **Unofficial.** *The puk* is a hobby project, not affiliated with or endorsed by xAI or the makers of the Grok Bot app. It talks to Grok Bot through the desktop app's **private** protocol, which can change without notice and may not be allowed by the service's terms. Use it at your own risk, with your own account.

## What it does

- **Your bots, synced.** Sign in to your Grok Bot account (QR code on *the puk*) and your bots appear with their names, avatars, custom photos, and voices.
- **Real voice calls.** Tap and talk: speech-to-speech on xAI's realtime API, in the bot's voice and with its instructions. Talk over the bot to interrupt it and say something else, or tap to stop it.
- **Real work.** Ask for something that needs tools (web, mail, another bot) and it is handed to the bot's own chat, with its memory and tools. *The puk* speaks the result when it lands.
- **Jarvis mode.** Optional HUD ring instead of avatars, where every tap talks to one chief bot ([details](doc/usage.md#jarvis-mode)).
- **Interactive tutorial.** Guided gesture lessons on first setup, played again from Settings → Tutorial and ending on a reference card.
- **Word-by-word display.** Optional Spritz-style pill synced to the voice output.
- **No server of your own.** *The puk* talks straight to Grok Bot and xAI. An optional xAI API key enables a speech-to-text and text-to-speech fallback.
- **On-device setup portal.** Scan a QR code to join *the puk*'s hotspot, pick your Wi-Fi on a phone-friendly setup page, done. Remembers up to 5 networks, including a phone hotspot for when you are out.
- **Pluggable provider architecture.** Assistants sit behind a clean `provider::Provider` interface (`providers/`), ready for additional voice backends such as [Meta Muse](https://github.com/facebookincubator/muse-gadget-sdk/tree/main/esp32).

## Hardware

One board, nothing to solder:

| Part | Notes | Where to buy |
|---|---|---|
| **Waveshare ESP32-S3-Touch-AMOLED-1.43C** | ESP32-S3 (8 MB flash, 8 MB PSRAM), 1.43″ 466×466 round AMOLED, touch, dual mics, speaker amp, battery charger | [Amazon](https://www.amazon.com/s?k=Waveshare+ESP32-S3-Touch-AMOLED-1.43C) · [Waveshare](https://www.waveshare.com/esp32-s3-touch-amoled-1.43c.htm) |
| USB-C **data** cable | For flashing and power | Any |
| 3.7 V LiPo, MX1.25 plug (optional) | To use it unplugged. SKU 34383 comes with one; 34384 doesn't. | Usually bundled |

Make sure you get the **1.43C** (the "C" variant: CO5300 panel, CST820 touch, ES8311/ES7210 audio). Other Waveshare 1.43″ boards use different chips and won't work as-is. Details, pinout notes, and buying tips: [doc/hardware.md](doc/hardware.md).

Without a screen, it also runs on Seeed's **reSpeaker XVF3800 with XIAO ESP32S3**, a 4-mic array with its own echo canceller and one button: [doc/hardware.md](doc/hardware.md#without-a-screen-respeaker-xvf3800-with-xiao-esp32s3).

You also need a **2.4 GHz Wi-Fi network** (or a phone hotspot) and a **Grok Bot account** with at least one bot.

## Quick start

1. **Clone, build, and flash** (Windows with Git, PowerShell 7, and Python 3.9–3.13 on PATH):

   ```powershell
   git clone https://github.com/devlooped/thepuk
   cd thepuk
   pwsh ./build.ps1 -Flash
   ```

   `build.ps1` sets up ESP-IDF 5.5 in `.tools/espressif`, builds the firmware, auto-detects the plugged-in ESP32-S3 COM port (or pass `-Port COM5`), and flashes it. Add `-Monitor` to attach the serial console afterwards.

   On Linux/macOS with ESP-IDF 5.5 sourced:

   ```bash
   idf.py set-target esp32s3
   idf.py build flash monitor
   ```

   If the board isn't detected: hold **BOOT**, press **PWR**, release BOOT, and flash again.

2. **Set it up:** scan the QR code on *the puk* to join its `thepuk-XXXX` hotspot, pick your Wi-Fi on `http://192.168.4.1`, then sign in to Grok Bot by tapping the screen. Full walkthrough: [Getting started](doc/getting-started.md).

## Documentation

| | |
|---|---|
| [Getting started](doc/getting-started.md) | From a new board to your first conversation |
| [Using *the puk*](doc/usage.md) | Gestures, normal & Jarvis modes, quick panel, settings, Wi-Fi |
| [Hardware](doc/hardware.md) | The 1.43C board, pinout, buttons, battery |
| [Architecture](doc/architecture.md) | Core modules, provider interface, audio & UI pipeline |
| [Security](SECURITY.md) | Secret sealing, threat model, reporting vulnerabilities |

## Gestures

| Gesture | Action |
|---|---|
| Swipe left/right | Change bot (not during a conversation) |
| Tap | Idle: start listening. Listening: send now. Thinking/speaking: stop the bot and listen (or talk over it). A tap never ends a call. |
| Mute / Hang up | During a conversation, the pill at the bottom of the screen; also Back/Sleep: press to mute, hold 1 s to hang up. One mute, the quick panel's too: it stays off until turned back on, and the home screen shows it |
| Swipe down (from the top), or tap the status tab | Quick panel: volume and brightness on the bezel, Mute, Sleep, Assistant, Setup QR, and Settings; the X in its middle closes it |
| Press and hold | On-device Settings (not during a conversation) |
| Back/Sleep short press | Back or close what is open (Settings, the quick panel, a QR). With nothing open: in a conversation, mute; otherwise standby (screen off, call hung up, light sleep; touches ignored until pressed again). Back/Sleep is the board's BOOT button, the side button farther from the USB-C port |
| Back/Sleep hold 5 s | QR to the setup page (on Wi-Fi), or setup mode with the hotspot (offline) |

## Repository layout

```
main/            core ESP-IDF firmware: board, battery, audio + AEC, app state machine, Wi-Fi, setup portal, provider seam
  ui/            LVGL 9 UI: bot avatars (SDF shapes & photos), Jarvis HUD, quick panel, settings drum, tutorial, fonts
  web/           embedded on-device setup portal (portal.html)
providers/       assistant backends registered in providers/providers.cmake
  grok/          Grok Bot: realtime voice calls, classic xAI STT/TTS fallback, Jarvis mode, tool tasks
tools/           ESP-IDF environment helpers and provider boundary check
doc/             documentation and media
```

<!-- include https://github.com/devlooped/.github/raw/main/osmf.md -->
## Open Source Maintenance Fee

To ensure the long-term sustainability of this project, users of this package who generate
revenue must pay an [Open Source Maintenance Fee](https://opensourcemaintenancefee.org).
While the source code is freely available under the terms of the [License](license.txt),
this package and other aspects of the project require [adherence to the Maintenance Fee](osmfeula.txt).

To pay the Maintenance Fee, [become a Sponsor](https://github.com/sponsors/devlooped) at the proper
OSMF tier. A single fee covers all of [Devlooped packages](https://www.nuget.org/profiles/Devlooped).
<!-- https://github.com/devlooped/.github/raw/main/osmf.md -->

## License

[MIT](license.txt) · [OSMF EULA](osmfeula.txt). Third-party components keep their own licenses: fonts in `main/ui/fonts` are generated from Inter and JetBrains Mono (SIL OFL 1.1), LVGL is MIT, and ESP-IDF and its components are Apache-2.0. "Grok" and "xAI" are trademarks of their owners; this project only uses the names to say what it works with.

<!-- include https://github.com/devlooped/sponsors/raw/main/footer.md -->
---

# Sponsors

[![Clarius Org](https://avatars.githubusercontent.com/u/71888636?v=4&s=39 "Clarius Org")](https://github.com/clarius)
[![MFB Technologies, Inc.](https://avatars.githubusercontent.com/u/87181630?v=4&s=39 "MFB Technologies, Inc.")](https://github.com/MFB-Technologies-Inc)
[![SandRock](https://avatars.githubusercontent.com/u/321868?u=99e50a714276c43ae820632f1da88cb71632ec97&v=4&s=39 "SandRock")](https://github.com/sandrock)
[![DRIVE.NET, Inc.](https://avatars.githubusercontent.com/u/15047123?v=4&s=39 "DRIVE.NET, Inc.")](https://github.com/drivenet)
[![Keith Pickford](https://avatars.githubusercontent.com/u/16598898?u=64416b80caf7092a885f60bb31612270bffc9598&v=4&s=39 "Keith Pickford")](https://github.com/Keflon)
[![Thomas Bolon](https://avatars.githubusercontent.com/u/127185?u=7f50babfc888675e37feb80851a4e9708f573386&v=4&s=39 "Thomas Bolon")](https://github.com/tbolon)
[![Jacob Foshee](https://avatars.githubusercontent.com/u/480334?v=4&s=39 "Jacob Foshee")](https://github.com/jfoshee)
[![](https://avatars.githubusercontent.com/u/33566379?u=bf62e2b46435a267fa246a64537870fd2449410f&v=4&s=39 "")](https://github.com/Mrxx99)
[![Eric Johnson](https://avatars.githubusercontent.com/u/26369281?u=41b560c2bc493149b32d384b960e0948c78767ab&v=4&s=39 "Eric Johnson")](https://github.com/eajhnsn1)
[![Jonathan ](https://avatars.githubusercontent.com/u/5510103?u=98dcfbef3f32de629d30f1f418a095bf09e14891&v=4&s=39 "Jonathan ")](https://github.com/Jonathan-Hickey)
[![Ken Bonny](https://avatars.githubusercontent.com/u/6417376?u=569af445b6f387917029ffb5129e9cf9f6f68421&v=4&s=39 "Ken Bonny")](https://github.com/KenBonny)
[![Simon Cropp](https://avatars.githubusercontent.com/u/122666?v=4&s=39 "Simon Cropp")](https://github.com/SimonCropp)
[![agileworks-eu](https://avatars.githubusercontent.com/u/5989304?v=4&s=39 "agileworks-eu")](https://github.com/agileworks-eu)
[![Zheyu Shen](https://avatars.githubusercontent.com/u/4067473?v=4&s=39 "Zheyu Shen")](https://github.com/arsdragonfly)
[![Vezel](https://avatars.githubusercontent.com/u/87844133?v=4&s=39 "Vezel")](https://github.com/vezel-dev)
[![ChilliCream](https://avatars.githubusercontent.com/u/16239022?v=4&s=39 "ChilliCream")](https://github.com/ChilliCream)
[![4OTC](https://avatars.githubusercontent.com/u/68428092?v=4&s=39 "4OTC")](https://github.com/4OTC)
[![domischell](https://avatars.githubusercontent.com/u/66068846?u=0a5c5e2e7d90f15ea657bc660f175605935c5bea&v=4&s=39 "domischell")](https://github.com/DominicSchell)
[![Adrian Alonso](https://avatars.githubusercontent.com/u/2027083?u=129cf516d99f5cb2fd0f4a0787a069f3446b7522&v=4&s=39 "Adrian Alonso")](https://github.com/adalon)
[![torutek](https://avatars.githubusercontent.com/u/33917059?v=4&s=39 "torutek")](https://github.com/torutek)
[![Ryan McCaffery](https://avatars.githubusercontent.com/u/16667079?u=c0daa64bb5c1b572130e05ae2b6f609ecc912d4d&v=4&s=39 "Ryan McCaffery")](https://github.com/mccaffers)
[![Seika Logiciel](https://avatars.githubusercontent.com/u/2564602?v=4&s=39 "Seika Logiciel")](https://github.com/SeikaLogiciel)
[![Andrew Grant](https://avatars.githubusercontent.com/devlooped-user?s=39 "Andrew Grant")](https://github.com/wizardness)
[![eska-gmbh](https://avatars.githubusercontent.com/devlooped-team?s=39 "eska-gmbh")](https://github.com/eska-gmbh)
[![Geodata AS](https://avatars.githubusercontent.com/u/5946299?v=4&s=39 "Geodata AS")](https://github.com/geodata-no)
[![Röbbek Capital](https://avatars.githubusercontent.com/u/116765313?v=4&s=39 "Röbbek Capital")](https://github.com/Roebbek-Capital)
[![Schüco](https://avatars.githubusercontent.com/u/125355474?v=4&s=39 "Schüco")](https://github.com/schueco)
[![Vertica Open Source Fund](https://avatars.githubusercontent.com/u/359072813?v=4&s=39 "Vertica Open Source Fund")](https://github.com/Vertica-Open-Source-Fund)
[![codefortynine](https://avatars.githubusercontent.com/devlooped-team?s=39 "codefortynine")](https://github.com/codefortynine)

[![Sponsor this project](https://avatars.githubusercontent.com/devlooped-sponsor?s=118 "Sponsor this project")](https://github.com/sponsors/devlooped)

[Learn more about GitHub Sponsors](https://github.com/sponsors)
<!-- https://github.com/devlooped/sponsors/raw/main/footer.md -->
