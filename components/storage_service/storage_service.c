/*
 * storage_service — NVS backend
 *
 * All settings are stored in NVS key-value pairs across six namespaces.
 * No FATFS partition is used. The qsocalls table is embedded in the binary.
 */

#include "storage_service.h"

#include "esp_err.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "storage_service";

/* NVS namespaces — max 15 chars each */
#define NVS_NS_SYS "mcw_sys"
#define NVS_NS_KEY "mcw_key"
#define NVS_NS_LES "mcw_les"
#define NVS_NS_WRD "mcw_wrd"
#define NVS_NS_CAL "mcw_cal"
#define NVS_NS_PLN "mcw_pln"

/* Embedded qsocalls.csv (from CMakeLists EMBED_TXTFILES) */
extern const uint8_t qsocalls_csv_start[] asm("_binary_qsocalls_csv_start");
extern const uint8_t qsocalls_csv_end[]   asm("_binary_qsocalls_csv_end");

/* Value bounds */
#define STORAGE_VOLUME_MIN              0U
#define STORAGE_VOLUME_MAX              99U
#define STORAGE_TONE_HZ_MIN             300U
#define STORAGE_TONE_HZ_MAX             999U
#define STORAGE_KEY_WPM_MIN             5U
#define STORAGE_KEY_WPM_MAX             60U
#define STORAGE_LESSON_MIN              1U
#define STORAGE_LESSON_MAX              40U
#define STORAGE_LESSON_DURATION_MIN     1U
#define STORAGE_LESSON_DURATION_MAX     5U
#define STORAGE_LESSON_WPM_MIN          5U
#define STORAGE_LESSON_WPM_MAX          40U
#define STORAGE_LESSON_GROUP_MIN        2U
#define STORAGE_LESSON_GROUP_MAX        7U
#define STORAGE_WORD_WPM_MIN            5U
#define STORAGE_WORD_WPM_MAX            40U
#define STORAGE_WORD_LESSON_MIN         9U
#define STORAGE_WORD_LESSON_MAX         40U
#define STORAGE_WORD_MAX_LEN_MIN        2U
#define STORAGE_WORD_MAX_LEN_MAX        15U
#define STORAGE_CALLSIGN_WPM_MIN        5U
#define STORAGE_CALLSIGN_WPM_MAX        40U
#define STORAGE_DELAY_S_MIN             0U
#define STORAGE_DELAY_S_MAX             5U
#define STORAGE_PLAINTEXT_WPM_MIN       5U
#define STORAGE_PLAINTEXT_WPM_MAX       40U
#define STORAGE_KEYER_TX_DELAY_MIN      0U
#define STORAGE_KEYER_TX_DELAY_MAX      99U
#define STORAGE_KEYER_TUNE_TIMEOUT_MIN  0U
#define STORAGE_KEYER_TUNE_TIMEOUT_MAX  20U
#define STORAGE_KEYER_REPEAT_MIN        1U
#define STORAGE_KEYER_REPEAT_MAX        99U
#define STORAGE_KEYER_SK_WPM_MIN        5U
#define STORAGE_KEYER_SK_WPM_MAX        60U
#define STORAGE_KEYER_CHAR_GAP_MIN      2U
#define STORAGE_KEYER_CHAR_GAP_MAX      6U

/* Default values */
#define STORAGE_KEYER_DEFAULT_M1            "CQ POTA"
#define STORAGE_KEYER_DEFAULT_M2            ""
#define STORAGE_KEYER_DEFAULT_M3            ""
#define STORAGE_KEYER_DEFAULT_M4            ""
#define STORAGE_KEYER_DEFAULT_M5            ""
#define STORAGE_KEYER_PREVIOUS_DEFAULT_M1   "CQ SOTA DE AG6AQ"
#define STORAGE_KEYER_PREVIOUS_DEFAULT_M2   "TU UR CA CA BK"
#define STORAGE_KEYER_PREVIOUS_DEFAULT_M3   "BK TU 72 DE AG6AQ E E"
#define STORAGE_KEYER_PREVIOUS_DEFAULT_M4   "AG6AQ"
#define STORAGE_KEYER_PREVIOUS_DEFAULT_M5   "BK TU GM UR 599 599 CA CA BK"
#define STORAGE_KEYER_OLD_DEFAULT_M2        "[" "CALL] TU [" "OP] UR [" "599]*2 CA CA BK"
#define STORAGE_KEYER_OLD_DEFAULT_M5        "BK TU GM UR [" "599]*2 CA CA BK"
#define STORAGE_KEYER_DEFAULT_MYCALL        "AG6AQ"
#define STORAGE_SYSTEM_DEFAULT_DATE         "2026-01-01"
#define STORAGE_SYSTEM_DEFAULT_TIME         "00:00:00"

#define STORAGE_QSOCALLS_LINE_MAX 128

/* Module state */
static bool s_storage_ready;
static bool s_settings_loaded;

/* In-memory configuration and results */
static storage_system_config_t s_system_config;
static keyer_config_t          s_keyer_config;
static cw_lesson_config_t      s_lesson_config;
static cw_word_config_t        s_word_config;
static cw_callsign_config_t    s_callsign_config;
static cw_plaintext_config_t   s_plaintext_config;
static cw_lesson_result_t      s_lesson_result;
static cw_word_result_t        s_word_result;
static cw_callsign_result_t    s_callsign_result;
static cw_plaintext_result_t   s_plaintext_result;

/* ---- pure helpers ---- */

static uint8_t storage_clamp_u8(uint8_t value, uint8_t min_value, uint8_t max_value)
{
    if (value < min_value) { return min_value; }
    if (value > max_value) { return max_value; }
    return value;
}

static void storage_copy_keyer_message(char *destination, const char *source)
{
    if (destination == NULL) { return; }
    snprintf(destination, KEYER_MESSAGE_MAX_LEN + 1U, "%.*s",
             (int)KEYER_MESSAGE_MAX_LEN, source ? source : "");
}

static void storage_copy_keyer_mycall(char *destination, const char *source)
{
    size_t out = 0U;
    if (destination == NULL) { return; }
    if (source == NULL) { destination[0] = '\0'; return; }
    while (*source != '\0' && out < KEYER_MYCALL_MAX_LEN) {
        char ch = (char)toupper((unsigned char)*source++);
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '/') {
            destination[out++] = ch;
        }
    }
    destination[out] = '\0';
}

static void storage_settings_set_defaults(void)
{
    s_system_config = (storage_system_config_t){
        .volume      = 80,
        .tone_hz     = 700,
        .key_in_mode = KEYER_KEY_IN_PADDLE,
        .key_in_wpm  = 19,
        .date        = STORAGE_SYSTEM_DEFAULT_DATE,
        .time        = STORAGE_SYSTEM_DEFAULT_TIME,
    };

    s_keyer_config = (keyer_config_t){
        .key_out_mode      = KEYER_KEY_OUT_PADDLE,
        .paddle_mode       = KEYER_PADDLE_IAMBIC_A,
        .sk_wpm            = 19,
        .tx_delay_s        = 0,
        .tune_timeout_s    = 10,
        .repeat_interval_s = 6,
        .char_gap_mult     = 3,
        .mycall  = STORAGE_KEYER_DEFAULT_MYCALL,
        .message = {
            STORAGE_KEYER_DEFAULT_M1,
            STORAGE_KEYER_DEFAULT_M2,
            STORAGE_KEYER_DEFAULT_M3,
            STORAGE_KEYER_DEFAULT_M4,
            STORAGE_KEYER_DEFAULT_M5,
        },
    };

    s_lesson_config = (cw_lesson_config_t){
        .lesson        = 1,
        .duration_min  = 1,
        .code_wpm      = 20,
        .effective_wpm = 12,
        .group_len     = 0,
    };

    s_word_config = (cw_word_config_t){
        .start_wpm    = 20,
        .min_char_wpm = 10,
        .lesson       = 40,
        .max_word_len = 15,
        .max_wpm      = 30,
        .delay_s      = 1,
    };

    s_callsign_config = (cw_callsign_config_t){
        .start_wpm    = 20,
        .min_char_wpm = 10,
        .max_wpm      = 30,
        .delay_s      = 1,
    };

    s_plaintext_config = (cw_plaintext_config_t){
        .code_wpm      = 20,
        .effective_wpm = 12,
    };

    memset(&s_lesson_result,   0, sizeof(s_lesson_result));
    memset(&s_word_result,     0, sizeof(s_word_result));
    memset(&s_callsign_result, 0, sizeof(s_callsign_result));
    memset(&s_plaintext_result, 0, sizeof(s_plaintext_result));
}

/* ---- date/time validation (used by normalize) ---- */

static bool storage_is_leap_year(uint16_t year)
{
    return (year % 4U == 0U) && ((year % 100U) != 0U || (year % 400U) == 0U);
}

static uint8_t storage_days_in_month(uint16_t year, uint8_t month)
{
    static const uint8_t days[] = {
        31U, 28U, 31U, 30U, 31U, 30U, 31U, 31U, 30U, 31U, 30U, 31U,
    };
    if (month < 1U || month > 12U) { return 0U; }
    if (month == 2U && storage_is_leap_year(year)) { return 29U; }
    return days[month - 1U];
}

static bool storage_parse_fixed_uint(const char *text, size_t offset, size_t count,
                                     uint16_t *out_value)
{
    uint16_t value = 0U;
    if (text == NULL || out_value == NULL || count == 0U) { return false; }
    for (size_t i = 0U; i < count; ++i) {
        unsigned char ch = (unsigned char)text[offset + i];
        if (!isdigit(ch)) { return false; }
        value = (uint16_t)(value * 10U + (uint16_t)(ch - '0'));
    }
    *out_value = value;
    return true;
}

static bool storage_date_string_valid(const char *date)
{
    uint16_t year, month, day;
    if (date == NULL || strlen(date) != STORAGE_SYSTEM_DATE_LEN) { return false; }
    if (date[4] != '-' || date[7] != '-') { return false; }
    if (!storage_parse_fixed_uint(date, 0U, 4U, &year) ||
        !storage_parse_fixed_uint(date, 5U, 2U, &month) ||
        !storage_parse_fixed_uint(date, 8U, 2U, &day)) { return false; }
    if (year < 2024U || year > 2099U || month < 1U || month > 12U || day < 1U) { return false; }
    return day <= storage_days_in_month(year, (uint8_t)month);
}

static bool storage_time_string_valid(const char *time)
{
    uint16_t hour, minute, second;
    if (time == NULL || strlen(time) != STORAGE_SYSTEM_TIME_LEN) { return false; }
    if (time[2] != ':' || time[5] != ':') { return false; }
    if (!storage_parse_fixed_uint(time, 0U, 2U, &hour) ||
        !storage_parse_fixed_uint(time, 3U, 2U, &minute) ||
        !storage_parse_fixed_uint(time, 6U, 2U, &second)) { return false; }
    return hour <= 23U && minute <= 59U && second <= 59U;
}

/* ---- normalize functions ---- */

static void storage_normalize_system_config(bool *changed)
{
    uint8_t normalized_volume =
        storage_clamp_u8(s_system_config.volume, STORAGE_VOLUME_MIN, STORAGE_VOLUME_MAX);
    uint16_t normalized_tone_hz = s_system_config.tone_hz;
    uint8_t normalized_wpm =
        storage_clamp_u8(s_system_config.key_in_wpm, STORAGE_KEY_WPM_MIN, STORAGE_KEY_WPM_MAX);
    keyer_key_in_mode_t normalized_mode = s_system_config.key_in_mode;
    char normalized_date[STORAGE_SYSTEM_DATE_LEN + 1U];
    char normalized_time[STORAGE_SYSTEM_TIME_LEN + 1U];

    snprintf(normalized_date, sizeof(normalized_date), "%s",
             storage_date_string_valid(s_system_config.date) ? s_system_config.date
                                                             : STORAGE_SYSTEM_DEFAULT_DATE);
    snprintf(normalized_time, sizeof(normalized_time), "%s",
             storage_time_string_valid(s_system_config.time) ? s_system_config.time
                                                             : STORAGE_SYSTEM_DEFAULT_TIME);

    if (normalized_tone_hz < STORAGE_TONE_HZ_MIN) {
        normalized_tone_hz = STORAGE_TONE_HZ_MIN;
    } else if (normalized_tone_hz > STORAGE_TONE_HZ_MAX) {
        normalized_tone_hz = STORAGE_TONE_HZ_MAX;
    }

    if ((int)normalized_mode < (int)KEYER_KEY_IN_PADDLE ||
        (int)normalized_mode > (int)KEYER_KEY_IN_SK_R) {
        normalized_mode = KEYER_KEY_IN_PADDLE;
    }

    if (normalized_volume != s_system_config.volume ||
        normalized_tone_hz != s_system_config.tone_hz ||
        normalized_wpm != s_system_config.key_in_wpm ||
        normalized_mode != s_system_config.key_in_mode ||
        strcmp(normalized_date, s_system_config.date) != 0 ||
        strcmp(normalized_time, s_system_config.time) != 0) {
        if (changed != NULL) { *changed = true; }
    }

    s_system_config.volume     = normalized_volume;
    s_system_config.tone_hz    = normalized_tone_hz;
    s_system_config.key_in_wpm = normalized_wpm;
    s_system_config.key_in_mode = normalized_mode;
    snprintf(s_system_config.date, sizeof(s_system_config.date), "%s", normalized_date);
    snprintf(s_system_config.time, sizeof(s_system_config.time), "%s", normalized_time);
}

static void storage_normalize_keyer_config(bool *changed)
{
    keyer_config_t before = s_keyer_config;

    if ((int)s_keyer_config.key_out_mode < (int)KEYER_KEY_OUT_PADDLE ||
        (int)s_keyer_config.key_out_mode > (int)KEYER_KEY_OUT_OFF) {
        s_keyer_config.key_out_mode = KEYER_KEY_OUT_PADDLE;
    }

    if ((int)s_keyer_config.paddle_mode < (int)KEYER_PADDLE_IAMBIC_A ||
        (int)s_keyer_config.paddle_mode > (int)KEYER_PADDLE_BUG) {
        s_keyer_config.paddle_mode = KEYER_PADDLE_IAMBIC_A;
    }

    s_keyer_config.sk_wpm =
        storage_clamp_u8(s_keyer_config.sk_wpm, STORAGE_KEYER_SK_WPM_MIN, STORAGE_KEYER_SK_WPM_MAX);
    s_keyer_config.tx_delay_s =
        storage_clamp_u8(s_keyer_config.tx_delay_s, STORAGE_KEYER_TX_DELAY_MIN, STORAGE_KEYER_TX_DELAY_MAX);
    s_keyer_config.repeat_interval_s =
        storage_clamp_u8(s_keyer_config.repeat_interval_s, STORAGE_KEYER_REPEAT_MIN, STORAGE_KEYER_REPEAT_MAX);
    s_keyer_config.tune_timeout_s =
        storage_clamp_u8(s_keyer_config.tune_timeout_s, STORAGE_KEYER_TUNE_TIMEOUT_MIN, STORAGE_KEYER_TUNE_TIMEOUT_MAX);
    s_keyer_config.char_gap_mult =
        storage_clamp_u8(s_keyer_config.char_gap_mult, STORAGE_KEYER_CHAR_GAP_MIN, STORAGE_KEYER_CHAR_GAP_MAX);

    for (uint8_t i = 0U; i < KEYER_MESSAGE_COUNT; ++i) {
        s_keyer_config.message[i][KEYER_MESSAGE_MAX_LEN] = '\0';
    }
    s_keyer_config.mycall[KEYER_MYCALL_MAX_LEN] = '\0';
    storage_copy_keyer_mycall(s_keyer_config.mycall, s_keyer_config.mycall);
    if (s_keyer_config.mycall[0] == '\0') {
        storage_copy_keyer_mycall(s_keyer_config.mycall, STORAGE_KEYER_DEFAULT_MYCALL);
    }

    if (strcmp(s_keyer_config.message[0], STORAGE_KEYER_PREVIOUS_DEFAULT_M1) == 0) {
        storage_copy_keyer_message(s_keyer_config.message[0], STORAGE_KEYER_DEFAULT_M1);
    }
    if (strcmp(s_keyer_config.message[1], STORAGE_KEYER_OLD_DEFAULT_M2) == 0 ||
        strcmp(s_keyer_config.message[1], STORAGE_KEYER_PREVIOUS_DEFAULT_M2) == 0) {
        storage_copy_keyer_message(s_keyer_config.message[1], STORAGE_KEYER_DEFAULT_M2);
    }
    if (strcmp(s_keyer_config.message[2], STORAGE_KEYER_PREVIOUS_DEFAULT_M3) == 0) {
        storage_copy_keyer_message(s_keyer_config.message[2], STORAGE_KEYER_DEFAULT_M3);
    }
    if (strcmp(s_keyer_config.message[3], STORAGE_KEYER_PREVIOUS_DEFAULT_M4) == 0) {
        storage_copy_keyer_message(s_keyer_config.message[3], STORAGE_KEYER_DEFAULT_M4);
    }
    if (strcmp(s_keyer_config.message[4], STORAGE_KEYER_OLD_DEFAULT_M5) == 0 ||
        strcmp(s_keyer_config.message[4], STORAGE_KEYER_PREVIOUS_DEFAULT_M5) == 0) {
        storage_copy_keyer_message(s_keyer_config.message[4], STORAGE_KEYER_DEFAULT_M5);
    }

    if (memcmp(&before, &s_keyer_config, sizeof(before)) != 0 && changed != NULL) {
        *changed = true;
    }
}

static void storage_normalize_lesson_config(bool *changed)
{
    cw_lesson_config_t before = s_lesson_config;

    s_lesson_config.lesson =
        storage_clamp_u8(s_lesson_config.lesson, STORAGE_LESSON_MIN, STORAGE_LESSON_MAX);
    s_lesson_config.duration_min =
        storage_clamp_u8(s_lesson_config.duration_min, STORAGE_LESSON_DURATION_MIN, STORAGE_LESSON_DURATION_MAX);
    s_lesson_config.code_wpm =
        storage_clamp_u8(s_lesson_config.code_wpm, STORAGE_LESSON_WPM_MIN, STORAGE_LESSON_WPM_MAX);
    s_lesson_config.effective_wpm =
        storage_clamp_u8(s_lesson_config.effective_wpm, STORAGE_LESSON_WPM_MIN, STORAGE_LESSON_WPM_MAX);

    if (s_lesson_config.effective_wpm > s_lesson_config.code_wpm) {
        s_lesson_config.effective_wpm = s_lesson_config.code_wpm;
    }

    if (s_lesson_config.group_len != 0U) {
        s_lesson_config.group_len =
            storage_clamp_u8(s_lesson_config.group_len, STORAGE_LESSON_GROUP_MIN, STORAGE_LESSON_GROUP_MAX);
    }

    if (memcmp(&before, &s_lesson_config, sizeof(before)) != 0 && changed != NULL) {
        *changed = true;
    }
}

static void storage_normalize_word_config(bool *changed)
{
    cw_word_config_t before = s_word_config;

    s_word_config.start_wpm =
        storage_clamp_u8(s_word_config.start_wpm, STORAGE_WORD_WPM_MIN, STORAGE_WORD_WPM_MAX);
    s_word_config.max_wpm =
        storage_clamp_u8(s_word_config.max_wpm, STORAGE_WORD_WPM_MIN, STORAGE_WORD_WPM_MAX);
    s_word_config.min_char_wpm =
        storage_clamp_u8(s_word_config.min_char_wpm, STORAGE_WORD_WPM_MIN, STORAGE_WORD_WPM_MAX);
    s_word_config.lesson =
        storage_clamp_u8(s_word_config.lesson, STORAGE_WORD_LESSON_MIN, STORAGE_WORD_LESSON_MAX);
    s_word_config.max_word_len =
        storage_clamp_u8(s_word_config.max_word_len, STORAGE_WORD_MAX_LEN_MIN, STORAGE_WORD_MAX_LEN_MAX);
    s_word_config.delay_s =
        storage_clamp_u8(s_word_config.delay_s, STORAGE_DELAY_S_MIN, STORAGE_DELAY_S_MAX);

    if (s_word_config.start_wpm > s_word_config.max_wpm) {
        s_word_config.start_wpm = s_word_config.max_wpm;
    }

    if (memcmp(&before, &s_word_config, sizeof(before)) != 0 && changed != NULL) {
        *changed = true;
    }
}

static void storage_normalize_callsign_config(bool *changed)
{
    cw_callsign_config_t before = s_callsign_config;

    s_callsign_config.max_wpm =
        storage_clamp_u8(s_callsign_config.max_wpm, STORAGE_CALLSIGN_WPM_MIN, STORAGE_CALLSIGN_WPM_MAX);
    s_callsign_config.start_wpm =
        storage_clamp_u8(s_callsign_config.start_wpm, STORAGE_CALLSIGN_WPM_MIN, STORAGE_CALLSIGN_WPM_MAX);
    s_callsign_config.min_char_wpm =
        storage_clamp_u8(s_callsign_config.min_char_wpm, STORAGE_CALLSIGN_WPM_MIN, STORAGE_CALLSIGN_WPM_MAX);
    s_callsign_config.delay_s =
        storage_clamp_u8(s_callsign_config.delay_s, STORAGE_DELAY_S_MIN, STORAGE_DELAY_S_MAX);

    if (s_callsign_config.start_wpm > s_callsign_config.max_wpm) {
        s_callsign_config.start_wpm = s_callsign_config.max_wpm;
    }

    if (memcmp(&before, &s_callsign_config, sizeof(before)) != 0 && changed != NULL) {
        *changed = true;
    }
}

static void storage_normalize_plaintext_config(bool *changed)
{
    cw_plaintext_config_t before = s_plaintext_config;

    s_plaintext_config.code_wpm =
        storage_clamp_u8(s_plaintext_config.code_wpm, STORAGE_PLAINTEXT_WPM_MIN, STORAGE_PLAINTEXT_WPM_MAX);
    s_plaintext_config.effective_wpm =
        storage_clamp_u8(s_plaintext_config.effective_wpm, STORAGE_PLAINTEXT_WPM_MIN, STORAGE_PLAINTEXT_WPM_MAX);

    if (s_plaintext_config.effective_wpm > s_plaintext_config.code_wpm) {
        s_plaintext_config.effective_wpm = s_plaintext_config.code_wpm;
    }

    if (memcmp(&before, &s_plaintext_config, sizeof(before)) != 0 && changed != NULL) {
        *changed = true;
    }
}

static void storage_normalize_all_settings(bool *changed)
{
    storage_normalize_system_config(changed);
    storage_normalize_keyer_config(changed);
    storage_normalize_lesson_config(changed);
    storage_normalize_word_config(changed);
    storage_normalize_callsign_config(changed);
    storage_normalize_plaintext_config(changed);
}

/* ---- NVS I/O ---- */

/* Load all settings from NVS into in-memory structs.
   Missing keys keep the default set by storage_settings_set_defaults().
   sk_wpm_found_out is set to false if sk_wpm was never stored (needs inheritance). */
static void storage_nvs_load_all(bool *sk_wpm_found_out)
{
    nvs_handle_t h;
    uint8_t u8;
    uint16_t u16;
    uint32_t u32;
    bool sk_wpm_found = false;

    /* mcw_sys */
    if (nvs_open(NVS_NS_SYS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "volume", &u8) == ESP_OK) {
            s_system_config.volume = u8;
        }
        if (nvs_get_u16(h, "tone_hz", &u16) == ESP_OK) {
            s_system_config.tone_hz = u16;
        }
        if (nvs_get_u8(h, "key_in", &u8) == ESP_OK) {
            s_system_config.key_in_mode = (keyer_key_in_mode_t)u8;
        }
        if (nvs_get_u8(h, "key_in_wpm", &u8) == ESP_OK) {
            s_system_config.key_in_wpm = u8;
        }
        {
            size_t len = sizeof(s_system_config.date);
            nvs_get_str(h, "date", s_system_config.date, &len);
        }
        {
            size_t len = sizeof(s_system_config.time);
            nvs_get_str(h, "time", s_system_config.time, &len);
        }
        nvs_close(h);
    }

    /* mcw_key */
    if (nvs_open(NVS_NS_KEY, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "key_out", &u8) == ESP_OK) {
            s_keyer_config.key_out_mode = (keyer_key_out_mode_t)u8;
        }
        if (nvs_get_u8(h, "paddle", &u8) == ESP_OK) {
            s_keyer_config.paddle_mode = (keyer_paddle_mode_t)u8;
        }
        if (nvs_get_u8(h, "sk_wpm", &u8) == ESP_OK) {
            s_keyer_config.sk_wpm = u8;
            sk_wpm_found = true;
        }
        if (nvs_get_u8(h, "tx_delay_s", &u8) == ESP_OK) {
            s_keyer_config.tx_delay_s = u8;
        }
        if (nvs_get_u8(h, "tune_tmo_s", &u8) == ESP_OK) {
            s_keyer_config.tune_timeout_s = u8;
        }
        if (nvs_get_u8(h, "repeat_ivl_s", &u8) == ESP_OK) {
            s_keyer_config.repeat_interval_s = u8;
        }
        if (nvs_get_u8(h, "char_gap", &u8) == ESP_OK) {
            s_keyer_config.char_gap_mult = u8;
        }
        {
            char tmp[KEYER_MYCALL_MAX_LEN + 1U];
            size_t len = sizeof(tmp);
            if (nvs_get_str(h, "mycall", tmp, &len) == ESP_OK) {
                storage_copy_keyer_mycall(s_keyer_config.mycall, tmp);
            }
        }
        {
            static const char *const msg_keys[KEYER_MESSAGE_COUNT] = {
                "m1", "m2", "m3", "m4", "m5"
            };
            for (uint8_t i = 0U; i < KEYER_MESSAGE_COUNT; ++i) {
                char tmp[KEYER_MESSAGE_MAX_LEN + 1U];
                size_t len = sizeof(tmp);
                if (nvs_get_str(h, msg_keys[i], tmp, &len) == ESP_OK) {
                    storage_copy_keyer_message(s_keyer_config.message[i], tmp);
                }
            }
        }
        nvs_close(h);
    }

    /* mcw_les */
    if (nvs_open(NVS_NS_LES, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "lesson", &u8) == ESP_OK)   { s_lesson_config.lesson = u8; }
        if (nvs_get_u8(h, "dur_min", &u8) == ESP_OK)  { s_lesson_config.duration_min = u8; }
        if (nvs_get_u8(h, "code_wpm", &u8) == ESP_OK) { s_lesson_config.code_wpm = u8; }
        if (nvs_get_u8(h, "eff_wpm", &u8) == ESP_OK)  { s_lesson_config.effective_wpm = u8; }
        if (nvs_get_u8(h, "grp_len", &u8) == ESP_OK)  { s_lesson_config.group_len = u8; }
        if (nvs_get_u8(h, "best_acc", &u8) == ESP_OK) { s_lesson_result.best_accuracy = u8; }
        if (nvs_get_u8(h, "last_acc", &u8) == ESP_OK) { s_lesson_result.last_accuracy = u8; }
        if (nvs_get_u32(h, "attempts", &u32) == ESP_OK) { s_lesson_result.attempts = u32; }
        nvs_close(h);
    }

    /* mcw_wrd */
    if (nvs_open(NVS_NS_WRD, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "start_wpm", &u8) == ESP_OK)   { s_word_config.start_wpm = u8; }
        if (nvs_get_u8(h, "min_chr_wpm", &u8) == ESP_OK) { s_word_config.min_char_wpm = u8; }
        if (nvs_get_u8(h, "lesson", &u8) == ESP_OK)      { s_word_config.lesson = u8; }
        if (nvs_get_u8(h, "max_word_len", &u8) == ESP_OK) { s_word_config.max_word_len = u8; }
        if (nvs_get_u8(h, "max_wpm", &u8) == ESP_OK)     { s_word_config.max_wpm = u8; }
        if (nvs_get_u8(h, "delay_s", &u8) == ESP_OK)     { s_word_config.delay_s = u8; }
        if (nvs_get_u32(h, "best_score", &u32) == ESP_OK) { s_word_result.best_score = u32; }
        if (nvs_get_u8(h, "best_mx_wpm", &u8) == ESP_OK) { s_word_result.best_max_wpm = u8; }
        if (nvs_get_u32(h, "attempts", &u32) == ESP_OK)  { s_word_result.attempts = u32; }
        nvs_close(h);
    }

    /* mcw_cal */
    if (nvs_open(NVS_NS_CAL, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "start_wpm", &u8) == ESP_OK)    { s_callsign_config.start_wpm = u8; }
        if (nvs_get_u8(h, "min_chr_wpm", &u8) == ESP_OK)  { s_callsign_config.min_char_wpm = u8; }
        if (nvs_get_u8(h, "max_wpm", &u8) == ESP_OK)      { s_callsign_config.max_wpm = u8; }
        if (nvs_get_u8(h, "delay_s", &u8) == ESP_OK)      { s_callsign_config.delay_s = u8; }
        if (nvs_get_u32(h, "best_score", &u32) == ESP_OK) { s_callsign_result.best_score = u32; }
        if (nvs_get_u8(h, "best_mx_wpm", &u8) == ESP_OK)  { s_callsign_result.best_max_wpm = u8; }
        if (nvs_get_u32(h, "attempts", &u32) == ESP_OK)   { s_callsign_result.attempts = u32; }
        nvs_close(h);
    }

    /* mcw_pln */
    if (nvs_open(NVS_NS_PLN, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "code_wpm", &u8) == ESP_OK)     { s_plaintext_config.code_wpm = u8; }
        if (nvs_get_u8(h, "eff_wpm", &u8) == ESP_OK)      { s_plaintext_config.effective_wpm = u8; }
        if (nvs_get_u16(h, "best_acc10", &u16) == ESP_OK) { s_plaintext_result.best_accuracy_tenths = u16; }
        if (nvs_get_u16(h, "last_acc10", &u16) == ESP_OK) { s_plaintext_result.last_accuracy_tenths = u16; }
        if (nvs_get_u32(h, "attempts", &u32) == ESP_OK)   { s_plaintext_result.attempts = u32; }
        nvs_close(h);
    }

    if (sk_wpm_found_out != NULL) {
        *sk_wpm_found_out = sk_wpm_found;
    }
}

/* Write all in-memory state to NVS. Returns true if all namespaces committed. */
static bool storage_nvs_save(void)
{
    nvs_handle_t h;
    esp_err_t err;
    bool ok = true;

    /* mcw_sys */
    err = nvs_open(NVS_NS_SYS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "volume",      s_system_config.volume);
        nvs_set_u16(h, "tone_hz",     s_system_config.tone_hz);
        nvs_set_u8(h,  "key_in",      (uint8_t)s_system_config.key_in_mode);
        nvs_set_u8(h,  "key_in_wpm",  s_system_config.key_in_wpm);
        nvs_set_str(h, "date",        s_system_config.date);
        nvs_set_str(h, "time",        s_system_config.time);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_SYS, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_SYS, esp_err_to_name(err));
        ok = false;
    }

    /* mcw_key */
    err = nvs_open(NVS_NS_KEY, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "key_out",      (uint8_t)s_keyer_config.key_out_mode);
        nvs_set_u8(h,  "paddle",       (uint8_t)s_keyer_config.paddle_mode);
        nvs_set_u8(h,  "sk_wpm",       s_keyer_config.sk_wpm);
        nvs_set_u8(h,  "tx_delay_s",   s_keyer_config.tx_delay_s);
        nvs_set_u8(h,  "tune_tmo_s",   s_keyer_config.tune_timeout_s);
        nvs_set_u8(h,  "repeat_ivl_s", s_keyer_config.repeat_interval_s);
        nvs_set_u8(h,  "char_gap",     s_keyer_config.char_gap_mult);
        nvs_set_str(h, "mycall",       s_keyer_config.mycall);
        nvs_set_str(h, "m1",           s_keyer_config.message[0]);
        nvs_set_str(h, "m2",           s_keyer_config.message[1]);
        nvs_set_str(h, "m3",           s_keyer_config.message[2]);
        nvs_set_str(h, "m4",           s_keyer_config.message[3]);
        nvs_set_str(h, "m5",           s_keyer_config.message[4]);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_KEY, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_KEY, esp_err_to_name(err));
        ok = false;
    }

    /* mcw_les */
    err = nvs_open(NVS_NS_LES, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "lesson",    s_lesson_config.lesson);
        nvs_set_u8(h,  "dur_min",   s_lesson_config.duration_min);
        nvs_set_u8(h,  "code_wpm",  s_lesson_config.code_wpm);
        nvs_set_u8(h,  "eff_wpm",   s_lesson_config.effective_wpm);
        nvs_set_u8(h,  "grp_len",   s_lesson_config.group_len);
        nvs_set_u8(h,  "best_acc",  s_lesson_result.best_accuracy);
        nvs_set_u8(h,  "last_acc",  s_lesson_result.last_accuracy);
        nvs_set_u32(h, "attempts",  (uint32_t)s_lesson_result.attempts);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_LES, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_LES, esp_err_to_name(err));
        ok = false;
    }

    /* mcw_wrd */
    err = nvs_open(NVS_NS_WRD, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "start_wpm",   s_word_config.start_wpm);
        nvs_set_u8(h,  "min_chr_wpm", s_word_config.min_char_wpm);
        nvs_set_u8(h,  "lesson",      s_word_config.lesson);
        nvs_set_u8(h,  "max_word_len", s_word_config.max_word_len);
        nvs_set_u8(h,  "max_wpm",     s_word_config.max_wpm);
        nvs_set_u8(h,  "delay_s",     s_word_config.delay_s);
        nvs_set_u32(h, "best_score",  (uint32_t)s_word_result.best_score);
        nvs_set_u8(h,  "best_mx_wpm", s_word_result.best_max_wpm);
        nvs_set_u32(h, "attempts",    (uint32_t)s_word_result.attempts);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_WRD, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_WRD, esp_err_to_name(err));
        ok = false;
    }

    /* mcw_cal */
    err = nvs_open(NVS_NS_CAL, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "start_wpm",   s_callsign_config.start_wpm);
        nvs_set_u8(h,  "min_chr_wpm", s_callsign_config.min_char_wpm);
        nvs_set_u8(h,  "max_wpm",     s_callsign_config.max_wpm);
        nvs_set_u8(h,  "delay_s",     s_callsign_config.delay_s);
        nvs_set_u32(h, "best_score",  (uint32_t)s_callsign_result.best_score);
        nvs_set_u8(h,  "best_mx_wpm", s_callsign_result.best_max_wpm);
        nvs_set_u32(h, "attempts",    (uint32_t)s_callsign_result.attempts);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_CAL, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_CAL, esp_err_to_name(err));
        ok = false;
    }

    /* mcw_pln */
    err = nvs_open(NVS_NS_PLN, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_u8(h,  "code_wpm",   s_plaintext_config.code_wpm);
        nvs_set_u8(h,  "eff_wpm",    s_plaintext_config.effective_wpm);
        nvs_set_u16(h, "best_acc10", s_plaintext_result.best_accuracy_tenths);
        nvs_set_u16(h, "last_acc10", s_plaintext_result.last_accuracy_tenths);
        nvs_set_u32(h, "attempts",   (uint32_t)s_plaintext_result.attempts);
        err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "nvs commit %s: %s", NVS_NS_PLN, esp_err_to_name(err));
            ok = false;
        }
    } else {
        ESP_LOGE(TAG, "nvs_open %s (w): %s", NVS_NS_PLN, esp_err_to_name(err));
        ok = false;
    }

    if (ok) {
        ESP_LOGI(TAG, "settings saved to NVS");
    }
    return ok;
}

/* ---- public API ---- */

void storage_service_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated; erasing and re-initializing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
        return;
    }
    s_storage_ready = true;
    ESP_LOGI(TAG, "initialized: NVS");
}

bool storage_profile_load(void)
{
    bool sk_wpm_found = false;
    bool needs_save = false;

    if (!s_storage_ready) {
        return false;
    }

    storage_settings_set_defaults();
    storage_nvs_load_all(&sk_wpm_found);

    if (!sk_wpm_found) {
        s_keyer_config.sk_wpm = s_system_config.key_in_wpm;
        needs_save = true;
    }

    storage_normalize_all_settings(&needs_save);
    s_settings_loaded = true;

    if (needs_save) {
        (void)storage_nvs_save();
    }

    ESP_LOGI(TAG, "settings loaded from NVS");
    return true;
}

bool storage_profile_save(void)
{
    if (!s_storage_ready) {
        return false;
    }

    if (!s_settings_loaded) {
        storage_settings_set_defaults();
        s_settings_loaded = true;
    }

    storage_normalize_all_settings(NULL);
    return storage_nvs_save();
}

bool storage_session_log_append(const char *line)
{
    ESP_LOGI(TAG, "session log skipped: %s", line ? line : "");
    return false;
}

bool storage_qsocalls_load(keyer_op_entry_t **entries, size_t *count)
{
    keyer_op_entry_t *loaded = NULL;
    size_t loaded_count = 0U;
    size_t capacity = 0U;

    if (entries == NULL || count == NULL) {
        return false;
    }

    *entries = NULL;
    *count = 0U;

    const char *pos = (const char *)qsocalls_csv_start;
    const char *data_end = (const char *)qsocalls_csv_end;

    while (pos < data_end) {
        const char *line_start = pos;
        while (pos < data_end && *pos != '\n' && *pos != '\r') {
            ++pos;
        }
        size_t line_len = (size_t)(pos - line_start);
        while (pos < data_end && (*pos == '\n' || *pos == '\r')) {
            ++pos;
        }

        if (line_len == 0U || line_len >= STORAGE_QSOCALLS_LINE_MAX) {
            continue;
        }

        char line[STORAGE_QSOCALLS_LINE_MAX];
        memcpy(line, line_start, line_len);
        line[line_len] = '\0';

        while (line_len > 0U && isspace((unsigned char)line[line_len - 1U])) {
            line[--line_len] = '\0';
        }
        if (line_len == 0U || line[0] == '#' || line[0] == ';') {
            continue;
        }

        char *comma = strchr(line, ',');
        if (comma == NULL) {
            continue;
        }
        *comma = '\0';
        const char *call = line;
        const char *name = comma + 1;

        while (isspace((unsigned char)*name)) {
            ++name;
        }

        if (strcmp(call, "call") == 0 && strcmp(name, "name") == 0) {
            continue;
        }
        if (strchr(name, ',') != NULL) {
            continue;
        }

        size_t call_len = strlen(call);
        size_t name_len = strlen(name);

        if (call_len == 0U || call_len > KEYER_OP_CALL_MAX_LEN ||
            name_len == 0U || name_len > KEYER_OP_NAME_MAX_LEN) {
            continue;
        }

        if (loaded_count >= capacity) {
            size_t next_capacity = capacity == 0U ? 64U : capacity * 2U;
            keyer_op_entry_t *next =
                (keyer_op_entry_t *)realloc(loaded, next_capacity * sizeof(*loaded));
            if (next == NULL) {
                ESP_LOGW(TAG, "OP lookup allocation failed after %u rows; using partial table",
                         (unsigned)loaded_count);
                break;
            }
            loaded = next;
            capacity = next_capacity;
        }

        snprintf(loaded[loaded_count].call, sizeof(loaded[loaded_count].call),
                 "%.*s", (int)KEYER_OP_CALL_MAX_LEN, call);
        snprintf(loaded[loaded_count].name, sizeof(loaded[loaded_count].name),
                 "%.*s", (int)KEYER_OP_NAME_MAX_LEN, name);
        ++loaded_count;
    }

    *entries = loaded;
    *count = loaded_count;
    ESP_LOGI(TAG, "loaded %u OP lookup rows from embedded qsocalls", (unsigned)loaded_count);
    return true;
}

bool storage_system_load_config(storage_system_config_t *config)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_system_config;
    return true;
}

bool storage_system_save_config(const storage_system_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_system_config = *config;
    s_settings_loaded = true;
    storage_normalize_system_config(NULL);
    return storage_nvs_save();
}

bool storage_keyer_load_config(keyer_config_t *config)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_keyer_config;
    return true;
}

bool storage_keyer_save_config(const keyer_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_keyer_config = *config;
    s_settings_loaded = true;
    storage_normalize_keyer_config(NULL);
    return storage_nvs_save();
}

bool storage_lesson_load(cw_lesson_config_t *config, cw_lesson_result_t *result)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_lesson_config;
    if (result != NULL) {
        *result = s_lesson_result;
    }
    return true;
}

bool storage_lesson_save_config(const cw_lesson_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_lesson_config = *config;
    s_settings_loaded = true;
    storage_normalize_lesson_config(NULL);
    return storage_nvs_save();
}

bool storage_lesson_save_result(const cw_lesson_result_t *result)
{
    if (!s_storage_ready || result == NULL) {
        return false;
    }
    s_lesson_result.best_accuracy = result->best_accuracy;
    s_lesson_result.last_accuracy = result->last_accuracy;
    s_lesson_result.attempts      = result->attempts;
    return storage_nvs_save();
}

bool storage_word_load(cw_word_config_t *config, cw_word_result_t *result)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_word_config;
    if (result != NULL) {
        *result = s_word_result;
    }
    return true;
}

bool storage_word_save_config(const cw_word_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_word_config = *config;
    s_settings_loaded = true;
    storage_normalize_word_config(NULL);
    return storage_nvs_save();
}

bool storage_word_save_result(const cw_word_result_t *result)
{
    if (!s_storage_ready || result == NULL) {
        return false;
    }
    s_word_result.best_score   = result->best_score;
    s_word_result.best_max_wpm = result->best_max_wpm;
    s_word_result.attempts     = result->attempts;
    return storage_nvs_save();
}

bool storage_callsign_load(cw_callsign_config_t *config, cw_callsign_result_t *result)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_callsign_config;
    if (result != NULL) {
        *result = s_callsign_result;
    }
    return true;
}

bool storage_callsign_save_config(const cw_callsign_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_callsign_config = *config;
    s_settings_loaded = true;
    storage_normalize_callsign_config(NULL);
    return storage_nvs_save();
}

bool storage_callsign_save_result(const cw_callsign_result_t *result)
{
    if (!s_storage_ready || result == NULL) {
        return false;
    }
    s_callsign_result.best_score   = result->best_score;
    s_callsign_result.best_max_wpm = result->best_max_wpm;
    s_callsign_result.attempts     = result->attempts;
    return storage_nvs_save();
}

bool storage_plaintext_load(cw_plaintext_config_t *config, cw_plaintext_result_t *result)
{
    if (!s_storage_ready || !s_settings_loaded || config == NULL) {
        return false;
    }
    *config = s_plaintext_config;
    if (result != NULL) {
        *result = s_plaintext_result;
    }
    return true;
}

bool storage_plaintext_save_config(const cw_plaintext_config_t *config)
{
    if (!s_storage_ready || config == NULL) {
        return false;
    }
    if (!s_settings_loaded) {
        storage_settings_set_defaults();
    }
    s_plaintext_config = *config;
    s_settings_loaded = true;
    storage_normalize_plaintext_config(NULL);
    return storage_nvs_save();
}

bool storage_plaintext_save_result(const cw_plaintext_result_t *result)
{
    if (!s_storage_ready || result == NULL) {
        return false;
    }
    s_plaintext_result.best_accuracy_tenths = result->best_accuracy_tenths;
    s_plaintext_result.last_accuracy_tenths = result->last_accuracy_tenths;
    s_plaintext_result.attempts             = result->attempts;
    return storage_nvs_save();
}

/* Compatibility stubs: no FATFS or USB drive in NVS build */
bool storage_fatfs_is_mounted(void)
{
    return false;
}

bool storage_usb_drive_is_enabled(void)
{
    return false;
}

bool storage_usb_drive_set_enabled(bool enabled)
{
    if (enabled) {
        ESP_LOGW(TAG, "USB Drive not available in NVS build");
        return false;
    }
    return true;
}
