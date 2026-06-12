# NVS Migration Plan — M5 Launcher Compatibility

This document captures the analysis and implementation plan for making the
minicwmod firmware compatible with installation via the M5Stack Launcher,
without requiring a full 8 MB direct flash.

---

## Root Cause

When the M5 Launcher "installs" an app from the SD card, it writes only the
**app binary** to one of its own OTA partitions. The M5 Launcher's bootloader
and partition table remain in place. That partition table does **not** contain
a FAT partition.

The firmware's storage layer calls
`esp_vfs_fat_spiflash_mount_rw_wl("fatfs", ...)`, which searches the active
partition table for a partition labelled `fatfs`. Under the M5 Launcher the
search fails, the mount returns an error, and all reads and writes are silently
skipped — hence nothing is ever saved.

**Current workaround:** flash the full 8 MB merged binary directly
(bootloader + partition table + firmware + pre-formatted FAT image at
0x500000) using esptool or the Espressif web flasher at
https://espressif.github.io/esptool-js/. This bypasses the M5 Launcher
entirely and installs our own partition table, which does include the
`fatfs` partition.

---

## Solution: Replace FATFS with NVS

The **NVS (Non-Volatile Storage)** partition (label `nvs`, offset 0x9000,
size 24 KB) is present in every standard ESP-IDF partition table — both in
our custom layout and in the M5 Launcher's layout. NVS stores key-value pairs
and requires no special partition beyond the standard `nvs` entry.

Migrating the storage backend from FATFS to NVS would make the firmware work
both when installed via M5 Launcher and when flashed directly, with no change
to the flash procedure.

---

## Trade-offs

| Before (FATFS)                              | After (NVS)                                  |
|---------------------------------------------|----------------------------------------------|
| `setting.txt` editable via USB Drive        | removed (USB Drive was already disabled)     |
| `qsocalls.csv` as a file                    | hardcoded C array in firmware                |
| Only direct flash works                     | M5 Launcher **and** direct flash work        |
| 3 MB FAT partition in flash                 | no FAT partition needed                      |
| Merged binary is always 8 MB               | merged binary much smaller                  |

---

## Scope

This is a **significant refactor** (~400–600 lines changed/new in
`storage_service.c`). The public API (`storage_profile_load`,
`storage_lesson_save_result`, etc.) stays identical — the rest of the
codebase is unaffected.

---

## Implementation

### 1. `components/storage_service/storage_service.c`

Replace includes:
```c
// Remove:
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
// Add:
#include "nvs_flash.h"
#include "nvs.h"
```

Remove all FATFS/WL static variables and helper functions
(`storage_mount_fatfs`, `storage_unmount_fatfs`, `s_wl_handle`, etc.).

**NVS namespaces** (≤15 chars each, prefix `mcw_`):

| Namespace  | Content                                                 |
|------------|---------------------------------------------------------|
| `mcw_sys`  | volume, tone_hz, key_in, key_in_wpm, date, time         |
| `mcw_key`  | key_out, paddle, sk_wpm, tx_delay_s, tune_tmo_s, rpt_ivl_s, mycall, m1–m5 |
| `mcw_les`  | lesson, dur_min, code_wpm, eff_wpm, grp_len, best_acc, last_acc, attempts |
| `mcw_wrd`  | speed, min_chr_wpm, lesson, max_len, max_wpm, delay_s, best_score, best_mx_wpm, attempts |
| `mcw_cal`  | speed, min_chr_wpm, max_wpm, delay_s, best_score, best_mx_wpm, attempts |
| `mcw_pln`  | code_wpm, eff_wpm, best_acc10, last_acc10, attempts     |

Note: NVS key names have a 15-character limit. Longer names are shortened:
`best_accuracy_tenths` → `best_acc10`, `effective_wpm` → `eff_wpm`,
`repeat_interval_s` → `rpt_ivl_s`, `best_max_wpm` → `best_mx_wpm`.

`storage_service_init()` — initialise NVS flash, handle
`ESP_ERR_NVS_NO_FREE_PAGES` / `ESP_ERR_NVS_NEW_VERSION_FOUND` by erasing
and re-initialising:
```c
void storage_service_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
        return;
    }
    s_storage_ready = true;
    s_usb_drive_enabled = false;
    ESP_LOGI(TAG, "initialized: NVS storage ready");
}
```

`storage_profile_load()` — open each namespace with `nvs_open()`, read
each key with `nvs_get_u8` / `nvs_get_i32` / `nvs_get_str`. A missing key
(`ESP_ERR_NVS_NOT_FOUND`) is not an error — the default value from
`storage_settings_set_defaults()` is kept.

`storage_write_settings_file()` → rename to `storage_nvs_save_all()` —
open each namespace, write all keys, call `nvs_commit()`, close.

All four `storage_*_save_result()` functions call `storage_nvs_save_all()`
internally (same as they currently call `storage_write_settings_file()`).

`storage_usb_drive_set_enabled()` remains a stub (enable always returns
false).

### 2. `components/storage_service/CMakeLists.txt`

```cmake
idf_component_register(
    SRCS "storage_service.c"
    INCLUDE_DIRS "include"
    REQUIRES
        cw_trainer_service
        keyer_service
    PRIV_REQUIRES
        log
        nvs_flash
)
```
Remove: `fatfs`, `wear_levelling`, `esp_partition`. Add: `nvs_flash`.

### 3. `partitions.csv`

Remove the `fatfs` partition. Expand the factory partition to fill the
freed space:
```
nvs,        data, nvs,     0x9000,   0x6000,
phy_init,   data, phy,     0xf000,   0x1000,
factory,    app,  factory, 0x10000,  0x7F0000,
```

### 4. `sdkconfig.defaults`

Remove the FATFS and wear-levelling options (no longer needed):
```
CONFIG_FATFS_SECTOR_512=y      ← remove
CONFIG_WL_SECTOR_SIZE_512=y    ← remove
CONFIG_WL_SECTOR_MODE_PERF=y   ← remove
CONFIG_FATFS_LFN_HEAP=y        ← remove
CONFIG_FATFS_MAX_LFN=255       ← remove
```

### 5. `qsocalls.csv` → embedded C array

`qsocalls.csv` cannot be stored in NVS (variable-length, table-like data).
It is embedded as a `static const char *s_default_calls[]` array directly
in `keyer_service.c` (or a new `qsocalls_default.h` header).
`storage_qsocalls_load()` returns this built-in list instead of reading a
file.

### 6. `fatfs_image/` directory

Can be deleted after the migration — the CMake target that builds the FAT
image is no longer needed.

---

## Build Steps After Migration

```
idf.py fullclean
idf.py build
```

The merged binary will be significantly smaller (no 3 MB FAT image embedded).
It can still be flashed directly with esptool or the web flasher; in addition,
the plain `mini_cw.bin` app binary can be installed via M5 Launcher.

---

## Verification

1. **Direct flash**: Flash merged binary to offset 0x0 → app starts,
   settings survive reboot.
2. **Via M5 Launcher**: Copy only `mini_cw.bin` to SD card, install via
   M5 Launcher → app starts, settings survive reboot.
3. **Lesson test**: Start a lesson, press Enter → result screen shows correct
   scores → after reboot the lesson overview shows Last/Best.
