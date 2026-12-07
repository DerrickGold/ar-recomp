// M0 skeleton check. Status word g_m0_status: 0 while running, 0xC0DE0000 | nitrofs_ok when done.
#include <nds.h>
#include <filesystem.h>
#include <stdio.h>
#include <string.h>

volatile u32 g_m0_frames;
volatile u32 g_m0_status;

static void on_vblank(void) { g_m0_frames++; }

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);
    consoleDemoInit();
    printf("ActRaiserDS M0 hello\n");

    u32 fs_ok = 0;
    char buf[32] = {0};
    if (nitroFSInit(NULL))
    {
        FILE *f = fopen("nitro:/hello.txt", "rb");
        if (f)
        {
            fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            fs_ok = strncmp(buf, "hello from nitrofs", 18) == 0;
        }
    }
    printf("NitroFS: %s\n", fs_ok ? "ok" : "FAILED");

    for (int i = 0; i < 60; i++)
        swiWaitForVBlank();
    g_m0_status = 0xC0DE0000u | fs_ok;
    printf("VBlank IRQs after 60 waits: %lu\n", (unsigned long)g_m0_frames);

    while (1)
    {
        swiWaitForVBlank();
        scanKeys();
        printf("\x1b[6;0Hkeys %04lx  frame %lu   ", (unsigned long)keysHeld(), (unsigned long)g_m0_frames);
    }
}
