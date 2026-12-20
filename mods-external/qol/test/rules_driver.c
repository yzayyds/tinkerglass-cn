/* Host unit test for rules.h (using real fw 01.00.1600 strings & classes) */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../rules.h"

static void test_utf16(void)
{
    uint16_t s[] = { 'C', 'a', 'm', 'e', 'r', 'a', ' ', 'C', 'a', 'l', 'i', 'b', 'r', 'a', 't', 'i', 'o', 'n', '\n', 0x00e4, 0 };
    char out[64];
    const size_t n = qol_utf16_ascii_lower(s, out, sizeof out);
    assert(n == 20);
    assert(strcmp(out, "camera calibration ?") == 0);

    /* Truncation */
    char small[7];
    assert(qol_utf16_ascii_lower(s, small, sizeof small) == 6);
    assert(strcmp(small, "camera") == 0);

    /* NULL / low pointer / unaligned pointer safety */
    assert(qol_utf16_ascii_lower(NULL, out, sizeof out) == 0 && out[0] == '\0');
    assert(qol_utf16_ascii_lower((const uint16_t *)(uintptr_t)0x100, out, sizeof out) == 0 && out[0] == '\0');
    assert(qol_utf16_ascii_lower((const uint16_t *)((uintptr_t)s + 1), out, sizeof out) == 0 && out[0] == '\0');
}

static void test_notifications(void)
{
    const unsigned ALL_NOTE = QOL_HIDE_CAL_ERROR | QOL_HIDE_GEO_WARNINGS | QOL_HIDE_SD_WARNINGS | QOL_HIDE_LOW_POWER;

    /* Camera / vision / gimbal calibration notices (hidden only when enabled, level < 3) */
    assert(qol_note_hidden(QOL_HIDE_CAL_ERROR, 1, 1, 2, 1, "Camera calibration error", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_CAL_ERROR, 1, 1, 2, 1, "", "Vision sensor calibration required") == 1);
    assert(qol_note_hidden(QOL_HIDE_CAL_ERROR, 1, 1, 2, 1, "Gimbal calibration error", "") == 1);
    assert(qol_note_hidden(0u, 1, 1, 2, 1, "Camera calibration error", "") == 0);

    /* Real fw 01.00.1600 flight-critical calibration & progress strings: NEVER hidden */
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 10, 1, "Compass calibration required", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 11, 1, "RC calibration required", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 12, 1, "IMU calibration required", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 13, 1, "Compass calibrating...", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 14, 1, "IMU calibration successful", "") == 0);

    /* Advisory GEO / warning-zone banners */
    assert(qol_note_hidden(QOL_HIDE_GEO_WARNINGS, 1, 2, 3, 1, "In Warning Zone. Fly with caution", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_GEO_WARNINGS, 1, 2, 3, 1, "", "Authorization Zone nearby") == 1);
    assert(qol_note_hidden(QOL_HIDE_GEO_WARNINGS, 1, 2, 3, 1, "FlySafe database notice", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_CAL_ERROR, 1, 2, 3, 1, "In Warning Zone", "") == 0);

    /* Real fw 01.00.1600 mandatory airspace/enforcement alerts: NEVER hidden */
    assert(qol_note_hidden(ALL_NOTE, 1, 2, 20, 2, "In Restricted Zone. Landing", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 2, 21, 2, "Aircraft in GEO Zone. Unable to take off", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 2, 22, 2, "Aircraft at Altitude Zone (120 m) boundary. Move away or land promptly", "") == 0);

    /* SD card nags */
    assert(qol_note_hidden(QOL_HIDE_SD_WARNINGS, 1, 3, 4, 1, "No SD Card", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_SD_WARNINGS, 1, 3, 4, 1, "", "SD card slow. Recording stopped") == 1);
    assert(qol_note_hidden(QOL_HIDE_SD_WARNINGS, 1, 3, 4, 1, "Keine SD-Karte eingesetzt", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_CAL_ERROR, 1, 3, 4, 1, "No SD Card", "") == 0);

    /* Low-power mode banners */
    assert(qol_note_hidden(QOL_HIDE_LOW_POWER, 1, 4, 5, 1, "Low-Power Mode Enabled", "") == 1);
    assert(qol_note_hidden(QOL_HIDE_LOW_POWER, 1, 4, 5, 1, "", "Air Unit in low power mode") == 1);

    /* Critical level (>= QOL_NOTE_LEVEL_CRITICAL) is NEVER hidden regardless of text */
    assert(qol_note_hidden(ALL_NOTE, 1, 1, 2, QOL_NOTE_LEVEL_CRITICAL, "Camera calibration error", "") == 0);

    /* Language-independent (source, kind, code) table distinguishes goggles vs HMS tables */
    static const qol_note_id TBL[] = { { 2, 10, 42, QOL_HIDE_CAL_ERROR } };
    assert(qol_note_hidden_ex(QOL_HIDE_CAL_ERROR, 2, 10, 42, 1, "?", "", TBL, 1) == 1);
    assert(qol_note_hidden_ex(QOL_HIDE_CAL_ERROR, 1, 10, 42, 1, "?", "", TBL, 1) == 0);

    /* Critical safety allowlist: NEVER suppressed even if ALL_NOTE is enabled */
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 1, 2, "Air Unit Overheating", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 2, 2, "Goggles Battery Low", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 3, 2, "Critically Low Battery: camera calibration", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 4, 2, "High Temperature Warning", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 5, 2, "Returning Home (RTH)", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 1, 9, 6, 2, "Failsafe activated", "") == 0);

    /* the analog mod's own notifications (6, 16) and (8, 12) are NEVER touched */
    assert(qol_note_hidden(ALL_NOTE, 0, 6, 16, 1, "Camera calibration error", "") == 0);
    assert(qol_note_hidden(ALL_NOTE, 0, 8, 12, 1, "No SD Card", "") == 0);
}

static void test_osd_classes(void)
{
    /* Verified fw 01.00.1600 classes */
    assert(qol_osd_class_bit("__vmt_DuOSDGlassBatteryIndicator", 0) == QOL_OSD_GOGGLES_BAT);
    assert(qol_osd_class_bit("__vmt_DuOSDSDStateGroup", 0) == QOL_OSD_SD);

    /* Record/Capture containers stay 0 so hide_osd_rec does not hide SD card icons */
    assert(qol_osd_class_bit("__vmt_DuOSDRecordAndCapture", 0) == 0u);
    assert(qol_osd_class_bit("__vmt_DuOSDRecordIndicators", 0) == 0u);
    assert(qol_osd_class_bit("__vmt_DuOSDRecStateGroupWithTime", 0) == QOL_OSD_REC);
    assert(qol_osd_class_bit("__vmt_DuOSDCaptureIndicator", 0) == QOL_OSD_REC);
    assert(qol_osd_class_bit("__vmt_DuOSDPanoIndicator", 0) == QOL_OSD_REC);
    assert(qol_osd_class_bit("__vmt_DuOSDScreenRecordIcon", 0) == QOL_OSD_REC);

    /* Guides: safety frame + auxiliary grid (including inside DuOSDOALayer), NOT ViewsImage */
    assert(qol_osd_class_bit("__vmt_DuSafetyFrameSafetyFrameView", 0) == QOL_OSD_GUIDES);
    assert(qol_osd_class_bit("__vmt_DuOSDAuxiliaryLineView", 1) == QOL_OSD_GUIDES);
    assert(qol_osd_class_bit("__vmt_ViewsImage", 0) == 0u);

    /* Low-signal warning border is NEVER hidden by hide_osd_link */
    assert(qol_osd_class_bit("__vmt_DuOSDLowSignalBottomBorder", 0) == 0u);

    /* Flight mode icon & HSI on fw 01.00.1600 map to QOL_OSD_AIRCRAFT */
    assert(qol_osd_class_bit("__vmt_MxBindableIndexedImage", 0) == QOL_OSD_AIRCRAFT);
    assert(qol_osd_class_bit("__vmt_DuHSIIndicatorView", 0) == QOL_OSD_AIRCRAFT);

    /* Non-OSD views outside OA layer are never touched */
    assert(qol_osd_class_bit("__vmt_CoreGroup", 0) == 0u);
    assert(qol_osd_class_bit("__vmt_DuDrawerContainer", 0) == 0u);
    assert(qol_osd_class_bit("__vmt_DuNotificationViewToast", 0) == 0u);
}

static void test_armed_tap_gate(void)
{
    int64_t grace = 0;
    assert(qol_armed_step(0, 0, 1000, &grace) == 0);
    assert(qol_armed_step(1, 0, 2000, &grace) == 0);
    /* Armed */
    assert(qol_armed_step(1, 1, 3000, &grace) == 1);
    assert(qol_tap_allowed(QOL_BLOCK_TAP_ARMED, 1, 0) == 0); /* blocked from opening */
    assert(qol_tap_allowed(QOL_BLOCK_TAP_ARMED, 1, 1) == 1); /* always allow closing */
    assert(qol_tap_allowed(0u, 1, 0) == 1);                  /* setting off -> allowed */

    /* Post-disarm grace period (5 s) */
    assert(qol_armed_step(1, 0, 7999, &grace) == 1);
    assert(qol_armed_step(1, 0, 8000, &grace) == 0);
    assert(qol_tap_allowed(QOL_BLOCK_TAP_ARMED, 0, 0) == 1);
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--keys") == 0) {
        for (int i = 0; i < QOL_NCFG; i++)
            printf("%s=%d\n", QOL_CFG_SPECS[i].key, QOL_CFG_SPECS[i].def);
        return 0;
    }
    test_utf16();
    test_notifications();
    test_osd_classes();
    test_armed_tap_gate();
    printf("qol_rules: ok\n");
    return 0;
}
