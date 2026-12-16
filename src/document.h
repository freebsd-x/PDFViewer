#pragma once
// An open PDF, for one thread at a time. Poppler does the reading and drawing.

#include "geometry.h"
#include "text.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace poppler { class document; }

namespace pdf {

struct Picture { std::vector<uint8_t> rgba; uint32_t w = 0, h = 0; };
struct Heading { std::string title; int level = 0, page = -1; };   // of its contents; page -1: nowhere
enum class Opened { Yes, Locked, NotAPdf };

class Document {
public:
    Document();
    ~Document();

    // Locked: it needs a password, or this one's wrong.
    [[nodiscard]] Opened open(const std::string& bytes, const std::string& password);
    [[nodiscard]] const std::vector<PageSize>& sizes() const noexcept { return sizes_; }
    [[nodiscard]] const std::vector<Heading>& contents() const noexcept { return contents_; }

    // The part at x, y of the page drawn `scale` pixels a point, turned.
    [[nodiscard]] bool draw(int page, int turn, double scale, int x, int y, int w, int h, Picture& out) const;
    [[nodiscard]] PageText text(int page) const;

private:
    std::unique_ptr<poppler::document> doc_;
    std::vector<PageSize> sizes_;
    std::vector<Heading> contents_;
};

}  // namespace pdf
