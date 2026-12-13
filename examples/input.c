// SPDX-License-Identifier: GPL-2.0-only

#include <barista/barista.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static void pause_ms(void) { Sleep(10); }
#else
#include <unistd.h>
static void pause_ms(void) { usleep(10000); }
#endif

int main(int argc, char** argv)
{
    barista_session* session = NULL;
    barista_input input;
    barista_status status;
    int i;
    if (argc == 2 && strcmp(argv[1], "--version") == 0)
    {
        printf("libbarista ABI %u\n", (unsigned)barista_abi_version());
        return barista_abi_version() == BARISTA_ABI_VERSION ? 0 : 1;
    }
    status = barista_open(BARISTA_ABI_VERSION, argc > 1 ? argv[1] : NULL, &session);
    if (status != BARISTA_OK)
    {
        fprintf(stderr, "%s\n", barista_status_string(status));
        return 1;
    }
    for (i = 0; i < 500; ++i)
    {
        if (barista_read_input(session, &input) == BARISTA_OK)
        {
            printf("Buttons 0x%06x, left stick (%d, %d), touch pressure %u\n",
                   (unsigned)input.buttons, input.sticks[0], input.sticks[1], (unsigned)input.touch_pressure);
            barista_close(session);
            return 0;
        }
        pause_ms();
    }
    fprintf(stderr, "No fresh GamePad input within five seconds. Is Barista running?\n");
    barista_close(session);
    return 2;
}
