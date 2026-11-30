# Getting started with thepuk

This guide takes you from a new board to your first voice conversation with one of your Grok Bot bots.

## What you need

- A **Waveshare ESP32-S3-Touch-AMOLED-1.43C** and a USB-C data cable ([Hardware](hardware.md)).
- A **2.4 GHz Wi-Fi network** (ESP32-S3 has no 5 GHz radio) or a 2.4 GHz phone hotspot.
- A **Grok Bot account** with at least one bot.
- Optional: an **xAI API key** from [console.x.ai](https://console.x.ai) for speech-to-text / text-to-speech fallback when a realtime voice call cannot connect.
- A phone or computer with a browser.

## 1. Build and flash the firmware

On Windows (Git, PowerShell 7, and Python 3.9–3.13 on PATH):

```powershell
git clone --recursive https://github.com/devlooped/thepuk
cd thepuk
pwsh ./build.ps1 -Flash
```

`build.ps1` sets up ESP-IDF 5.5 in `.tools/espressif`, builds the firmware, auto-detects the plugged-in ESP32-S3 COM port (or pass `-Port COM5`), and flashes it. Pass `-Monitor` to watch logs over USB.

On Linux or macOS (with ESP-IDF 5.5 sourced):

```bash
idf.py set-target esp32s3
idf.py build flash monitor
```

If flashing fails to connect: hold **BOOT**, press **PWR**, release BOOT, and flash again.

## 2. Connect the puck to Wi-Fi

1. Power on the puck. With no Wi-Fi saved, it displays **the puk setup** and a QR code.
2. Scan the QR code with your phone camera to join **`thepuk-XXXX`** (hold the setup screen to reveal the password if connecting from a laptop).
3. The setup page opens automatically, or browse to `http://192.168.4.1`.
4. On the **Network** tab, pick your 2.4 GHz Wi-Fi from the scan list (or tap **Not listed?**) and enter its password.
5. Tap **Save and join**. The puck connects to your Wi-Fi and displays the local setup QR code.

You can save up to 5 networks, including a phone hotspot marked **Phone hotspot** so the puck prefers home Wi-Fi whenever it is in range.

## 3. Sign in to Grok Bot

Do either of these:

- **On the puck:** tap the placeholder screen ("Tap to sign in to Grok Bot"), scan the QR code with your phone, and sign in.
- **On the setup page:** open the setup QR (swipe down → **Setup**, or visit `http://thepuk.local`), go to the **Assistant** tab, tap **Grok Bot**, and press **Sign in to Grok Bot**.

Once linked, your bots sync with their names, avatars, custom photos, and voices, followed by an interactive gesture tutorial (tap **Skip** any time; replay the card from **Settings → Tutorial**).

Optionally paste an **xAI API key** on Grok Bot's page for classic STT/TTS fallback.

## 4. Have your first conversation

1. Swipe left or right to pick a bot.
2. **Tap** the screen. After the chime, speak naturally.
3. Pause to let the puck send, or tap again to send immediately.
4. The bot answers out loud. Turn on **Show words** (Assistant tab or on-device Settings) to stream each word in a pill above the avatar.
5. After the reply, the puck listens for follow-ups for a few seconds. Talk over the bot to interrupt it, or tap **Hang up** to end the call.

## Troubleshooting

| Problem | Fix |
|---|---|
| `thepuk-XXXX` hotspot doesn't appear | Hold **BOOT** for 5 s while offline to reopen setup mode. |
| Puck can't join Wi-Fi | Confirm the network is 2.4 GHz and the password is correct. After 60 s without reaching a saved network, the puck reopens `thepuk-XXXX`. |
| `thepuk.local` doesn't load | Swipe down from the top, tap **Setup**, and scan the QR code to open the puck's IP directly on the same LAN. |
| "Couldn't start the voice call" | Try again, or add an xAI API key on Grok Bot's page for STT/TTS fallback. |
| "Sign in to Grok Bot again" | Your sign-in expired. Tap **Sign in again** on the setup page or tap the puck when prompted. |
| "Didn't catch that" | Speak closer or raise **Mic sensitivity** on the Device tab. |
| A new bot is missing | Tap **Sync bots** on the setup page. |
