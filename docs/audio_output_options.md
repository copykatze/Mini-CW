# Audio Output Options for the M5Stack Cardputer (Original)

The original Cardputer has no built-in audio output. The internal speaker is
driven by an **NS4168 Class-D amplifier in BTL mode** (Bridge-Tied Load),
meaning both output pins carry a differential PWM signal — neither is
referenced to ground. Headphones expect a single-ended signal. The FAT
filesystem (setting.txt, qsocalls.csv) resides in an internal flash partition;
the physical SD card slot is **not used** by the firmware and is completely
free.

---

## Option 1 — Direct Connection to NS4168 Output (with Switch)

Connect headphones instead of (or switchable from) the internal speaker
between OUTP and OUTN of the NS4168, optionally via a DPDT toggle switch.

**Pros:**
- No soldering to PCB pads required (speaker wires are accessible)
- No firmware changes needed
- Simplest mechanical setup

**Cons:**
- NS4168 is BTL: differential PWM signal, no ground reference
- Headphone drivers receive unfiltered PWM pulses (noise, potential damage)
- Unpredictable audio quality; unsuitable for continuous use

**Verdict:** Not recommended.

---

## Option 2 — RC Low-Pass Filter on NS4168 Output

Take one output pin (OUTP), pass it through a series resistor (~100 Ω) and a
capacitor to ground (low-pass filter), and feed the filtered signal to a
3.5 mm jack. Optionally add a switch to toggle between the BTL speaker and the
filtered single-ended headphone output.

**Pros:**
- No firmware changes needed
- Very low component cost (< €1)
- Sufficient for simple tones (sine wave, Morse code)

**Cons:**
- Requires soldering to NS4168 output pads or speaker solder points
- R/C values must be matched to the BTL output voltage
- Single-ended signal derived from BTL: half the useful voltage, slightly
  higher distortion
- Not suitable for wideband audio; adequate for Morse code use

**Verdict:** Pragmatic starting point, sufficient for this use case.

---

## Option 3 — Tap the I2S Bus + External PCM5102A DAC

The Cardputer's I2S data lines (GPIO41 = BCLK, GPIO43 = LRCK, GPIO42 = DOUT)
are a **bus**: a second I2S receiver can listen in parallel without disturbing
the NS4168. A PCM5102A breakout module (~€3–5) with an integrated 3.5 mm jack
is soldered to these three pins.

**Pros:**
- No firmware changes needed (PCM5102A auto-configures from the I2S clock)
- Internal speaker and headphones work simultaneously
- Excellent audio quality (true stereo DAC, 32-bit)
- PCM5102A modules are cheap and widely available

**Cons:**
- GPIO41/42/43 are only accessible by **fine-pitch soldering to ESP32-S3 pads**
  on the PCB (no external connector)
- Requires soldering experience and appropriate tools
- No mechanical switch needed (both outputs always active), but no
  headphone on/off without an additional inline switch

**Verdict:** Cleanest no-firmware solution, but demanding soldering work.

---

## Option 4 — SD Card Slot Breakout + PCM5102A + Second I2S Channel

A microSD breakout adapter is inserted into the SD slot to expose the SPI
pins. A PCM5102A module is connected to those pins. The firmware initialises a
second I2S peripheral (I2S1) on these pins and writes the audio stream to both
peripherals simultaneously.

| SD Slot Pin | GPIO | → PCM5102A        |
|-------------|------|-------------------|
| CLK         | 40   | BCK (Bit Clock)   |
| CS          | 12   | LRCK (LR Clock)   |
| MOSI        | 14   | DIN (Data)        |
| MISO        | 39   | (not needed)      |

**Pros:**
- No soldering to PCB pads; SD slot is mechanically accessible
- Internal speaker and headphones work simultaneously
- Excellent audio quality (PCM5102A, true DAC)
- SD slot is unused by the firmware (FAT resides in flash)
- Extensible (e.g. independent software volume control per output)

**Cons:**
- Requires a **small firmware change**: initialise I2S1 and write audio data
  to both I2S instances
- MicroSD breakout adapter and PCM5102A module must be sourced (~€5–8)
- Mechanical build (wiring, enclosure) must be designed by the user
- SD card slot can no longer be used for storage cards (irrelevant for this
  firmware)

**Verdict:** Recommended solution for permanent, high-quality headphone output.
Modest firmware effort, no intrusive PCB modifications.

---

## Option 5 — Bluetooth Headphones (A2DP)

**Not feasible on the original Cardputer.**

The Cardputer uses an **ESP32-S3**, which supports only **Bluetooth Low Energy
(BLE, Bluetooth 5.0)**. It does *not* include Bluetooth Classic (BR/EDR).
Standard Bluetooth headphones use the **A2DP profile** (Advanced Audio
Distribution Profile), which runs exclusively over Bluetooth Classic — not BLE.

There is therefore no supported path for streaming audio to a conventional
Bluetooth headset from this hardware, regardless of firmware effort.

**Why the distinction matters:**

| Feature | ESP32 (classic) | ESP32-S3 (Cardputer) |
|---------|----------------|----------------------|
| Bluetooth Classic (BR/EDR) | Yes | **No** |
| A2DP audio streaming | Yes | **No** |
| Bluetooth LE (BLE) | Yes | Yes |
| BLE Audio (BT 5.2 LC3) | No | No (BT 5.0 only) |

Note: *Bluetooth LE Audio* (introduced in Bluetooth 5.2 with the LC3 codec)
would theoretically allow audio over BLE, but the ESP32-S3 only implements
Bluetooth 5.0 LE and does not support the Isochronous Channels (ISO) required
for LE Audio. Modern BLE Audio headphones are therefore also incompatible.

**Pros:**
- Wireless, no cables or additional hardware

**Cons:**
- Fundamentally impossible: ESP32-S3 lacks Bluetooth Classic (no A2DP)
- BLE Audio (BT 5.2) also not supported by the ESP32-S3
- No firmware workaround exists

**Verdict:** Not an option on the original Cardputer. If wireless audio is a
hard requirement, a separate Bluetooth Classic transmitter module fed from the
analog output of Option 2 or 4 could bridge the gap — but adds significant
complexity and cost.

---

## Quick Comparison

| Option | Firmware | Soldering | Audio Quality | Cost  |
|--------|----------|-----------|---------------|-------|
| 1 — BTL direct           | none   | low    | unsuitable       | < €1  |
| 2 — RC filter            | none   | medium | adequate (CW)    | < €1  |
| 3 — Tap I2S bus          | none   | high   | excellent        | €3–5  |
| 4 — SD slot + PCM5102A   | minor  | low    | excellent        | €5–8  |
| 5 — Bluetooth (A2DP)     | —      | —      | not possible     | —     |
