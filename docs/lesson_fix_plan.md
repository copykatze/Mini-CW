# Plan: Fix — Lesson Result Screen (Stack Overflow)

## Context

After pressing Enter to check a lesson, the app reboots back to the Keyer screen instead of showing the result. This also explains why settings were broken before: the same crash path was triggered.

**Root cause confirmed**: `cw_lesson_mode_submit()` in `components/cw_trainer_service/cw_lesson_mode.c` declares two 1025-byte local arrays on the stack:

```c
char target[CW_LESSON_TARGET_MAX + 1U];  // 1025 bytes
char copy[CW_LESSON_COPY_MAX + 1U];      // 1025 bytes
```

Total stack frame for this function alone: **≈ 2100 bytes**.

The main task stack is configured at only **3584 bytes** (`CONFIG_ESP_MAIN_TASK_STACK_SIZE=3584` in `sdkconfig`). The full call chain to `cw_lesson_mode_submit()` consumes:

| Frame | Approx. bytes |
|-------|---------------|
| FreeRTOS task overhead | ~200 |
| `app_main()` | ~100 |
| `app_core_run()` | ~60 |
| `app_core_handle_ui_event()` | ~60 |
| `app_core_handle_lesson_select()` | ~50 |
| `cw_trainer_lesson_submit()` (wrapper) | ~40 |
| `cw_lesson_mode_submit()` | **~2100** |
| `cw_lesson_compact_text()` × 2 | ~120 |
| `cw_lesson_normalized_len()` × 2 | ~100 |
| **Total** | **~2830** |

Remaining stack: 3584 − 2830 ≈ **750 bytes** — right at the edge. `CONFIG_FREERTOS_CHECK_STACKOVERFLOW_CANARY=y` detects the corruption on the next context switch and calls `esp_system_abort()` → panic → reboot → Keyer screen.

The Levenshtein arrays (`prev[1025]` / `curr[1025]`) in `cw_trainer_levenshtein()` are already `static` and therefore do NOT consume stack — that pattern should be applied to the two offending arrays as well.

---

## Two-Part Fix

### 1. `components/cw_trainer_service/cw_lesson_mode.c` — make large locals static

In `cw_lesson_mode_submit()` (line 395), change:

```c
// Before
char target[CW_LESSON_TARGET_MAX + 1U];
char copy[CW_LESSON_COPY_MAX + 1U];

// After
static char target[CW_LESSON_TARGET_MAX + 1U];
static char copy[CW_LESSON_COPY_MAX + 1U];
```

This is safe because:
- `cw_lesson_mode_submit()` is only ever called from the single main app task.
- Both arrays are fully overwritten by `cw_lesson_compact_text()` before any data is read.
- Matches the pattern already used in `cw_trainer_levenshtein()`.

This reduces worst-case stack usage by **2050 bytes**.

### 2. `sdkconfig.defaults` — raise the main task stack as a safety margin

Add one line:

```
CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192
```

3584 bytes is too small for an app with this complexity. 8 KB is a reasonable floor; the ESP32-S3 has 512 KB of on-chip SRAM so the cost is negligible. This prevents any future stack-overflow regressions.

---

## Critical Files

| File | Change |
|------|--------|
| `components/cw_trainer_service/cw_lesson_mode.c` (line 397–398) | Add `static` to `target[]` and `copy[]` |
| `sdkconfig.defaults` | Add `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192` |

No other files need changes. This is a minimal, targeted fix.

---

## Verification

1. Build: `idf.py build` (or `idf.py fullclean && idf.py build` to pick up sdkconfig change)
2. Flash merged binary via web flasher at address 0x0
3. Navigate to **Lessons** mode (OPT → '2')
4. Press Enter → lesson starts, Morse audio plays
5. Press Enter again during/after audio → result screen must appear showing `Acc:X Err:Y / S:X C:Y / B:X T:X / Enter=new run`
6. Verify the result screen persists until Enter is pressed again (new run) or mode is changed
7. After a reboot, confirm Last/Best accuracy values are saved (shown in READY state)

---

## Note on NVS Migration

The previously planned NVS migration for M5 Launcher compatibility is documented in `docs/nvs_migration_plan.md` and is NOT part of this fix. It remains a future optional task.
