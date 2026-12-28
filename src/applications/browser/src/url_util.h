#pragma once
#include <string>
#include <vector>

namespace lb {

inline std::string normalize_path(const std::string &p)
{
    std::string path = p, query;
    size_t q = path.find('?');
    if (q != std::string::npos) { query = path.substr(q); path = path.substr(0, q); }
    std::vector<std::string> out;
    size_t i = 0;
    while (i <= path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        std::string seg = path.substr(i, j - i);
        if (seg == "..") { if (!out.empty()) out.pop_back(); }
        else if (seg != "." && !(seg.empty() && i != 0 && j != path.size())) out.push_back(seg);
        i = j + 1;
    }
    std::string r;
    for (size_t k = 0; k < out.size(); ++k) { if (k) r += '/'; r += out[k]; }
    if (r.empty() || r[0] != '/') r = "/" + r;
    return r + query;
}

inline std::string resolve_url(std::string rel, const std::string &base)
{
    size_t h = rel.find('#');
    if (h != std::string::npos) rel = rel.substr(0, h);
    while (!rel.empty() && (rel[0] == ' ' || rel[0] == '\t' || rel[0] == '\n')) rel.erase(0, 1);
    while (!rel.empty() && (rel.back() == ' ' || rel.back() == '\t' || rel.back() == '\n' || rel.back() == '\r')) rel.pop_back();
    if (rel.empty()) return "";
    if (rel.compare(0, 7, "http://") == 0 || rel.compare(0, 8, "https://") == 0) return rel;

    size_t colon = rel.find(':'), slash = rel.find('/');
    if (colon != std::string::npos && (slash == std::string::npos || colon < slash)) return "";

    size_t se = base.find("://");
    if (se == std::string::npos) return "";
    std::string scheme = base.substr(0, se);
    size_t pe = base.find('/', se + 3);
    std::string origin = pe == std::string::npos ? base : base.substr(0, pe);
    std::string path = pe == std::string::npos ? "/" : base.substr(pe);
    size_t q = path.find_first_of("?#");
    if (q != std::string::npos) path = path.substr(0, q);

    if (rel.compare(0, 2, "//") == 0) return scheme + ":" + rel;
    if (rel[0] == '/') return origin + normalize_path(rel);
    if (rel[0] == '?') return origin + path + rel;
    size_t ls = path.rfind('/');
    std::string dir = path.substr(0, ls == std::string::npos ? 0 : ls + 1);
    return origin + normalize_path(dir + rel);
}

} // namespace lb