//wifi_manager.c
#include "wifi_driver.h"
#include "rtl8723de.h"
#include "debug.h"

static const wifi_driver_ops_t *g_wifi_driver;

int wifi_register_driver(const wifi_driver_ops_t *ops)
{
    if (!ops || !ops->init)
        return -1;

    g_wifi_driver = ops;

    int rc = g_wifi_driver->init();
    if (rc != 0)
    {
        log_error("WIFI", "driver init failed: %d", rc);
        g_wifi_driver = NULL;
        return -1;
    }

    log_info("WIFI", "Wi-Fi driver initialized");
    return 0;
}

int wifi_manager_init(void)
{
    return wifi_register_driver(rtl8723de_get_ops());
}