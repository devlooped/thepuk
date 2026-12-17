# Hardware

thepuk runs on one off-the-shelf board. No soldering, no extra parts beyond a USB-C data cable.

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
| **BOOT** | farther from the USB-C port | Hold 5 s: setup-page QR (on Wi-Fi) or setup mode (offline). Held while powering on: start in setup mode. In a conversation: short press mutes/unmutes, quick double-click or 1 s hold hangs up. Otherwise short press: wake (a subsequent press on the idle home screen calls the last agent used, if any) or standby (screen off, call hung up, light sleep; touches ignored until pressed again). |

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
