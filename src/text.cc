#include "text.h"

#include <limits>

namespace pdf {

namespace {

bool isSpace(char16_t c) { return c == u' ' || c == u'\n' || c == u'\t' || c == u'\r' || c == 0xA0 || c == 0x3000 || (c >= 0x2000 && c <= 0x200B); }

// Small letters of the alphabets that have capitals (the same length, so places stay).
char16_t small(char16_t c) {
    if (c < 0x80) return c >= u'A' && c <= u'Z' ? static_cast<char16_t>(c + 32) : c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F)) return static_cast<char16_t>(c + 32);
    if ((c >= 0x100 && c <= 0x137) || (c >= 0x14A && c <= 0x177) || (c >= 0x460 && c <= 0x481) || (c >= 0x1E00 && c <= 0x1EFF)) return static_cast<char16_t>(c | 1);
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E)) return static_cast<char16_t>(c % 2 ? c + 1 : c);
    if (c >= 0x400 && c <= 0x40F) return static_cast<char16_t>(c + 80);
    if (c >= 0xFF21 && c <= 0xFF3A) return static_cast<char16_t>(c + 32);
    return c;
}

Box around(const std::vector<Box>& boxes) {
    Box b;
    bool any = false;
    for (const Box& k : boxes) {
        if (k.w <= 0 && k.h <= 0) continue;
        if (!any) { b = k; any = true; continue; }
        const float r = std::max(b.right(), k.right()), d = std::max(b.bottom(), k.bottom());
        b.x = std::min(b.x, k.x);
        b.y = std::min(b.y, k.y);
        b.w = r - b.x;
        b.h = d - b.y;
    }
    return b;
}

}  // namespace

PageText joinWords(const std::vector<Word>& words) {
    PageText out;
    Box last;
    bool last_sideways = false, space = false;
    for (const Word& w : words) {
        if (w.text.empty() || w.boxes.size() != w.text.size()) continue;
        Box at = around(w.boxes);
        // Along the line it's written on, whichever way that goes.
        const auto along = [&](const Box& b) { return w.sideways ? Box{b.y, b.x, b.h, b.w} : b; };
        if (!out.text.empty()) {
            const Box a = along(last), b = along(at);
            const float high = std::max(1.0f, std::min(a.h, b.h));
            const float shared = std::min(a.bottom(), b.bottom()) - std::max(a.y, b.y);
            const float apart = std::max(b.x - a.right(), a.x - b.right());
            const bool same_line = w.sideways == last_sideways && shared > high * 0.4f && apart < high * 2.5f;
            if (!same_line) { out.text += u'\n'; out.boxes.push_back({}); }
            else if (space || apart > high * 0.15f) { out.text += u' '; out.boxes.push_back({}); }
        }
        out.text += w.text;
        out.boxes.insert(out.boxes.end(), w.boxes.begin(), w.boxes.end());
        last = at;
        last_sideways = w.sideways;
        space = w.space_after;
    }
    return out;
}

std::vector<Range> find(const PageText& page, std::u16string_view what) {
    std::u16string q;
    for (const char16_t c : what) {
        if (!isSpace(c)) q += small(c);
        else if (!q.empty() && q.back() != u' ') q += u' ';
    }
    while (!q.empty() && q.back() == u' ') q.pop_back();
    std::vector<Range> out;
    if (q.empty()) return out;
    const std::u16string& t = page.text;
    for (size_t i = 0; i < t.size(); ++i) {
        size_t at = i, k = 0;
        while (k < q.size() && at < t.size()) {
            if (q[k] == u' ') {
                if (!isSpace(t[at])) break;
                while (at < t.size() && isSpace(t[at])) ++at;
                ++k;
            } else if (small(t[at]) == q[k]) { ++at; ++k; }
            // A word broken over two lines ("gar-", "den").
            else if (k > 0 && t[at] == u'-' && at + 1 < t.size() && t[at + 1] == u'\n') at += 2;
            else if (k > 0 && t[at] == u'\n' && t[at - 1] >= 0x1100) ++at;   // (Korean, Chinese, Japanese break anywhere)
            else break;
        }
        if (k < q.size()) continue;
        out.emplace_back(i, at);
        i = at - 1;
    }
    return out;
}

std::vector<Box> boxesOf(const PageText& page, Range letters) {
    std::vector<Box> out, line;
    const size_t to = std::min(letters.second, page.text.size());
    for (size_t i = letters.first; i <= to; ++i) {
        if (i == to || page.text[i] == u'\n') {
            if (const Box b = around(line); b.w > 0 && b.h > 0) out.push_back(b);
            line.clear();
        } else line.push_back(page.boxes[i]);
    }
    return out;
}

static size_t nearest(const PageText& page, float x, float y, float& far) {
    size_t best = 0;
    far = std::numeric_limits<float>::max();
    for (size_t i = 0; i < page.boxes.size(); ++i) {
        const Box& b = page.boxes[i];
        if (b.w <= 0 && b.h <= 0) continue;
        const float dx = std::max({b.x - x, x - b.right(), 0.0f}), dy = std::max({b.y - y, y - b.bottom(), 0.0f});
        // (Up or down counts for more: beside a line's end is still that line.)
        const float d = dx + dy * 8;
        if (d < far) { far = d; best = i; }
    }
    return best;
}

size_t placeAt(const PageText& page, float x, float y) {
    if (page.text.empty()) return 0;
    float far = 0;
    const size_t i = nearest(page, x, y, far);
    const Box& b = page.boxes[i];
    // Past its middle: after it. (Sideways, its line goes up or down; next to it tells which.)
    const size_t other = i + 1 < page.boxes.size() && page.boxes[i + 1].h > 0 ? i + 1 : i > 0 && page.boxes[i - 1].h > 0 ? i - 1 : i;
    const Box& o = page.boxes[other];
    if (other != i && std::abs(o.x - b.x) < std::abs(o.y - b.y)) {
        const bool down = (other > i) == (o.y > b.y);
        return (y > b.y + b.h / 2) == down ? i + 1 : i;
    }
    return x > b.x + b.w / 2 ? i + 1 : i;
}

bool onText(const PageText& page, float x, float y) {
    if (page.text.empty()) return false;
    float far = 0;
    (void)nearest(page, x, y, far);
    return far < 6.0f;
}

Range wordAt(const PageText& page, size_t letter) {
    const auto& t = page.text;
    if (t.empty()) return {0, 0};
    letter = std::min(letter, t.size() - 1);
    if (isSpace(t[letter]) && letter > 0) --letter;
    const auto part = [&](char16_t c) { return !isSpace(c) && !(c < 0x80 && !((c >= u'0' && c <= u'9') || (c >= u'A' && c <= u'Z') || (c >= u'a' && c <= u'z') || c == u'\'' || c == u'_')); };
    if (!part(t[letter])) return {letter, letter + 1};
    size_t from = letter, to = letter;
    while (from > 0 && part(t[from - 1])) --from;
    while (to < t.size() && part(t[to])) ++to;
    return {from, to};
}

std::string toUtf8(std::u16string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00u);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) out += static_cast<char>(c);
        else if (c < 0x800) { out += static_cast<char>(0xC0 | c >> 6); out += static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { out += static_cast<char>(0xE0 | c >> 12); out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63)); }
        else { out += static_cast<char>(0xF0 | c >> 18); out += static_cast<char>(0x80 | (c >> 12 & 63)); out += static_cast<char>(0x80 | (c >> 6 & 63)); out += static_cast<char>(0x80 | (c & 63)); }
    }
    return out;
}

std::u16string fromUtf8(std::string_view s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        const size_t n = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 0;
        if (n == 0 || i + n > s.size()) { out += u'\xFFFD'; ++i; continue; }
        uint32_t c = n == 1 ? b : b & (0xFF >> (n + 1));
        for (size_t k = 1; k < n; ++k) c = c << 6 | (static_cast<unsigned char>(s[i + k]) & 63);
        i += n;
        if (c >= 0x10000) { c -= 0x10000; out += static_cast<char16_t>(0xD800 + (c >> 10)); out += static_cast<char16_t>(0xDC00 + (c & 0x3FF)); }
        else out += static_cast<char16_t>(c);
    }
    return out;
}

}  // namespace pdf
