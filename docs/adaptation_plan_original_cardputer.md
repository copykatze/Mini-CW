# Adaptation Plan: Mini-CW for Original M5Stack Cardputer

## Context

Mini-CW targets the Cardputer ADV (ATV). The user only has the original M5Stack
Cardputer. Several hardware differences require code changes. A paddle is
attached to G1, G2, GND — the Port.A connector pins (GPIO1, GPIO2).

---

## Hardware Differences

### Audio chip
- **ADV**: ES8311 codec — needs I2C control (GPIO8/9) plus I2S audio (GPIO41/42/43/46).
- **Original**: NS4168 I2S DAC — no I2C control needed, same I2S audio pins
  (BCLK=GPIO41, WS=GPIO43, DOUT=GPIO42).
- The `board_cardputer_adv` component must be replaced with a new
  `board_cardputer` component that drives I2S directly without a codec.

### Keyboard controller
- **ADV**: TCA8418 I2C scanner.
- **Original**: IOMatrix GPIO scanner.
  - Output (driven to select row): GPIO8, GPIO9, GPIO11
  - Input (read with pull-up): GPIO13, GPIO15, GPIO3, GPIO4, GPIO5, GPIO6, GPIO7
- The M5Cardputer library already contains both readers. The bug is that
  `M5Cardputer.beginDisplayOnly()` hardcodes `Keyboard.beginCardputerADV()`
  regardless of which board is actually detected.

### Paddle GPIO conflict — why G13/G15 cannot be used
The ADV firmware uses GPIO13 (dit) and GPIO15 (dah) for paddle input. On the
original Cardputer, **both of these are IOMatrix keyboard input pins**. Using
them for the paddle would fight the keyboard matrix driver. They must be
changed to GPIO1 and GPIO2 (G1/G2).

### G1 (GPIO1) and G2 (GPIO2) — zero conflict with keyboard
GPIO1 and GPIO2 are Port.A connector pins. They are **completely absent from the
IOMatrix keyboard pin set** ({8,9,11} outputs and {13,15,3,4,5,6,7} inputs).
Attaching a paddle to G1/G2 causes no interference with the keyboard under any
operating mode.

### KeyOut GPIO conflict
The ADV firmware uses GPIO3 (KeyOut tip) and GPIO6 (KeyOut ring). Both are also
IOMatrix keyboard input pins on the original Cardputer. KeyOut must be disabled.

### I2C / RTC
Port.A (GPIO1/GPIO2) is the only externally accessible I2C bus on the original
Cardputer. With both pins used by the paddle, the optional DS3231 RTC cannot be
connected at the same time. `platform_hal` already handles a missing RTC
gracefully (probes and sets `s_ds3231_available = false`).

---

## Keyboard and Paddle Coexistence

Because G1/G2 are not keyboard pins, the paddle and keyboard are entirely
independent and always work simultaneously. No software changes are needed to
coordinate them per mode.

**How it works in each mode:**

| Mode | Keyboard | Paddle (G1/G2) |
|------|----------|----------------|
| **Keyer** | Opt/Ctrl menus, memory keys, typed TX text | Sends CW; full iambic/bug/straight-key timing active |
| **Lessons** (receive practice) | Types copy; Enter submits; Backspace edits | Still polled; squeezing produces sidetone but does not interfere with trainer |
| **Words / Calls / Plain** | Same as Lessons | Same as Lessons |
| **System** | Full keyboard navigation | Idle |

`keyer_service` runs as a background FreeRTOS task polling GPIO1/GPIO2
continuously. `ui_service` polls the keyboard independently via
`M5Cardputer.update()`. The two loops touch completely different GPIO pins and
never interfere.

---

## Implementation Steps

### Step 1 — Create `components/board_cardputer/` (NS4168 audio, no ES8311)

Copy `board_cardputer_adv/` as the base. Modify as follows.

**`include/board_pins.h`**
Remove `BOARD_I2C_SDA` / `BOARD_I2C_SCL` (no codec I2C).
Keep I2S pins identical to ADV:
```c
#define BOARD_I2S_BCLK  GPIO_NUM_41
#define BOARD_I2S_WS    GPIO_NUM_43
#define BOARD_I2S_DOUT  GPIO_NUM_42
#define BOARD_I2S_MCLK  GPIO_NUM_NC
```

**`board_audio.cpp`**
Replace the ES8311 + I2C path with direct I2S TX-only init:
- Open `I2S_NUM_0` TX channel only (ADV used full-duplex for its codec mic;
  original Cardputer's NS4168 is output-only so TX is sufficient).
- Same slot config as ADV: Philips, 16-bit, mono, 48 kHz.
- Software volume: store a `g_volume_percent`, multiply samples by
  `(g_volume_percent / 100.0f)` inside `board_audio_write()` before writing
  to `i2s_channel_write()`. This replaces the ES8311 hardware volume register.
- Keep all function signatures identical to `board_cardputer_adv/board_audio.*`
  so `audio_output_port.c` requires no changes.

Key difference from ADV:
```cpp
// ADV:      i2s_new_channel(&chan_cfg, &g_i2s_tx, &g_i2s_rx);  // full-duplex
// Original: i2s_new_channel(&chan_cfg, &g_i2s_tx, NULL);        // TX-only
// Then write directly: i2s_channel_write(g_i2s_tx, ...) — no esp_codec_dev
```

**`board_i2c.cpp`**
Stub: `board_i2c_get_bus()` always returns `ESP_ERR_NOT_SUPPORTED`.
Port.A is occupied by the paddle; the RTC cannot be connected simultaneously.

**`board_power.cpp`**
Copy unchanged from `board_cardputer_adv/`. GPIO10 ADC battery read is
identical on both board variants.

**`CMakeLists.txt`**
```cmake
idf_component_register(
    SRCS "board_audio.cpp" "board_i2c.cpp" "board_power.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_gpio esp_driver_i2s esp_adc
)
```
`esp_driver_i2c` and `esp_codec_dev` are removed (not used).

---

### Step 2 — Fix keyboard init for original Cardputer

**`components/M5Cardputer/src/utility/Keyboard/Keyboard.h` + `Keyboard.cpp`**

Add one new public method that creates the IOMatrix reader directly, without
relying on `M5.getBoard()` (which is not populated when `beginDisplayOnly()`
bypasses `M5.begin()`):

```cpp
// Keyboard.h — add declaration
void beginCardputer();

// Keyboard.cpp — add implementation
void Keyboard::beginCardputer() {
    _keyboard_reader = std::make_unique<IOMatrixKeyboardReader>();
    _keyboard_reader->begin();
}
```

**`components/M5Cardputer/src/M5Cardputer.h` + `M5Cardputer.cpp`**

Fix `beginDisplayOnly()` to detect the board via M5GFX (which probes GPIOs
inside `Display.begin()`) instead of hardcoding ADV:

```cpp
void M5_CARDPUTER::beginDisplayOnly(bool enableKeyboard) {
    _displayOnly = true;
    _enableKeyboard = enableKeyboard;
    Display.begin();          // M5GFX probes GPIO8/9 here, sets Display.board()
    Display.setRotation(1);
    if (enableKeyboard) {
        if (Display.board() == lgfx::board_t::board_M5CardputerADV) {
            Keyboard.beginCardputerADV();   // TCA8418 — unchanged ADV path
        } else {
            Keyboard.beginCardputer();      // IOMatrix — new method above
        }
    }
}
```

`Display.board()` returns the `lgfx::board_t` enum populated during GPIO
detection inside `Display.begin()`. The ADV has GPIO8/GPIO9 pulled HIGH by the
ES8311 codec; the original Cardputer does not. M5GFX uses this difference to
distinguish the two variants automatically.

---

### Step 3 — Update paddle GPIO pins in `keyer_service.c`

File: `components/keyer_service/keyer_service.c`, lines 35–38.

```c
// Before (ADV — conflicts with keyboard matrix on original Cardputer):
#define KEYER_GPIO_TIP       GPIO_NUM_13
#define KEYER_GPIO_RING      GPIO_NUM_15
#define KEYER_GPIO_OUT_TIP   GPIO_NUM_3
#define KEYER_GPIO_OUT_RING  GPIO_NUM_6

// After (original Cardputer):
#define KEYER_GPIO_TIP       GPIO_NUM_1   // G1 — paddle dit/tip
#define KEYER_GPIO_RING      GPIO_NUM_2   // G2 — paddle dah/ring
#define KEYER_GPIO_OUT_TIP   GPIO_NUM_NC  // no available KeyOut pin
#define KEYER_GPIO_OUT_RING  GPIO_NUM_NC
```

Also apply guards to the KeyOut GPIO path:
- In the output GPIO init function, skip `gpio_config()` when the pin is
  `GPIO_NUM_NC` (the value -1 must not be passed to the GPIO driver).
- Wherever `gpio_set_level()` is called for key-out, add a guard:
  `if (pin != GPIO_NUM_NC) gpio_set_level(pin, level);`
- Change the initial value of `s_key_out_mode` to `KEYER_KEY_OUT_OFF` so it
  defaults to disabled without requiring user configuration.

---

### Step 4 — Update CMakeLists.txt in dependent components

Replace `board_cardputer_adv` with `board_cardputer` in three files:

| File | Line | Change |
|------|------|--------|
| `components/audio_service/CMakeLists.txt` | 7 | `board_cardputer_adv` → `board_cardputer` |
| `components/M5Cardputer/CMakeLists.txt` | 16 | same |
| `components/platform_hal/CMakeLists.txt` | 5 | same |

---

### Step 5 — Update `develop_notes.md`

Add a section documenting the original Cardputer pin assignments and limitations:

```
Adapter pins (original Cardputer):
  PaddleIn: G1-Tip (dit), G2-Ring (dah), GND  — GPIO1/GPIO2, Port.A connector
  KeyOut:   disabled (GPIO3/GPIO6 are keyboard matrix inputs)
  Debug:    G4-TX, G5-RX (usable, not keyboard matrix pins)
  RTC:      not available when paddle uses G1/G2 (Port.A occupied)
```

---

## Files to Create / Modify

| Action | Path |
|---|---|
| **Create** | `components/board_cardputer/CMakeLists.txt` |
| **Create** | `components/board_cardputer/include/board_pins.h` |
| **Create** | `components/board_cardputer/board_audio.cpp` |
| **Create** | `components/board_cardputer/board_i2c.cpp` |
| **Create** | `components/board_cardputer/board_power.cpp` |
| **Modify** | `components/keyer_service/keyer_service.c` |
| **Modify** | `components/M5Cardputer/src/M5Cardputer.cpp` |
| **Modify** | `components/M5Cardputer/src/M5Cardputer.h` |
| **Modify** | `components/M5Cardputer/src/utility/Keyboard/Keyboard.cpp` |
| **Modify** | `components/M5Cardputer/src/utility/Keyboard/Keyboard.h` |
| **Modify** | `components/audio_service/CMakeLists.txt` |
| **Modify** | `components/M5Cardputer/CMakeLists.txt` |
| **Modify** | `components/platform_hal/CMakeLists.txt` |
| **Modify** | `develop_notes.md` |

---

## Verification

1. **Build**: `idf.py build` — must complete without errors.
2. **Flash**: `idf.py -p <PORT> flash monitor`
3. **Display**: 240×135 screen shows Mini-CW UI.
4. **Keyboard**: Type on physical keyboard — characters appear. Navigate menus
   with Opt/Ctrl. All keys must register (exercises the IOMatrix reader).
5. **Paddle**: Short G1 to GND → dit tone. Short G2 to GND → dah tone.
   Squeeze both → iambic behaviour.
6. **Simultaneous use**: In Keyer mode, open a menu with Opt while squeezing
   the paddle — both must respond correctly and independently.
7. **Training modes**: Switch to Lessons, listen to CW, type copy on keyboard.
   Confirm full keyboard input works. Squeeze paddle (sidetone plays; trainer
   is unaffected).
8. **Audio**: CW sidetone plays through the built-in speaker (NS4168 via I2S).
9. **RTC fallback**: System boots to software time (2026-01-01). No crash or
   hang from the unavailable I2C bus.
10. **No KeyOut conflict**: Keyboard still responds correctly with paddle wires
    connected (GPIO1/GPIO2 are not keyboard matrix pins — no overlap).
