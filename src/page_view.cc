#include "page_view.h"

#include "xkit/application.h"
#include "xkit/theme.h"
#include "xkit/translator.h"

#include <chrono>
#include <cstring>

namespace pdf {

using namespace fbx::xkit;
using namespace fbx::shared;

namespace {
constexpr size_t kKeep = 192u << 20;     // bytes of pages drawn
constexpr float kSideWidth = 128;        // a small page's
constexpr float kBarRoom = 14;

void rect(fbx::xrender::DisplayList& dl, float x, float y, float w, float h, Color c, float radius = 0) {
    RectData r{};
    r.x_ = x; r.y_ = y; r.width_ = w; r.height_ = h;
    r.r_ = c.r; r.g_ = c.g; r.b_ = c.b; r.a_ = c.a;
    r.border_radius_ = radius;
    dl.addCommand(CommandType::DrawRect, {reinterpret_cast<const uint8_t*>(&r), sizeof(r)});
}
}  // namespace

// ── The pictures ────────────────────────────────────────────────────────────────

void Book::set(std::vector<PageSize> sizes) {
    for (auto& [t, d] : tiles_) retireImageId(d.id);
    tiles_.clear();
    bytes_ = 0;
    texts_.clear();
    need_[0] = need_[1] = {};
    read_all_ = false;
    sizes_ = std::move(sizes);
    ++version_;
}

void Book::add(const Tile& t, Picture p) {
    Drawn d;
    d.failed = p.rgba.empty();
    d.rgba = std::move(p.rgba);
    d.w = p.w;
    d.h = p.h;
    d.id = d.failed ? 0 : nextImageId();
    d.used = ++clock_;
    if (const auto it = tiles_.find(t); it != tiles_.end()) { bytes_ -= it->second.rgba.size(); retireImageId(it->second.id); }
    bytes_ += d.rgba.size();
    tiles_[t] = std::move(d);
    forget();
}

// The ones not seen for longest go first; never those just asked for.
void Book::forget() {
    while (bytes_ > kKeep) {
        auto oldest = tiles_.end();
        for (auto it = tiles_.begin(); it != tiles_.end(); ++it)
            if (!it->second.rgba.empty() && it->second.used + 40 < clock_ && (oldest == tiles_.end() || it->second.used < oldest->second.used)) oldest = it;
        if (oldest == tiles_.end()) return;
        bytes_ -= oldest->second.rgba.size();
        retireImageId(oldest->second.id);
        tiles_.erase(oldest);
    }
}

const Book::Drawn* Book::drawn(const Tile& t) {
    const auto it = tiles_.find(t);
    if (it == tiles_.end()) return nullptr;
    it->second.used = ++clock_;
    return &it->second;
}

const Book::Drawn* Book::standIn(int page, int turn) {
    Drawn* best = nullptr;
    for (auto it = tiles_.lower_bound(Tile{page, turn, 0, 0, 0, 0}); it != tiles_.end() && it->first.page == page && it->first.turn == turn; ++it)
        if (it->first.whole() && !it->second.failed && (!best || it->second.w > best->w)) best = &it->second;
    if (best) best->used = ++clock_;
    return best;
}

void Book::need(bool side, std::vector<Tile> now, std::vector<Tile> later, std::vector<int> texts) {
    Need& n = need_[side ? 1 : 0];
    if (n.now == now && n.later == later && n.texts == texts) return;
    n = {std::move(now), std::move(later), std::move(texts)};
    ask();
}

void Book::ask() {
    std::vector<Tile> now = need_[0].now, later = need_[1].now;
    later.insert(later.end(), need_[0].later.begin(), need_[0].later.end());
    const auto have = [this](const Tile& t) { return tiles_.contains(t); };
    std::erase_if(now, have);
    std::erase_if(later, have);
    std::vector<int> texts = need_[0].texts;
    if (read_all_) {
        const int n = static_cast<int>(sizes_.size());
        for (int i = 0; i < n; ++i) texts.push_back((read_from_ + i) % n);
    }
    std::erase_if(texts, [this](int p) { return texts_.contains(p); });
    reader_.want(std::move(now), std::move(texts), std::move(later));
}

// ── Where things are ────────────────────────────────────────────────────────────

void PageView::arrangeNow(float w, float h) {
    if (wanted_page_ < 0 && w == for_.w && h == for_.h && For{book_->version(), turn_, two_, zoom_, w, h, fit_} == for_) return;
    // What's at the top stays there, unless a page was asked for.
    const bool same_book = for_.book == book_->version();
    int keep = same_book ? static_cast<int>(pageAt(all_, y_)) : 0;
    float down = 0, across = 0.5f;
    if (same_book && !all_.pages.empty()) {
        const Box& b = all_.pages[static_cast<size_t>(keep)];
        down = (y_ - b.y) / std::max(1.0f, b.h);
        across = (x_ + view_w_ / 2) / std::max(1.0f, all_.w);
    }
    if (wanted_page_ >= 0) { keep = wanted_page_; down = wanted_down_; wanted_page_ = -1; }
    view_w_ = w;
    view_h_ = h;
    const auto& sizes = book_->sizes();
    Spacing s;
    if (side_) {
        s.below = 22;
        float widest = 1;
        for (const PageSize& p : sizes) widest = std::max(widest, turned(p, turn_).w);
        zoom_ = std::min(kSideWidth, std::max(20.0f, w - 2 * s.margin - kBarRoom)) / widest;
    } else if (fit_ != Fit::None && !sizes.empty()) zoom_ = zoomToFit(sizes, turn_, two_, fit_, w - kBarRoom, h, s);
    all_ = arrange(sizes, turn_, two_, zoom_, side_ || all_.w <= w ? w - (side_ ? kBarRoom : 0) : w, s);
    for_ = {book_->version(), turn_, two_, zoom_, w, h, fit_};
    if (!all_.pages.empty()) {
        keep = std::clamp(keep, 0, static_cast<int>(all_.pages.size()) - 1);
        const Box& b = all_.pages[static_cast<size_t>(keep)];
        y_ = b.y + down * b.h - (down == 0 ? s.margin : 0);
        x_ = all_.w * across - w / 2;
    } else x_ = y_ = 0;
    keepInside();
    tellPage();
}

void PageView::keepInside() {
    y_ = std::clamp(std::round(y_), 0.0f, std::max(0.0f, all_.h - view_h_));
    x_ = std::clamp(std::round(x_), 0.0f, std::max(0.0f, all_.w - view_w_));
}

void PageView::tellPage() {
    if (side_ || all_.pages.empty()) return;
    // The one at a third from the top; at the very end, the last.
    const int now = y_ > 0 && y_ >= all_.h - view_h_ - 1 ? static_cast<int>(pageAt(all_, y_ + view_h_ - 20)) : static_cast<int>(pageAt(all_, y_ + view_h_ / 3));
    if (now == page_) return;
    page_ = now;
    if (on_page) on_page(now);
}

void PageView::setZoom(float z, float ax, float ay) {
    z = std::clamp(z, kMinZoom, kMaxZoom);
    if (ax < 0) { ax = view_w_ / 2; ay = 0; }
    fit_ = Fit::None;
    if (z == zoom_ || all_.pages.empty()) { zoom_ = z; return; }
    const size_t p = pageAt(all_, y_ + ay);
    const Box was = all_.pages[p];
    const float fx = (x_ + ax - was.x) / was.w, fy = (y_ + ay - was.y) / was.h;
    zoom_ = z;
    arrangeNow(view_w_, view_h_);
    const Box& b = all_.pages[p];
    x_ = b.x + fx * b.w - ax;
    y_ = b.y + fy * b.h - ay;
    glide_ = 0;
    keepInside();
    tellPage();
}

void PageView::setFit(Fit f) {
    fit_ = f;
    // (A whole page at a time: from its top.)
    if (f == Fit::Page && !side_) { wanted_page_ = page_; wanted_down_ = 0; }
}
void PageView::setTurn(int t) { turn_ = t & 3; clearSelection(); }
void PageView::setTwo(bool on) { if (on != two_) { wanted_page_ = page_; wanted_down_ = 0; } two_ = on; }

void PageView::show(int page, float down) {
    glide_ = 0;
    wanted_page_ = page;
    wanted_down_ = std::clamp(down, 0.0f, 1.0f);
}

float PageView::downPage() const {
    if (all_.pages.empty()) return 0;
    const Box& b = all_.pages[static_cast<size_t>(std::clamp(page_, 0, static_cast<int>(all_.pages.size()) - 1))];
    return std::clamp((y_ - b.y) / std::max(1.0f, b.h), 0.0f, 1.0f);
}

void PageView::reveal(int page) {
    if (page < 0 || static_cast<size_t>(page) >= all_.pages.size()) return;
    const Box& b = all_.pages[static_cast<size_t>(page)];
    if (b.y - 8 < y_) y_ = b.y - 16;
    else if (b.bottom() + 24 > y_ + view_h_) y_ = b.bottom() + 24 - view_h_;
    keepInside();
}

void PageView::reveal(const Hit& hit) {
    const PageText* t = book_->text(hit.page);
    if (!t || static_cast<size_t>(hit.page) >= all_.pages.size()) return show(hit.page);
    const auto boxes = boxesOf(*t, hit.at);
    if (boxes.empty()) return show(hit.page);
    glide_ = 0;
    const Box b = onScreen(hit.page, boxes.front());   // from the view's corner
    if (b.y < 24 || b.bottom() > view_h_ - 24) y_ += b.y - view_h_ * 0.35f;
    if (b.x < 12 || b.right() > view_w_ - 24) x_ += b.x - view_w_ * 0.35f;
    keepInside();
    tellPage();
}

void PageView::scrollTo(float y) { glide_ = 0; y_ = y; keepInside(); tellPage(); }

void PageView::scrollBy(float dx, float dy, bool glide) {
    if (!glide) {
        x_ += dx;
        y_ += dy;
        keepInside();
        tellPage();
        return;
    }
    if (glide_ * dy < 0) glide_ = 0;
    const bool going = glide_ != 0;
    glide_ += dy;
    if (going) return;
    XApplication::addScroller([weak = std::weak_ptr<Widget>(shared_from_this())] {
        const auto v = std::static_pointer_cast<PageView>(weak.lock());
        if (!v || v->glide_ == 0) return false;
        float step = v->glide_ * 0.22f;
        if (std::abs(step) < 1) step = v->glide_ > 0 ? std::min(1.0f, v->glide_) : std::max(-1.0f, v->glide_);
        const float before = v->y_;
        v->glide_ -= step;
        v->y_ += step;
        v->keepInside();
        v->tellPage();
        if (std::abs(v->glide_) < 0.5f || v->y_ == before) v->glide_ = 0;
        XApplication::requestFrame();
        return v->glide_ != 0;
    });
}

Box PageView::onScreen(int page, const Box& b) const {
    const Box& p = all_.pages[static_cast<size_t>(page)];
    const Box r = turnBox(b, book_->sizes()[static_cast<size_t>(page)], turn_);
    const float k = p.w / std::max(1.0f, turned(book_->sizes()[static_cast<size_t>(page)], turn_).w);
    return {p.x - x_ + r.x * k, p.y - y_ + r.y * k, r.w * k, r.h * k};
}

// The letter nearest to a point of the view.
bool PageView::spotAt(float x, float y, Spot& out, bool& on_text) const {
    on_text = false;
    if (all_.pages.empty()) return false;
    size_t p = pageAt(all_, y_ + y);
    if (two_ && p + 1 < all_.pages.size() && p % 2 == 0 && x_ + x > all_.pages[p + 1].x - 7) ++p;
    const PageText* t = book_->text(static_cast<int>(p));
    if (!t) return false;
    const Box& b = all_.pages[p];
    const PageSize size = book_->sizes()[p];
    const float k = b.w / std::max(1.0f, turned(size, turn_).w);
    float px = (x_ + x - b.x) / k, py = (y_ + y - b.y) / k;
    turnBack(px, py, size, turn_);
    out = {static_cast<int>(p), placeAt(*t, px, py)};
    on_text = b.holds(x_ + x, y_ + y) && onText(*t, px, py);
    return true;
}

void PageView::selectPage(int page) {
    if (const PageText* t = book_->text(page)) { from_ = {page, 0}; to_ = {page, t->text.size()}; }
}

std::string PageView::selectedText() const {
    const Spot a = std::min(from_, to_), b = std::max(from_, to_);
    std::string out;
    if (a.page < 0) return out;
    for (int p = a.page; p <= b.page; ++p) {
        const PageText* t = book_->text(p);
        if (!t) continue;
        const size_t from = p == a.page ? std::min(a.at, t->text.size()) : 0, to = p == b.page ? std::min(b.at, t->text.size()) : t->text.size();
        if (!out.empty()) out += '\n';
        if (to > from) out += toUtf8(std::u16string_view(t->text).substr(from, to - from));
    }
    return out;
}

ScissorData PageView::bar(bool sideways, float thick) const {
    const float view = sideways ? view_w_ : view_h_, all = sideways ? all_.w : all_.h, at = sideways ? x_ : y_;
    if (all <= view + 1) return {};
    const float room = view - 4, size = std::min(room, std::max(28.0f, room * view / all)), from = 2 + (room - size) * at / (all - view);
    return sideways ? ScissorData{from, view_h_ - 2 - thick, size, thick} : ScissorData{view_w_ - 2 - thick, from, thick, size};
}

// ── Drawing ─────────────────────────────────────────────────────────────────────

class RenderPages : public RenderNode {
public:
    explicit RenderPages(std::weak_ptr<PageView> v) : view_(std::move(v)) { setKeepColors(true); }
    [[nodiscard]] Size performLayout(const Constraints& c) noexcept override {
        const Size s = c.clamp({c.max_width_ < 50000 ? c.max_width_ : 600, c.max_height_ < 50000 ? c.max_height_ : 400});
        if (const auto v = view_.lock()) v->arrangeNow(s.width_, s.height_);
        return s;
    }
    void paintSelf(fbx::xrender::DisplayList& dl, Offset o) noexcept override;

    // The page numbers, which are drawn and not widgets.
    [[nodiscard]] std::vector<TextLine> visibleLines() const override {
        std::vector<TextLine> out;
        const auto v = view_.lock();
        if (!v || !v->side_) return out;
        for (size_t i = pageAt(v->all_, v->y_ - 22); i < v->all_.pages.size(); ++i) {
            const Box& b = v->all_.pages[i];
            if (b.y - v->y_ > v->view_h_) break;
            out.push_back({{b.x + b.w / 2 - 4, b.bottom() - v->y_ + 4}, std::to_string(i + 1)});
        }
        return out;
    }
    // Its bars grow wider under the pointer and while held, as every window's.
    GrowingBar bars[2];                                          // (the one down the side; the one across)
    [[nodiscard]] int barAt(Offset at) const noexcept {          // -1: none's there
        const auto v = view_.lock();
        if (!v || at.x_ < 0 || at.y_ < 0 || at.x_ > size_.width_ || at.y_ > size_.height_) return -1;
        if (at.x_ >= v->view_w_ - kBarRoom && v->bar(false).width_ > 0) return 0;
        return !v->side_ && at.y_ >= v->view_h_ - kBarRoom && v->bar(true).width_ > 0 ? 1 : -1;
    }
    [[nodiscard]] bool overBar(Offset at) const noexcept override { return barAt(at) >= 0; }
    void pointAtBar(const Offset* at) noexcept override {
        const int on = at ? barAt(*at) : -1;
        bool other = false;
        for (int i = 0; i < 2; ++i) if (std::exchange(bars[i].pointed, i == on) != (i == on)) other = true;
        if (other) growBars(shared_from_this());
    }
    void holdBar(int which) noexcept {                           // -1: let go
        for (int i = 0; i < 2; ++i) bars[i].held = i == which;
        growBars(shared_from_this());
    }
    bool growBarsBy(float ms) noexcept override {
        const bool a = bars[0].grow(ms), b = bars[1].grow(ms);
        return a || b;
    }

private:
    std::weak_ptr<PageView> view_;
};

void RenderPages::paintSelf(fbx::xrender::DisplayList& dl, Offset o) noexcept {
    const auto v = view_.lock();
    if (!v) return;
    v->arrangeNow(size_.width_, size_.height_);
    Book& book = *v->book_;
    const Theme& theme = ThemeManager::getInstance().getCurrentTheme();
    const Color accent = theme.accent;
    ClipScope clip(dl, {o.x_, o.y_, size_.width_, size_.height_});
    // The side panel's small pages are on the panel; the big ones on grey, in either theme.
    rect(dl, o.x_, o.y_, size_.width_, size_.height_, v->side_ ? theme.surface : kBehindPages);

    const float scale = displayScale();
    std::vector<Tile> now, later;
    std::vector<int> texts;
    const auto& pages = v->all_.pages;
    const auto tileOf = [&](size_t i) { return Tile{static_cast<int>(i), v->turn_, static_cast<int>(std::lround(pages[i].w * scale)), static_cast<int>(std::lround(pages[i].h * scale)), 0, 0}; };
    const size_t first = pages.empty() ? 0 : pageAt(v->all_, v->y_ - 24);
    size_t end = first;
    for (size_t i = v->two_ ? first & ~size_t{1} : first; i < pages.size(); ++i) {
        const Box b{o.x_ + pages[i].x - v->x_, o.y_ + pages[i].y - v->y_, pages[i].w, pages[i].h};
        if (b.y > o.y_ + size_.height_ && !(v->two_ && i % 2)) break;
        end = i + 1;
        if (v->side_ && static_cast<int>(i) == v->page_) rect(dl, b.x - 4, b.y - 4, b.w + 8, b.h + 8, accent, 4);
        else rect(dl, b.x - 1, b.y - 1, b.w + 2, b.h + 2, {0, 0, 0, 0.35f});
        rect(dl, b.x, b.y, b.w, b.h, {1, 1, 1, 1});
        if (v->side_) {
            const std::string n = std::to_string(i + 1);
            RenderText t(n, 12);
            t.setColor(static_cast<int>(i) == v->page_ ? theme.text : theme.textSecondary);
            t.paintSelf(dl, {b.x + b.w / 2 - 3.5f * static_cast<float>(n.size()), b.bottom() + 5});
        } else if (!book.text(static_cast<int>(i))) texts.push_back(static_cast<int>(i));

        const auto image = [&](const Book::Drawn& d, float x, float y, float w, float h) {
            ImageData im;
            std::memset(&im, 0, sizeof(im));
            im.x_ = x; im.y_ = y; im.width_ = w; im.height_ = h;
            im.texture_id_ = d.id;
            im.pixel_ptr_ = d.rgba.data();
            im.pixel_width_ = d.w;
            im.pixel_height_ = d.h;
            im.uv_x1_ = im.uv_y1_ = im.opacity_ = 1;
            dl.addCommand(CommandType::DrawImage, {reinterpret_cast<const uint8_t*>(&im), sizeof(im)});
        };
        // The parts of it in the view: those there are, and the rest asked for.
        const Tile whole = tileOf(i);
        std::vector<std::pair<Box, const Book::Drawn*>> have;
        bool lacking = false;
        const int step = whole.whole() ? std::max(whole.w, whole.h) + 1 : Tile::kSide;
        for (int ty = 0; ty < whole.h; ty += step)
            for (int tx = 0; tx < whole.w; tx += step) {
                Tile t = whole;
                t.x = tx;
                t.y = ty;
                const Box at{b.x + static_cast<float>(tx) / scale, b.y + static_cast<float>(ty) / scale, static_cast<float>(t.partW()) / scale, static_cast<float>(t.partH()) / scale};
                if (at.bottom() < o.y_ || at.y > o.y_ + size_.height_ || at.right() < o.x_ || at.x > o.x_ + size_.width_) continue;
                const auto* d = book.drawn(t);
                if (!d) { lacking = true; now.push_back(t); }
                else if (!d->failed) have.emplace_back(at, d);
            }
        if (lacking) if (const auto* d = book.standIn(static_cast<int>(i), v->turn_)) image(*d, b.x, b.y, b.w, b.h);
        for (const auto& [at, d] : have) image(*d, at.x, at.y, at.w, at.h);
    }
    if (!v->side_) {
        // Marks over the page.
        const auto mark = [&](int page, Range letters, Color c) {
            if (page < 0 || static_cast<size_t>(page) < first || static_cast<size_t>(page) >= end) return;
            const PageText* t = book.text(page);
            if (!t) return;
            for (const Box& b : boxesOf(*t, letters)) {
                const Box s = v->onScreen(page, b);
                rect(dl, o.x_ + s.x - 1, o.y_ + s.y - 1, s.w + 2, s.h + 2, c, 2);
            }
        };
        for (size_t i = 0; i < v->hits_.size(); ++i) mark(v->hits_[i].page, v->hits_[i].at, static_cast<int>(i) == v->hit_ ? Color{1.0f, 0.5f, 0.0f, 0.5f} : Color{1.0f, 0.88f, 0.0f, 0.4f});
        if (v->hasSelection()) {
            const Spot a = std::min(v->from_, v->to_), z = std::max(v->from_, v->to_);
            for (int p = std::max(a.page, static_cast<int>(first)); p <= z.page && static_cast<size_t>(p) < end; ++p)
                if (const PageText* t = book.text(p)) mark(p, {p == a.page ? a.at : 0, p == z.page ? z.at : t->text.size()}, {0.15f, 0.45f, 1.0f, 0.32f});
        }
        // The ones next to come into view.
        for (const size_t i : {end, first == 0 ? pages.size() : first - 1})
            if (i < pages.size()) if (const Tile t = tileOf(i); t.whole() && !book.drawn(t)) later.push_back(t);
    }
    book.need(v->side_, std::move(now), std::move(later), std::move(texts));

    for (const bool sideways : {false, true})
    {
        const GrowingBar& bar = bars[sideways];
        const ScissorData b = v->bar(sideways, bar.width());
        if (b.width_ <= 0 || (sideways && v->side_)) continue;
        if (bar.wide > 0) {
            const Color track{0.6f, 0.6f, 0.6f, 0.2f * bar.wide};
            if (sideways) rect(dl, o.x_, o.y_ + v->view_h_ - kBarRoom, v->view_w_, kBarRoom, track, 0);
            else rect(dl, o.x_ + v->view_w_ - kBarRoom, o.y_, kBarRoom, v->view_h_, track, 0);
        }
        rect(dl, o.x_ + b.x_, o.y_ + b.y_, b.width_, b.height_, {0.6f, 0.6f, 0.6f, bar.held ? 0.9f : 0.6f + 0.15f * bar.wide}, bar.width() / 2);
    }
}

// ── The pointer ─────────────────────────────────────────────────────────────────

class PageViewElement : public Element {
public:
    explicit PageViewElement(std::shared_ptr<PageView> v) {
        renderNode_ = std::make_shared<RenderPages>(v);
        renderNode_->setAccessibilityRole("Document");
        renderNode_->setAccessibilityLabel(fbx::xkit::tr(v->side() ? "Small pages" : "Page"));
        widget_ = std::move(v);
    }
    void mount(std::shared_ptr<Element> parent) noexcept override { parent_ = parent; renderNode_->setOwnerElement(shared_from_this()); }
    void update(std::shared_ptr<Widget>) noexcept override {}
    void unmount() noexcept override { parent_.reset(); }
    void syncState() noexcept override {
        Element::syncState();
        renderNode_->setFlexGrow(widget_->flexGrow());
    }

    [[nodiscard]] bool handleEvent(const InputMessage& e) noexcept override {
        PageView& v = *std::static_pointer_cast<PageView>(widget_);
        const Offset at = renderNode_->getAbsoluteOffset();
        const float x = static_cast<float>(e.value_a_) - at.x_, y = static_cast<float>(e.value_b_) - at.y_;
        const bool inside = x >= 0 && y >= 0 && x < renderNode_->getSize().width_ && y < renderNode_->getSize().height_;
        switch (e.type_) {
        case InputEventType::MouseWheel: {
            if (e.value_b_ == 0 && e.value_a_ == 0) return false;
            const auto by = static_cast<float>(e.value_b_);
            if ((e.modifiers_ & 2) && !v.side_) {
                float cx = 0, cy = 0;
                XApplication::cursorPosition(cx, cy);
                v.setZoom(v.zoom() * std::exp(std::clamp(-by, -15.0f, 15.0f) * 0.04f), cx - at.x_, cy - at.y_);
                if (v.on_zoom) v.on_zoom();
            } else if (e.modifiers_ & 1) v.scrollBy(by * 24, 0);
            else v.scrollBy(static_cast<float>(e.value_a_) * 24, by * 36, true);
            XApplication::requestFrame();
            return true;
        }
        case InputEventType::MouseButton:
            if (e.char_value_ == 0) {
                const Doing was = std::exchange(doing_, Doing::Nothing);
                static_cast<RenderPages&>(*renderNode_).holdBar(-1);
                if (was == Doing::Nothing) return false;
                if (was == Doing::Press && inside) press(v, x, y);
                return true;
            }
            if (!inside || (e.modifiers_ >> 16 != 0 && e.modifiers_ >> 16 != 272)) return false;
            down(v, x, y);
            XApplication::capturePointer(shared_from_this());
            return true;
        case InputEventType::MouseMove: move(v, x, y); return doing_ != Doing::Nothing;

        case InputEventType::TouchDown:
            if (e.modifiers_ != 0) break;
            v.glide_ = 0;
            press_x_ = last_x_ = x;
            press_y_ = last_y_ = y;
            speed_ = 0;
            doing_ = Doing::Press;
            return true;
        case InputEventType::TouchMove:
            if (e.modifiers_ != 0 || doing_ == Doing::Nothing) break;
            if (doing_ == Doing::Press && std::hypot(x - press_x_, y - press_y_) < 8) return true;
            doing_ = Doing::Pan;
            speed_ = speed_ * 0.5f + (last_y_ - y) * 0.5f;
            v.scrollBy(last_x_ - x, last_y_ - y);
            last_x_ = x;
            last_y_ = y;
            return true;
        case InputEventType::TouchUp: {
            if (e.modifiers_ != 0 || doing_ == Doing::Nothing) break;
            const bool tap = std::exchange(doing_, Doing::Nothing) == Doing::Press;
            if (tap) press(v, press_x_, press_y_);
            else if (std::abs(speed_) > 2) v.scrollBy(0, speed_ * 12, true);
            return true;
        }
        case InputEventType::GesturePinchBegin:
        case InputEventType::GesturePinchEnd: pinched_ = 1; return true;
        case InputEventType::GesturePinchUpdate: {
            const float s = static_cast<float>(e.modifiers_) / 1000.0f;
            if (s <= 0 || v.side_) return true;
            float cx = 0, cy = 0;
            XApplication::cursorPosition(cx, cy);
            v.setZoom(v.zoom() * s / std::exchange(pinched_, s), std::clamp(cx - at.x_, 0.0f, v.view_w_), std::clamp(cy - at.y_, 0.0f, v.view_h_));
            if (v.on_zoom) v.on_zoom();
            return true;
        }
        default: break;
        }
        return false;
    }

private:
    enum class Doing { Nothing, Press, Select, Pan, Bar, BarAcross };

    void press(PageView& v, float x, float y) {
        if (!v.side_) return;
        for (size_t i = 0; i < v.all_.pages.size(); ++i) {
            Box b = v.all_.pages[i];
            b.h += 22;
            if (b.holds(v.x_ + x, v.y_ + y)) { if (v.on_pressed) v.on_pressed(static_cast<int>(i)); return; }
        }
    }

    void down(PageView& v, float x, float y) {
        using Clock = std::chrono::steady_clock;
        v.glide_ = 0;
        press_x_ = last_x_ = x;
        press_y_ = last_y_ = y;
        for (const bool sideways : {false, true}) {
            const ScissorData b = v.bar(sideways);
            if (b.width_ <= 0 || (sideways ? y < v.view_h_ - kBarRoom : x < v.view_w_ - kBarRoom)) continue;
            doing_ = sideways ? Doing::BarAcross : Doing::Bar;
            static_cast<RenderPages&>(*renderNode_).holdBar(sideways ? 1 : 0);
            const float p = sideways ? x - b.x_ : y - b.y_, size = sideways ? b.width_ : b.height_;
            held_ = p >= 0 && p <= size ? p : size / 2;   // (beside the handle: it comes to the pointer)
            moveBar(v, x, y);
            return;
        }
        if (v.side_) { doing_ = Doing::Press; return; }
        XApplication::requestFocus(nullptr);              // (the keys are the pages' now)
        Spot s;
        bool on_text = false;
        (void)v.spotAt(x, y, s, on_text);
        const auto now = Clock::now();
        const bool twice = now - pressed_ < std::chrono::milliseconds(400) && std::hypot(x - twice_x_, y - twice_y_) < 5;
        pressed_ = twice ? Clock::time_point{} : now;
        twice_x_ = x;
        twice_y_ = y;
        v.clearSelection();
        if (!on_text) { doing_ = Doing::Pan; return; }
        doing_ = Doing::Select;
        v.from_ = v.to_ = s;
        if (twice) {
            const Range w = wordAt(*v.book_->text(s.page), s.at);
            v.from_ = {s.page, w.first};
            v.to_ = {s.page, w.second};
            doing_ = Doing::Press;
        }
    }

    void moveBar(PageView& v, float x, float y) {
        const bool sideways = doing_ == Doing::BarAcross;
        const ScissorData b = v.bar(sideways);
        const float view = sideways ? v.view_w_ : v.view_h_, all = sideways ? v.all_.w : v.all_.h, size = sideways ? b.width_ : b.height_;
        const float f = ((sideways ? x : y) - held_ - 2) / std::max(1.0f, view - 4 - size);
        (sideways ? v.x_ : v.y_) = f * (all - view);
        v.keepInside();
        v.tellPage();
    }

    void move(PageView& v, float x, float y) {
        switch (doing_) {
        case Doing::Bar:
        case Doing::BarAcross: moveBar(v, x, y); break;
        case Doing::Pan:
            v.scrollBy(last_x_ - x, last_y_ - y);
            break;
        case Doing::Select: {
            // Past the top or the bottom: on, as far as the pointer is past it.
            if (y < 0) v.scrollBy(0, std::max(-60.0f, y));
            else if (y > v.view_h_) v.scrollBy(0, std::min(60.0f, y - v.view_h_));
            Spot s;
            bool on = false;
            if (v.spotAt(x, std::clamp(y, 0.0f, v.view_h_ - 1), s, on)) v.to_ = s;
            break;
        }
        case Doing::Nothing:
            if (!v.side_) {
                Spot s;
                bool on = false;
                (void)v.spotAt(x, y, s, on);
                const bool bar = (x > v.view_w_ - kBarRoom && v.bar(false).width_ > 0) || (y > v.view_h_ - kBarRoom && v.bar(true).width_ > 0);
                renderNode_->setCursor(bar ? CursorShape::Default : on ? CursorShape::Text : CursorShape::Grab);
            }
            break;
        default: break;
        }
        last_x_ = x;
        last_y_ = y;
    }

    Doing doing_ = Doing::Nothing;
    float press_x_ = 0, press_y_ = 0, last_x_ = 0, last_y_ = 0, held_ = 0, speed_ = 0, pinched_ = 1, twice_x_ = 0, twice_y_ = 0;
    std::chrono::steady_clock::time_point pressed_{};
};

std::shared_ptr<Element> PageView::createElement() noexcept {
    return std::make_shared<PageViewElement>(std::static_pointer_cast<PageView>(shared_from_this()));
}

}  // namespace pdf
