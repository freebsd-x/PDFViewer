#include "document.h"

#include <Link.h>
#include <Outline.h>
#include <PDFDoc.h>
#include <Stream.h>
#include <poppler/cpp/poppler-document.h>
#include <poppler/cpp/poppler-page-renderer.h>
#include <poppler/cpp/poppler-page.h>

#include <optional>

namespace pdf {

namespace {

// Its contents. (Poppler's simple interface gives their names and not their pages.)
void headings(PDFDoc& doc, const std::vector<OutlineItem*>& items, int level, std::vector<Heading>& out) {
    if (level > 12) return;
    for (OutlineItem* it : items) {
        if (out.size() >= 20000) return;
        Heading h;
        h.level = level;
        std::u16string title;
        for (const Unicode c : it->getTitle()) {
            if (c < 32) title += u' ';
            else if (c >= 0x10000) { title += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10)); title += static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF)); }
            else title += static_cast<char16_t>(c);
        }
        h.title = toUtf8(title);
        if (const LinkAction* a = it->getAction(); a && a->getKind() == actionGoTo) {
            const auto* go = static_cast<const LinkGoTo*>(a);
            std::unique_ptr<LinkDest> named;
            const LinkDest* to = go->getDest();
            if (!to && go->getNamedDest()) { named = doc.findDest(go->getNamedDest()); to = named.get(); }
            if (to) h.page = (to->isPageRef() ? doc.findPage(to->getPageRef()) : to->getPageNum()) - 1;
        }
        out.push_back(std::move(h));
        it->open();
        if (it->hasKids() && it->getKids()) headings(doc, *it->getKids(), level + 1, out);
    }
}

std::vector<Heading> contentsOf(const std::string& bytes, const std::string& password) {
    std::vector<Heading> out;
    std::optional<GooString> pw;
    if (!password.empty()) pw.emplace(password);
    PDFDoc doc(std::make_unique<MemStream>(bytes.data(), 0, static_cast<Goffset>(bytes.size()), Object::null()), pw, pw);
    if (!doc.isOk()) return out;
    if (Outline* o = doc.getOutline(); o && o->getItems()) headings(doc, *o->getItems(), 0, out);
    return out;
}

}  // namespace

Document::Document() = default;
Document::~Document() = default;

Opened Document::open(const std::string& bytes, const std::string& password) {
    poppler::byte_array data(bytes.begin(), bytes.end());   // (it takes this one over)
    doc_.reset(poppler::document::load_from_data(&data, password, password));
    sizes_.clear();
    contents_.clear();
    if (!doc_) return Opened::NotAPdf;
    if (doc_->is_locked()) { doc_.reset(); return Opened::Locked; }
    for (int i = 0; i < doc_->pages(); ++i) {
        const std::unique_ptr<poppler::page> p(doc_->create_page(i));
        PageSize s{612, 792};
        if (p) {
            const poppler::rectf box = p->page_rect();
            const auto way = p->orientation();
            const bool side = way == poppler::page::landscape || way == poppler::page::seascape;
            s = {static_cast<float>(side ? box.height() : box.width()), static_cast<float>(side ? box.width() : box.height())};
            if (!(s.w >= 1 && s.h >= 1)) s = {612, 792};
        }
        sizes_.push_back(s);
    }
    if (sizes_.empty()) return Opened::NotAPdf;
    contents_ = contentsOf(bytes, password);
    return Opened::Yes;
}

bool Document::draw(int page, int turn, double scale, int x, int y, int w, int h, Picture& out) const {
    const std::unique_ptr<poppler::page> p(doc_ ? doc_->create_page(page) : nullptr);
    if (!p || w <= 0 || h <= 0) return false;
    poppler::page_renderer r;
    r.set_render_hint(poppler::page_renderer::text_antialiasing, true);
    r.set_render_hint(poppler::page_renderer::antialiasing, true);
    const poppler::image img = r.render_page(p.get(), 72 * scale, 72 * scale, x, y, w, h, static_cast<poppler::rotation_enum>(turn & 3));
    if (!img.is_valid()) return false;
    out.w = static_cast<uint32_t>(img.width());
    out.h = static_cast<uint32_t>(img.height());
    out.rgba.resize(static_cast<size_t>(out.w) * out.h * 4);
    for (uint32_t row = 0; row < out.h; ++row) {
        const auto* from = reinterpret_cast<const uint8_t*>(img.const_data()) + static_cast<size_t>(row) * static_cast<size_t>(img.bytes_per_row());
        uint8_t* to = out.rgba.data() + static_cast<size_t>(row) * out.w * 4;
        for (uint32_t i = 0; i < out.w; ++i, from += 4, to += 4) { to[0] = from[2]; to[1] = from[1]; to[2] = from[0]; to[3] = 255; }
    }
    return true;
}

PageText Document::text(int page) const {
    const std::unique_ptr<poppler::page> p(doc_ ? doc_->create_page(page) : nullptr);
    if (!p) return {};
    std::vector<Word> words;
    for (const poppler::text_box& b : p->text_list()) {
        Word w;
        const poppler::ustring t = b.text();
        w.text.assign(t.begin(), t.end());
        // (The library counts letters; one beyond the 65536 common ones is two here.)
        size_t letter = 0;
        for (size_t i = 0; i < w.text.size(); ++i) {
            const poppler::rectf c = b.char_bbox(letter);
            w.boxes.push_back({static_cast<float>(c.x()), static_cast<float>(c.y()), static_cast<float>(c.width()), static_cast<float>(c.height())});
            if (!(w.text[i] >= 0xD800 && w.text[i] < 0xDC00)) ++letter;
        }
        w.space_after = b.has_space_after();
        w.sideways = b.rotation() % 2 != 0;
        words.push_back(std::move(w));
    }
    return joinWords(words);
}

}  // namespace pdf
