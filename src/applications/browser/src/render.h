#pragma once
#include <litehtml.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include "stb_truetype.h"
#include "stb_image.h"
#include "luma_http.h"
#include "url_util.h"
#include <cerrno>
#include <unordered_set>

namespace lb {

using litehtml::pixel_t;
static inline pixel_t PX(float v) { return pixel_t(v); }
static inline int iround(float v) { return (int)std::floor(v + 0.5f); }

struct IRect {
    int x0, y0, x1, y1;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};
static inline IRect isect(IRect a, IRect b)
{
    return { std::max(a.x0, b.x0), std::max(a.y0, b.y0), std::min(a.x1, b.x1), std::min(a.y1, b.y1) };
}
static inline IRect to_irect(const litehtml::position &p)
{
    return { iround(p.x.value()), iround(p.y.value()), iround(p.right().value()), iround(p.bottom().value()) };
}
static inline IRect clip_rect(const litehtml::clipping *c, IRect base)
{
    IRect r = base;
    if (c) c->apply([&](const litehtml::clipping &cl) { r = isect(r, to_irect(cl.pos())); });
    return r;
}

// ---------------------------------------------------------------- canvas
struct Canvas {
    int w = 0, h = 0;
    std::vector<uint8_t> px;   // RGBA
    void reset(int W, int H) { w = W; h = H; px.assign((size_t)W * H * 4, 255); }
    void clear() { std::fill(px.begin(), px.end(), (uint8_t)255); }
    IRect bounds() const { return { 0, 0, w, h }; }
    inline void blend(int x, int y, int r, int g, int b, int a)
    {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        uint8_t *p = &px[((size_t)y * w + x) * 4];
        if (a >= 255) { p[0] = (uint8_t)r; p[1] = (uint8_t)g; p[2] = (uint8_t)b; p[3] = 255; return; }
        p[0] = (uint8_t)((p[0] * (255 - a) + r * a) / 255);
        p[1] = (uint8_t)((p[1] * (255 - a) + g * a) / 255);
        p[2] = (uint8_t)((p[2] * (255 - a) + b * a) / 255);
        p[3] = 255;
    }
};

static void fill_rect(Canvas &cv, IRect r, const litehtml::web_color &c)
{
    r = isect(r, cv.bounds());
    if (r.empty() || c.alpha == 0) return;
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) cv.blend(x, y, c.red, c.green, c.blue, c.alpha);
}

// ---------------------------------------------------------------- fonts
static uint32_t next_cp(const char *&s)
{
    unsigned char c = (unsigned char)*s++;
    if (c < 0x80) return c;
    int n = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : (c >= 0xC0) ? 1 : 0;
    if (n == 0) return 0xFFFD;
    uint32_t cp = n == 3 ? (c & 7) : n == 2 ? (c & 15) : (c & 31);
    for (int i = 0; i < n && ((unsigned char)*s & 0xC0) == 0x80; ++i) cp = (cp << 6) | ((unsigned char)*s++ & 0x3F);
    return cp;
}

struct FontFile {
    std::vector<unsigned char> data;
    stbtt_fontinfo info;
    bool ok = false;
    std::string err;
    bool load(const std::string &path)
    {
        int fd = open(path.c_str(), O_RDONLY);
        if (fd < 0) { err = "open failed errno=" + std::to_string(errno); return false; }
        unsigned char buf[16384];
        ssize_t n;
        while ((n = read(fd, buf, sizeof buf)) > 0) data.insert(data.end(), buf, buf + n);
        int rerr = errno;
        close(fd);
        if (n < 0 || data.empty()) { err = "read failed errno=" + std::to_string(rerr); return false; }
        ok = stbtt_InitFont(&info, data.data(), stbtt_GetFontOffsetForIndex(data.data(), 0)) != 0;
        if (!ok) err = "not a valid TTF, " + std::to_string(data.size()) + " bytes read";
        return ok;
    }
};

struct Glyph {
    int w = 0, h = 0, xoff = 0, yoff = 0;
    std::vector<uint8_t> bmp;
};

class FontBank {
public:
    FontFile files[4];   // 0 sans, 1 bold, 2 italic, 3 mono
    std::string report;
    bool load(const std::string &dir)
    {
        static const char *names[4] = { "DejaVuSans.ttf", "DejaVuSans-Bold.ttf",
                                        "DejaVuSans-Oblique.ttf", "DejaVuSansMono.ttf" };
        for (int i = 0; i < 4; ++i) files[i].load(dir + "/" + names[i]);
        if (!files[0].ok) report = std::string(names[0]) + ": " + files[0].err;
        return files[0].ok;
    }
    const Glyph &glyph(int file, float size, float scale, uint32_t cp)
    {
        uint64_t key = ((uint64_t)file << 56) | ((uint64_t)(uint32_t)(size * 8.0f) << 28) | cp;
        auto it = cache_.find(key);
        if (it != cache_.end()) return it->second;
        if (cache_.size() > 6000) cache_.clear();
        Glyph g;
        int w = 0, h = 0, xo = 0, yo = 0;
        unsigned char *bmp = stbtt_GetCodepointBitmap(&files[file].info, scale, scale, (int)cp, &w, &h, &xo, &yo);
        if (bmp) { g.bmp.assign(bmp, bmp + (size_t)w * h); stbtt_FreeBitmap(bmp, nullptr); }
        g.w = w; g.h = h; g.xoff = xo; g.yoff = yo;
        return cache_.emplace(key, std::move(g)).first->second;
    }
private:
    std::unordered_map<uint64_t, Glyph> cache_;
};

struct LFont {
    bool has = false;
    int file = 0;
    float size = 16, scale = 0;
    int ascent = 0, descent = 0, xh = 0;
    bool underline = false, strike = false;
};

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

struct Resources {
    struct Want { std::string url; bool is_css; };
    std::unordered_map<std::string, std::string> css;
    std::unordered_map<std::string, std::shared_ptr<Image>> img;
    std::unordered_set<std::string> failed, requested;
    std::vector<Want> wanted;                     // asked for by litehtml, not fetched yet
    int ncss = 0, nimg = 0;
    static constexpr int kMaxCss = 3, kMaxImg = 8;
    size_t img_bytes = 0;
    static constexpr size_t kMaxImgBytes = 8u << 20;

    void want(const std::string &url, bool is_css)
    {
        if (failed.count(url) || requested.count(url)) return;
        if (is_css ? ncss >= kMaxCss : nimg >= kMaxImg) return;
        if (is_css) ++ncss; else ++nimg;
        requested.insert(url);
        wanted.push_back({ url, is_css });
    }
};

static std::shared_ptr<Image> decode_image(const std::string &data)
{
    int w = 0, h = 0, n = 0;
    unsigned char *d = stbi_load_from_memory((const stbi_uc *)data.data(), (int)data.size(), &w, &h, &n, 4);
    if (!d) return nullptr;
    if (w <= 0 || h <= 0 || (long)w * h > 1000000L) { stbi_image_free(d); return nullptr; }
    auto im = std::make_shared<Image>();
    im->w = w; im->h = h;
    im->rgba.assign(d, d + (size_t)w * h * 4);
    stbi_image_free(d);
    return im;
}

static std::string lower_str(std::string s)
{
    for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}

// ---------------------------------------------------------------- container
class LumaContainer : public litehtml::document_container {
public:
    int vw = 800, vh = 480;
    std::string page_url, base, title, pending_link;

    LumaContainer(FontBank *fb, Resources *r) : fonts_(fb), res_(r) {}

    // ---- fonts
    litehtml::uint_ptr create_font(const litehtml::font_description &d, const litehtml::document *,
                                   litehtml::font_metrics *fm) override
    {
        std::string fam = lower_str(d.family);
        int file = 0;
        if (fam.find("mono") != std::string::npos || fam.find("courier") != std::string::npos ||
            fam.find("consolas") != std::string::npos) file = 3;
        else if (d.weight >= 600) file = 1;
        else if (d.style != litehtml::font_style_normal) file = 2;
        if (!fonts_->files[file].ok) file = 0;

        float size = d.size.value();
        if (size < 4.0f) size = 4.0f;
        if (size > 200.0f) size = 200.0f;

        auto *f = new LFont;
        f->file = file; f->size = size;
        f->has = fonts_->files[file].ok;
        float ch = size * 0.6f;
        if (f->has) {
            stbtt_fontinfo &info = fonts_->files[file].info;
            f->scale = stbtt_ScaleForMappingEmToPixels(&info, size);
            int a, dd, lg;
            stbtt_GetFontVMetrics(&info, &a, &dd, &lg);
            f->ascent = iround(a * f->scale);
            f->descent = iround(-dd * f->scale);
            int x0, y0, x1, y1;
            f->xh = stbtt_GetCodepointBox(&info, 'x', &x0, &y0, &x1, &y1) ? iround(y1 * f->scale) : iround(size * 0.5f);
            int adv, lsb;
            stbtt_GetCodepointHMetrics(&info, '0', &adv, &lsb);
            ch = adv * f->scale;
        } else {
            f->ascent = iround(size * 0.8f); f->descent = iround(size * 0.2f); f->xh = iround(size * 0.5f);
        }
        f->underline = (d.decoration_line & litehtml::text_decoration_line_underline) != 0;
        f->strike = (d.decoration_line & litehtml::text_decoration_line_line_through) != 0;

        if (fm) {
            fm->font_size = PX(size);
            fm->height = PX((float)(f->ascent + f->descent));
            fm->ascent = PX((float)f->ascent);
            fm->descent = PX((float)f->descent);
            fm->x_height = PX((float)f->xh);
            fm->ch_width = PX(ch);
            fm->sub_shift = PX(size / 5.0f);
            fm->super_shift = PX(size / 3.0f);
            fm->draw_spaces = true;
        }
        return (litehtml::uint_ptr)f;
    }
    void delete_font(litehtml::uint_ptr h) override { delete (LFont *)h; }

    float advance(const LFont &f, uint32_t cp) const
    {
        if (!f.has) return f.size * 0.6f;
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&fonts_->files[f.file].info, (int)cp, &adv, &lsb);
        return adv * f.scale;
    }

    pixel_t text_width(const char *text, litehtml::uint_ptr h) override
    {
        auto *f = (LFont *)h;
        float w = 0;
        const char *s = text;
        while (*s) w += advance(*f, next_cp(s));
        return PX(std::ceil(w));
    }

    void draw_text(litehtml::uint_ptr hdc, const char *text, const litehtml::draw_text_opt &opt) override
    {
        Canvas &cv = *(Canvas *)hdc;
        auto *f = (LFont *)opt.font;
        if (!f || !f->has) return;
        IRect cr = clip_rect(opt.clip, cv.bounds());
        if (cr.empty()) return;
        const litehtml::web_color &c = opt.color;
        float x = opt.pos.x.value(), start = x;
        int base = iround(opt.pos.y.value()) + f->ascent;
        const char *s = text;
        while (*s) {
            uint32_t cp = next_cp(s);

            // This will skip fonts which is not installed
            if (!stbtt_FindGlyphIndex(&fonts_->files[f->file].info, (int)cp)) { x += advance(*f, cp); continue; }

            if (cp != ' ' && cp != '\t' && cp != '\n' && cp != '\r') {
                const Glyph &g = fonts_->glyph(f->file, f->size, f->scale, cp);
                int gx = iround(x) + g.xoff, gy = base + g.yoff;
                for (int yy = 0; yy < g.h; ++yy) {
                    int py = gy + yy;
                    if (py < cr.y0 || py >= cr.y1) continue;
                    for (int xx = 0; xx < g.w; ++xx) {
                        int px = gx + xx;
                        if (px < cr.x0 || px >= cr.x1) continue;
                        int cov = g.bmp[(size_t)yy * g.w + xx];
                        if (cov) cv.blend(px, py, c.red, c.green, c.blue, c.alpha * cov / 255);
                    }
                }
            }
            x += advance(*f, cp);
        }
        int th = std::max(1, iround(f->size / 14.0f));
        if (f->underline) fill_rect(cv, isect({ iround(start), base + 1, iround(x), base + 1 + th }, cr), c);
        if (f->strike) fill_rect(cv, isect({ iround(start), base - f->xh / 2, iround(x), base - f->xh / 2 + th }, cr), c);
    }

    pixel_t pt_to_px(float pt) const override { return PX(pt * 96.0f / 72.0f); }
    pixel_t get_default_font_size() const override { return PX(16.0f); }
    const char *get_default_font_name() const override { return "DejaVu Sans"; }

    // ---- list markers
    void draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker &m, const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        if (m.marker_type == litehtml::list_style_type_none) return;
        IRect cr = clip_rect(clip, cv.bounds());
        IRect p = to_irect(m.pos);
        int s = std::min(p.x1 - p.x0, p.y1 - p.y0);
        int cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2, rad = std::max(2, s / 3);
        if (m.marker_type == litehtml::list_style_type_disc || m.marker_type == litehtml::list_style_type_circle) {
            bool ring = m.marker_type == litehtml::list_style_type_circle;
            for (int y = cy - rad; y <= cy + rad; ++y)
                for (int x = cx - rad; x <= cx + rad; ++x) {
                    if (x < cr.x0 || x >= cr.x1 || y < cr.y0 || y >= cr.y1) continue;
                    int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
                    if (d2 <= rad * rad && (!ring || d2 >= (rad - 1) * (rad - 1)))
                        cv.blend(x, y, m.color.red, m.color.green, m.color.blue, m.color.alpha);
                }
        } else if (m.marker_type == litehtml::list_style_type_square) {
            fill_rect(cv, isect({ cx - rad, cy - rad, cx + rad, cy + rad }, cr), m.color);
        } else {
            std::string t = std::to_string(m.index) + ".";
            litehtml::draw_text_opt o;
            o.font = m.font; o.color = m.color; o.pos = m.pos; o.clip = clip;
            draw_text(hdc, t.c_str(), o);
        }
    }

    // ---- images
        litehtml::uint_ptr load_image(const std::string &src, const std::string &baseurl, bool) override
    {
        std::string url = resolve_url(src, baseurl.empty() ? base : baseurl);
        if (url.empty()) return 0;
        auto it = res_->img.find(url);
        if (it != res_->img.end()) return (litehtml::uint_ptr)it->second.get();
        res_->want(url, false);        // fetched in the background, page re-renders when it arrives
        return 0;
    }

    void get_image_size(litehtml::uint_ptr id, litehtml::size &sz) override
    {
        auto *im = (Image *)id;
        if (im) sz = litehtml::size(PX((float)im->w), PX((float)im->h));
    }

    void draw_image(litehtml::uint_ptr hdc, const litehtml::background_layer &l, litehtml::uint_ptr id,
                    const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        auto *im = (Image *)id;
        if (!im) return;
        IRect a = isect(isect(clip_rect(clip, cv.bounds()), to_irect(l.border_box)), to_irect(l.clip_box));
        IRect o = to_irect(l.origin_box);
        int ow = o.x1 - o.x0, oh = o.y1 - o.y0;
        if (a.empty() || ow <= 0 || oh <= 0) return;
        bool rx = l.repeat == litehtml::background_repeat_repeat || l.repeat == litehtml::background_repeat_repeat_x;
        bool ry = l.repeat == litehtml::background_repeat_repeat || l.repeat == litehtml::background_repeat_repeat_y;
        for (int y = a.y0; y < a.y1; ++y) {
            int dy = y - o.y0;
            if (ry) dy = ((dy % oh) + oh) % oh; else if (dy < 0 || dy >= oh) continue;
            int sy = (int)((long)dy * im->h / oh);
            for (int x = a.x0; x < a.x1; ++x) {
                int dx = x - o.x0;
                if (rx) dx = ((dx % ow) + ow) % ow; else if (dx < 0 || dx >= ow) continue;
                int sx = (int)((long)dx * im->w / ow);
                const uint8_t *p = &im->rgba[((size_t)sy * im->w + sx) * 4];
                cv.blend(x, y, p[0], p[1], p[2], p[3]);
            }
        }
    }

    // ---- fills, gradients, borders
    void draw_solid_fill(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const litehtml::web_color &c,
                         const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        if (l.is_root) { fill_rect(cv, cv.bounds(), c); return; }
        fill_rect(cv, isect(isect(clip_rect(clip, cv.bounds()), to_irect(l.border_box)), to_irect(l.clip_box)), c);
    }

    // Gradients are approximated by their average colour for now.
    template <class G>
    void fill_average(litehtml::uint_ptr hdc, const litehtml::background_layer &l, const G &g, const litehtml::clipping *clip)
    {
        if (g.color_points.empty()) return;
        int r = 0, gg = 0, b = 0, a = 0, n = (int)g.color_points.size();
        for (auto &p : g.color_points) { r += p.color.red; gg += p.color.green; b += p.color.blue; a += p.color.alpha; }
        draw_solid_fill(hdc, l, litehtml::web_color((litehtml::byte)(r / n), (litehtml::byte)(gg / n),
                                                    (litehtml::byte)(b / n), (litehtml::byte)(a / n)), clip);
    }
    void draw_linear_gradient(litehtml::uint_ptr h, const litehtml::background_layer &l,
                              const litehtml::background_layer::linear_gradient &g, const litehtml::clipping *c) override
    { fill_average(h, l, g, c); }
    void draw_radial_gradient(litehtml::uint_ptr h, const litehtml::background_layer &l,
                              const litehtml::background_layer::radial_gradient &g, const litehtml::clipping *c) override
    { fill_average(h, l, g, c); }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer &,
                             const litehtml::background_layer::conic_gradient &, const litehtml::clipping *) override {}

    void draw_borders(litehtml::uint_ptr hdc, const litehtml::borders &b, const litehtml::position &pos, bool,
                      const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        IRect cr = clip_rect(clip, cv.bounds());
        IRect p = to_irect(pos);
        auto vis = [](const litehtml::border &x) {
            return x.style != litehtml::border_style_none && x.style != litehtml::border_style_hidden && x.width.value() > 0.0f;
        };
        auto wd = [](const litehtml::border &x) { return std::max(1, iround(x.width.value())); };
        if (vis(b.top))    fill_rect(cv, isect({ p.x0, p.y0, p.x1, p.y0 + wd(b.top) }, cr), b.top.color);
        if (vis(b.bottom)) fill_rect(cv, isect({ p.x0, p.y1 - wd(b.bottom), p.x1, p.y1 }, cr), b.bottom.color);
        if (vis(b.left))   fill_rect(cv, isect({ p.x0, p.y0, p.x0 + wd(b.left), p.y1 }, cr), b.left.color);
        if (vis(b.right))  fill_rect(cv, isect({ p.x1 - wd(b.right), p.y0, p.x1, p.y1 }, cr), b.right.color);
    }

    // ---- form controls (simple)
    void draw_combobox_marker(litehtml::uint_ptr hdc, const litehtml::position &pos, const litehtml::web_color &c,
                              const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        IRect cr = clip_rect(clip, cv.bounds());
        IRect p = to_irect(pos);
        int cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2, n = std::max(3, (p.x1 - p.x0) / 3);
        for (int i = 0; i < n; ++i)
            fill_rect(cv, isect({ cx - n + i, cy - n / 2 + i, cx + n - i, cy - n / 2 + i + 1 }, cr), c);
    }
    void draw_checkbox(litehtml::uint_ptr hdc, const litehtml::position &pos, bool checked, bool,
                       const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        IRect cr = clip_rect(clip, cv.bounds());
        IRect p = to_irect(pos);
        int s = std::min(p.x1 - p.x0, p.y1 - p.y0), x = (p.x0 + p.x1 - s) / 2, y = (p.y0 + p.y1 - s) / 2;
        litehtml::web_color border(118, 118, 118), white(255, 255, 255), dark(32, 96, 200);
        fill_rect(cv, isect({ x, y, x + s, y + s }, cr), border);
        fill_rect(cv, isect({ x + 1, y + 1, x + s - 1, y + s - 1 }, cr), white);
        if (checked) fill_rect(cv, isect({ x + 3, y + 3, x + s - 3, y + s - 3 }, cr), dark);
    }
    void draw_radio(litehtml::uint_ptr hdc, const litehtml::position &pos, bool checked, bool,
                    const litehtml::clipping *clip) override
    {
        Canvas &cv = *(Canvas *)hdc;
        IRect cr = clip_rect(clip, cv.bounds());
        IRect p = to_irect(pos);
        int s = std::min(p.x1 - p.x0, p.y1 - p.y0), cx = (p.x0 + p.x1) / 2, cy = (p.y0 + p.y1) / 2, r = s / 2;
        for (int y = cy - r; y <= cy + r; ++y)
            for (int x = cx - r; x <= cx + r; ++x) {
                if (x < cr.x0 || x >= cr.x1 || y < cr.y0 || y >= cr.y1) continue;
                int d2 = (x - cx) * (x - cx) + (y - cy) * (y - cy);
                if (d2 <= r * r) cv.blend(x, y, 118, 118, 118, 255);
                if (d2 <= (r - 1) * (r - 1)) cv.blend(x, y, 255, 255, 255, 255);
                if (checked && d2 <= (r / 2) * (r / 2)) cv.blend(x, y, 32, 96, 200, 255);
            }
    }

    // ---- document callbacks
    void set_caption(const char *c) override { title = c ? c : ""; }
    void set_base_url(const char *u) override
    {
        if (u && *u) { std::string r = resolve_url(u, page_url); if (!r.empty()) base = r; }
    }
    void link(const std::shared_ptr<litehtml::document> &, const litehtml::element::ptr &) override {}
    void on_anchor_click(const char *url, const litehtml::element::ptr &) override
    {
        if (!url || !*url || url[0] == '#') return;
        pending_link = resolve_url(url, base);
    }
    void on_mouse_event(const litehtml::element::ptr &, litehtml::mouse_event) override {}
    void set_cursor(const char *) override {}

    void transform_text(std::string &t, litehtml::text_transform tt) override
    {
        switch (tt) {
        case litehtml::text_transform_uppercase:
            for (auto &c : t) if (c >= 'a' && c <= 'z') c -= 32;
            break;
        case litehtml::text_transform_lowercase:
            for (auto &c : t) if (c >= 'A' && c <= 'Z') c += 32;
            break;
        case litehtml::text_transform_capitalize: {
            bool st = true;
            for (auto &c : t) { if (st && c >= 'a' && c <= 'z') c -= 32; st = (c == ' ' || c == '\t' || c == '\n'); }
            break;
        }
        default: break;
        }
    }

    void import_css(std::string &text, const std::string &url, std::string &baseurl) override
    {
        std::string full = resolve_url(url, baseurl.empty() ? base : baseurl);
        if (full.empty()) return;
        auto it = res_->css.find(full);
        if (it != res_->css.end()) { text = it->second; baseurl = full; return; }
        res_->want(full, true);
    }

    void get_viewport(litehtml::position &v) const override { v = litehtml::position(PX(0), PX(0), PX((float)vw), PX((float)vh)); }
    litehtml::element::ptr create_element(const char *, const litehtml::string_map &,
                                          const std::shared_ptr<litehtml::document> &) override { return nullptr; }
    void get_media_features(litehtml::media_features &m) const override
    {
        m.type = litehtml::media_type_screen;
        m.width = PX((float)vw); m.height = PX((float)vh);
        m.device_width = PX((float)vw); m.device_height = PX((float)vh);
        m.color = 8; m.monochrome = 0; m.color_index = 0;
        m.resolution = PX(96.0f);
    }
    void get_language(std::string &lang, std::string &culture) const override { lang = "en"; culture = ""; }

private:
    FontBank *fonts_;
    Resources *res_;
};

// ---------------------------------------------------------------- page view
class PageView {
public:
    PageView() { fonts_ok_ = fonts_.load("/fonts"); canvas_.reset(w_, h_); }

    bool fonts_ok() const { return fonts_ok_; }
    const std::string &font_report() const { return fonts_.report; }
    const Canvas &canvas() const { return canvas_; }
    const std::string &title() const { static const std::string e; return page_ ? page_->c->title : e; }

    void set_viewport(int w, int h)
    {
        if (w < 64 || h < 64 || (w == w_ && h == h_)) return;
        w_ = w; h_ = h;
        canvas_.reset(w, h);
        if (page_) {
            page_->c->vw = w; page_->c->vh = h;
            page_->doc->render(PX((float)w));
            update_height();
        }
    }

    bool load_html(const std::string &html, const std::string &url, std::string &err)
    {
        auto p = std::make_unique<Page>();

        std::string src = html;
        const size_t kMaxHtml = 600 * 1024;
        if (src.size() > kMaxHtml) {
            src.resize(kMaxHtml);
            size_t gt = src.rfind('>');
            if (gt != std::string::npos) src.resize(gt + 1);   // cut at a tag boundary
        }
        p->html = src;                         // use src instead of html when you set p->html
        page_.reset();
        p->html = html;
        p->c = std::make_unique<LumaContainer>(&fonts_, &p->res);
        p->c->page_url = url; p->c->base = url;
        if (!build(*p, err)) return false;
        page_ = std::move(p);
        scroll_ = 0;
        update_height();
        return true;
    }

    bool rerender(std::string &err)          // same page, after new CSS/images arrived
    {
        if (!page_) return false;
        if (!build(*page_, err)) return false;
        update_height();
        return true;
    }

    std::vector<Resources::Want> take_wanted()
    {
        std::vector<Resources::Want> v;
        if (page_) v.swap(page_->res.wanted);
        return v;
    }
    Resources *resources() { return page_ ? &page_->res : nullptr; }

    void scroll_by(int dy)
    {
        long v = (long)scroll_ + dy;
        int maxs = std::max(0, content_h_ - h_);
        scroll_ = (int)std::max(0L, std::min((long)maxs, v));
    }

    void paint()
    {
        canvas_.clear();
        if (!page_) return;
        litehtml::position clip(PX(0), PX(0), PX((float)w_), PX((float)h_));
        page_->doc->draw((litehtml::uint_ptr)&canvas_, PX(0), PX((float)-scroll_), &clip);
    }

    // Returns the absolute URL of a clicked link ("" when the click was not on a link).
    std::string click(int x, int y)
    {
        if (!page_) return "";
        auto redraw = [](const litehtml::position &) {};
        pixel_t px = PX((float)x), py = PX((float)(y + scroll_)), cx = PX((float)x), cy = PX((float)y);
        page_->c->pending_link.clear();
        page_->doc->on_mouse_over(px, py, cx, cy, redraw);
        page_->doc->on_lbutton_down(px, py, cx, cy, redraw);
        page_->doc->on_lbutton_up(px, py, cx, cy, redraw);
        return page_->c->pending_link;
    }

private:
        struct Page {
        Resources res;                        // declared first: destroyed last
        std::unique_ptr<LumaContainer> c;
        litehtml::document::ptr doc;
        std::string html;
    };
    
    bool build(Page &p, std::string &err)
    {
        p.c->vw = w_; p.c->vh = h_;
        p.doc.reset();                        // free the old document BEFORE building the new one
        auto d = litehtml::document::createFromString(p.html, p.c.get());
        if (!d) { err = "could not parse page"; return false; }
        d->render(PX((float)w_));
        p.doc = d;
        return true;
    }
    
    void update_height() { content_h_ = iround(std::ceil(page_->doc->height().value())); scroll_by(0); }

    FontBank fonts_;
    bool fonts_ok_ = false;
    Canvas canvas_;
    std::unique_ptr<Page> page_;
    int w_ = 800, h_ = 470, scroll_ = 0, content_h_ = 0;
};

} // namespace lb