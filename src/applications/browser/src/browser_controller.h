#pragma once
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "app.h"
#include "render.h"

class BrowserController {
public:
    explicit BrowserController(const slint::ComponentHandle<BrowserWindow> &ui) : weak_(ui)
    {
        auto &st = ui->global<BrowserState>();
        st.on_navigate([this](slint::SharedString u) { navigate(std::string(u.data(), u.size()), true); });
        st.on_back([this] { go_back(); });
        st.on_scroll_by([this](int dy) { view_.scroll_by(dy); refresh(); });
        st.on_click([this](int x, int y) { on_click(x, y); });
        st.on_viewport([this](int w, int h) { view_.set_viewport(w, h); refresh(); });

        std::string note = view_.fonts_ok() ? ""
            : "<p style=\"color:#c00\">Fonts missing: copy sans.ttf, bold.ttf, italic.ttf, mono.ttf to /fonts on the OS image.</p>";
        show("<html><head><title>Luma Browser</title></head><body style=\"font-family:sans-serif;margin:24px\">"
             "<h1>Luma Browser</h1><p>Type an address above and press Enter.</p>"
             "<p>Try <a href=\"http://example.com/\">example.com</a> or "
             "<a href=\"https://www.wikipedia.org/\">wikipedia.org</a>.</p>" + note + "</body></html>",
             "about:home", "Ready");
    }

private:
    slint::ComponentWeakHandle<BrowserWindow> weak_;
    lb::PageView view_;
    std::vector<std::string> history_;
    std::string current_;

    static slint::SharedString ss(const std::string &s) { return slint::SharedString(s); }

    static std::string esc(const std::string &s)
    {
        std::string o;
        for (char c : s) {
            if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;"; else o += c;
        }
        return o;
    }

    slint::Image make_image()
    {
        const lb::Canvas &cv = view_.canvas();
        slint::SharedPixelBuffer<slint::Rgba8Pixel> buf((uint32_t)cv.w, (uint32_t)cv.h);
        std::memcpy(buf.begin(), cv.px.data(), (size_t)cv.w * cv.h * 4);
        return slint::Image(buf);
    }

    void refresh()
    {
        view_.paint();
        if (auto ui = weak_.lock()) (*ui)->global<BrowserState>().set_page(make_image());
    }

    void show(const std::string &html, const std::string &url, const std::string &status)
    {
        std::string err, st = status;
        if (!view_.load_html(html, url, err)) st = "Render error: " + err;
        if (!view_.fonts_ok()) st += " | fonts: " + view_.font_report();
        if (auto ui = weak_.lock()) {
            auto &s = (*ui)->global<BrowserState>();
            s.set_title(ss(view_.title().empty() ? url : view_.title()));
            s.set_status(ss(st));
            s.set_url(ss(url == "about:home" ? "" : url));
            s.set_can_back(!history_.empty());
        }
        refresh();
    }

    void on_click(int x, int y)
    {
        std::string link = view_.click(x, y);
        if (link.empty()) return;
        navigate(link, true);     // deferred, so the document is not replaced inside its own click handler
    }

    void go_back()
    {
        if (history_.empty()) return;
        std::string u = history_.back();
        history_.pop_back();
        navigate(u, false);
    }

    void navigate(std::string url, bool push)
    {
        size_t b = url.find_first_not_of(" \t");
        size_t e = url.find_last_not_of(" \t");
        if (b == std::string::npos) return;
        url = url.substr(b, e - b + 1);

        if (url.find("://") == std::string::npos) {
            bool host_like = url.find(' ') == std::string::npos && url.find('.') != std::string::npos;
            if (host_like) {
                url = "http://" + url;
            } else {
                std::string q;
                for (unsigned char c : url) {
                    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') q += (char)c;
                    else if (c == ' ') q += '+';
                    else { char h[4]; snprintf(h, sizeof h, "%%%02X", c); q += h; }
                }
                url = "https://html.duckduckgo.com/html/?q=" + q;
            }
        }
        if (auto ui = weak_.lock()) {
            auto &s = (*ui)->global<BrowserState>();
            s.set_status(ss("Loading " + url + " ..."));
            s.set_url(ss(url));
        }
        slint::Timer::single_shot(std::chrono::milliseconds(80), [this, url, push] { load(url, push); });
    }

    void load(const std::string &url, bool push)
    {
        HttpResponse r;
        bool ok = luma::http_get(url, r);
        std::string html, status, final_url = ok ? r.final_url : url;
        if (!ok) {
            html = "<html><body style=\"font-family:sans-serif;margin:24px\"><h2>Could not load page</h2><p>" +
                   esc(url) + "</p><p style=\"color:#c00\">" + esc(r.error) + "</p></body></html>";
            status = "Failed: " + r.error;
            final_url = url;
        } else {
            std::string ct = lb::lower_str(luma::header_value("\n" + r.headers, "content-type"));
            if (ct.empty() || ct.find("html") != std::string::npos) html = r.body;
            else if (ct.compare(0, 5, "text/") == 0) html = "<html><body><pre>" + esc(r.body) + "</pre></body></html>";
            else if (ct.compare(0, 6, "image/") == 0) html = "<html><body><img src=\"" + final_url + "\"></body></html>";
            else html = "<html><body style=\"font-family:sans-serif;margin:24px\"><p>Cannot display " + esc(ct) +
                        " (" + std::to_string(r.body.size()) + " bytes)</p></body></html>";
            status = "Done - " + std::to_string(r.body.size()) + " bytes, HTTP " + std::to_string(r.status);
            if (r.tls) status += r.verified ? " - HTTPS verified" : " - HTTPS (certificate NOT verified)";
            if (push && !current_.empty() && current_ != final_url && current_ != "about:home")
                history_.push_back(current_);
            if (push && current_ == "about:home") history_.push_back(current_);
            current_ = final_url;
        }
        show(html, final_url, status);
    }
};