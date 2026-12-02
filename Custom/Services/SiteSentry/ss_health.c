/**
 * @file ss_health.c
 * @brief SiteSentry fork (patch 1): reads what the NE301 really exposes about its health.
 *
 * Sources (all already read by stock firmware for its own web pages, so nothing new is asked
 * of the hardware):
 *  - power and battery: device_service_get_cached_info() (U0 "USB in" flag, then the battery
 *    ADC), and the battery voltage through MISC_CMD_ADC_GET_VOLTAGE (added to misc.c).
 *  - network and signal: the communication service's cached state. Cellular RSSI comes from
 *    the 4G interface while it is up; CSQ and the network type are the modem's values from its
 *    last refresh (stock reads them when the link comes up, not on every upload).
 *  - SD card: sd_get_disk_info() (FileX keeps the free space in RAM, so this is cheap).
 *  - uptime: rtc_get_uptime_ms().
 */
#include "ss_health.h"
#include "ss_version.h"
#include "ss_service.h"
#include "device_service.h"
#include "communication_service.h"
#include "dev_manager.h"
#include "misc.h"
#include "sd_file.h"
#include "drtc.h"
#include "buffer_mgr.h"
#include "ss_super_glue.h"   /* us-v4.3.1-14: the reset cause */
#include "ss_super.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>

static aicam_bool_t contains_nocase(const char *hay, const char *needle)
{
    if (!hay || !needle) return AICAM_FALSE;
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return AICAM_TRUE;
    }
    return AICAM_FALSE;
}

static volatile ss_power_override_t s_override = SS_POWER_OVERRIDE_AUTO;

void ss_health_set_power_override(ss_power_override_t o)
{
    s_override = o;
}

ss_power_override_t ss_health_power_override(void)
{
    return s_override;
}

ss_power_t ss_health_power_source(void)
{
    ss_service_load_state();   /* the saved override, if the state file was not read yet */
    ss_power_override_t o = s_override;
    /* no need to ask the hardware when the override decides */
    return o == SS_POWER_OVERRIDE_AUTO ? ss_health_power_detected() : ss_power_effective(SS_POWER_UNKNOWN, o);
}

/* 9015: the last reading, so the web page (the web server task) never asks the hardware */
static volatile ss_power_t s_last_detected = SS_POWER_UNKNOWN;
static volatile bool s_have_detected;

ss_power_t ss_health_power_detected_cached(void)
{
    return s_have_detected ? s_last_detected : SS_POWER_UNKNOWN;
}

ss_power_t ss_health_power_detected(void)
{
    ss_power_t p = ss_health_power_detected_hw();
    s_last_detected = p;
    s_have_detected = true;
    return p;
}

ss_power_t ss_health_power_detected_hw(void)
{
    ss_power_t p = SS_POWER_UNKNOWN;
    device_info_config_t *info = (device_info_config_t *)buffer_calloc(1, sizeof(*info));
    if (!info) return p;
    if (device_service_get_cached_info(info) == AICAM_OK) {
        if (strcmp(info->power_supply_type, "full-power") == 0) p = SS_POWER_MAINS;
        else if (strcmp(info->power_supply_type, "battery") == 0) p = SS_POWER_BATTERY;
    }
    buffer_free(info);
    return p;
}

/* The battery straight from the battery driver (its task measures every 15 s, USB power in or
 * not). CamThink's cached device info says 0% while USB power is in, so on solar, where the panel
 * charging reads as USB power, that cannot be used. */
static int read_battery(uint32_t *mv_out)
{
    if (mv_out) *mv_out = 0;
    device_t *bat = device_find_pattern(BATTERY_DEVICE_NAME, DEV_TYPE_MISC);
    uint8_t rate = 255;
    uint32_t mv = 0;
    if (!bat || device_ioctl(bat, MISC_CMD_ADC_GET_PERCENT, &rate, 0) != 0 ||
        device_ioctl(bat, MISC_CMD_ADC_GET_VOLTAGE, (uint8_t *)&mv, 0) != 0) return -1;
    int pct = ss_power_battery_reading(rate, mv);
    if (pct >= 0 && mv_out) *mv_out = mv;
    return pct;
}

/* us-v4.3.1-14: the voltage on the battery input as the battery driver's ADC reads it (on a camera
 * powered through the battery module's input, that is the supply), and the lowest seen since the
 * start (sampled every 2 s by the SiteSentry task). Left out when it cannot be read. */
static volatile uint32_t s_supply_min_mv;

static bool read_supply(uint32_t *mv_out)
{
    device_t *bat = device_find_pattern(BATTERY_DEVICE_NAME, DEV_TYPE_MISC);
    uint32_t mv = 0;
    if (!bat || device_ioctl(bat, MISC_CMD_ADC_GET_VOLTAGE, (uint8_t *)&mv, 0) != 0) return false;
    if (mv < 500 || mv > 30000) return false;
    *mv_out = mv;
    return true;
}

int ss_health_battery_pct(void)
{
    return read_battery(NULL);
}

static void add_power(cJSON *h)
{
    ss_service_load_state();
    ss_power_override_t o = s_override;
    ss_power_t detected = SS_POWER_UNKNOWN;
    device_info_config_t *info = (device_info_config_t *)buffer_calloc(1, sizeof(*info));
    aicam_bool_t have = info && device_service_get_cached_info(info) == AICAM_OK;
    if (have) {
        /* DECISION: "full-power" (USB-C or DC input present, or no battery fitted) is sent as
         * "mains". The board cannot tell a mains adaptor from a solar regulator on that input;
         * a solar unit charging through it also reports "mains", one running on its battery
         * reports "battery". A camera with no batteries fed through the battery module's input
         * reads as "battery": the installer sets the override to mains (set_power). */
        if (strcmp(info->power_supply_type, "full-power") == 0) detected = SS_POWER_MAINS;
        else if (strcmp(info->power_supply_type, "battery") == 0) detected = SS_POWER_BATTERY;
        /* anything else ("-": the battery could not be read) is unknown */
    }
    const char *eff = ss_power_name(ss_power_effective(detected, o));
    if (eff) cJSON_AddStringToObject(h, "power_source", eff);
    if (ss_power_name(detected)) cJSON_AddStringToObject(h, "power_detected", ss_power_name(detected));
    cJSON_AddStringToObject(h, "power_override", ss_power_override_name(o));
    if (o == SS_POWER_OVERRIDE_SOLAR) {
        /* 9005: the battery level and voltage whether the panel is charging or not; left out
         * when the battery cannot be read */
        uint32_t mv = 0;
        int pct = read_battery(&mv);
        if (pct >= 0) {
            cJSON_AddNumberToObject(h, "battery_pct", pct);
            cJSON_AddNumberToObject(h, "battery_mv", mv);
        }
    } else if (have && ss_power_reports_battery(detected, o)) {
        if (info->battery_percent >= 0.0f && info->battery_percent <= 100.0f) {
            cJSON_AddNumberToObject(h, "battery_pct", (int)(info->battery_percent + 0.5f));
        }
        device_t *bat = device_find_pattern(BATTERY_DEVICE_NAME, DEV_TYPE_MISC);
        uint32_t mv = 0;
        if (bat && device_ioctl(bat, MISC_CMD_ADC_GET_VOLTAGE, (uint8_t *)&mv, 0) == 0 &&
            mv >= 3000 && mv <= 6500) {
            cJSON_AddNumberToObject(h, "battery_mv", mv);
        }
    }
    if (info) buffer_free(info);
}

static const char *cellular_generation(const char *network_type)
{
    if (!network_type || !network_type[0]) return "cellular";
    if (contains_nocase(network_type, "NR") || contains_nocase(network_type, "5G")) return "5g";
    if (contains_nocase(network_type, "LTE") || contains_nocase(network_type, "CAT")) return "lte";
    if (contains_nocase(network_type, "WCDMA") || contains_nocase(network_type, "UMTS") ||
        contains_nocase(network_type, "HSPA") || contains_nocase(network_type, "3G")) return "3g";
    if (contains_nocase(network_type, "GSM") || contains_nocase(network_type, "EDGE") ||
        contains_nocase(network_type, "GPRS") || contains_nocase(network_type, "2G")) return "2g";
    return "cellular";
}

static void add_network(cJSON *h)
{
    communication_type_t type = communication_get_current_type();
    communication_type_info_t ti;
    memset(&ti, 0, sizeof(ti));
    aicam_bool_t have_ti = (type != COMM_TYPE_NONE && communication_get_type_info(type, &ti) == AICAM_OK);

    switch (type) {
    case COMM_TYPE_CELLULAR: {
        cellular_detail_info_t *ci = (cellular_detail_info_t *)buffer_calloc(1, sizeof(*ci));
        aicam_bool_t have_ci = ci && communication_cellular_get_detail_info(ci) == AICAM_OK;
        cJSON_AddStringToObject(h, "network", cellular_generation(have_ci ? ci->network_type : NULL));
        int32_t rssi = (have_ti && ti.signal_strength < 0) ? ti.signal_strength
                                                           : (have_ci ? ci->rssi : 0);
        if (rssi <= -20 && rssi >= -140) cJSON_AddNumberToObject(h, "rssi_dbm", rssi);
        if (have_ci && ci->csq >= 0 && ci->csq <= 31) cJSON_AddNumberToObject(h, "csq", ci->csq);
        if (ci) buffer_free(ci);
        break;
    }
    case COMM_TYPE_WIFI:
        cJSON_AddStringToObject(h, "network", "wifi");
        if (have_ti && ti.signal_strength <= -1 && ti.signal_strength >= -120) {
            cJSON_AddNumberToObject(h, "rssi_dbm", ti.signal_strength);
        }
        break;
    case COMM_TYPE_HALOW:
        cJSON_AddStringToObject(h, "network", "halow");
        if (have_ti && ti.signal_strength <= -1 && ti.signal_strength >= -120) {
            cJSON_AddNumberToObject(h, "rssi_dbm", ti.signal_strength);
        }
        break;
    case COMM_TYPE_POE:
        cJSON_AddStringToObject(h, "network", "ethernet");
        break;
    default:
        break;
    }
}

static void add_sd(cJSON *h)
{
    sd_disk_info_t sd;
    int r = sd_get_disk_info(&sd);
    if (sd.mode == SD_MODE_UNPLUG) {
        cJSON_AddStringToObject(h, "sd_status", "missing");
    } else if (sd.mode == SD_MODE_NORMAL && r == 0) {
        cJSON_AddStringToObject(h, "sd_status", "ok");
        cJSON_AddNumberToObject(h, "sd_free_mb", sd.free_KBytes / 1024);
    } else if (sd.mode == SD_MODE_UNKNOWN || (sd.mode == SD_MODE_NORMAL && r != 0)) {
        cJSON_AddStringToObject(h, "sd_status", "error");
    }
    /* SD_MODE_FORMATING: being formatted from the web page, left out until it is done */
}

cJSON *ss_health_build(void)
{
    cJSON *h = cJSON_CreateObject();
    if (!h) return NULL;
    add_power(h);
    add_network(h);
    cJSON_AddStringToObject(h, "fw_version", SITESENTRY_FW_VERSION);
    add_sd(h);
    cJSON_AddNumberToObject(h, "uptime_s", (double)(rtc_get_uptime_ms() / 1000ULL));
    /* us-v4.3.1-14: why this start happened, every upload (brown-out apart from a power-on), and
     * the supply as the battery input reads it */
    uint32_t rsr = ss_super_reset_flags();
    char flags[12];
    snprintf(flags, sizeof(flags), "0x%08lx", (unsigned long)rsr);
    cJSON_AddStringToObject(h, "reset_cause", ss_reset_cause_name(rsr));
    cJSON_AddStringToObject(h, "reset_flags", flags);
    uint32_t mv = 0;
    if (read_supply(&mv)) cJSON_AddNumberToObject(h, "supply_mv", mv);
    if (s_supply_min_mv) cJSON_AddNumberToObject(h, "supply_min_mv", s_supply_min_mv);
    return h;
}

void ss_health_supply_sample(void)
{
    uint32_t mv = 0;
    if (read_supply(&mv) && (s_supply_min_mv == 0 || mv < s_supply_min_mv)) s_supply_min_mv = mv;
}
