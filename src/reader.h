#pragma once
// The PDF on a thread of its own: pages are drawn and read there, so that a heavy one
// doesn't stop the window. What's asked for replaces what was asked before.

#include "document.h"

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pdf {

// A part of a page as drawn: the whole is w by h pixels, the part at `x`, `y`.
struct Tile {
    int page = 0, turn = 0, w = 0, h = 0, x = 0, y = 0;
    auto operator<=>(const Tile&) const = default;
    static constexpr int kSide = 2048;
    [[nodiscard]] bool whole() const noexcept { return w <= 0 || (static_cast<int64_t>(w) * h <= 2 * kSide * kSide && std::max(w, h) <= 4096); }
    [[nodiscard]] int partW() const noexcept { return whole() ? w : std::min(kSide, w - x); }
    [[nodiscard]] int partH() const noexcept { return whole() ? h : std::min(kSide, h - y); }
};

class Reader {
public:
    struct Result {
        Opened opened = Opened::NotAPdf;
        std::vector<PageSize> sizes;
        std::vector<Heading> contents;
    };
    // How to get back to the window's thread, where all of these are called.
    using Post = std::function<void(std::function<void()>)>;
    std::function<void(Result)> on_opened;
    std::function<void(const Tile&, Picture)> on_tile;    // nothing in it: it can't be drawn
    std::function<void(int page, std::shared_ptr<const PageText>)> on_text;

    explicit Reader(Post post) : post_(std::move(post)) {}
    ~Reader();

    void open(std::shared_ptr<const std::string> bytes, std::string password);
    // In this order: `now`, then the text of pages, then `later`.
    void want(std::vector<Tile> now, std::vector<int> texts, std::vector<Tile> later);

private:
    void run();

    Post post_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    uint64_t opened_ = 0;         // answers about another one are dropped
    std::shared_ptr<const std::string> bytes_;
    std::string password_;
    std::vector<Tile> now_, later_, sent_;   // sent_: drawn, and not yet taken
    std::vector<int> texts_, texts_sent_;
    std::thread thread_;
};

}  // namespace pdf
