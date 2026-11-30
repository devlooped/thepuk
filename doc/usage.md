# Using thepuk

## The screen

```
        ╭──( ((·)) ▭ )──────╮   ← status tab: Wi-Fi and battery
       ╱  ┃   weather   ┃    ╲   ← word pill (when Show words is on)
      │                       │
      │  ╭───╮                │
      │  │● ●│  ┄┄┄┄┄┄┄┄┄┄┄┄  │   ← bot avatar and voice wave
      │  ╰───╯                │
      │                       │
       ╲                     ╱
        ╰───────────────────╯
```

- **Avatar:** each bot renders with its shape and colour from Grok Bot. Bots with a custom picture show that photo inside a colour ring that breathes when idle and pulses with audio. Up to 10 bot photos are cached in the `photos` flash partition.
- **Status tab:** top capsule with Wi-Fi signal and battery. Pull it down or tap at the top for the quick panel.
- **Word pill:** off by default; enable **Show words** (setup page → Assistant → Grok Bot, or on-device Settings) to display spoken words synced to audio in normal mode.

### Jarvis mode

Enable **Jarvis mode** on Grok Bot's page (setup page → **Assistant**) and pick a **Chief bot** (any bot, hidden ones included). The puck switches to a J.A.R.V.I.S.-style HUD ring where every tap talks to the chief bot:

| State | Word | Look |
|---|---|---|
| Idle | ONLINE / STANDBY | Sky blue, still (`ONLINE` while a voice call is open, `STANDBY` once idle) |
| Listening | LISTENING | Cyan; core reacts to mic level |
| Sending | SENDING | Cyan; outer segments fill |
| Thinking | THINKING | Silver; outer segments pulse |
| Speaking | SPEAKING | Teal; core glows with voice output |

Pick the Jarvis voice (`Zenith`, `Rigel`, `Orion`, or `Perseus`) in the setup page or on-device Settings.

### Quick panel

Swipe down from the top (or tap at the top) on any home screen, even mid-conversation:

- **Left bezel arc:** Volume.
- **Right bezel arc:** Brightness.
- **Mute:** Mutes/unmutes the microphone until you turn it back on (the call's own Mute lasts only that call).
- **Sleep:** Enters standby (same as short-pressing BOOT).
- **Assistant:** Switches assistants when more than one provider is built into the firmware.
- **Setup:** Shows the setup page QR (or starts hotspot setup mode when offline).
- **Settings:** Opens on-device Settings.

### On-device Settings

Open from the quick panel (**Settings**) or by pressing and holding the home screen. Swipe left/right between pages; swipe up/down (or tap upper/lower third) to adjust values:

**Volume**, **Brightness**, **Speech speed** (0.7–1.5×), **Assistant** (when multiple providers are present), **Wi-Fi** (switch among saved networks in range, or **Add with phone**), **Sleep after**, **Show words** (normal mode), **Interrupt by voice**, **Voice** (Jarvis mode), **Setup page**, **Tutorial**, **Restart**, and **Done**.

Close settings by tapping **X**, holding still on the screen, tapping **Done**, or short-pressing **BOOT**.

## Gestures

| Gesture | What it does |
|---|---|
| **Swipe left / right** | Switch bot (normal mode) or switch page (Settings) |
| **Swipe down / tap top** | Open quick panel (swipe up or tap centre to close) |
| **Tap** (idle) | Start listening |
| **Tap** (listening) | Send immediately |
| **Tap** (thinking / speaking) | Interrupt bot and start listening |
| **Mute / Hang up** | The pill at the bottom during a call: mute the mic (for that call only) or end the call. BOOT does both too: a press mutes, a 1 s hold hangs up (the red half fills as you hold; let go early and nothing happens). With **Call buttons on screen** off (setup page, **Device**) only BOOT does: a small mic-off circle shows while muted (tap it to unmute), and a red circle with a filling ring while BOOT is held |
| **Press and hold** | Open on-device Settings |
| **Tap** (on a notice) | Dismiss notice (cancels sign-in on a sign-in QR) |
| **BOOT short press** | Close Settings / skip Tutorial; in a conversation, mute; otherwise enter/exit pocket standby (screen off, call ended, light sleep; only BOOT wakes it) |
| **BOOT hold 5 s** | Show setup page QR (online) or enter hotspot setup mode (offline) |
| **BOOT held at power-on** | Boot directly into hotspot setup mode |

## Sleep and power

Screen dims after 2 minutes idle. Default timers (configurable on the **Device** tab):

- **Light sleep (10 min):** screen, speaker, and mic power down while Wi-Fi stays connected so incoming task results still arrive. Tap or press BOOT to wake immediately.
- **Deep sleep (1 hour):** full low-power sleep once no tasks are pending. Tap or press BOOT to restart in a few seconds.

Neither sleep activates while charging, during setup/sign-in, or while the setup page is active.

## First-run tutorial

On first setup, after your bots sync, an interactive tutorial walks through each gesture one by one (tap, swipe sideways, swipe down, press and hold, BOOT button). Tap **Skip** or press **BOOT** to exit early; view the gesture card any time under **Settings → Tutorial**.

## Talking, tasks, and interrupting

- **Realtime voice calls:** streams 24 kHz PCM over WebSocket to xAI realtime with full acoustic echo cancellation (AEC) so you can talk over the bot naturally to interrupt it (toggle **Interrupt by voice** on the Device tab).
- **Tasks:** requests requiring tools (web search, mail, other bots) are handed to the bot's Grok Bot chat. When a result lands, the puck speaks it if you are on that bot's page, or marks that bot with a coloured dot until you swipe back.
- **Classic fallback:** if a voice call cannot connect and an xAI API key is saved, the puck falls back to xAI STT → Grok Bot chat → xAI TTS for 5 minutes.

## Setup page

Open `http://thepuk.local` (or scan the Setup QR) from any device on the same Wi-Fi network, or `http://192.168.4.1` on the `thepuk-XXXX` hotspot:

- **Network:** manage up to 5 saved 2.4 GHz networks, scan, test passwords before saving, and mark phone hotspots.
- **Device:** volume, mic sensitivity, brightness, speech speed, interrupt by voice, call buttons on screen, light/deep sleep timers, firmware version, and restart.
- **Assistant:** configure Grok Bot (sign in, sync bots, drag to reorder, hide/show bots, Jarvis mode, chief bot, Show words, optional xAI API key).
