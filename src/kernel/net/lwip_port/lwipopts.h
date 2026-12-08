#pragma once
#define NO_SYS                 1
#define LWIP_SOCKET            0
#define LWIP_NETCONN           0
#define LWIP_DHCP              0          /* wifi_ip.c already does DHCP; lwIP gets the result as a static address */
#define LWIP_DNS               1
#define LWIP_UDP               1
#define LWIP_TCP               1
#define LWIP_ICMP              1
#define LWIP_ARP               1
#define LWIP_ETHERNET          1
#define LWIP_STATS             0
#define MEM_LIBC_MALLOC        0          /* lwIP uses its own static heap */
#define MEM_ALIGNMENT          8
#define MEM_SIZE               (64 * 1024)
#define PBUF_POOL_SIZE         32
#define PBUF_POOL_BUFSIZE      512
#define MEMP_NUM_PBUF          32
#define MEMP_NUM_TCP_PCB       8
#define TCP_MSS                360        /* the Wi-Fi transmit slot limits one packet to 400 bytes */
#define TCP_WND                (4 * TCP_MSS)
#define TCP_SND_BUF            (4 * TCP_MSS)
#define LWIP_RAND()            ((uint32_t)pit_get_ticks() * 2654435761u)

#define LWIP_NO_CTYPE_H         1
#define LWIP_NO_INTTYPES_H      1
#define SYS_LIGHTWEIGHT_PROT    0

extern unsigned long long pit_get_ticks(void);