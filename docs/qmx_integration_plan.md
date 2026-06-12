# QMX+ Integration Plan for the Cardputer

This document captures the feasibility analysis and implementation plan for
connecting a QRP Labs QMX+ transceiver to the M5Stack Cardputer (original)
running the minicwmod CW trainer firmware.

---

## Core Finding: USB is Problematic

The ESP32-S3 has a single USB-OTG peripheral, currently configured in
**device mode** (TinyUSB MSC for the "USB Drive" feature). The QMX+ is
itself a USB device (it presents a USB audio interface and a CDC-ACM virtual
serial port to a host). For the Cardputer to talk to it over USB, the
Cardputer would have to become the **USB host** — which is mutually exclusive
with the current device mode and would eliminate the MSC "USB Drive"
functionality. This is a silicon-level hardware constraint, not a software
limitation.

---

## Option A — Physical Key Output (recommended, immediately actionable)

**What it provides:** The Cardputer iambic keyer sends real CW to the QMX+
via its physical key input jack, which the QMX+ then transmits over the air.
Text typed in Keyer mode appears on air. No USB conflicts, no software
restructuring.

### Hardware

- **GPIO12** (SD card CS pin — never used by the firmware, confirmed free)
  as the key output signal
- A simple optocoupler circuit (e.g. PC817) between GPIO12 and the QMX+
  3.5 mm TRS key connector provides galvanic isolation and protects against
  ground loops / voltage differences:
  ```
  GPIO12 → 330 Ω → optocoupler LED anode
  optocoupler LED cathode → GND
  optocoupler collector → QMX+ key tip (dit/straight)
  optocoupler emitter → QMX+ GND (sleeve)
  ```
- If separate dit/dah paddle outputs are wanted (letting the QMX+ do its own
  iambic shaping), a second optocoupler on GPIO39 (SD MISO, also free) can
  drive the ring (dah) contact.

### Firmware change

Single file: `components/keyer_service/keyer_service.c`

Change `KEYER_GPIO_OUT_TIP` from `GPIO_NUM_NC` to `GPIO_NUM_12`. The
existing `keyer_configure_key_out_gpio()` and `keyer_set_gpio_level_if_ready()`
functions already handle NC guards and GPIO config correctly — no further
changes needed.

The default key-out mode remains `KEYER_KEY_OUT_OFF`; the user enables it
via the Keyer settings menu (set Key Out to `SK` or `Pdl`).

**Complexity: Low** (2-line code change + 3 components of hardware)
**Recommendation: Implement first.**

---

## Option B — USB Host + CDC-ACM CAT Control (feasible, high effort)

**What it provides:** Read/set QMX+ frequency, switch mode (CW/USB/LSB),
control PTT. The operating frequency could be shown on the Cardputer display.

### Challenges

- USB host mode conflicts with the existing TinyUSB device mode (MSC).
  The "USB Drive" feature (user-editable `setting.txt`, `qsocalls.csv` over
  USB) would be lost unless implemented as a separate build target.
- `esp_usb_host` + CDC-ACM host driver must be added as new dependencies.
- A new `qmx_cat_service` component is needed: USB host task, CDC-ACM class
  driver, QMX+ VID/PID matching, serial port at 38400 baud, FT8xx-compatible
  CAT command dispatcher (`FA`, `FB`, `MD`, `TX`, `RX`, …).
- The QMX+ CAT command set is documented as FT8xx-compatible but has
  QMX-specific variations that must be verified against the actual hardware.
- Best implemented as a separate `sdkconfig.defaults.cat` build target to
  leave the standard binary (with MSC) unchanged.

**Complexity: High** (weeks of work)
**Recommendation: Optional — implement as a future separate firmware variant.**

---

## Option C — USB Audio (QMX+ as Sound Card)

**Short verdict: Not practical.**

- No USB Audio Class (UAC) 1.0 host driver exists in ESP-IDF 5.5; one would
  have to be written from scratch.
- The Cardputer's NS4168 amplifier is output-only; there is no I2S RX path,
  so receiving audio from the QMX+ and playing it back would require
  significant new audio routing code in addition to the missing UAC driver.
- The QMX+ already has its own speaker and headphone jack; the practical
  benefit of routing its audio through the Cardputer's small speaker is
  minimal.

**Recommendation: Skip.**

---

## Direct Answers to the Original Questions

| Question | Answer |
|---|---|
| Connect QMX+ via USB-C? | Physically yes; functionally only after major USB restructuring |
| Use as USB sound card? | No — no UAC host driver, speaker is output-only |
| CAT commands for control? | Yes, but significant effort (Option B), MSC is lost |
| Send keyboard input as CW? | Yes, immediately via physical key output (Option A) |

---

## Recommended Implementation Order

1. **Now — Option A:** set `GPIO_NUM_12` as key output, build optocoupler cable
2. **Later (optional) — Option B:** USB host / CAT as a separate build target
3. **Skip — Option C**

---

## Files to Modify (Option A)

| File | Change |
|---|---|
| `components/keyer_service/keyer_service.c` | `KEYER_GPIO_OUT_TIP` → `GPIO_NUM_12` |
| `release/MiniCW_V1_1.bin` | update after rebuild |

## Verification (Option A)

1. Flash firmware; in Keyer menu set Key Out to `SK` or `Pdl`
2. Measure GPIO12 vs GND with a multimeter: signal should pull low on key press
3. Wire optocoupler circuit and connect to QMX+ key jack
4. Transmit a test character — CW should be audible on air
