#pragma once
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include "app.h"
#include "render.h"
#include "luma_async.h"
#include <exception>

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
        show_home();
    }

private:
    enum Phase { IDLE, MAIN, SUBS };

    slint::ComponentWeakHandle<BrowserWindow> weak_;
    lb::PageView view_;
    std::vector<std::string> history_;
    std::string current_, requested_, main_status_;
    slint::Timer tick_;
    std::unique_ptr<luma::AsyncFetch> job_;
    Phase phase_ = IDLE;
    bool push_ = true, got_any_ = false;
    std::vector<lb::Resources::Want> queue_;
    size_t qi_ = 0;
    int round_ = 0, ticks_ = 0;

    static slint::SharedString ss(const std::string &s) { return slint::SharedString(s); }

    static std::string esc(const std::string &s)
    {
        std::string o;
        for (char c : s) {
            if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;"; else if (c == '&') o += "&amp;"; else o += c;
        }
        return o;
    }

    void set_status(const std::string &s)
    {
        if (auto ui = weak_.lock()) (*ui)->global<BrowserState>().set_status(ss(s));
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

    void show_home()
    {
        show("<html><head><title>Luma Browser</title></head><body style=\"font-family:sans-serif;margin:24px\">"
             "<h1>Luma Browser</h1><p>Type an address or a search above and press Enter.</p>"
             "<p>Try <a href=\"http://example.com/\">example.com</a> or "
             "<a href=\"https://www.wikipedia.org/\">wikipedia.org</a>.</p></body></html>",
             "about:home", "Ready");
        current_ = "about:home";
    }

    void on_click(int x, int y)
    {
        std::string link = view_.click(x, y);
        if (!link.empty()) navigate(link, true);
    }

    void go_back()
    {
        if (history_.empty()) return;
        std::string u = history_.back();
        history_.pop_back();
        if (u == "about:home") { cancel(); show_home(); return; }
        navigate(u, false);
    }

    void cancel()
    {
        tick_.stop();
        job_.reset();
        queue_.clear();
        phase_ = IDLE;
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

        cancel();
        push_ = push;
        requested_ = url;
        if (auto ui = weak_.lock()) (*ui)->global<BrowserState>().set_url(ss(url));
        set_status("Loading " + url + " ...");

        job_ = std::make_unique<luma::AsyncFetch>(url, 4u << 20);
        phase_ = MAIN;
        ticks_ = 0;
        tick_.start(slint::TimerMode::Repeated, std::chrono::milliseconds(4), [this] { on_tick(); });
    }

    void tick_body()
    {
        if (!job_) { tick_.stop(); return; }
        bool done = job_->step();
        if (!done) {
            if (++ticks_ % 60 == 0) show_progress();
            return;
        }
        if (phase_ == MAIN) main_done(); else sub_done();
    }

    void on_tick()
    {
        try {
            tick_body();
        } catch (const std::exception &e) {
            fail_load(std::string("Error: ") + e.what());
        } catch (...) {
            fail_load("Error: unknown exception");
        }
    }

    void fail_load(const std::string &msg)
    {
        cancel();
        set_status(msg);
    }

    void show_progress()
    {
        if (phase_ == MAIN)
            set_status("Loading " + requested_ + " - " + std::to_string(job_->received() / 1024) + " KB");
        else
            set_status(main_status_ + " | resources " + std::to_string(qi_ + 1) + "/" + std::to_string(queue_.size()));
    }

    void main_done()
    {
        std::unique_ptr<luma::AsyncFetch> job = std::move(job_);
        HttpResponse &r = job->resp();
        bool ok = job->ok();
        std::string html, status, final_url = ok ? r.final_url : requested_;

        if (!ok) {
            html = "<html><body style=\"font-family:sans-serif;margin:24px\"><h2>Could not load page</h2><p>" +
                   esc(requested_) + "</p><p style=\"color:#c00\">" + esc(r.error) + "</p></body></html>";
            status = "Failed: " + r.error;
        } else {
            std::string ct = lb::lower_str(luma::header_value("\n" + r.headers, "content-type"));
            if (ct.empty() || ct.find("html") != std::string::npos) html = r.body;
            else if (ct.compare(0, 5, "text/") == 0) html = "<html><body><pre>" + esc(r.body) + "</pre></body></html>";
            else if (ct.compare(0, 6, "image/") == 0) html = "<html><body><img src=\"" + final_url + "\"></body></html>";
            else html = "<html><body style=\"font-family:sans-serif;margin:24px\"><p>Cannot display " + esc(ct) +
                        " (" + std::to_string(r.body.size()) + " bytes)</p></body></html>";
            status = "Done - " + std::to_string(r.body.size()) + " bytes, HTTP " + std::to_string(r.status);
            if (r.tls) status += r.verified ? " - HTTPS verified" : " - HTTPS (certificate NOT verified)";
            if (push_ && !current_.empty() && current_ != final_url) history_.push_back(current_);
            current_ = final_url;
        }
        main_status_ = status;
        show(html, final_url, status);

        if (!ok) { tick_.stop(); phase_ = IDLE; return; }
        phase_ = SUBS;
        queue_ = view_.take_wanted();
        qi_ = 0;
        round_ = 1;
        got_any_ = false;
        next_sub();
    }

    void next_sub()
    {
        while (qi_ >= queue_.size()) {
            if (got_any_) {                          // a round finished: re-render with what arrived
                std::string err;
                if (view_.rerender(err)) refresh();
                got_any_ = false;
            }
            queue_ = view_.take_wanted();
            qi_ = 0;
            if (queue_.empty() || ++round_ > 4) { finish_all(); return; }
        }
        const lb::Resources::Want &w = queue_[qi_];
        job_ = std::make_unique<luma::AsyncFetch>(w.url, w.is_css ? (256u << 10) : (1u << 20));
        ticks_ = 0;
    }

    void sub_done()
    {
        std::unique_ptr<luma::AsyncFetch> job = std::move(job_);
        const lb::Resources::Want w = queue_[qi_];
        ++qi_;
        if (lb::Resources *res = view_.resources()) {
            HttpResponse &r = job->resp();
            bool good = job->ok() && r.status == 200 && !r.body.empty();
            if (good && w.is_css) {
                res->css[w.url] = std::move(r.body);
                got_any_ = true;
            } else if (good) {
                auto im = lb::decode_image(r.body);
                if (im && res->img_bytes + im->rgba.size() <= lb::Resources::kMaxImgBytes) {
                    res->img_bytes += im->rgba.size();
                    res->img[w.url] = im;
                    got_any_ = true;
                } else {
                    res->failed.insert(w.url);
                }
            } else {
                res->failed.insert(w.url);
            }
        }
        next_sub();
    }

    void finish_all()
    {
        tick_.stop();
        job_.reset();
        phase_ = IDLE;
        set_status(main_status_);
    }
};