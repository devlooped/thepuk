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

Enable **Jarvis mode** on Grok Bot's page (setup page → **Assistant**) and pick a **Chief bot** (one of the bots on the puk, or the Grok Bot app's chief). The puk switches to a J.A.R.V.I.S.-style HUD ring where every tap talks to the chief bot:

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
- **Assistant:** Switches assistants when more than one provider is built into the firmware. With two, a tap switches to the other one if it is set up; otherwise it opens the chooser (as the Settings' **Assistant** page).
- **Setup:** Shows the setup page QR (or starts hotspot setup mode when offline).
- **Settings:** Opens on-device Settings.
- **X**, in the centre: Closes the panel (as a swipe up).

### On-device Settings

Open from the quick panel (**Settings**) or by pressing and holding the home screen. They open on the list of settings: swipe up/down (or tap upper/lower third) to choose one and tap it to open its page, where the same gestures adjust its value. Swipe left or right to go back: from a page to the list, and from the list out of Settings. The settings:

**Volume**, **Brightness**, **Speech speed** (0.7–1.5×), **Assistant** (when multiple providers are present: one set up shows its plain name and asks **Switch to …?**; one not set up has a gear before its name and asks **Set up …?**, whose **Yes** shows the setup page's QR, opening the page at that assistant), **Wi-Fi** (switch among saved networks in range, or **Add with phone**), **Sleep after**, **Show words** (normal mode), **Interrupt by voice**, **Voice** (Jarvis mode), **Setup page**, **Tutorial**, and **Restart** (it asks **Restart the puk?** first; only **Yes** restarts).

Short-pressing **BOOT** goes back as the swipe does: from a page to the list, and from the list out of Settings. Holding still on the screen closes Settings from anywhere.

### Screen lock

A 4-digit PIN on the puk, set on the setup page's **Device** tab (**Lock with a PIN**, under **Deep sleep after**). The lock turns on once you type
that PIN on the puk too: the puk shows its keypad ("Type the new PIN") for a minute, and its top button cancels.
Once it's on, the puk locks when its screen goes off (light sleep, a short press of BOOT) or after a time you choose
(**Lock after the screen goes off**: right away, 5 min, 15 min or 1 hour), and it starts locked after a restart.
Waking it shows the keypad: the 10 digits round the edge, 1 at the top, and 4 dots in the middle. The 4th digit
unlocks it, with no OK; **Delete** takes back a digit. A wrong PIN shakes the dots. From the 5th wrong PIN in a row,
each one makes the next try wait: 30 s, then twice as long each time, up to an hour, and a restart doesn't shorten it.

While it's locked, only the keypad and BOOT's short press (sleep and wake) do anything: no conversation, quick panel,
settings, or setup QR (BOOT held 5 s does nothing). A bot that speaks up on its own leaves its answer in its chat, as
in standby. A sign-in started from the setup page waits under the keypad until the PIN.

Changing the PIN or when it locks, or turning it off, asks for the current PIN on the setup page. Wrong ones there make
the page wait the same way, but never the puk's keypad. The page is plain http, so a PIN typed there crosses the
Wi-Fi unencrypted, like the Wi-Fi passwords and keys typed there. Forgot it? Flash the firmware again over USB with the
flash erased: that erases its settings (Wi-Fi, sign-ins and keys too) and it starts as new. The lock keeps people who
pick up the puk out; it isn't encryption, and it doesn't close the setup page to people on your Wi-Fi.

### Settings lock

The puk keeps talking, and only its owner changes it (a child's puk, a shared one). Set on the setup page's
**Device** tab (**Lock the settings**): an 8-digit settings PIN, a **Top volume for guests**, and whether **Guests can
change the Wi-Fi**. It turns on once you type that PIN on the puk too ("New settings PIN", for a minute; the top
button cancels).

Locked, a guest keeps talking, Mute, volume up to the top volume, brightness, the levels, swiping between the visible
bots, and the top button's standby; the quick panel has only Mute and the levels (and Wi-Fi when guests can change
it). Holding the screen, or the top button 5 s, asks for the settings PIN, and the puk is yours until the screen dims.
With the screen lock on too, its keypad has an **Owner** key: the settings PIN unlocks both. The setup page asks for
the settings PIN before anything else. It's plain http, so the PIN crosses the Wi-Fi unencrypted, as the passwords
typed there do. Forgot it? Flash the firmware again with the flash erased.

## Gestures

| Gesture | What it does |
|---|---|
| **Swipe left / right** | Switch bot (normal mode) or go back (Settings: to the list, then out) |
| **Swipe down / tap top** | Open quick panel (the X in its centre, a tap on its status, a swipe up, or BOOT closes it) |
| **Tap** (idle) | Start listening |
| **Tap** (listening) | Send immediately |
| **Tap** (thinking / speaking) | Interrupt bot and start listening |
| **Mute / Hang up** | The pill at the bottom during a call: mute the mic (for that call only) or end the call. BOOT does both too: a press mutes, a 1 s hold hangs up (the red half fills as you hold; let go early and nothing happens). With **Call buttons on screen** off (setup page, **Device**) only BOOT does: a small mic-off circle shows while muted (tap it to unmute), and a red circle with a filling ring while BOOT is held |
| **Press and hold** | Open on-device Settings |
| **Tap** (on a notice) | Dismiss notice |
| **BOOT short press** | Back, or close when there is nowhere to go back to: a Settings page returns to the list; the list, the quick panel, a setup QR and the Tutorial close; a question is answered No. With nothing open: in a conversation, mute; otherwise enter/exit pocket standby (screen off, call ended, light sleep; only BOOT wakes it) |
| **BOOT hold 5 s** | Show setup page QR (online) or enter hotspot setup mode (offline) |
| **BOOT held at power-on** | Boot directly into hotspot setup mode |

## Sleep and power

Screen dims after 2 minutes idle. Default timers (configurable on the **Device** tab):

- **Light sleep (10 min):** screen, speaker, and mic power down while Wi-Fi stays connected so incoming task results still arrive. Tap or press BOOT to wake immediately.
- **Deep sleep (1 hour):** full low-power sleep once no tasks are pending. Tap or press BOOT to restart in a few seconds.

Neither sleep activates while charging, during setup/sign-in, or while the setup page is active. Deep sleep also waits
for the cable to come out: a puk on its charger with the battery full stays in light sleep, on Wi-Fi.

## First-run tutorial

On first setup, after your bots sync, an interactive tutorial walks through each gesture one by one (tap, swipe sideways, swipe down, press and hold, BOOT button). Tap **Skip** or press **BOOT** to exit early; view the gesture card any time under **Settings → Tutorial**.

## Talking, tasks, and interrupting

- **Realtime voice calls:** streams 24 kHz PCM over WebSocket to xAI realtime with full acoustic echo cancellation (AEC) so you can talk over the bot naturally to interrupt it (toggle **Interrupt by voice** on the Device tab).
- **Tasks:** requests requiring tools (web search, mail, other bots) are handed to the bot's Grok Bot chat. When a result lands, the puk speaks it if you are on that bot's page, or marks that bot with a coloured dot until you swipe back.
- **Classic fallback:** if a voice call cannot connect and an xAI API key is saved, the puk falls back to xAI STT → Grok Bot chat → xAI TTS for 5 minutes.

## Setup page

Open `http://thepuk.local` (or scan the Setup QR) from any device on the same Wi-Fi network, or `http://192.168.4.1` on the `thepuk-XXXX` hotspot:

- **Network:** manage up to 5 saved 2.4 GHz networks, scan, test passwords before saving, and mark phone hotspots.
  A network whose password you change keeps the one it had until the new one joins: change it on the puk before you
  change it on the router, and the puk stays online in between.
- **Device:** volume, mic sensitivity, brightness, speech speed, interrupt by voice, call buttons on screen, light/deep sleep timers, firmware version, and restart.
- **Assistant:** configure Grok Bot (sign in, sync bots, drag to reorder, hide/show bots, Jarvis mode, chief bot, Show words, optional xAI API key).
  The first sync puts on the puk the bots pinned in the Grok Bot app, and, without a chief there (its starred bot), all
  your bots if you have 5 or fewer, else the first by name when none is pinned. With a chief and nothing else on the
  puk, the puk shows the chief alone. Add the others from **On Grok Bot**.
