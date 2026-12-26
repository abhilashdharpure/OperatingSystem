#include <fcntl.h>
#include <unistd.h>
#include <time.h>

int main(void)
{
    int fd = open("/proc/net/wifi_ctl", O_WRONLY);
    if (fd < 0) return 1;
    struct timespec ts = { 0, 2 * 1000 * 1000 };       /* 2 ms */
    for (;;) {
        write(fd, "poll", 4);
        nanosleep(&ts, 0);
    }
}