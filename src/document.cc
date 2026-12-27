#include "document.h"

#include "system_fonts.h"

#include <fpdf_doc.h>
#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_flatten.h>
#include <fpdf_formfill.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <mutex>

namespace pdf {

namespace {

// The library keeps things of its own that documents share.
std::mutex& library() {
    static auto* m = new std::mutex;
    beginLibrary();
    return *m;
}

// What's filled in on a form is drawn by its form part, which wants somebody to tell of
// changes: there are none here.
FPDF_FORMFILLINFO quiet() {
    FPDF_FORMFILLINFO f{};
    f.version = 1;
    f.FFI_Invalidate = [](FPDF_FORMFILLINFO*, FPDF_PAGE, double, double, double, double) {};
    f.FFI_SetCursor = [](FPDF_FORMFILLINFO*, int) {};
    f.FFI_SetTimer = [](FPDF_FORMFILLINFO*, int, TimerCallback) { return 0; };
    f.FFI_KillTimer = [](FPDF_FORMFILLINFO*, int) {};
    f.FFI_GetLocalTime = [](FPDF_FORMFILLINFO*) { return FPDF_SYSTEMTIME{}; };
    f.FFI_GetPage = [](FPDF_FORMFILLINFO*, FPDF_DOCUMENT, int) -> FPDF_PAGE { return nullptr; };
    f.FFI_GetRotation = [](FPDF_FORMFILLINFO*, FPDF_PAGE) { return 0; };
    f.FFI_ExecuteNamedAction = [](FPDF_FORMFILLINFO*, FPDF_BYTESTRING) {};
    return f;
}

void add(std::u16string& to, unsigned c) {
    if (c >= 0x10000) {
        to += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
        to += static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
    } else {
        to += static_cast<char16_t>(c);
    }
}

// A letter and the mark drawn over it by itself (as TeX's older fonts have it), as one; 0: no such.
char16_t withMark(char16_t mark, char16_t letter) {
    struct Marks { char16_t mark; std::u16string_view letters, made; };
    static constexpr Marks kMarks[] = {
        {u'\u00A8', u"aeiouyAEIOUY\u0131", u"\u00E4\u00EB\u00EF\u00F6\u00FC\u00FF\u00C4\u00CB\u00CF\u00D6\u00DC\u0178\u00EF"},
        {u'\u00B4', u"aeiouyAEIOUYcnszCNSZ\u0131", u"\u00E1\u00E9\u00ED\u00F3\u00FA\u00FD\u00C1\u00C9\u00CD\u00D3\u00DA\u00DD\u0107\u0144\u015B\u017A\u0106\u0143\u015A\u0179\u00ED"},
        {u'`', u"aeiouAEIOU\u0131", u"\u00E0\u00E8\u00EC\u00F2\u00F9\u00C0\u00C8\u00CC\u00D2\u00D9\u00EC"},
        {u'\u02C6', u"aeiouAEIOU\u0131", u"\u00E2\u00EA\u00EE\u00F4\u00FB\u00C2\u00CA\u00CE\u00D4\u00DB\u00EE"},
        {u'\u02DC', u"anoANO", u"\u00E3\u00F1\u00F5\u00C3\u00D1\u00D5"},
        {u'\u02C7', u"cenrszCENRSZ", u"\u010D\u011B\u0148\u0159\u0161\u017E\u010C\u011A\u0147\u0158\u0160\u017D"},
        {u'\u02DA', u"auAU", u"\u00E5\u016F\u00C5\u016E"},
        {u'\u00B8', u"csCS", u"\u00E7\u015F\u00C7\u015E"},
    };
    for (const Marks& m : kMarks)
        if (mark == m.mark || (m.mark == u'\u02C6' && mark == u'^') || (m.mark == u'\u02DC' && mark == u'~'))
            if (const size_t i = m.letters.find(letter); i != std::u16string_view::npos) return m.made[i];
    return 0;
}

void headings(FPDF_DOCUMENT doc, FPDF_BOOKMARK in, int level, std::vector<Heading>& out) {
    if (level > 12) return;
    // (One that goes round in a circle ends with the count.)
    for (FPDF_BOOKMARK b = FPDFBookmark_GetFirstChild(doc, in); b && out.size() < 20000; b = FPDFBookmark_GetNextSibling(doc, b)) {
        Heading h;
        h.level = level;
        std::u16string title(FPDFBookmark_GetTitle(b, nullptr, 0) / 2, u'\0');
        if (!title.empty()) FPDFBookmark_GetTitle(b, title.data(), title.size() * 2);
        while (!title.empty() && title.back() == u'\0') title.pop_back();
        for (char16_t& c : title)
            if (c < 32) c = u' ';
        h.title = toUtf8(title);
        FPDF_DEST to = FPDFBookmark_GetDest(doc, b);
        if (!to)
            if (const FPDF_ACTION a = FPDFBookmark_GetAction(b); a && FPDFAction_GetType(a) == PDFACTION_GOTO) to = FPDFAction_GetDest(doc, a);
        if (to) h.page = FPDFDest_GetDestPageIndex(doc, to);
        out.push_back(std::move(h));
        headings(doc, b, level + 1, out);
    }
}

// Is something filled in on it?
bool hasFields(FPDF_PAGE page) {
    for (int i = 0, n = FPDFPage_GetAnnotCount(page); i < n; ++i)
        if (const FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, i)) {
            const bool field = FPDFAnnot_GetSubtype(a) == FPDF_ANNOT_WIDGET;
            FPDFPage_CloseAnnot(a);
            if (field) return true;
        }
    return false;
}

}  // namespace

struct Document::Open {
    std::string bytes, password;   // (read as they're needed)
    FPDF_FORMFILLINFO info = quiet();
    FPDF_DOCUMENT doc = nullptr;
    FPDF_FORMHANDLE form = nullptr;
    // The page asked for last: its parts are drawn one after another.
    FPDF_PAGE page = nullptr;
    int number = -1;

    FPDF_PAGE at(int n) {
        if (n == number) return page;
        leave();
        page = FPDF_LoadPage(doc, n);
        number = n;
        if (page && form) FORM_OnAfterLoadPage(page, form);
        return page;
    }
    void leave() {
        if (page && form) FORM_OnBeforeClosePage(page, form);
        if (page) FPDF_ClosePage(page);
        page = nullptr;
        number = -1;
    }
    bool load() {
        doc = FPDF_LoadMemDocument64(bytes.data(), bytes.size(), password.c_str());
        if (!doc) return false;
        form = FPDFDOC_InitFormFillEnvironment(doc, &info);
        if (form) FPDF_SetFormFieldHighlightAlpha(form, 0);
        return true;
    }
    ~Open() {
        leave();
        if (form) FPDFDOC_ExitFormFillEnvironment(form);
        if (doc) FPDF_CloseDocument(doc);
    }
};

Document::Document() = default;
Document::~Document() {
    if (!open_) return;
    std::lock_guard lk(library());
    open_.reset();
}

Opened Document::open(const std::string& bytes, const std::string& password) {
    std::lock_guard lk(library());
    sizes_.clear();
    contents_.clear();
    open_ = std::make_unique<Open>();
    Open& o = *open_;
    o.bytes = bytes;
    o.password = password;
    if (!o.load()) {
        const bool locked = FPDF_GetLastError() == FPDF_ERR_PASSWORD;
        open_.reset();
        return locked ? Opened::Locked : Opened::NotAPdf;
    }
    for (int i = 0, n = FPDF_GetPageCount(o.doc); i < n; ++i) {
        FS_SIZEF size{};
        PageSize s{612, 792};
        if (FPDF_GetPageSizeByIndexF(o.doc, i, &size) && size.width >= 1 && size.height >= 1) s = {size.width, size.height};
        sizes_.push_back(s);
    }
    if (sizes_.empty()) { open_.reset(); return Opened::NotAPdf; }
    headings(o.doc, nullptr, 0, contents_);
    return Opened::Yes;
}

bool Document::draw(int page, int turn, double scale, int x, int y, int w, int h, Picture& out) const {
    if (!open_ || page < 0 || static_cast<size_t>(page) >= sizes_.size() || w <= 0 || h <= 0 || w > 32768 || h > 32768) return false;
    const PageSize s = turned(sizes_[static_cast<size_t>(page)], turn);
    const double wide = std::round(s.w * scale), high = std::round(s.h * scale);
    if (!(wide >= 1 && high >= 1 && wide < 1e6 && high < 1e6)) return false;
    std::lock_guard lk(library());
    const FPDF_PAGE p = open_->at(page);
    if (!p) return false;
    out.w = static_cast<uint32_t>(w);
    out.h = static_cast<uint32_t>(h);
    out.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    const FPDF_BITMAP to = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRx, out.rgba.data(), w * 4);
    if (!to) return false;
    const int flags = FPDF_ANNOT | FPDF_REVERSE_BYTE_ORDER;
    FPDF_RenderPageBitmap(to, p, -x, -y, static_cast<int>(wide), static_cast<int>(high), turn & 3, flags);
    if (open_->form) FPDF_FFLDraw(open_->form, to, p, -x, -y, static_cast<int>(wide), static_cast<int>(high), turn & 3, flags);
    FPDFBitmap_Destroy(to);
    for (size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255;
    return true;
}

PageText Document::text(int page) const {
    if (!open_ || page < 0 || static_cast<size_t>(page) >= sizes_.size()) return {};
    std::lock_guard lk(library());
    FPDF_PAGE p = open_->at(page);
    // What's filled in isn't the page's own text. In a copy it's made so, where it's drawn.
    Open copy;
    if (p && hasFields(p)) {
        copy.bytes = open_->bytes;
        copy.password = open_->password;
        if (copy.load() && copy.at(page) && FPDFPage_Flatten(copy.page, FLAT_NORMALDISPLAY) == FLATTEN_SUCCESS) {
            copy.leave();
            if (const FPDF_PAGE filled = copy.at(page)) p = filled;
        }
    }
    const FPDF_TEXTPAGE t = p ? FPDFText_LoadPage(p) : nullptr;
    if (!t) return {};
    // Its places are measured up from the page's lower left, before the page's own turning.
    FS_RECTF whole{};
    if (!FPDF_GetPageBoundingBox(p, &whole)) whole = {0, sizes_[static_cast<size_t>(page)].h, sizes_[static_cast<size_t>(page)].w, 0};
    const PageSize unturned{whole.right - whole.left, whole.top - whole.bottom};
    const int own = FPDFPage_GetRotation(p) & 3;
    std::vector<Word> words;
    Word word;
    const auto end = [&](bool space) {
        if (word.text.empty()) {
            if (space && !words.empty()) words.back().space_after = true;
            return;
        }
        word.space_after = space;
        words.push_back(std::move(word));
        word = {};
    };
    for (int i = 0, n = FPDFText_CountChars(t); i < n; ++i) {
        unsigned c = FPDFText_GetUnicode(t, i);
        if (c == 2 || FPDFText_IsHyphen(t, i) == 1) c = '-';   // (at a line's end)
        if (c == '\r' || c == '\n' || c == 0) { end(false); continue; }
        if (c <= 32 || c == 0xA0 || c == 0x3000) { end(true); continue; }
        FS_RECTF r{};
        if (!FPDFText_GetLooseCharBox(t, i, &r)) continue;
        const Box b = turnBox({r.left - whole.left, whole.top - r.top, r.right - r.left, r.top - r.bottom}, unturned, own);
        const float angle = FPDFText_GetCharAngle(t, i);
        const bool sideways = ((angle < 0 ? 0 : static_cast<int>(std::lround(angle / 1.5707963f))) + own) % 2 != 0;
        if (!word.text.empty() && sideways != word.sideways) end(false);
        word.sideways = sideways;
        // (The mark first or the letter first; in the same place, or it's a mark in its own right.)
        if (!word.text.empty() && c < 0x10000) {
            const Box& a = word.boxes.back();
            const float shared = std::min(a.right(), b.right()) - std::max(a.x, b.x);
            if (shared > 0.5f * std::min(a.w, b.w)) {
                const char16_t was = word.text.back(), now = static_cast<char16_t>(c);
                char16_t one = withMark(was, now);
                if (!one) one = withMark(now, was);
                if (one) {
                    if (withMark(was, now)) word.boxes.back() = b;   // (the letter's)
                    word.text.back() = one;
                    continue;
                }
            }
        }
        const size_t before = word.text.size();
        add(word.text, c);
        for (size_t k = before; k < word.text.size(); ++k) word.boxes.push_back(b);
    }
    end(false);
    FPDFText_ClosePage(t);
    return joinWords(words);
}

}  // namespace pdf
