#include "reader.h"

#include <algorithm>
#include <system_error>

namespace pdf {

Reader::~Reader() {
    { std::lock_guard lk(mutex_); stop_ = true; }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Reader::open(std::shared_ptr<const std::string> bytes, std::string password) {
    {
        std::lock_guard lk(mutex_);
        ++opened_;
        bytes_ = std::move(bytes);
        password_ = std::move(password);
        now_.clear();
        later_.clear();
        sent_.clear();
        texts_.clear();
        texts_sent_.clear();
    }
    // (Where the system can't make a thread just now, the next page asked for tries again.)
    if (!thread_.joinable()) try { thread_ = std::thread([this] { run(); }); } catch (const std::system_error&) {}
    wake_.notify_all();
}

void Reader::want(std::vector<Tile> now, std::vector<int> texts, std::vector<Tile> later) {
    {
        std::lock_guard lk(mutex_);
        const auto taken = [](const auto& sent) { return [&sent](const auto& x) { return std::find(sent.begin(), sent.end(), x) != sent.end(); }; };
        std::erase_if(now, taken(sent_));
        std::erase_if(later, taken(sent_));
        std::erase_if(texts, taken(texts_sent_));
        now_ = std::move(now);
        later_ = std::move(later);
        texts_ = std::move(texts);
    }
    wake_.notify_all();
}

void Reader::run() {
    auto doc = std::make_unique<Document>();
    uint64_t mine = 0;
    for (;;) {
        std::shared_ptr<const std::string> bytes;
        std::string password;
        Tile tile;
        int text = -1;
        {
            std::unique_lock lk(mutex_);
            wake_.wait(lk, [&] { return stop_ || mine != opened_ || !now_.empty() || !texts_.empty() || !later_.empty(); });
            if (stop_) return;
            if (mine != opened_) {
                mine = opened_;
                bytes = std::move(bytes_);
                password = std::exchange(password_, {});
            } else if (!texts_.empty() && now_.empty()) {
                text = texts_.front();
                texts_.erase(texts_.begin());
                texts_sent_.push_back(text);
            } else {
                auto& from = now_.empty() ? later_ : now_;
                tile = from.front();
                from.erase(from.begin());
                sent_.push_back(tile);
            }
        }
        // (An answer that comes after another file was opened is for no one.)
        const auto answer = [this, mine](std::function<void()> f) {
            post_([this, mine, f = std::move(f)] {
                { std::lock_guard lk(mutex_); if (mine != opened_) return; }
                f();
            });
        };
        if (bytes) {
            auto r = std::make_shared<Result>();
            // One that can't be opened leaves the one there was.
            auto next = std::make_unique<Document>();
            r->opened = next->open(*bytes, password);
            if (r->opened == Opened::Yes) {
                doc = std::move(next);
                r->sizes = doc->sizes();
                r->contents = doc->contents();
            }
            answer([this, r] { if (on_opened) on_opened(std::move(*r)); });
        } else if (text >= 0) {
            auto t = std::make_shared<const PageText>(doc->text(text));
            answer([this, t, text] {
                { std::lock_guard lk(mutex_); std::erase(texts_sent_, text); }
                if (on_text) on_text(text, t);
            });
        } else {
            auto p = std::make_shared<Picture>();
            if (tile.page >= 0 && static_cast<size_t>(tile.page) < doc->sizes().size()) {
                const PageSize s = turned(doc->sizes()[static_cast<size_t>(tile.page)], tile.turn);
                if (!doc->draw(tile.page, tile.turn, tile.w / static_cast<double>(s.w), tile.x, tile.y, tile.partW(), tile.partH(), *p)) *p = {};
            }
            answer([this, p, tile] {
                { std::lock_guard lk(mutex_); std::erase(sent_, tile); }
                if (on_tile) on_tile(tile, std::move(*p));
            });
        }
    }
}

}  // namespace pdf
