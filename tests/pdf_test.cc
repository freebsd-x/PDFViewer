// The PDF Viewer's own sums: where pages are, what's found, marked and copied. And a small
// PDF made here, read and drawn.

#include "../src/document.h"
#include "../src/system_fonts.h"

#include <cstdlib>
#include <gtest/gtest.h>
#include <sys/capsicum.h>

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

static std::string pdfOf(const std::vector<std::string>& objects) {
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

// Two pages, the second turned by the file; a bar of colour; contents, one by name.
static std::string sample() {
    const std::string draw = "BT /F1 20 Tf 50 700 Td (Garden gate) Tj ET 1 0 0 rg 0 0 612 100 re f";
    return pdfOf({
        "<</Type/Catalog/Pages 2 0 R/Outlines 6 0 R/Dests<</gate[4 0 R/Fit]>>>>",
        "<</Type/Pages/Count 2/Kids[3 0 R 4 0 R]>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Contents 5 0 R/Resources<</Font<</F1<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 612 792]/Rotate 90/Contents 5 0 R/Resources<</Font<</F1<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>>>>>>>",
        "<</Length " + std::to_string(draw.size()) + ">>stream\n" + draw + "\nendstream",
        "<</First 7 0 R/Last 8 0 R/Count 2>>",
        "<</Title(One)/Parent 6 0 R/Next 8 0 R/Dest[3 0 R/Fit]/First 9 0 R/Last 9 0 R/Count 1>>",
        "<</Title(Two)/Parent 6 0 R/Prev 7 0 R/Dest/gate>>",
        "<</Title(Inside)/Parent 7 0 R/Dest[4 0 R/Fit]>>"});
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

// One page of 400 x 300 whose words are in fonts it doesn't bring, and a field filled in.
static std::string bare(const std::string& draw, int rotate = 0) {
    return pdfOf({
        "<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[8 0 R]/DR<</Font<</Helv 5 0 R>>>>/DA(/Helv 14 Tf 0 g)/NeedAppearances true>>>>",
        "<</Type/Pages/Kids[3 0 R]/Count 1>>",
        "<</Type/Page/Parent 2 0 R/MediaBox[0 0 400 300]/Rotate " + std::to_string(rotate) + "/Resources<</Font<</F1 5 0 R/F3 6 0 R>>>>/Contents 4 0 R/Annots[8 0 R]>>",
        "<</Length " + std::to_string(draw.size()) + ">>stream\n" + draw + "\nendstream",
        "<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>",
        "<</Type/Font/Subtype/Type0/BaseFont/HYSMyeongJo-Medium/Encoding/UniKS-UCS2-H/DescendantFonts[<</Type/Font/Subtype/CIDFontType0/BaseFont/HYSMyeongJo-Medium/CIDSystemInfo<</Registry(Adobe)/Ordering(Korea1)/Supplement 1>>/DW 1000/FontDescriptor 7 0 R>>]>>",
        "<</Type/FontDescriptor/FontName/HYSMyeongJo-Medium/Flags 4/FontBBox[0 -200 1000 900]/ItalicAngle 0/Ascent 850/Descent -150/CapHeight 700/StemV 80>>",
        "<</Type/Annot/Subtype/Widget/FT/Tx/T(name)/V(Filled in)/Rect[40 80 240 104]/F 4/DA(/Helv 14 Tf 0 g)>>"});
}
static const std::string kWordsDrawn = "BT /F1 24 Tf 40 240 Td (Hello) Tj ET BT /F3 24 Tf 40 150 Td <C815C6D0> Tj ET";   // 정원
static int dark(const Document& d, int x, int y, int w, int h) {
    Picture p;
    if (!d.draw(0, 0, 1, x, y, w, h, p)) return -1;
    int n = 0;
    for (size_t i = 0; i < p.rgba.size(); i += 4) n += p.rgba[i] < 128;
    return n;
}

TEST(Document, FontsItDoesntBringAndWhatsFilledIn) {
    keepSystemFonts();
    Document d;
    ASSERT_EQ(d.open(bare(kWordsDrawn), ""), Opened::Yes);
    EXPECT_GT(dark(d, 40, 38, 70, 26), 80);     // Hello
    EXPECT_GT(dark(d, 40, 126, 50, 30), 80);    // the Korean
    EXPECT_GT(dark(d, 40, 196, 100, 24), 30);   // the field
    const PageText t = d.text(0);
    EXPECT_EQ(toUtf8(t.text), "Hello\n정원\nFilled in");
    const auto found = find(t, u"filled in");
    ASSERT_EQ(found.size(), 1u);
    const Box b = boxesOf(t, found[0]).at(0);
    EXPECT_GE(b.x, 38);
    EXPECT_GE(b.y, 190);
    EXPECT_LE(b.bottom(), 224);
    // Reading the text leaves the page as it was: the field drawn once, in its place.
    EXPECT_GT(dark(d, 40, 196, 100, 24), 30);
    EXPECT_EQ(toUtf8(d.text(0).text), toUtf8(t.text));
    ASSERT_EQ(d.open(bare(kWordsDrawn, 90), ""), Opened::Yes);
    EXPECT_EQ(find(d.text(0), u"Filled in").size(), 1u);
}

TEST(Document, AnAccentDrawnByItselfIsItsLetters) {
    Document d;   // (the mark, then back over it for the letter; and a mark in its own right)
    ASSERT_EQ(d.open(bare("BT /F1 24 Tf 40 240 Td (M) Tj 22 0 Td (\\250) Tj 0 0 Td (o) Tj 13 0 Td (ller) Tj ET BT /F1 24 Tf 40 150 Td (a\\250o) Tj ET"), ""), Opened::Yes);
    const PageText t = d.text(0);
    EXPECT_EQ(find(t, u"Möller").size(), 1u) << toUtf8(t.text);
    EXPECT_EQ(find(t, u"a¨o").size(), 1u) << toUtf8(t.text);
    EXPECT_EQ(t.text.size(), t.boxes.size());
}

TEST(Document, LockedUntilItsPassword) {
    // (100 x 80 points, black in a corner)
    static const std::string_view hex =
    "255044462d312e370a25c7ec8fa20a2525496e766f636174696f6e3a206773202d71202d644e4f5041555345202d644241544348202d73"
    "4445564943453d7064667772697465202d734f776e657250617373776f72643d3f202d735573657250617373776f72643d3f202d64456e"
    "6372797074696f6e523d33202d644b65794c656e6774683d313238202d734f757470757446696c653d3f203f0a352030206f626a0a3c3c"
    "2f4c656e6774682036203020522f46696c746572202f466c6174654465636f64653e3e0a73747265616d0aac3616493eaf8f66637bc766"
    "89e19530704422eaddc8d4107047a82c522479cfd4035e762e50ab7d656e6473747265616d0a656e646f626a0a342030206f626a0a3c3c"
    "2f547970652f506167652f4d65646961426f78205b302030203130302038305d0a2f506172656e742033203020520a2f5265736f757263"
    "65733c3c2f50726f635365745b2f5044465d0a3e3e0a2f436f6e74656e74732035203020520a3e3e0a656e646f626a0a332030206f626a"
    "0a3c3c202f54797065202f5061676573202f4b696473205b0a34203020520a5d202f436f756e7420310a3e3e0a656e646f626a0a312030"
    "206f626a0a3c3c2f54797065202f436174616c6f67202f50616765732033203020520a2f4d657461646174612038203020520a3e3e0a65"
    "6e646f626a0a382030206f626a0a3c3c2f547970652f4d657461646174610a2f537562747970652f584d4c2f4c656e6774682031343537"
    "3e3e73747265616d0a3c3f787061636b657420626567696e3d27efbbbf272069643d2757354d304d7043656869487a7265537a4e54637a"
    "6b633964273f3e0a3c3f61646f62652d7861702d66696c74657273206573633d2243524c46223f3e0a3c783a786d706d65746120786d6c"
    "6e733a783d2761646f62653a6e733a6d6574612f2720783a786d70746b3d27584d5020746f6f6c6b697420322e392e312d31332c206672"
    "616d65776f726b20312e36273e0a3c7264663a52444620786d6c6e733a7264663d27687474703a2f2f7777772e77332e6f72672f313939"
    "392f30322f32322d7264662d73796e7461782d6e73232720786d6c6e733a69583d27687474703a2f2f6e732e61646f62652e636f6d2f69"
    "582f312e302f273e0a3c7264663a4465736372697074696f6e207264663a61626f75743d222220786d6c6e733a7064663d27687474703a"
    "2f2f6e732e61646f62652e636f6d2f7064662f312e332f27207064663a50726f64756365723d2747504c2047686f737473637269707420"
    "31302e30382e30272f3e0a3c7264663a4465736372697074696f6e207264663a61626f75743d222220786d6c6e733a786d703d27687474"
    "703a2f2f6e732e61646f62652e636f6d2f7861702f312e302f273e3c786d703a4d6f64696679446174653e323032362d31322d32375431"
    "383a33363a32342b30393a30303c2f786d703a4d6f64696679446174653e0a3c786d703a437265617465446174653e323032362d31322d"
    "32375431383a33363a32342b30393a30303c2f786d703a437265617465446174653e0a3c786d703a4d65746164617461446174653e3230"
    "32362d31322d32375431383a33363a32342b30393a30303c2f786d703a4d65746164617461446174653e0a3c786d703a43726561746f72"
    "546f6f6c3e27556e6b6e6f776e4170706c69636174696f6e273c2f786d703a43726561746f72546f6f6c3e3c2f7264663a446573637269"
    "7074696f6e3e0a3c7264663a4465736372697074696f6e207264663a61626f75743d222220786d6c6e733a786d704d4d3d27687474703a"
    "2f2f6e732e61646f62652e636f6d2f7861702f312e302f6d6d2f2720786d704d4d3a446f63756d656e7449443d27757569643a38383063"
    "303439392d333966352d313166642d303030302d363235363466346335633937272f3e0a3c7264663a4465736372697074696f6e207264"
    "663a61626f75743d222220786d6c6e733a786d704d4d3d27687474703a2f2f6e732e61646f62652e636f6d2f7861702f312e302f6d6d2f"
    "2720786d704d4d3a52656e646974696f6e436c6173733d2764656661756c74272f3e0a3c7264663a4465736372697074696f6e20726466"
    "3a61626f75743d222220786d6c6e733a786d704d4d3d27687474703a2f2f6e732e61646f62652e636f6d2f7861702f312e302f6d6d2f27"
    "20786d704d4d3a56657273696f6e49443d2731272f3e0a3c7264663a4465736372697074696f6e207264663a61626f75743d222220786d"
    "6c6e733a64633d27687474703a2f2f7075726c2e6f72672f64632f656c656d656e74732f312e312f272064633a666f726d61743d276170"
    "706c69636174696f6e2f706466273e3c64633a7469746c653e3c7264663a416c743e3c7264663a6c6920786d6c3a6c616e673d27782d64"
    "656661756c74273e27556e7469746c6564273c2f7264663a6c693e3c2f7264663a416c743e3c2f64633a7469746c653e3c2f7264663a44"
    "65736372697074696f6e3e0a3c2f7264663a5244463e0a3c2f783a786d706d6574613e0a20202020202020202020202020202020202020"
    "20202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020200a20"
    "20202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020202020"
    "202020202020202020202020202020200a3c3f787061636b657420656e643d2777273f3e0a656e6473747265616d0a656e646f626a0a37"
    "2030206f626a0a3c3c2f46696c7465722f466c6174654465636f64650a2f547970652f4f626a53746d0a2f4e20320a2f46697273742038"
    "2f4c656e677468203130323e3e73747265616d0a89e0921b36902c4d17a3d2fc25f22e3524ffc62cdb22b60bbc8659ce337aaffe466fc6"
    "47392737043b188b4a81667bd28cd09507072090e87d6dbac73dfda1b3dda483fc00b68c7907c0e1412dfe0c50ed7f9172e656a45f1f04"
    "975230f692bdb9173ede2b180a656e6473747265616d0a656e646f626a0a392030206f626a0a3c3c2f46696c746572202f5374616e6461"
    "7264202f562032202f4c656e67746820313238202f522033202f50202d34202f4f20282c62d625ab2371551e7d7e8611876d796edded73"
    "14989b57bc1cf55c5c05c1f279290a2f55202893931a09ef84fed16097bf2ac19313c75c28bf4e5e4e758a4164004e56fffa0108293e3e"
    "0a656e646f626a0a31302030206f626a0a3c3c0a2f54797065202f585265660a2f53697a652031310a2f526f6f74203120302052202f49"
    "6e666f2032203020520a2f4944205b3c45434443453739303237434532433932423144344539464334423035303832443e3c4543444345"
    "3739303237434532433932423144344539464334423035303832443e5d0a2f456e6372797074203920302052202f496e646578205b3020"
    "3131205d0a2f57205b31203220325d0a2f46696c746572202f466c6174654465636f64652f4c656e6774682035320a3e3e0a7374726561"
    "6d0a789c636060f8ff9f91712b030313033b03232363150390e404120cb321620c8cec9f40625f8104c73620c1e9cac00000d5b606eb0a"
    "656e6473747265616d0a656e646f626a0a7374617274787265660a323337330a2525454f460a";
    std::string bytes;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) bytes += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    Document d;
    EXPECT_EQ(d.open(bytes, ""), Opened::Locked);
    EXPECT_EQ(d.open(bytes, "wrong"), Opened::Locked);
    ASSERT_EQ(d.open(bytes, "secret"), Opened::Yes);
    EXPECT_FLOAT_EQ(d.sizes().at(0).w, 100);
    EXPECT_EQ(dark(d, 0, 40, 50, 40), 2000);
    EXPECT_EQ(dark(d, 0, 0, 100, 39), 0);
}

// As the app is: the sandbox first, then the file.
TEST(DocumentDeathTest, FontsInTheSandbox) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");   // (a program of its own)
    EXPECT_EXIT({
        keepSystemFonts();
        if (cap_enter() != 0) std::_Exit(2);
        Document d;
        if (d.open(bare(kWordsDrawn), "") != Opened::Yes) std::_Exit(3);
        std::_Exit(dark(d, 40, 38, 70, 26) > 80 && dark(d, 40, 126, 50, 30) > 80 ? 0 : 4);
    }, testing::ExitedWithCode(0), "");
}
