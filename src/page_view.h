#pragma once
// The pages on the screen: scrolled, drawn as they come, with what's found and selected
// marked. And the same, small, in a column at the side.

#include "reader.h"

#include "xkit/element.h"
#include "xkit/render_node.h"
#include "xkit/widget.h"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace pdf {

// The document as both views see it, and the pictures of its pages there are.
class Book {
public:
    explicit Book(Reader& reader) : reader_(reader) {}
    ~Book() { clear(); }

    void set(std::vector<PageSize> sizes);
    void clear() { set({}); }
    [[nodiscard]] const std::vector<PageSize>& sizes() const noexcept { return sizes_; }
    [[nodiscard]] uint64_t version() const noexcept { return version_; }

    void add(const Tile& t, Picture p);
    void add(int page, std::shared_ptr<const PageText> t) { texts_[page] = std::move(t); }
    [[nodiscard]] const PageText* text(int page) const { const auto it = texts_.find(page); return it == texts_.end() ? nullptr : it->second.get(); }
    // Every page's text is wanted (to search it), from this page on.
    void readAll(bool on, int from = 0) { read_all_ = on; read_from_ = from; ask(); }
    void askAgain() { ask(); }          // (the reader forgets what it was asked when another file is tried)

    struct Drawn { std::vector<uint8_t> rgba; uint32_t w = 0, h = 0, id = 0; uint64_t used = 0; bool failed = false; };
    [[nodiscard]] const Drawn* drawn(const Tile& t);
    // Any other picture of the whole page, to show until the right one is there.
    [[nodiscard]] const Drawn* standIn(int page, int turn);
    // What one of the views lacks.
    void need(bool side, std::vector<Tile> now, std::vector<Tile> later, std::vector<int> texts);

private:
    void ask();
    void forget();

    Reader& reader_;
    std::vector<PageSize> sizes_;
    uint64_t version_ = 0, clock_ = 0;
    std::map<Tile, Drawn> tiles_;
    size_t bytes_ = 0;
    std::unordered_map<int, std::shared_ptr<const PageText>> texts_;
    struct Need { std::vector<Tile> now, later; std::vector<int> texts; } need_[2];
    bool read_all_ = false;
    int read_from_ = 0;
};

struct Hit { int page; Range at; };
struct Spot { int page = -1; size_t at = 0; auto operator<=>(const Spot&) const = default; };

// Behind the big pages, in either theme.
inline constexpr fbx::xkit::Color kBehindPages{0.22f, 0.22f, 0.23f, 1.0f};

class PageView : public fbx::xkit::Widget {
public:
    PageView(std::shared_ptr<Book> book, bool side) noexcept : book_(std::move(book)), side_(side) {}
    [[nodiscard]] std::shared_ptr<fbx::xkit::Element> createElement() noexcept override;

    // Told: the page in view has changed; its size has (by a pinch, or Ctrl and the wheel).
    std::function<void(int page)> on_page;
    std::function<void()> on_zoom;
    std::function<void(int page)> on_pressed;   // (at the side)

    [[nodiscard]] const std::shared_ptr<Book>& book() const noexcept { return book_; }
    [[nodiscard]] bool side() const noexcept { return side_; }

    void setZoom(float pixels_a_point, float at_x = -1, float at_y = -1);   // what's at that point stays there
    void setFit(Fit f);
    void setTurn(int quarter_turns);
    void setTwo(bool on);
    [[nodiscard]] float zoom() const noexcept { return zoom_; }
    [[nodiscard]] Fit fit() const noexcept { return fit_; }
    [[nodiscard]] int turn() const noexcept { return turn_; }
    [[nodiscard]] bool two() const noexcept { return two_; }

    [[nodiscard]] int page() const noexcept { return page_; }
    void setCurrent(int page) noexcept { page_ = page; }                    // (at the side: the one marked)
    void show(int page, float down = 0);                                    // how far down it: 0 to 1
    [[nodiscard]] float downPage() const;
    void reveal(int page);                                                  // just into view
    void reveal(const Hit& hit);
    void scrollBy(float dx, float dy, bool glide = false);
    void scrollTo(float y);
    [[nodiscard]] float viewHeight() const noexcept { return view_h_; }
    [[nodiscard]] float viewWidth() const noexcept { return view_w_; }
    [[nodiscard]] float height() const noexcept { return all_.h; }

    void setHits(std::vector<Hit> hits, int current) { hits_ = std::move(hits); hit_ = current; }
    [[nodiscard]] bool hasSelection() const noexcept { return from_.page >= 0 && from_ != to_; }
    void clearSelection() noexcept { from_ = to_ = {}; }
    void selectPage(int page);
    [[nodiscard]] std::string selectedText() const;

private:
    friend class RenderPages;
    friend class PageViewElement;
    void arrangeNow(float w, float h);
    void keepInside();
    void tellPage();
    [[nodiscard]] fbx::shared::ScissorData bar(bool sideways, float thick = 6) const;   // the scroll bar's handle; empty: none
    [[nodiscard]] bool spotAt(float x, float y, Spot& out, bool& on_text) const;
    [[nodiscard]] Box onScreen(int page, const Box& b) const;

    std::shared_ptr<Book> book_;
    bool side_;
    float zoom_ = kActual;
    Fit fit_ = Fit::Width;
    int turn_ = 0;
    bool two_ = false;
    int page_ = 0;
    float x_ = 0, y_ = 0, view_w_ = 0, view_h_ = 0;
    float glide_ = 0;
    Arrangement all_;
    struct For { uint64_t book = 0; int turn = 0; bool two = false; float zoom = 0, w = 0, h = 0; Fit fit = Fit::None; bool operator==(const For&) const = default; } for_;
    int wanted_page_ = -1;       // to be shown as soon as it's known where it is
    float wanted_down_ = 0;
    std::vector<Hit> hits_;
    int hit_ = -1;
    Spot from_, to_;
};

}  // namespace pdf
