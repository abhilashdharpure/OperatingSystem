#include "luma_app.h"
#include "app.h"
#include "browser_controller.h"

int main()
{
    if (!luma_start("browser", 820, 560)) return 1;

    auto ui = BrowserWindow::create();
    BrowserController browser(ui);

    auto& wc = ui->global<WindowControl>();
    wc.on_start_move([]      { if (g_win) g_win->begin_move(); });
    wc.on_toggle_maximize([] { if (g_win) g_win->toggle_maximize(); });
    wc.on_minimize([]        { if (g_win) g_win->minimize(); });
    wc.on_close([]           { if (g_win) g_win->close_window(); });

    ui->run();
    return 0;
}