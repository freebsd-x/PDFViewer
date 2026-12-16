// The PDF Viewer's own sums: where pages are, what's found, marked and copied. And a small
// PDF made here, read and drawn.

#include "../src/document.h"

#include <gtest/gtest.h>

using namespace pdf;

static Word word(const char16_t* t, float x, float y, bool space = true) {
    Word w;
    w.text = t;
    for (size_t i = 0; i < w.text.size(); ++i) w.boxes.push_back({x + 6 * static_cast<float>(i), y, 6, 10});
    w.space_after = space;
    return w;
}
static const std::vector<Word> kWords = {word(u"The", 10, 10), word(u"Garden", 34, 10, false), word(u"grows", 10, 24), word(u"a", 46, 24), word(u"gar-", 58, 24, false), word(u"den", 10, 38, false)};

TEST(Text, WordsMakeLines) {
    const PageText p = joinWords(kWords);
    EXPECT_EQ(toUtf8(p.text), "The Garden\ngrows a gar-\nden");
    EXPECT_EQ(p.text.size(), p.boxes.size());
}

TEST(Text, FindsWhateverTheCapitalsAndOverLines) {
    const PageText p = joinWords(kWords);
    EXPECT_EQ(find(p, u"garden"), (std::vector<Range>{{4, 10}, {19, 27}}));   // (the second broken over two lines)
    EXPECT_EQ(find(p, u"GARDEN  grows"), (std::vector<Range>{{4, 16}}));
    EXPECT_TRUE(find(p, u"").empty());
    EXPECT_TRUE(find(p, u"   ").empty());
    EXPECT_TRUE(find(p, u"gardens").empty());
    const PageText ko = joinWords({word(u"정원의", 10, 10, false), word(u"씨앗", 40, 10, false), word(u"안녕", 10, 24, false), word(u"하세요", 10, 38, false)});
    EXPECT_EQ(toUtf8(ko.text), "정원의 씨앗\n안녕\n하세요");
    EXPECT_EQ(find(ko, u"원의 씨").size(), 1u);
    EXPECT_EQ(find(ko, u"안녕하세요").size(), 1u);
    const PageText accents = joinWords({word(u"ÉCOLE", 0, 0), word(u"Ω", 50, 0), word(u"ЖУК", 70, 0)});
    EXPECT_EQ(find(accents, u"école ω жук").size(), 1u);
}

TEST(Text, ABoxForEachLine) {
    const PageText p = joinWords(kWords);
    EXPECT_EQ(boxesOf(p, {4, 16}), (std::vector<Box>{{34, 10, 36, 10}, {10, 24, 30, 10}}));
    EXPECT_TRUE(boxesOf(p, {10, 11}).empty());
    EXPECT_EQ(boxesOf(p, {0, 999}).size(), 3u);
}

TEST(Text, ThePlaceNearestThePointer) {
    const PageText p = joinWords(kWords);
    EXPECT_EQ(placeAt(p, 0, 15), 0u);          // left of the first line
    EXPECT_EQ(placeAt(p, 500, 15), 10u);       // right of it: its end
    EXPECT_EQ(placeAt(p, 11, 28), 11u);
    EXPECT_EQ(placeAt(p, 15, 28), 12u);        // past the middle of "g"
    EXPECT_TRUE(onText(p, 20, 15));
    EXPECT_FALSE(onText(p, 20, 80));
    EXPECT_EQ(placeAt(PageText{}, 5, 5), 0u);
    EXPECT_EQ(wordAt(p, 6), (Range{4, 10}));
    EXPECT_EQ(wordAt(p, 10), (Range{4, 10}));  // the line's end
}

TEST(Text, Utf8AndBack) {
    for (const char* s : {"plain", "정원", "é😀x"}) EXPECT_EQ(toUtf8(fromUtf8(s)), s);
    EXPECT_EQ(toUtf8(fromUtf8("a\xff")), "a\xEF\xBF\xBD");
    EXPECT_EQ(toUtf8(std::u16string_view(u"\xD800", 1)), "\xEF\xBF\xBD");
}

TEST(Geometry, BelowOneAnotherAndSideBySide) {
    const std::vector<PageSize> s = {{100, 200}, {200, 100}, {100, 200}};
    const Arrangement one = arrange(s, 0, false, 1, 400);
    EXPECT_EQ(one.pages[0], (Box{150, 16, 100, 200}));
    EXPECT_EQ(one.pages[1], (Box{100, 230, 200, 100}));
    EXPECT_FLOAT_EQ(one.h, 16 + 200 + 14 + 100 + 14 + 200 + 16);
    const Arrangement two = arrange(s, 0, true, 1, 100);
    EXPECT_FLOAT_EQ(two.w, 16 + 100 + 14 + 200 + 16);
    EXPECT_FLOAT_EQ(two.pages[1].x, two.pages[0].right() + 14);
    EXPECT_FLOAT_EQ(two.pages[1].y, 66);       // the lower one in the middle of its row
    EXPECT_EQ(arrange(s, 1, false, 2, 10).pages[0].w, 400);
    EXPECT_EQ(pageAt(one, 0), 0u);
    EXPECT_EQ(pageAt(one, 231), 1u);
    EXPECT_EQ(pageAt(one, 1e6f), 2u);
    EXPECT_EQ(pageAt(Arrangement{}, 5), 0u);
}

TEST(Geometry, Fits) {
    const std::vector<PageSize> s = {{100, 200}, {200, 100}};
    EXPECT_FLOAT_EQ(zoomToFit(s, 0, false, Fit::Width, 432, 100), 2);
    EXPECT_FLOAT_EQ(zoomToFit(s, 0, false, Fit::Page, 432, 232), 1);
    EXPECT_FLOAT_EQ(zoomToFit(s, 0, true, Fit::Width, 346, 100), 1);
    EXPECT_GE(zoomToFit(s, 0, false, Fit::Page, 1, 1), kMinZoom);
    EXPECT_LE(arrange(s, 0, false, zoomToFit(s, 0, false, Fit::Width, 500, 100), 500).w, 500);
}

TEST(Geometry, TurnsAndBack) {
    const PageSize s{100, 200};
    const Box b{10, 20, 30, 5};
    for (int t = 0; t < 4; ++t) {
        const Box r = turnBox(b, s, t);
        float x = r.x + r.w / 2, y = r.y + r.h / 2;
        turnBack(x, y, s, t);
        EXPECT_FLOAT_EQ(x, 25) << t;
        EXPECT_FLOAT_EQ(y, 22.5f) << t;
    }
    EXPECT_EQ(turnBox(b, s, 1), (Box{175, 10, 5, 30}));
}

// Two pages, the second turned by the file; a bar of colour; contents, one by name.
static std::string sample() {
    const std::string draw = "BT /F1 20 Tf 50 700 Td (Garden gate) Tj ET 1 0 0 rg 0 0 612 100 re f";
    const std::vector<std::string> objects = {
        "<</Type/Catalog/Pages 2 0 R/Outlines 6 0 R/Dests<</gate[4 0 R/Fit]>>>>",
        "<</Type/Pages/Count 2/Kids[3 0 R 4 0 R]>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 5 0 R/Resources<</Font<</F1<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Rotate 90/Contents 5 0 R/Resources<</Font<</F1<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>>>",
        "<</Length " + std::to_string(draw.size()) + ">>stream\n" + draw + "\nendstream",
        "<</First 7 0 R/Last 8 0 R/Count 2>>",
        "<</Title(One)/Parent 6 0 R/Next 8 0 R/Dest[3 0 R/Fit]/First 9 0 R/Last 9 0 R/Count 1>>",
        "<</Title(Two)/Parent 6 0 R/Prev 7 0 R/Dest/gate>>",
        "<</Title(Inside)/Parent 7 0 R/Dest[4 0 R/Fit]>>"};
    std::string out = "%PDF-1.4\n", table;
    for (size_t i = 0; i < objects.size(); ++i) {
        char at[24];
        std::snprintf(at, sizeof(at), "%010zu 00000 n \n", out.size());
        table += at;
        out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const std::string n = std::to_string(objects.size() + 1), at = std::to_string(out.size());
    return out + "xref\n0 " + n + "\n0000000000 65535 f \n" + table + "trailer<</Size " + n + "/Root 1 0 R>>\nstartxref\n" + at + "\n%%EOF\n";
}

TEST(Document, ReadsTextContentsAndSizes) {
    Document d;
    ASSERT_EQ(d.open(sample(), ""), Opened::Yes);
    ASSERT_EQ(d.sizes().size(), 2u);
    EXPECT_FLOAT_EQ(d.sizes()[0].w, 612);
    EXPECT_FLOAT_EQ(d.sizes()[1].w, 792);
    ASSERT_EQ(d.contents().size(), 3u);
    EXPECT_EQ(d.contents()[0].page, 0);
    EXPECT_EQ(d.contents()[1].title, "Inside");
    EXPECT_EQ(d.contents()[1].level, 1);
    EXPECT_EQ(d.contents()[1].page, 1);
    EXPECT_EQ(d.contents()[2].page, 1);
    for (int page = 0; page < 2; ++page) {
        const PageText t = d.text(page);
        EXPECT_EQ(toUtf8(t.text), "Garden gate") << page;
        ASSERT_EQ(boxesOf(t, {0, 11}).size(), 1u);
        const Box b = boxesOf(t, {0, 11})[0];
        EXPECT_GE(b.x, 0);
        EXPECT_LE(b.right(), d.sizes()[static_cast<size_t>(page)].w);
        EXPECT_EQ(b.w > b.h, page == 0);
    }
    Document bad;
    EXPECT_EQ(bad.open("hello", ""), Opened::NotAPdf);
    EXPECT_EQ(bad.open("", ""), Opened::NotAPdf);
    EXPECT_TRUE(bad.text(0).text.empty());
}

TEST(Document, DrawsTurnedAndInParts) {
    Document d;
    ASSERT_EQ(d.open(sample(), ""), Opened::Yes);
    const auto red = [](const Picture& p, uint32_t x, uint32_t y) { const uint8_t* c = &p.rgba[(static_cast<size_t>(y) * p.w + x) * 4]; return c[0] > 200 && c[1] < 60; };
    Picture p;
    ASSERT_TRUE(d.draw(0, 0, 0.5, 0, 0, 306, 396, p));
    EXPECT_TRUE(red(p, 150, 390));
    EXPECT_FALSE(red(p, 150, 200));
    ASSERT_TRUE(d.draw(0, 1, 0.5, 0, 0, 396, 306, p));     // a quarter to the right: its bottom is at the left
    EXPECT_TRUE(red(p, 5, 150));
    EXPECT_FALSE(red(p, 390, 150));
    ASSERT_TRUE(d.draw(1, 0, 0.5, 0, 0, 396, 306, p));     // and so the file says of the second
    EXPECT_TRUE(red(p, 5, 150));
    ASSERT_TRUE(d.draw(0, 0, 0.5, 100, 340, 50, 20, p));   // a part of it, across the bar's top edge (346)
    EXPECT_EQ(p.w, 50u);
    EXPECT_FALSE(red(p, 10, 2));
    EXPECT_TRUE(red(p, 10, 12));
    EXPECT_FALSE(d.draw(7, 0, 1, 0, 0, 10, 10, p));
}
