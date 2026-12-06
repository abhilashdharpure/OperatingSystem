#include "settings_controller.h"
#include <chrono>
#include <cmath>
#include <cstdio>

#include "luma_settings_client.h"
#include <cstdlib>

// #define DSETTINGS_NO_WIFI_DIAG

static slint::SharedString S(const std::string& s) { return slint::SharedString(s); }

std::shared_ptr<slint::Model<InfoLine>> SettingsController::to_model(const std::vector<InfoRow>& rows)
{
    std::vector<InfoLine> v;
    for (auto& r : rows) v.push_back(InfoLine{ S(r.key), S(r.value) });
    return std::make_shared<slint::VectorModel<InfoLine>>(std::move(v));
}

SettingsController::SettingsController(slint::ComponentHandle<SettingsWindow> ui, ISettingsBackend& be)
    : ui_(ui), be_(be)
{
    auto& s = ui->global<SettingsState>();
    s.on_setting_changed([this](slint::SharedString k, slint::SharedString v) {
        be_.apply(std::string(k), std::string(v));
    });
    s.on_page_opened([this](int p) {
        switch (p) {
            case 0: refresh_display(); break;
            case 3: refresh_network(); break;
            case 4: refresh_wifi(); break;
            case 5: refresh_battery(); break;
            case 6: refresh_about();   break;
        }
    });

    s.on_wifi_connect([this](slint::SharedString bssid, slint::SharedString ssid, int ch, int sec, slint::SharedString pass) {
        be_.wifi_connect(std::string(bssid), std::string(ssid), ch, sec, std::string(pass));
        refresh_wifi_conn();
        refresh_wifi_diag();                     // the kernel finished before write() returned
    });
    s.on_wifi_diag_refresh([this] { refresh_wifi_diag(); });
    s.on_wifi_disconnect([this] { be_.wifi_disconnect(); refresh_wifi_conn(); });
    s.on_wifi_rescan([this] { be_.wifi_scan(); refresh_wifi(); });

    s.on_wifi_set_enabled([this](bool on) {
        be_.wifi_set_enabled(on);
        refresh_wifi();
        refresh_wifi_conn();
    });

    static slint::Timer conn_timer;                               // the kernel answers this read at once: no sweep
    conn_timer.start(slint::TimerMode::Repeated, std::chrono::milliseconds(500), [this] { refresh_wifi_conn(); });

    refresh_display();
    refresh_network();
    // refresh_wifi();
    refresh_battery();
    refresh_about();
    timer_.start(slint::TimerMode::Repeated, std::chrono::seconds(5), [this] { refresh_battery(); });

    auto& sc = SettingsClient::get();
    sc.on_changed = [this](const std::string& k, const std::string& v) { apply_remote(k, v); };
    for (auto& [k, v] : sc.cache) apply_remote(k, v);
}

void SettingsController::refresh_display()
{
    DisplayInfo d;
    std::vector<InfoRow> rows;
    char b[96];
    if (be_.read_display(d)) {
        std::snprintf(b, sizeof b, "%d x %d", d.width, d.height);          rows.push_back({"Resolution", b});
        std::snprintf(b, sizeof b, "%d-bit", d.bpp);                       rows.push_back({"Colour depth", b});
        if (d.refresh_mhz > 0) std::snprintf(b, sizeof b, "%.0f Hz", d.refresh_mhz / 1000.0);
        else                   std::snprintf(b, sizeof b, "Unknown");
        rows.push_back({"Refresh rate", b});
        if (d.phys_w_mm > 0 && d.phys_h_mm > 0) {
            double diag = std::sqrt((double)d.phys_w_mm * d.phys_w_mm + (double)d.phys_h_mm * d.phys_h_mm) / 25.4;
            std::snprintf(b, sizeof b, "%d x %d mm (%.1f in)", d.phys_w_mm, d.phys_h_mm, diag);
        } else std::snprintf(b, sizeof b, "Unknown");
        rows.push_back({"Physical size", b});
        rows.push_back({"Display", d.name.empty() ? "Unknown" : d.name});
        rows.push_back({"Interface scale", "100%"});
    } else {
        rows.push_back({"Display", "No display information"});
    }
    with_state([&](auto& s) { s.set_display_info(to_model(rows)); });
}

void SettingsController::refresh_battery()
{
    BatteryInfo b;
    be_.read_battery(b);

    std::string t;
    if (b.present && b.minutes >= 0) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "About %d h %d min %s", b.minutes / 60, b.minutes % 60,
                      b.charging ? "until full" : "remaining");
        t = buf;
    } else if (b.present) {
        t = "Estimating time...";
    }

    std::vector<InfoRow> rows;
    if (b.present && b.design_mwh > 0 && b.full_mwh > 0) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%d%% of design capacity", b.full_mwh * 100 / b.design_mwh);
        rows.push_back({"Battery health", buf});
    }

    with_state([&](auto& s) {
        s.set_battery_present(b.present);
        s.set_battery_percent(b.percent);
        s.set_battery_charging(b.charging);
        s.set_ac_online(b.ac_online);
        s.set_battery_time(S(t));
        s.set_power_info(to_model(rows));
    });
}
void SettingsController::refresh_wifi_conn()
{
    WifiConn c;
    bool ok = be_.read_wifi_conn(c);
    with_state([&](auto& st) {
        st.set_wifi_conn_state(S(ok ? c.state : std::string("idle")));
        st.set_wifi_conn_ssid(S(ok ? c.ssid : std::string()));
        st.set_wifi_conn_text(S(ok ? c.text : std::string()));
    });
}

void SettingsController::refresh_wifi_diag()
{
    std::vector<InfoRow> rows;
    be_.read_wifi_diag(rows);
    with_state([&](auto& st) { st.set_wifi_diag(to_model(rows)); });
}

void SettingsController::refresh_network()
{
    with_state([&](auto& s) {
        s.set_network_status("No network adapter");

        NetworkInfo info;
        be_.read_network(info);

        std::vector<InfoRow> networkList;
        networkList.push_back(InfoRow("IP Address", info.ip_address));
        networkList.push_back(InfoRow("MAC Address", info.mac_address));
        networkList.push_back(InfoRow("Interface Name", info.interface_name));
        networkList.push_back(InfoRow("Gateway", info.gateway));

        s.set_network_info(to_model(networkList));
    });
}

void SettingsController::refresh_wifi()
{
    WifiInfo w;
    bool ok = be_.read_wifi(w);
    std::sort(w.networks.begin(), w.networks.end(),
              [](const WifiNetwork& a, const WifiNetwork& b) { return a.rssi > b.rssi; });   // strongest first


    std::string status;
    if (!ok || w.adapter.empty() && w.radio_on) status = "No Wi-Fi adapter";
    else if (!w.radio_on)                       status = "Wi-Fi is off";
    else if (w.scan == "unsupported") status = w.adapter + ": " + w.state + ". Scanning is not available yet.";
    else {
        status = std::to_string(w.networks.size()) + " networks found  -  " + w.adapter;
        if (!w.mac.empty()) status += "  " + w.mac;
    }

    std::vector<InfoRow> rows;
    if (!w.adapter.empty()) {
        rows.push_back({"Adapter", w.adapter});
        rows.push_back({"State", w.state});
        rows.push_back({"Hardware address", w.mac});
    }

    static const char* const sec[] = { "Open", "WEP", "WPA", "WPA2", "WPA3" };
    std::vector<WifiNet> nets;
    for (const auto& n : w.networks) {
        if (!n.ssid[0]) continue;                                 // hidden networks cannot be joined yet
        int sc = (n.security >= 0 && n.security <= 4) ? n.security : 0;
        char d[96];
        std::snprintf(d, sizeof d, "%d dBm, channel %d, %s", n.rssi, n.channel, sec[sc]);
        WifiNet x;
        x.ssid = S(n.ssid);  x.detail = S(d);  x.secure = sc != 0;
        x.bssid = S(n.bssid); x.channel = n.channel; x.security = sc; x.rssi = n.rssi;
        nets.push_back(x);
    }

    with_state([&](auto& st) {
        st.set_wifi_status(S(status));
        st.set_wifi_info(to_model(rows));
        st.set_wifi_nets(std::make_shared<slint::VectorModel<WifiNet>>(std::move(nets)));
        st.set_wifi_on(w.radio_on);
    });
}
void SettingsController::refresh_about()
{
    with_state([&](auto& s) { s.set_about_info(to_model(be_.read_about())); });
}


void SettingsController::apply_remote(const std::string& k, const std::string& v)
{
    auto ui = ui_.lock(); if (!ui) return;
    int n = std::atoi(v.c_str());
    auto& s = (*ui)->global<SettingsState>();
    if      (k == "appearance.accent")    (*ui)->global<Theme>().set_accent(n);
    else if (k == "appearance.wallpaper") (*ui)->global<Theme>().set_wallpaper(n);
    else if (k == "sound.volume")         s.set_volume(n);
    else if (k == "sound.muted")          s.set_muted(n != 0);
    else if (k == "network.wifi")         s.set_wifi_on(n != 0);
    else if (k == "wifi.enable")         s.set_wifi_on(n != 0);
    else if (k == "display.mode") 
    {
        //VectorModel<SharedString>
    }
}
