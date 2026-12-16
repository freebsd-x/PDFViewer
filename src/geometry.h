#pragma once
// Where the pages are: below one another, or two side by side, turned and scaled.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace pdf {

struct Box {
    float x = 0, y = 0, w = 0, h = 0;
    [[nodiscard]] float right() const noexcept { return x + w; }
    [[nodiscard]] float bottom() const noexcept { return y + h; }
    [[nodiscard]] bool holds(float px, float py) const noexcept { return px >= x && px < right() && py >= y && py < bottom(); }
    bool operator==(const Box&) const = default;
};
struct PageSize { float w = 0, h = 0; };   // points: 1/72 inch

enum class Fit { None, Width, Page };

constexpr float kActual = 96.0f / 72.0f;   // pixels a point at 100%

// `turn` is in quarter turns, clockwise.
[[nodiscard]] inline PageSize turned(PageSize s, int turn) noexcept { return turn % 2 ? PageSize{s.h, s.w} : s; }
// A box of the page, where it is on the turned one; and a point of that back on the page.
[[nodiscard]] inline Box turnBox(const Box& b, PageSize s, int turn) noexcept {
    switch (turn & 3) {
    case 1: return {s.h - b.bottom(), b.x, b.h, b.w};
    case 2: return {s.w - b.right(), s.h - b.bottom(), b.w, b.h};
    case 3: return {b.y, s.w - b.right(), b.h, b.w};
    default: return b;
    }
}
inline void turnBack(float& x, float& y, PageSize s, int turn) noexcept {
    const float px = x, py = y;
    switch (turn & 3) {
    case 1: x = py; y = s.h - px; break;
    case 2: x = s.w - px; y = s.h - py; break;
    case 3: x = s.w - py; y = px; break;
    default: break;
    }
}

struct Arrangement {
    std::vector<Box> pages;
    float w = 0, h = 0;
};

struct Spacing { float margin = 16, gap = 14, below = 0; };   // below: room under each page (its number)

// `zoom` is pixels a point; `view` how wide the window is (they're in its middle).
[[nodiscard]] inline Arrangement arrange(const std::vector<PageSize>& sizes, int turn, bool two, float zoom, float view, Spacing s = {}) {
    Arrangement a;
    a.pages.resize(sizes.size());
    const size_t each = two ? 2 : 1;
    const auto size = [&](size_t i) {
        const PageSize p = turned(sizes[i], turn);
        return PageSize{std::max(1.0f, std::round(p.w * zoom)), std::max(1.0f, std::round(p.h * zoom))};
    };
    for (size_t i = 0; i < sizes.size(); i += each) {
        float w = 2 * s.margin - s.gap;
        for (size_t k = i; k < std::min(i + each, sizes.size()); ++k) w += size(k).w + s.gap;
        if (two && i + 1 == sizes.size()) w += size(i).w + s.gap;   // (the last one alone stays on its side)
        a.w = std::max(a.w, w);
    }
    const float wide = std::max(a.w, view);
    float y = s.margin;
    for (size_t i = 0; i < sizes.size(); i += each) {
        float row = 0, w = 0;
        for (size_t k = i; k < std::min(i + each, sizes.size()); ++k) { row = std::max(row, size(k).h); w += size(k).w + (k > i ? s.gap : 0); }
        if (two && i + 1 == sizes.size()) w += size(i).w + s.gap;
        float x = std::round((wide - w) / 2);
        for (size_t k = i; k < std::min(i + each, sizes.size()); ++k) {
            const PageSize p = size(k);
            a.pages[k] = {x, y + std::round((row - p.h) / 2), p.w, p.h};
            x += p.w + s.gap;
        }
        y += row + s.below + s.gap;
    }
    a.w = wide;
    a.h = sizes.empty() ? 0 : y - s.gap + s.margin;
    return a;
}

constexpr float kMinZoom = kActual * 0.1f, kMaxZoom = kActual * 5.0f;

// So that the widest fits across (and, Fit::Page, the tallest from top to bottom).
[[nodiscard]] inline float zoomToFit(const std::vector<PageSize>& sizes, int turn, bool two, Fit fit, float view_w, float view_h, Spacing s = {}) {
    float w = 1, h = 1;
    for (size_t i = 0; i < sizes.size(); i += two ? 2 : 1) {
        const PageSize a = turned(sizes[i], turn), b = two ? turned(i + 1 < sizes.size() ? sizes[i + 1] : sizes[i], turn) : PageSize{};
        w = std::max(w, a.w + b.w);
        h = std::max({h, a.h, b.h});
    }
    float z = (view_w - 2 * s.margin - (two ? s.gap : 0)) / w;
    if (fit == Fit::Page) z = std::min(z, (view_h - 2 * s.margin) / h);
    return std::clamp(z, kMinZoom, kMaxZoom);
}

// The page at `y` down the whole, or the one nearest to it.
[[nodiscard]] inline size_t pageAt(const Arrangement& a, float y) {
    const auto it = std::find_if(a.pages.begin(), a.pages.end(), [&](const Box& b) { return b.bottom() > y; });
    return it == a.pages.end() ? (a.pages.empty() ? 0 : a.pages.size() - 1) : static_cast<size_t>(it - a.pages.begin());
}

}  // namespace pdf
