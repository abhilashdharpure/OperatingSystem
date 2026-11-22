//wifi_scan.c
#include "wifi_driver.h"
#include <string.h>

static wifi_network_t g_networks[WIFI_MAX_NETWORKS];
static int g_network_count = 0;

/*
 * Add a network or update an existing network
 * identified by its BSSID.
 *
 * Add your kernel spinlock around this cache
 * before enabling concurrent RX/UI access.
 */

int wifi_publish_network(const wifi_network_t *network)
{
    if (!network || network->ssid_len > WIFI_SSID_MAX_LEN)
        return -1;

    int index = -1;

    for (int i = 0; i < g_network_count; i++)
    {
        if (memcmp(g_networks[i].bssid,
                   network->bssid, 6) == 0)
        {
            index = i;
            break;
        }
    }

    if (index < 0)
    {
        if (g_network_count >= WIFI_MAX_NETWORKS)
            return -1;

        index = g_network_count++;
    }

    g_networks[index] = *network;

    g_networks[index].ssid[network->ssid_len] = '\0';

    return 0;
}

int wifi_get_networks(wifi_network_t *networks,
                      int max_networks)
{
    if (!networks || max_networks <= 0)
        return -1;

    int count = g_network_count;

    if (count > max_networks)
        count = max_networks;

    memcpy(networks, g_networks,
           count * sizeof(wifi_network_t));

    return count;
}