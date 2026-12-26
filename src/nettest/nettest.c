#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/syscall.h>

static void L(const char *fmt, ...)
{
    char b[160];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    __builtin_va_end(ap);
    syscall(0x1000, b);                 /* SYS_klog, same as init uses */
    printf(b);
}

int main(int argc, char **argv)
{
    const char *host = argc > 1 ? argv[1] : "example.com";
    uint32_t ip = 0;

    L("NETTEST: start host=%s\n", host);
    long rr = syscall(0x1002, host, &ip);
    L("NETTEST: resolve rc=%ld ip=%u.%u.%u.%u\n", rr,
      ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24);
    if (rr) return 1;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    L("NETTEST: socket fd=%d\n", s);
    if (s < 0) return 1;

    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons(80); a.sin_addr.s_addr = ip;
    int c = connect(s, (struct sockaddr *)&a, sizeof a);
    L("NETTEST: connect rc=%d\n", c);
    if (c < 0) return 1;

    char req[200];
    int n = snprintf(req, sizeof req,
        "GET / HTTP/1.0\r\nHost: %s\r\nUser-Agent: LumaOS\r\n\r\n", host);
    L("NETTEST: sent %d bytes\n", (int)write(s, req, n));

    char buf[100]; int total = 0, r;
    while ((r = read(s, buf, 99)) > 0) {
        total += r;
        if (total <= 1000) {
            buf[r] = 0;
            for (int i = 0; i < r; i++)
                if (buf[i] < 32 || buf[i] > 126) buf[i] = ' ';
            L("NETTEST: %s\n", buf);
        }
    }
    L("NETTEST: done, total=%d last read=%d\n", total, r);
    close(s);
    return 0;
}