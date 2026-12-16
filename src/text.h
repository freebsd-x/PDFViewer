#pragma once
// A page's text, each letter with its place: what's searched, marked and copied.

#include "geometry.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pdf {

struct Word {
    std::u16string text;
    std::vector<Box> boxes;    // one a letter
    bool space_after = false;
    bool sideways = false;     // written up or down the page
};

struct PageText {
    std::u16string text;       // in reading order, a line's end being '\n'
    std::vector<Box> boxes;    // one for each of them, in points; a space's or line end's is empty
};

using Range = std::pair<size_t, size_t>;   // letters, from and up to

[[nodiscard]] PageText joinWords(const std::vector<Word>& words);

// Every place it's found: whatever its capitals, and over the end of a line.
[[nodiscard]] std::vector<Range> find(const PageText& page, std::u16string_view what);

// What covers them: a box for each line.
[[nodiscard]] std::vector<Box> boxesOf(const PageText& page, Range letters);

// The place between two letters nearest to a point, and whether the point is on text.
[[nodiscard]] size_t placeAt(const PageText& page, float x, float y);
[[nodiscard]] bool onText(const PageText& page, float x, float y);
// The word around a letter.
[[nodiscard]] Range wordAt(const PageText& page, size_t letter);

[[nodiscard]] std::string toUtf8(std::u16string_view s);
[[nodiscard]] std::u16string fromUtf8(std::string_view s);

}  // namespace pdf
