#include <stdint.h>
#include <debug.h>

extern const void *g_crash_frame;
extern void crash_screen_draw(const void *frame);
extern void boot_fill(uint32_t rgb);
extern void boot_bits(int row, uint8_t v, uint32_t on);

void panic(const char *msg)
{
    static volatile int in_panic;
    if (in_panic++) for (;;) __asm__ volatile("hlt");          /* a fault inside panic(__func__) must not overwrite the first screen */

    uint64_t ra = (uint64_t)__builtin_return_address(0);
    boot_fill(0x00B00000);                                      /* red */
    if (g_crash_frame) crash_screen_draw(g_crash_frame);
    for (int i = 0; i < 6; i++) boot_bits(22 + i, (uint8_t)(ra >> (8 * (5 - i))), 0x00FFFFFF);   /* caller of panic(__func__) */

    log_critical("KERNEL", "ERROR PANIC: %s\n", msg ? msg : "(null)");   /* after drawing: logging could still fault */
    for (;;) __asm__ volatile("hlt");
}