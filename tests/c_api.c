// SPDX-License-Identifier: GPL-2.0-only

#include <barista/barista.h>
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Check failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
    barista_session* s = NULL;
    CHECK(barista_abi_version() == BARISTA_ABI_VERSION);
    CHECK(barista_open(0, NULL, &s) == BARISTA_ABI_MISMATCH && s == NULL);
    CHECK(barista_open(BARISTA_ABI_VERSION, NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_open(BARISTA_ABI_VERSION, "tcp://remote", &s) == BARISTA_INVALID_ARGUMENT && s == NULL);
    CHECK(!barista_connected(NULL) && barista_capabilities(NULL) == 0);
    CHECK(barista_set_rumble(NULL, 1) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_submit_video(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_submit_audio(NULL, NULL, 0) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_read_input(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_get_stats(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_get_connection_info(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_get_app_info(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_set_input_callback(NULL, NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_reconnect(NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_set_idle_frame(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_idle_revision(NULL) == 0);
    CHECK(barista_convert_i420(NULL, NULL, 0) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_request_keyboard(NULL, 0, "", "", 0, 0) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_cancel_keyboard(NULL, 1) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_poll_keyboard(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_scan_nfc(NULL, 1, 1000) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_check_nfc(NULL, 1, NULL, 1000) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_write_nfc(NULL, 1, NULL, NULL, 0) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_cancel_nfc(NULL, 1) == BARISTA_INVALID_ARGUMENT);
    CHECK(barista_poll_nfc(NULL, NULL) == BARISTA_INVALID_ARGUMENT);
    CHECK(strcmp(barista_status_string(BARISTA_OK), "OK") == 0);
    barista_close(NULL);
    return 0;
}
