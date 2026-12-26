# Hardware

thepuk runs on an off-the-shelf board. No soldering, no extra parts beyond a USB-C data cable. Its home is the Waveshare
ESP32-S3-Touch-AMOLED-1.43C; it also runs, with no screen, on the [reSpeaker XVF3800](#without-a-screen-respeaker-xvf3800-with-xiao-esp32s3).
The board is a build option (`main/Kconfig.board`), each with its own `main/board*.cpp`.

## The board: Waveshare ESP32-S3-Touch-AMOLED-1.43C

| | |
|---|---|
| SoC | ESP32-S3 (ESP32-S3-PICO-1-N8R8): dual-core 240 MHz, Wi-Fi 2.4 GHz, BLE |
| Memory | 8 MB flash, 8 MB PSRAM |
| Display | 1.43″ round AMOLED, 466×466, CO5300 controller (QSPI, driven with `esp_lcd_sh8601`) |
| Touch | CST820 capacitive |
| Audio | ES8311 codec + speaker amplifier (MX1.25 speaker header), ES7210 with dual microphones and a speaker reference input (slot 0: mic, slot 1: electrical copy of the speaker signal for the echo canceller, slot 2: second mic, slot 3: unused) |
| Power | USB-C or a 3.7 V single-cell LiPo (2-pin 1.25 mm header). ETA6098 charger, TPS63020 buck-boost to 3.3 V |
| Buttons | **PWR** and **BOOT** on the side edge |

Product pages: [Waveshare](https://www.waveshare.com/esp32-s3-touch-amoled-1.43c.htm) · [Waveshare wiki](https://docs.waveshare.com/ESP32-S3-Touch-AMOLED-1.43C) · [schematic and demos](https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.43C).

### Where to buy

- **Amazon:** [search for "Waveshare ESP32-S3-Touch-AMOLED-1.43C"](https://www.amazon.com/s?k=Waveshare+ESP32-S3-Touch-AMOLED-1.43C). Make sure the listing specifies **1.43C**, not 1.43 or 1.43B.
- **Waveshare** directly, or distributors.

Two kits exist:

| SKU | Contents |
|---|---|
| 34383 | Board in case, **with** a 3.7 V lithium battery |
| 34384 (-EN) | Board in case, **without** a battery |

> [!WARNING]
> Get the **"C"** variant. thepuk talks to the CO5300 panel, CST820 touch, and ES8311/ES7210 audio of the 1.43C. Other Waveshare 1.43″ boards use different display, touch, or audio chips and require changes in `main/board.cpp` and `main/audio.cpp`.

## Buttons

| Button | Where | Does |
|---|---|---|
| **PWR** | nearer the USB-C port | Short press: on (does nothing while on). Hold ~5 s: off (hardware power controller). Plugging in USB-C also turns it on. |
| **BOOT** | farther from the USB-C port | Hold 5 s: setup-page QR (on Wi-Fi) or setup mode (offline). Held while powering on: start in setup mode. When the screen is off, press once to wake it or double-click to wake it and call the last assistant. When the screen is on, press once to end any call and enter standby. Hold for 1 s during a call to hang up and stay awake. |

**Flashing doesn't connect?** Hold **BOOT**, press **PWR**, release BOOT, and flash again.

## Power and battery

<img src="media/battery.svg" width="720" alt="Back of the board: Wi-Fi antenna at top right, VBAT at top left, battery resting on the left half away from the antenna.">

- Plug a 3.7 V single-cell LiPo into `VBAT` (check `+` / `−` polarity against the silkscreen first).
- Keep the battery on the left half of the back, away from the antenna chip.
- `main/battery.cpp` filters voltage readings against load dips and charge-current jumps (ETA6098 STAT on GPIO7, half-VBAT ADC on GPIO4).

## Pins

| GPIO | Use |
|---|---|
| 9, 10, 11, 12, 13, 14, 15 | AMOLED QSPI: D0–D3, reset, clock, CS |
| 47, 48 | I²C SDA, SCL: touch (0x15), ES8311 (0x18), ES7210 (0x40) |
| 16 | Touch reset (held high through deep sleep) |
| 38, 39, 40, 41, 42 | I²S: MCLK, BCLK, WS, data to ES8311, data from ES7210 |
| 46 | Speaker amplifier (NS4150B) enable |
| 18 | Codec power (RT9193 enable) |
| 4 | Battery voltage (half, through divider) |
| 7 | Charger STAT (low = charging) |
| 0 | BOOT button (also wakes deep sleep) |
| 17 | Touch interrupt (wakes light and deep sleep, ignored in standby) |
| 5 | LED marked CHG (unused) |

The partition table is in `partitions.csv`: NVS (`nvs`), `phy_init`, a single 6 MB `factory` app partition, and a `photos` partition for cached bot avatars.

## Without a screen: reSpeaker XVF3800 with XIAO ESP32S3

Seeed's 4-mic array with a XIAO ESP32S3 plugged into it (`main/board_respeaker.cpp`). The XMOS XVF3800 does the
beamforming and the echo cancelling and gives the ESP one clean channel; there is no screen, no touch and no battery.
The UI runs as on the round screen, undrawn, and the puk never sleeps.

| | |
|---|---|
| SoC | ESP32-S3 (XIAO ESP32S3): 8 MB flash, 8 MB PSRAM, the same partition table |
| Audio | The ESP clocks Seeed's XVF3800 I2S firmware at 16 kHz, 32-bit stereo. The left channel carries the processed voice. During calls the right carries mic 0 after echo cancellation, before noise suppression. An idle listener can select the speech-recognition beam on the right with `board::set_mic_asr`. The local chime check takes priority and temporarily switches it to mic 0 before cancellation. The board converts to and from the puk's 24 kHz. The AIC3104 DAC controls volume for the 3.5 mm jack and speaker header. |
| Button | One, **mute** (the XVF3800's X1D09), read over I²C every 20 ms |
| LEDs | A ring of 12 WS2812, written over I²C through the XVF3800 (`board::set_leds`); `board::LED_HOME` is the index of the one nearest the button |
| Power | USB-C |

The standalone firmware uses only the button for call control. Press once to call the last agent (the selected agent
on first use). Press again to hang up. Neither press changes mute.
The ring shows what the puk is doing in place of the screen: what each look means is in
[usage.md](usage.md#without-a-screen).

The app's mute is the board's too (`board::set_mic_mute`): while the mic is off, X0D30 is on, so the four mics are off
in the chip and its red LED beside the button is lit, in a call and between calls. The XVF3800 also flips X0D30 by
itself at each press (firmware before 1.0.9); the board puts it back to what the app asked within 40 ms, and turns it
off as it starts.

With talk-over enabled, the puk compares both echo-cancelled channels with up to 400 ms of speaker history.
If it repeatedly hears strong playback at least 200 ms late, it lowers playback by 18 dB over 300 ms.
The lower level stays through gaps in the reply until capture ends or talk-over is switched off.
The saved volume stays the same.

During playback the puk buffers 840 ms of mic audio. When the left channel suppresses the start of a word,
the right can supply it after several frames of sound distinct from playback. On a known delayed path the
puk subtracts the matching part of the speaker signal from partly masked frames. The ring can show confirmed
speech up to 320 ms before it leaves the buffer. Muting discards the buffer. The local chime probe is
excluded from calls. Ordinary listening has no added delay.

Build it with `sdkconfig.respeaker` over the defaults, in a build folder of its own:

```
idf.py -B build-respeaker -D SDKCONFIG=build-respeaker/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.respeaker" build
```

> [!WARNING]
> Its console is on the USB port only. UART0's default pins, GPIO43 and 44, are the XVF3800's audio data lines here, and
> the XVF3800 drives GPIO43: a firmware built for the Waveshare logs on them and fights it.

| GPIO | Use |
|---|---|
| 5, 6 | I²C SDA, SCL: XVF3800 (0x2C), AIC3104 (0x18) |
| 7, 8 | I²S WS, BCLK (driven by the ESP) |
| 43 | I²S data from the XVF3800 (the mic) |
| 44 | I²S data to the XVF3800 (the speaker, and the echo canceller's reference) |

The XVF3800's control over I²C: write `{resource, command | 0x80, length + 1}`, then read `{status, bytes}`. The
button is the first of the three input bytes from resource 36, command 0 (X1D09, low while pressed).
The outputs use resource 20, command 0 to read (X0D11,
X0D30, X0D31, X0D33, X0D39) and 1 to write `{pin, value}`; X0D30 mutes the mics and lights the red LED, and survives
the ESP's restarts. The ring is resource 20 too: X0D33 powers it, command 12 set to 5 hands its LEDs to the host, and
command 19 (18 before the XVF3800's firmware 1.0.8) writes them, 4 bytes each (blue, green, red, 0). The ring keeps its
last colours while the ESP restarts or is flashed.
