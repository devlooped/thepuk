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

- **Avatar:** each bot renders with its shape and colour from Grok Bot. Bots with a custom picture show that photo inside a colour ring that breathes when idle and pulses with audio. Up to 10 bot photos are cached in the `photos` flash partition. With two or more bots, the bot's name and curved page dots appear along the bottom rim for 2 seconds on wake and after a swipe. A name too long for the rim slides through it once, and they stay until its end has shown.
- **Status tab:** top capsule with Wi-Fi signal and battery. Pull it down, or tap it, for the quick panel.
- **Word pill:** off by default; enable **Show words** (setup page → Assistant → Grok Bot, or on-device Settings) to display spoken words synced to audio in normal mode.

### Jarvis mode

Enable **Jarvis mode** on Grok Bot's page (setup page → **Assistant**) and pick a **Chief bot** (one of the bots on the puk, or the Grok Bot app's chief). The puk switches to a J.A.R.V.I.S.-style HUD ring where every tap talks to the chief bot:

| State | Word | Look |
|---|---|---|
| Idle | ONLINE / READY | Sky blue, still (`ONLINE` while a voice call is open, `READY` once idle) |
| Listening | LISTENING | Cyan; core reacts to mic level |
| Sending | SENDING | Cyan; outer segments fill |
| Thinking | THINKING | Silver; outer segments pulse |
| Speaking | SPEAKING | Teal; core glows with voice output |

Pick the Jarvis voice (`Zenith`, `Rigel`, `Orion`, or `Perseus`) in the setup page or on-device Settings.

### Quick panel

Swipe down from the top (or tap the status tab) on any home screen, even mid-conversation. Tap the **X** in the centre, swipe up, or press **Back/Sleep** to close it; it also closes automatically after 15 seconds untouched.

- **Status row:** Battery and percent at the top (inert), and the network name below it: tap the network name to open the Wi-Fi page when allowed (it no longer closes the panel).
- **Left bezel arc:** Volume (labelled **Volume** the first time the panel opens). Drag along it; a touch alone changes nothing (take the knob, or drag from anywhere on that half and the level moves by as much as the finger). While dragging, the speaker icon and percentage (`%`) show in the centre.
- **Right bezel arc:** Brightness (labelled **Brightness** the first time), the same way, showing the sun icon and percentage while dragging.
- **Button names:** A dial button (and the **X**) lights while pressed, and shows its name under the battery; sliding off cancels the tap.
- **Mute:** Mutes/unmutes the microphone until you turn it back on: the same mute as the call's Mute and Back/Sleep's press in a conversation, so it stays off from one conversation to the next. A mic while it's on, struck through on amber while it's off; muted, the home screen shows an amber mic-off glyph in the status tab (**MIC OFF** in Jarvis mode). A restart turns it back on.
- **Sleep / Hang up:** Outside a conversation, enters standby (same as short-pressing Back/Sleep with nothing open). During a conversation, turns into a red **Hang up** handset that ends the call and closes the panel without entering standby.
- **Assistant:** When more than one provider is built into the firmware, opens the chooser list (as on the Settings' **Assistant** page) so it always asks before switching.
- **Setup:** Shows the setup page QR (or starts hotspot setup mode when offline).
- **Settings:** Opens on-device Settings.
- **X**, in the centre: Closes the panel (as a swipe up).

### On-device Settings

Open from the quick panel (**Settings**) or by pressing and holding the home screen (not during a conversation). They open on the list of settings: swipe up/down (or tap upper/lower third) to choose one and tap it to open its page, where the same gestures adjust its value. On level pages (**Volume**, **Brightness**, **Speech speed**), higher values sit above and lower values below, with small **+** and **−** marks: tapping the upper third raises the level and the lower third lowers it, while a drag rolls the drum with your finger (pulling down brings the higher values down into the middle; lists stay as they are). Swipe left or right to go back: from a page to the list, and from the list out of Settings. The settings:

**Volume**, **Brightness**, **Text size** (**Smaller**, **Normal** by default, or **Larger**, applied at once; **Smaller** is the size the puk had; a notice or a hint with more words than the round screen has room for there, such as the lines round a QR, shows them a size smaller), **Speech speed** (0.7–1.5×), **Assistant** (when multiple providers are present: rolling to one only shows it, with **Tap to switch** under it, and going back leaves it; a tap on it asks: one set up shows its plain name and asks **Switch to …?**; one not set up has a wrench before its name and asks **Set up …?**, whose **Set up** shows the setup page's QR, opening the page at that assistant), **Wi-Fi** (switch among saved networks in range, or **Add with phone**), **Light sleep**, **Show words** (normal mode), **Interrupt by voice**, **Sounds** (on by default: a falling chime when a conversation ends, two low notes with an error, a tick for Mute on or off and for each PIN key, never over the bot's voice or into an open microphone; the chime that starts a conversation plays either way, as it says the puk listens), **Voice** (Jarvis mode), **Setup page**, **Tutorial**, **About** (Open Puk, its firmware's version, and the commit and day it was built), and **Restart** (it asks **Restart the puk?** first; only **Restart** restarts).

Each question has **Cancel** and a button that says what it does: **Switch**, **Join**, **Set up**, **Add**, **Restart**. During a conversation, switching assistant or joining a network ends it, and the question says so (**End call and join Office?**).

Short-pressing **Back/Sleep** goes back as the swipe does: from a page to the list, and from the list out of Settings. Holding still on the screen closes Settings from anywhere.

### Screen lock

A 4-digit PIN on the puk, set on the setup page's **Device** tab (**Lock with a PIN**, under **Deep sleep after**). The lock turns on once you type
that PIN on the puk too: the puk shows its keypad ("Type the new PIN") for a minute, and **Back/Sleep** cancels.
Once it's on, the puk locks when its screen goes off (light sleep, a short press of Back/Sleep) or after a time you choose
(**Lock after the screen goes off**: right away, 5 min, 15 min or 1 hour), and it starts locked after a restart.
Waking it shows the keypad: the 10 digits round the edge, 1 at the top, and 4 dots in the middle. A digit lights
while you press it and is typed when you lift your finger on it; slide off it to give it up. The 4th digit unlocks it, with no OK; **Delete**, a pill under the dots, takes back a digit. A wrong PIN shakes the dots and says **Incorrect PIN** for 2 s. From the 5th wrong PIN in a row,
each one makes the next try wait: 30 s, then twice as long each time, up to an hour, and a restart doesn't shorten it.

While it's locked, only the keypad and Back/Sleep's short press (sleep and wake) do anything: no conversation, quick
panel, settings, or setup QR (Back/Sleep held 5 s does nothing). A bot that speaks up on its own leaves its answer in its chat, as
in standby. A sign-in started from the setup page waits under the keypad until the PIN.

Changing the PIN or when it locks, or turning it off, asks for the current PIN on the setup page. Wrong ones there make
the page wait the same way, but never the puk's keypad. The page is plain http, so a PIN typed there crosses the
Wi-Fi unencrypted, like the Wi-Fi passwords and keys typed there. Forgot it? Flash the firmware again over USB with the
flash erased: that erases its settings (Wi-Fi, sign-ins and keys too) and it starts as new. The lock keeps people who
pick up the puk out; it isn't encryption, and it doesn't close the setup page to people on your Wi-Fi.

### Settings lock

The puk keeps talking, and only its owner changes it (a child's puk, a shared one). Set on the setup page's
**Device** tab (**Lock the settings**): an 8-digit settings PIN, a **Top volume for guests**, and whether **Guests can
change the Wi-Fi**. It turns on once you type that PIN on the puk too ("New settings PIN", for a minute;
Back/Sleep cancels).

Locked, a guest keeps talking, Mute, volume up to the top volume, brightness, the levels, swiping between the visible
bots, and Back/Sleep's standby; the quick panel has only Mute and the levels (and Wi-Fi when guests can change
it). Holding Back/Sleep 5 s asks for the settings PIN, and the puk is yours until the screen dims; holding the
screen does nothing while it is locked.
With the screen lock on too, its keypad has an **Owner** key: the settings PIN unlocks both. The setup page asks for
the settings PIN before anything else. It's plain http, so the PIN crosses the Wi-Fi unencrypted, as the passwords
typed there do. Forgot it? Flash the firmware again with the flash erased.

## Gestures

| Gesture | What it does |
|---|---|
| **Swipe left / right** | Switch bot (normal mode; the page must move 70 px, and not during a conversation, where the pages stay put) or go back (Settings: to the list, then out) |
| **Swipe down / tap the tab** | Open quick panel (the X in its centre, a swipe up, or Back/Sleep closes it) |
| **Tap** (idle) | Start listening. The face squeezes a little under the finger and springs back when it lifts or becomes a swipe or a pull. A press that moves 16 px or more is a swipe, not a tap |
| **Tap** (listening) | Send immediately. With nothing to send (nothing heard yet, or an assistant that hears the pause itself and keeps the conversation open) the face pulses once and listening goes on |
| **Tap** (thinking / speaking) | Interrupt bot and start listening |
| **Mute / Hang up** | The pill at the bottom during a call: mute the mic (amber while it's off; the quick panel's Mute too, so the next call starts muted until you turn it back on) or end the call. Mute takes a tap anywhere in the lower left; Hang up only on its half of the pill and 14 px round it, and not in the pill's first 0.4 s. Back/Sleep does both too: a single press mutes/unmutes, and a quick double-click or a 1 s hold hangs up (from 0.3 s to 1 s the red half fills; let go early and it cancels). With **Call buttons on screen** off (setup page, **Device**) only Back/Sleep does: a small amber mic-off circle shows while muted (tap it to unmute), and a red circle with a filling ring while Back/Sleep is held |
| **Press and hold** | Open on-device Settings: a finger held still for 0.7 s, a ring filling round the edge from 0.3 s. Not during a conversation, nor while the settings are locked for guests |
| **Tap** (on a notice) | Dismiss notice (a QR's line says **Tap to close**). Setup mode's QR stays while the puk is offline: its line says what a hold shows (**Hold for the password**, **Hold for the address**); on Wi-Fi a tap closes it, and the hotspot with it |
| **Back/Sleep short press** | Back, or close when there is nowhere to go back to: a Settings page returns to the list; the list, the quick panel, a setup QR and the Tutorial close; a question is answered No (Settings': Cancel). With nothing open: in a conversation, a single press mutes/unmutes and a quick double-click hangs up; from sleep or standby, one press wakes the screen and a subsequent press on the idle home screen starts a call with the last agent used (if any); otherwise enter pocket standby (call ended; the screen says **Standby**, **Press Back/Sleep to wake** for under a second, then goes off; light sleep; only Back/Sleep wakes it). Back/Sleep is the side button farther from the USB-C port, the board's BOOT |
| **Back/Sleep hold 5 s** | Outside a conversation, shows **Keep holding for setup** with a filling ring from 0.6 s (letting go before 5 s cancels instead of sleeping). At 5 s: show setup page QR (online) or enter hotspot setup mode (offline) |
| **Back/Sleep held at power-on** | Boot directly into hotspot setup mode |

## Without a screen

A puk without a screen ([the reSpeaker XVF3800](hardware.md#without-a-screen-respeaker-xvf3800-with-xiao-esp32s3))
shows what it is doing on its ring of 12 LEDs, in one language: **colour is the subject, motion is whose turn it is**.
Blue is the conversation with the bot, red is stop, amber the network, violet the puk itself, and green is done
(always a short blink). Breathing: it waits for you; a dot running round: wait for it; an arc that grows: progress,
and one that runs out: ending; two blinks: a result; steady: it stays so until you change it. "The dot" is the LED
nearest the button, and arcs start there and run clockwise.

> - **One dim dot:** ready. Press to talk.
> - **Blue:** talking with the bot. Breathing: it listens. A dot running: it thinks. Moving with the voice: it speaks.
> - **Red:** stop. Steady: the mic is off. Running out: hanging up. Two blinks: that didn't work.
> - **Amber:** the network. A growing fan: joining Wi-Fi. A blinking dot: no Wi-Fi.
> - **Violet:** the puk itself. Dotted and breathing: set me up. Two dots running: starting or updating, leave it plugged in.
> - **Green, two blinks:** done.

| State | The ring | Sound |
|---|---|---|
| **Ready** | The dot, dim white | Three rising notes once, after a power-on only |
| Connecting the call | One blue dot runs round (1.1 s a turn) | |
| Listening | Whole ring breathes blue (2.8 s); brighter while it hears you | Rising chime as it starts |
| Sending (weak link) | Blue arc grows from the dot | |
| Thinking | One blue dot runs round | |
| Speaking | Whole ring blue, its brightness follows the voice | The voice |
| Call ended | The ring fades to the dot | Falling chime |
| **Mic off** | Whole ring steady red, dim, whatever the bot does; the board's own red mute LED with it, in a call or not | Tick |
| Hanging up (button held) | Full red ring runs out clockwise, 0.3 s to 1 s | Falling chime at the end |
| Didn't work (any error, a press that can't work) | Two red blinks, then the dot says why | Two low notes |
| **Joining Wi-Fi** | Amber arc grows from the dot to both sides, again and again | |
| No Wi-Fi | The dot blinks amber, slowly | |
| Wi-Fi joined, a sign-in linked | Two green blinks | |
| **Starting** | Two violet dots, opposite, running | |
| Set me up (no Wi-Fi saved, a question, the setup page open) | Every other LED, breathing violet | |
| Setup steps | The ring in as many segments as steps: done green, current breathing violet (amber if its network fails), to do dark | |
| Holding for setup (5 s) | Violet arc grows from the dot, from 0.6 s | Tick when it gets there |
| Updating | Two violet dots running; a violet arc instead when the progress is known | |
| Assistant not set up, sign-in needed | The dot breathes violet | |
| Stopped after a crash (safe mode) | The dot blinks red | |

When several apply, the first of these wins: the button held, a blink, starting or updating, the conversation (mic
off over its other looks), setup, the network, the dot. A standing trouble only colours the dot, so a puk on all day
stays quiet, and sounds go with moments only, never with a standing state; they follow the setting **Sounds**, but for
the chime that starts listening. The brightness setting dims the ring, and the dot and mic off never go out.

The button's gestures are Back/Sleep's above, with nothing to wake:

| When | Press | Double press | Hold |
|---|---|---|---|
| Ready | Calls the last agent used, or the bot shown | | 5 s: setup |
| In a call | Mic off, or back on | Hangs up | 1 s: hangs up |
| Set me up, a notice | Closes it | | |
| No Wi-Fi, not set up | Two red blinks and two low notes; the dot keeps saying why | | 5 s: setup |

Mic off lasts from one call to the next, until it is turned back on or the puk restarts.

## Sleep and power

Screen dims after 2 minutes idle. Default timers (configurable on the **Device** tab):

A dim or dark screen's first touch only wakes it: a swipe turns no page and opens no panel.

- **Light sleep (10 min):** screen, speaker, and mic power down while Wi-Fi stays connected so incoming task results still arrive. Tap or press Back/Sleep to wake immediately.
- **Deep sleep (1 hour):** full low-power sleep once no tasks are pending. Tap or press Back/Sleep to restart in a few seconds.

Neither sleep activates while charging, during setup/sign-in, or while the setup page is active. Deep sleep also waits
for the cable to come out: a puk on its charger with the battery full stays in light sleep, on Wi-Fi.

## First-run tutorial

On first setup, after your bots sync, an interactive tutorial walks through each gesture one by one (tap, swipe sideways, swipe down, press and hold, the Back/Sleep button: in a call, press to mute, hold to end). Tap **Skip** or press **Back/Sleep** to exit early; play the lessons again any time from **Settings → Tutorial**.

## Talking, tasks, and interrupting

- **Realtime voice calls:** streams 24 kHz PCM over WebSocket to xAI realtime with full acoustic echo cancellation (AEC) so you can talk over the bot naturally to interrupt it (toggle **Interrupt by voice** on the Device tab).
- **Tasks:** requests requiring tools (web search, mail, other bots) are handed to the bot's Grok Bot chat. When a result lands, the puk speaks it if you are on that bot's page (keeping Settings, the quick panel or the tutorial open with a **Tap to stop** pill if one is up), or marks that bot with a coloured dot until you swipe back.
- **Classic fallback:** if a voice call cannot connect and an xAI API key is saved, the puk falls back to xAI STT → Grok Bot chat → xAI TTS for 5 minutes.

## Setup page

Open `http://thepuk.local` (or scan the Setup QR) from any device on the same Wi-Fi network, or `http://192.168.4.1` on the `thepuk-XXXX` hotspot:

- **Network:** manage up to 5 saved 2.4 GHz networks, scan, test passwords before saving, and mark phone hotspots.
  A network whose password you change keeps the one it had until the new one joins: change it on the puk before you
  change it on the router, and the puk stays online in between.
- **Device:** volume, sounds, mic sensitivity, brightness, text size, speech speed, interrupt by voice, call buttons on screen, light/deep sleep timers, firmware version, and restart.
- **Assistant:** configure Grok Bot (sign in, sync bots, drag to reorder, hide/show bots, Jarvis mode, chief bot, Show words, optional xAI API key).
  The first sync puts on the puk the bots pinned in the Grok Bot app, and, without a chief there (its starred bot), all
  your bots if you have 5 or fewer, else the first by name when none is pinned. With a chief and nothing else on the
  puk, the puk shows the chief alone. Add the others from **On Grok Bot**.
