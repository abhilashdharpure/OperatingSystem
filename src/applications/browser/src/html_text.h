#pragma once
#include <string>
#include <vector>
#include <cstdlib>
#include <cstring>

struct TextLine { std::string text; int kind; };   // 0 text, 1 heading, 2 error/info

namespace luma {

inline void utf8_append(std::string &o, unsigned long cp)
{
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
}

inline size_t decode_entity(const std::string &s, size_t i, std::string &out)
{
    size_t semi = s.find(';', i);
    if (semi == std::string::npos || semi - i > 10) { out += '&'; return i + 1; }
    std::string e = s.substr(i + 1, semi - i - 1);
    if (e == "amp") out += '&';
    else if (e == "lt") out += '<';
    else if (e == "gt") out += '>';
    else if (e == "quot") out += '"';
    else if (e == "apos") out += '\'';
    else if (e == "nbsp") out += ' ';
    else if (e == "mdash") utf8_append(out, 0x2014);
    else if (e == "ndash") utf8_append(out, 0x2013);
    else if (e == "hellip") utf8_append(out, 0x2026);
    else if (e == "copy") utf8_append(out, 0xA9);
    else if (!e.empty() && e[0] == '#') {
        unsigned long cp = (e.size() > 1 && (e[1] == 'x' || e[1] == 'X'))
                               ? strtoul(e.c_str() + 2, nullptr, 16) : strtoul(e.c_str() + 1, nullptr, 10);
        if (cp == 0xA0) out += ' '; else if (cp) utf8_append(out, cp); else { out += '&'; return i + 1; }
    } else { out += '&'; return i + 1; }
    return semi + 1;
}

inline void wrap_into(std::vector<TextLine> &out, const std::string &text, int kind, size_t width)
{
    std::string line; size_t cols = 0, i = 0;
    auto push = [&] { if (!line.empty()) out.push_back({line, kind}); line.clear(); cols = 0; };
    while (i < text.size()) {
        while (i < text.size() && text[i] == ' ') i++;
        size_t j = i, wcols = 0;
        while (j < text.size() && text[j] != ' ') { if (((unsigned char)text[j] & 0xC0) != 0x80) wcols++; j++; }
        if (j == i) break;
        std::string word = text.substr(i, j - i);
        i = j;
        while (wcols > width) {
            if (cols) push();
            size_t k = 0, c = 0;
            while (k < word.size() && (c < width || ((unsigned char)word[k] & 0xC0) == 0x80)) {
                if (((unsigned char)word[k] & 0xC0) != 0x80) c++;
                k++;
            }
            out.push_back({word.substr(0, k), kind});
            word = word.substr(k); wcols -= c;
        }
        if (cols && cols + 1 + wcols > width) push();
        if (cols) { line += ' '; cols++; }
        line += word; cols += wcols;
    }
    push();
}

inline std::string lower(std::string s) { for (auto &c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }

inline std::vector<TextLine> html_to_lines(const std::string &html, std::string &title, size_t width = 88)
{
    std::vector<TextLine> out;
    std::string low = lower(html);
    title.clear();
    size_t t0 = low.find("<title");
    if (t0 != std::string::npos) {
        size_t t1 = low.find('>', t0), t2 = low.find("</title", t0);
        if (t1 != std::string::npos && t2 != std::string::npos && t2 > t1) {
            std::string raw = html.substr(t1 + 1, t2 - t1 - 1), dec;
            for (size_t i = 0; i < raw.size();) { if (raw[i] == '&') i = decode_entity(raw, i, dec); else dec += raw[i++]; }
            wrap_into(out, dec, 0, 200);
            title = out.empty() ? "" : out[0].text; out.clear();
        }
    }

    std::string cur; int curKind = 0; bool pendingBullet = false, lastSpace = true;
    auto flush = [&](bool blank) {
        size_t b = cur.find_first_not_of(' ');
        if (b != std::string::npos) {
            size_t e = cur.find_last_not_of(' ');
            wrap_into(out, cur.substr(b, e - b + 1), curKind, width);
            if (blank) out.push_back({"", 0});
        }
        cur.clear(); lastSpace = true;
    };
    auto addch = [&](char c) {
        bool ws = (c == ' ' || c == '\n' || c == '\r' || c == '\t');
        if (ws) { if (!lastSpace) { cur += ' '; lastSpace = true; } }
        else {
            if (pendingBullet) { cur += "* "; pendingBullet = false; }
            cur += c; lastSpace = false;
        }
    };

    size_t i = 0, n = html.size();
    while (i < n) {
        char c = html[i];
        if (c == '<') {
            if (html.compare(i, 4, "<!--") == 0) { size_t e = html.find("-->", i + 4); i = e == std::string::npos ? n : e + 3; continue; }
            size_t e = html.find('>', i);
            if (e == std::string::npos) break;
            std::string tag = low.substr(i + 1, e - i - 1);
            bool closing = !tag.empty() && tag[0] == '/';
            size_t ns = closing ? 1 : 0, ne = ns;
            while (ne < tag.size() && ((tag[ne] >= 'a' && tag[ne] <= 'z') || (tag[ne] >= '0' && tag[ne] <= '9'))) ne++;
            std::string name = tag.substr(ns, ne - ns);
            i = e + 1;
            if (!closing && (name == "script" || name == "style" || name == "head")) {
                size_t k = low.find("</" + name, i);
                if (k == std::string::npos) { i = n; break; }
                size_t g = low.find('>', k); i = g == std::string::npos ? n : g + 1;
                continue;
            }
            bool heading = name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
            if (heading) { flush(false); curKind = closing ? 0 : 1; if (closing) out.push_back({"", 0}); }
            else if (name == "p" || name == "div" || name == "table" || name == "section" || name == "article" ||
                     name == "header" || name == "footer" || name == "blockquote" || name == "pre" || name == "hr")
                flush(name == "p" || name == "hr");
            else if (name == "br" || name == "tr" || name == "ul" || name == "ol") flush(false);
            else if (name == "li") { flush(false); if (!closing) pendingBullet = true; }
            else if (name == "td" || name == "th") { if (!closing) addch(' '); }
        } else if (c == '&') {
            std::string d; i = decode_entity(html, i, d);
            for (char ch : d) addch(ch);
        } else { addch(c); i++; }
    }
    flush(false);
    while (!out.empty() && out.back().text.empty()) out.pop_back();
    return out;
}

} // namespace luma