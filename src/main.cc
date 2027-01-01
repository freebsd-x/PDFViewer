// PDFViewer.xapp — documents.
//
// Opens what the user picks, drops on it or opens from Files. All the pages below one
// another, or two side by side; small ones and the document's contents at the side; text
// found, marked, selected and copied; locked documents by their password; each carried on
// with where it was left. Reading and drawing are on a thread of their own (reader.h).

#include "page_view.h"
#include "system_fonts.h"
#include "shared/icons.h"

#include "shared/protocol.h"
#include "xkit/app_settings.h"
#include "xkit/application.h"
#include "xkit/translator.h"
#include "xkit/clipboard.h"
#include "xkit/file_dialog.h"
#include "xkit/list_view.h"
#include "xkit/media_file.h"
#include "xkit/overlay.h"
#include "xkit/print.h"
#include "xkit/widget.h"
#include "xkit/xbus_client.h"
#include "xkit/open_files.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <memory>
#include <string>
#include <vector>

using namespace fbx::xkit;
using namespace fbx::shared;
using Clock = std::chrono::steady_clock;
using fbx::xserver::UniqueFd;
using pdf::Fit;

namespace {

constexpr ThemeRole kBar = ThemeRole::Surface, kDim = ThemeRole::TextSecondary, kBright = ThemeRole::Text;
// Where the pages are stays grey in either theme, as paper reads best there; so do the words on it.
constexpr Color kOnPages = fbx::xkit::media::onMediaDim;
constexpr int kZooms[] = {25, 50, 75, 100, 125, 150, 200, 300, 400};

std::string nameOf(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string folderOf(const std::string& path) {
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string{} : path.substr(0, slash);
}
std::string uriToPath(std::string p) {
    if (p.starts_with("file://")) p = p.substr(7);
    while (!p.empty() && (p.back() == '\n' || p.back() == '\r' || p.back() == ' ')) p.pop_back();
    return p;
}

// The pages chosen, as pictures (nothing here can take a PDF apart): for "Save as PDF" of
// only some of them, and for a printer of a locked one. Each keeps its own size.
std::string somePages(const std::string& bytes, const std::string& password, const std::string& title, PrintRange range, std::string& error) {
    pdf::Document doc;
    if (doc.open(bytes, password) != pdf::Opened::Yes) { error = "it couldn't be read"; return {}; }
    const int pages = static_cast<int>(doc.sizes().size());
    const int first = std::max(1, range.from), last = range.from <= 0 ? pages : std::min(pages, range.to);
    if (first > last) { error = pages == 1 ? fbx::xkit::tr("it has only one page") : fbx::xkit::trf("it has only {0} pages", {std::to_string(pages)}); return {}; }
    if (last - first >= 50) { error = range.from > 0 ? "at most 50 pages can be picked out; choose All instead" : "at most 50 pages of a locked document can be printed at a time"; return {}; }
    PdfWriter out;
    for (int n = first; n <= last; ++n) {
        const pdf::PageSize s = doc.sizes()[static_cast<size_t>(n - 1)];
        const double scale = std::min(200.0 / 72, 6000.0 / std::max(s.w, s.h));     // (a poster)
        pdf::Picture p;
        if (!doc.draw(n - 1, 0, scale, 0, 0, static_cast<int>(s.w * scale), static_cast<int>(s.h * scale), p)) { error = fbx::xkit::trf("page {0} couldn't be drawn", {std::to_string(n)}); return {}; }
        out.newPage(s.w, s.h);
        out.picture(0, 0, s.w, s.h, p.rgba.data(), p.w, p.h);
    }
    return out.finish(title);
}

class App {
public:
    std::shared_ptr<Widget> build();
    void start(XBusClient& bus, const std::string& first);

private:
    // The document
    void openPicked(const std::string& dir);
    void openFd(int fd, const std::string& path);
    void opened(pdf::Reader::Result r);
    void askPassword(bool again);
    void print();

    // Where each was left
    [[nodiscard]] std::string placeName() const;
    void rememberPlace();

    // Looking
    void goTo(int page);
    void askPage();
    void setZoom(int percent);
    void setFit(Fit f);
    void zoomStep(int by);
    void turn(int by);
    void setTwo(bool on);
    void showSide(int which);           // 0 nothing, 1 small pages, 2 contents
    void markContents();
    void tellZoom();
    void tellPage();

    // Finding
    void search(const std::string& what);
    void searchMore();
    void step(int by);
    void tellHits();

    bool key(const InputMessage& m);
    void copy();
    void frame();
    void note(const std::string& text) { note_->setText(fbx::xkit::tr(text)); note_until_ = Clock::now() + std::chrono::seconds(4); XApplication::requestFrame(); XApplication::wakeIn(4100); }
    uint64_t ask(const std::string& title, const std::string& text, const std::string& hint, bool secret, const std::string& button, std::function<void(const std::string&)> done);

    XBusClient* bus_ = nullptr;
    pdf::Reader reader_{[](std::function<void()> f) { XApplication::post(std::move(f)); }};
    std::shared_ptr<pdf::Book> book_ = std::make_shared<pdf::Book>(reader_);

    OpenFilesNow open_now_;
    std::string path_, name_, password_;
    std::shared_ptr<const std::string> bytes_;
    struct Opening { std::string path, password; std::shared_ptr<const std::string> bytes; bool tried = false; } next_;
    uint64_t prompt_ = 0;                                 // the window asking for its password
    std::vector<pdf::Heading> contents_;
    std::vector<std::string> recent_;
    uint64_t opened_ = 0;
    Clock::time_point moved_{}, note_until_{}, mouse_at_{}, bar_until_{};
    bool to_remember_ = false;
    int side_ = 1;

    std::string what_;
    std::u16string query_;
    std::vector<pdf::Hit> hits_;
    std::vector<bool> searched_;
    int hit_ = -1, from_page_ = 0;

    float mouse_x_ = -1, mouse_y_ = -1;
    std::shared_ptr<pdf::PageView> view_, small_;
    std::shared_ptr<TextWidget> title_, note_, hits_label_, empty_;
    std::shared_ptr<ButtonWidget> page_button_, turn_button_, two_button_, full_button_;
    std::shared_ptr<DropdownWidget> zoom_;
    std::shared_ptr<TextInputWidget> search_;
    std::shared_ptr<FlexRow> bar_, body_, title_box_, more_box_, note_box_;
    std::shared_ptr<FlexColumn> side_box_;
    std::shared_ptr<SegmentedControlWidget> side_choice_;
    std::shared_ptr<ListViewWidget> contents_list_;
    std::shared_ptr<ScrollViewWidget> contents_scroll_;
    std::shared_ptr<FlexRow> empty_box_;
};

// ── The document ────────────────────────────────────────────────────────────────

void App::openPicked(const std::string& dir) {
    if (!bus_) return;
    XFileDialog::pickToOpen(*bus_, "Open PDF", dir, [this](XFileDialog::Picked p) {
        if (p.cancelled) return;
        if (!p.fd) return note(fbx::xkit::trf("Couldn't open that file: {0}", {p.error}));
        openFd(p.fd.get(), p.path);
    });
}

// The one that's open stays until this has proved to be a PDF.
void App::openFd(int fd, const std::string& path) {
    std::string bytes;
    if (!readAllFd(fd, bytes)) return note(fbx::xkit::trf("Couldn't read {0}", {nameOf(path)}));
    OverlayManager::instance().dismiss(std::exchange(prompt_, 0));     // (the password of the one before isn't wanted now)
    next_ = {path, "", std::make_shared<const std::string>(std::move(bytes)), false};
    reader_.open(next_.bytes, "");
}

void App::opened(pdf::Reader::Result r) {
    if (r.opened != pdf::Opened::Yes) {
        book_->askAgain();
        if (r.opened == pdf::Opened::Locked) askPassword(std::exchange(next_.tried, true));
        else note(fbx::xkit::trf("{0} isn't a readable PDF", {nameOf(next_.path)}));
        return;
    }
    rememberPlace();
    path_ = next_.path;
    name_ = nameOf(path_);
    password_ = next_.password;
    bytes_ = next_.bytes;
    next_ = {};
    ++opened_;
    to_remember_ = false;
    book_->set(std::move(r.sizes));
    contents_ = std::move(r.contents);
    view_->clearSelection();
    view_->setTurn(0);
    small_->setTurn(0);
    view_->show(0);
    AppSettings::load(placeName(), [this, mine = opened_](const std::string& v) {
        const int page = std::atoi(v.c_str());
        const size_t colon = v.find(':');
        if (mine != opened_ || page <= 0 || static_cast<size_t>(page) > book_->sizes().size()) return;
        view_->show(page - 1, colon == std::string::npos ? 0 : static_cast<float>(std::atoi(v.c_str() + colon + 1)) / 1000.0f);
        note(fbx::xkit::trf("Going on from page {0}", {std::to_string(page)}));
        XApplication::requestFrame();
    });
    std::vector<ListRow> rows;
    for (const auto& h : contents_) rows.push_back({std::string(static_cast<size_t>(h.level) * 4, ' ') + h.title, ListRow::Icon::None, h.page >= 0 ? std::to_string(h.page + 1) : ""});
    contents_list_->setRows(std::move(rows));
    title_->setText(name_);
    XApplication::setTitle(fbx::xkit::tr("PDF Viewer") + " — " + name_);
    empty_box_->setVisibility(false);
    showSide(side_);
    tellPage();
    search(what_);
    XApplication::requestFrame();
}

void App::askPassword(bool again) {
    prompt_ = ask(fbx::xkit::trf("{0} is locked", {nameOf(next_.path)}), again ? "That password doesn't open it." : "It opens with its password, which isn't kept.", "Password", true, "Open", [this](const std::string& pw) {
        if (!next_.bytes) return;
        next_.password = pw;
        reader_.open(next_.bytes, pw);
    });
}

void App::print() {
    if (!bytes_ || book_->sizes().empty()) return;
    Print::document(name_, {.pages = static_cast<int>(book_->sizes().size()), .own_pages = true},
        [bytes = bytes_, password = password_, name = name_](const Print::Job& job, std::string& error) -> std::string {
            if (password.empty() && (!job.save || job.range.from <= 0)) return *bytes;   // (a printer picks them out itself)
            return somePages(*bytes, password, name, password.empty() || job.save ? job.range : PrintRange{}, error);
        });
}

// A small window with a field in it.
uint64_t App::ask(const std::string& title, const std::string& text, const std::string& hint, bool secret, const std::string& button, std::function<void(const std::string&)> done) {
    auto id = std::make_shared<uint64_t>(0);
    auto field = std::make_shared<TextInputWidget>("");
    field->setPlaceholder(fbx::xkit::tr(hint));
    field->setPasswordMode(secret);
    field->setAutofocus(true);
    field->setFixedSize(0, 36);
    field->setPadding(8);
    field->setBorderRadius(radius::control);
    field->setBackgroundColor(ThemeRole::Background);
    field->setAccessibilityLabel(fbx::xkit::tr(hint));
    const std::weak_ptr<TextInputWidget> typed = field;
    auto go = [id, typed, done = std::move(done)] {
        const auto f = typed.lock();
        const std::string s = f ? f->text() : "";
        OverlayManager::instance().dismiss(*id);
        done(s);
    };
    field->setOnSubmit([go](const std::string&) { go(); });
    auto head = std::make_shared<TextWidget>(fbx::xkit::tr(title), textSize(TextRole::Subtitle));
    head->setColor(kBright);
    auto say = std::make_shared<TextWidget>(fbx::xkit::tr(text), textSize(TextRole::Body));
    say->setColor(kDim);
    auto no = std::make_shared<ButtonWidget>(fbx::xkit::tr("Cancel"), [id] { OverlayManager::instance().dismiss(*id); });
    auto yes = std::make_shared<ButtonWidget>(fbx::xkit::tr(button), go);
    no->setPadding(9);
    yes->setPadding(9);
    auto buttons = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{std::make_shared<Spacer>(0, 0, true), no, yes});
    buttons->setGap(8);
    auto column = std::make_shared<FlexColumn>(std::vector<std::shared_ptr<Widget>>{head, say, field, buttons});
    column->setFixedSize(380, 0);
    column->setGap(12);
    column->setPadding(18);
    column->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    column->setBackgroundColor(ThemeRole::SurfaceRaised);
    column->setRaised(true);
    column->setBorderRadius(radius::card);
    OverlaySpec o;
    o.content = column;
    o.centered = true;
    o.modal = true;
    o.escapes = true;
    return *id = OverlayManager::instance().show(std::move(o));
}

// ── Where each was left ─────────────────────────────────────────────────────────
// By its name and size, so it's found again wherever it's opened from; of the last twenty.

std::string App::placeName() const {
    uint64_t h = 14695981039346656037ull;
    for (const char c : name_ + "/" + std::to_string(bytes_ ? bytes_->size() : 0)) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return std::format("at.{:08x}", static_cast<uint32_t>(h ^ (h >> 32)));
}

void App::rememberPlace() {
    if (!bytes_ || !to_remember_) return;
    to_remember_ = false;
    const std::string key = placeName();
    const int down = static_cast<int>(view_->downPage() * 1000);
    if (view_->page() == 0 && down < 50) { AppSettings::save(key, ""); return; }
    AppSettings::save(key, std::format("{}:{}", view_->page() + 1, down));
    if (!recent_.empty() && recent_.front() == key) return;
    std::erase(recent_, key);
    recent_.insert(recent_.begin(), key);
    while (recent_.size() > 18) { AppSettings::save(recent_.back(), ""); recent_.pop_back(); }
    std::string all;
    for (const auto& k : recent_) all += (all.empty() ? "" : " ") + k.substr(3);
    AppSettings::save("recent", all);
}

// ── Looking ─────────────────────────────────────────────────────────────────────

void App::goTo(int page) {
    if (book_->sizes().empty()) return;
    view_->show(std::clamp(page, 0, static_cast<int>(book_->sizes().size()) - 1));
    XApplication::requestFrame();
}

void App::askPage() {
    if (book_->sizes().empty()) return;
    ask("Go to a Page", fbx::xkit::trf("1 to {0}", {std::to_string(book_->sizes().size())}), "Page", false, "Go", [this](const std::string& s) {
        if (const int n = std::atoi(s.c_str()); n > 0) goTo(n - 1);
    });
}

void App::tellPage() {
    const size_t n = book_->sizes().size();
    page_button_->setText(n ? std::format("{} / {}", view_->page() + 1, n) : "— / —");
    small_->setCurrent(view_->page());
    small_->reveal(view_->page());
    markContents();
    moved_ = Clock::now();
    to_remember_ = true;
    XApplication::wakeIn(1600);
}

// The heading the page in view is under.
void App::markContents() {
    size_t at = ListViewWidget::kNone;
    for (size_t i = 0; i < contents_.size(); ++i)
        if (contents_[i].page >= 0 && contents_[i].page <= view_->page() && (at == ListViewWidget::kNone || contents_[i].page > contents_[at].page)) at = i;
    if (at != contents_list_->current()) { if (at == ListViewWidget::kNone) contents_list_->setCurrent(at); else contents_list_->show(at); }
}

void App::tellZoom() {
    const int percent = static_cast<int>(std::lround(view_->zoom() / pdf::kActual * 100));
    zoom_->setSelected(view_->fit() == Fit::Width ? 0 : view_->fit() == Fit::Page ? 1 : -1);
    if (view_->fit() != Fit::None) return;
    for (size_t i = 0; i < std::size(kZooms); ++i) if (kZooms[i] == percent) zoom_->setSelected(static_cast<int>(i) + 2);
}

void App::setFit(Fit f) {
    view_->setFit(f);
    AppSettings::save("zoom", f == Fit::Width ? "width" : "page");
    tellZoom();
    XApplication::requestFrame();
}

void App::setZoom(int percent) {
    view_->setZoom(static_cast<float>(percent) / 100 * pdf::kActual);
    AppSettings::save("zoom", std::to_string(percent) + "%");
    tellZoom();
    XApplication::requestFrame();
}

void App::zoomStep(int by) {
    const float now = view_->zoom() / pdf::kActual * 100;
    int to = by > 0 ? kZooms[std::size(kZooms) - 1] : kZooms[0];
    if (by > 0) { for (const int z : kZooms) if (static_cast<float>(z) > now + 1) { to = z; break; } }
    else for (const int z : kZooms) if (static_cast<float>(z) < now - 1) to = z;
    setZoom(to);
    note(std::format("{}%", to));
}

void App::turn(int by) {
    view_->setTurn(view_->turn() + by);
    small_->setTurn(view_->turn());
    XApplication::requestFrame();
}

void App::setTwo(bool on) {
    view_->setTwo(on);
    two_button_->setText(fbx::xkit::tr(on ? "One Page" : "Two Pages"));
    AppSettings::save("two", on ? "1" : "0");
    XApplication::requestFrame();
}

void App::showSide(int which) {
    side_ = which;
    const bool shown = which != 0 && !book_->sizes().empty() && !XApplication::isFullscreen();
    if (shown != (body_->children().size() == 2)) {
        body_->clearChildren();
        if (shown) body_->addChild(side_box_);
        body_->addChild(view_);
    }
    if (!shown) return;
    side_choice_->setSelected(which - 1);
    side_box_->clearChildren();
    side_box_->addChild(side_choice_);
    if (which == 1) side_box_->addChild(small_);
    else if (!contents_.empty()) side_box_->addChild(contents_scroll_);
    else {
        auto none = std::make_shared<TextWidget>(fbx::xkit::tr("This document has no contents."), textSize(TextRole::Body));
        none->setColor(kDim);
        none->setPadding(6);
        side_box_->addChild(none);
    }
    XApplication::requestFrame();
}

// ── Finding ─────────────────────────────────────────────────────────────────────

void App::search(const std::string& what) {
    what_ = what;
    query_ = pdf::fromUtf8(what);
    hits_.clear();
    hit_ = -1;
    from_page_ = view_->page();
    searched_.assign(book_->sizes().size(), false);
    const bool any = query_.find_first_not_of(u" \t") != std::u16string::npos && !searched_.empty();
    if (!any) query_.clear();
    book_->readAll(any, from_page_);
    searchMore();
    tellHits();
}

// In the pages whose text is there by now.
void App::searchMore() {
    if (query_.empty()) return;
    const auto before = hit_ >= 0 ? std::optional(hits_[static_cast<size_t>(hit_)]) : std::nullopt;
    bool more = false;
    for (size_t p = 0; p < searched_.size() && hits_.size() < 5000; ++p) {
        if (searched_[p]) continue;
        const pdf::PageText* t = book_->text(static_cast<int>(p));
        if (!t) continue;
        searched_[p] = true;
        for (const auto& r : pdf::find(*t, query_)) { hits_.push_back({static_cast<int>(p), r}); more = true; }
    }
    if (more) {
        std::sort(hits_.begin(), hits_.end(), [](const pdf::Hit& a, const pdf::Hit& b) { return std::tie(a.page, a.at) < std::tie(b.page, b.at); });
        const auto find = [&](int page, pdf::Range at) { return static_cast<int>(std::find_if(hits_.begin(), hits_.end(), [&](const pdf::Hit& h) { return std::tie(h.page, h.at) >= std::tie(page, at); }) - hits_.begin()); };
        if (before) hit_ = find(before->page, before->at);
        else {
            // The first from the page the user was on; those before it only once there are none after.
            const int at = find(from_page_, {0, 0});
            const bool read_on = std::all_of(searched_.begin() + from_page_, searched_.end(), [](bool b) { return b; });
            const bool next = at < static_cast<int>(hits_.size()) && std::all_of(searched_.begin() + from_page_, searched_.begin() + hits_[static_cast<size_t>(at)].page, [](bool b) { return b; });
            if (next) hit_ = at;
            else if (read_on) hit_ = 0;
            if (hit_ >= 0) view_->reveal(hits_[static_cast<size_t>(hit_)]);
        }
    }
    tellHits();
}

void App::step(int by) {
    if (hits_.empty()) return;
    const int n = static_cast<int>(hits_.size());
    hit_ = ((hit_ < 0 ? (by > 0 ? -1 : 0) : hit_) + by + n) % n;
    view_->reveal(hits_[static_cast<size_t>(hit_)]);
    tellHits();
    XApplication::requestFrame();
}

void App::tellHits() {
    view_->setHits(hits_, hit_);
    const bool all = std::all_of(searched_.begin(), searched_.end(), [](bool b) { return b; });
    hits_label_->setText(query_.empty() ? "" : hits_.empty() ? fbx::xkit::tr(all ? "Not found" : "Searching…") : std::format("{} / {}{}", hit_ + 1, hits_.size(), all ? "" : "+"));
}

// ── Keys ────────────────────────────────────────────────────────────────────────

void App::copy() {
    const std::string s = view_->selectedText();
    if (s.empty() || !bus_) return;
    Clipboard::setString(*bus_, s);
    note("Copied");
}

bool App::key(const InputMessage& m) {
    if (m.type_ != InputEventType::KeyPress || m.value_b_ == 0 || !OverlayManager::instance().empty() || (m.modifiers_ & (4u | 8u))) return false;
    if (Print::isShortcut(static_cast<int>(m.type_), m.value_a_, m.value_b_, static_cast<int>(m.modifiers_))) { print(); return true; }
    std::string role;
    if (const auto f = XApplication::getFocusedElement()) role = f->getSemanticTree().role;
    // In full screen Tab brings the bar, and goes on in it. (While it's away its button isn't pressed.)
    if (XApplication::isFullscreen()) {
        const bool there = bar_->isVisible();
        if (!there && role == "Button") role.clear();
        // (Typing in the field brings it back; reading on, by the arrows and Page Down, doesn't.)
        const bool reads = m.value_a_ == 1 || m.value_a_ == 103 || m.value_a_ == 104 || m.value_a_ == 108 || m.value_a_ == 109;
        if (m.value_a_ == 15 || (there && role == "Button") || (role == "TextInput" && (there || !reads))) { bar_until_ = Clock::now() + std::chrono::seconds(4); XApplication::wakeIn(4100); }
        if (m.value_a_ == 15 && !there) {
            // (Once they're there: what's posted runs before a frame, and posted again after it.)
            XApplication::post([this, on = (m.modifiers_ & 1u) == 0] { XApplication::post([this, on] { (void)XApplication::moveFocusWithin(bar_, on); }); });
            XApplication::requestFrame();
            return true;
        }
    }
    const bool typing = role == "TextInput", shift = m.modifiers_ & 1u;
    const float page = std::max(40.0f, view_->viewHeight() - 40);
    const int k = m.value_a_;
    if (m.modifiers_ & 2u) {
        switch (k) {
        case 24: openPicked(""); return true;                                  // O
        case 33: bar_until_ = Clock::now() + std::chrono::seconds(4); XApplication::wakeIn(4100); search_->focus(); search_->selectAll(); return true;          // F
        case 34: askPage(); return true;                                       // G
        case 46: if (typing || !view_->hasSelection()) return false; copy(); return true;        // C
        case 30: if (typing) return false; view_->selectPage(view_->page()); XApplication::requestFrame(); return true;   // A
        case 13: case 78: zoomStep(1); return true;                            // + −
        case 12: case 74: zoomStep(-1); return true;
        case 11: setZoom(100); return true;                                    // 0 1 2
        case 2: setFit(Fit::Width); return true;
        case 3: setFit(Fit::Page); return true;
        case 19: turn(shift ? -1 : 1); return true;                            // R
        case 102: goTo(0); return true;
        case 107: goTo(static_cast<int>(book_->sizes().size()) - 1); return true;
        default: return false;
        }
    }
    if (k == 61) { step(shift ? -1 : 1); return true; }                        // F3
    if (k == 87) { XApplication::setFullscreen(!XApplication::isFullscreen()); return true; }   // F11
    if (k == 1) {                                                              // Esc
        if (XApplication::isFullscreen()) { XApplication::setFullscreen(false); return true; }
        if (typing) { search_->setText(""); search(""); XApplication::requestFocus(nullptr); return true; }
        if (view_->hasSelection()) { view_->clearSelection(); XApplication::requestFrame(); return true; }
        return false;
    }
    if (typing || role == "List" || role == "ListBox") return false;
    const auto scroll = [&](float y) { view_->scrollBy(0, y, true); XApplication::requestFrame(); };
    switch (k) {
    case 57: if (role == "Button") return false; scroll(shift ? -page : page); return true;   // Space
    case 109: scroll(page); return true;
    case 104: scroll(-page); return true;
    case 102: view_->scrollTo(0); XApplication::requestFrame(); return true;
    case 107: view_->scrollTo(1e9f); XApplication::requestFrame(); return true;
    case 108: scroll(80); return true;
    case 103: scroll(-80); return true;
    case 106: goTo(view_->page() + (view_->two() ? 2 : 1)); return true;
    case 105: goTo(view_->page() - (view_->two() ? 2 : 1)); return true;
    case 33: XApplication::setFullscreen(!XApplication::isFullscreen()); return true;         // F
    case 32: setTwo(!view_->two()); return true;                                              // D
    default: return false;
    }
}

void App::frame() {
    const auto now = Clock::now();
    if (to_remember_ && now - moved_ > std::chrono::milliseconds(1500)) rememberPlace();
    note_box_->setVisibility(!note_->text().empty() && now < note_until_);
    // In full screen the bar comes when the pointer is at the top.
    const bool full = XApplication::isFullscreen();
    float x = 0, y = 0;
    XApplication::cursorPosition(x, y);
    bar_->setVisibility(!full || y < (bar_->isVisible() ? 60.0f : 6.0f) || now < bar_until_);
    full_button_->setText(fbx::xkit::tr(full ? "Leave" : "Full Screen"));
    int w = 0, h = 0;
    XApplication::windowSize(w, h);
    bar_->setFixedSize(static_cast<float>(w), 44);
    body_->setFixedSize(static_cast<float>(w), static_cast<float>(full ? h : std::max(60, h - 44)));
    body_->setMargin(full ? 0 : 44, 0, 0, 0);
    note_box_->setMargin(full ? 24 : 60, 24, 0, 0);
    if (const bool room = w >= 1180; room == title_box_->children().empty()) {
        if (room) title_box_->addChild(title_); else title_box_->clearChildren();
    }
    if (const bool room = w >= 900; room == more_box_->children().empty()) {     // (Ctrl+R and D still do it)
        if (room) { more_box_->addChild(turn_button_); more_box_->addChild(two_button_); } else more_box_->clearChildren();
    }
}

// ── The window ──────────────────────────────────────────────────────────────────

std::shared_ptr<Widget> App::build() {
    const auto text = [](const std::string& s, float size, ThemeRole c) {
        auto t = std::make_shared<TextWidget>(fbx::xkit::tr(s), size);
        t->setColor(c);
        return t;
    };
    const auto button = [](const char* label, const char* name, std::function<void()> press) {
        auto b = std::make_shared<ButtonWidget>(fbx::xkit::tr(label), std::move(press));
        b->setPadding(8);
        if (name) b->setAccessibilityLabel(fbx::xkit::tr(name));   // (its symbol says nothing to a screen reader)
        return b;
    };
    view_ = std::make_shared<pdf::PageView>(book_, false);
    view_->setFlexGrow(1);
    small_ = std::make_shared<pdf::PageView>(book_, true);
    small_->setFlexGrow(1);
    view_->on_page = [this](int) { tellPage(); };
    view_->on_zoom = [this] { tellZoom(); note(std::format("{}%", std::lround(view_->zoom() / pdf::kActual * 100))); };
    small_->on_pressed = [this](int p) { goTo(p); };

    page_button_ = button("— / —", "Page. Press to go to another", [this] { askPage(); });
    std::vector<std::string> zooms{fbx::xkit::tr("Fit Width"), fbx::xkit::tr("Fit Page")};
    for (const int z : kZooms) zooms.push_back(std::to_string(z) + "%");
    zoom_ = std::make_shared<DropdownWidget>(zooms, 0, [this](int i) {
        if (i == 0) setFit(Fit::Width);
        else if (i == 1) setFit(Fit::Page);
        else if (static_cast<size_t>(i) < std::size(kZooms) + 2) setZoom(kZooms[i - 2]);
    });
    zoom_->setAccessibilityLabel(fbx::xkit::tr("Size"));
    two_button_ = button("Two Pages", nullptr, [this] { setTwo(!view_->two()); });
    full_button_ = button("Full Screen", nullptr, [] { XApplication::setFullscreen(!XApplication::isFullscreen()); });
    search_ = std::make_shared<TextInputWidget>("");
    search_->setPlaceholder(fbx::xkit::tr("Search"));
    search_->setFontSize(textSize(TextRole::Body));
    search_->setFixedSize(150, 30);
    search_->setPadding(6);
    search_->setBorderRadius(radius::control);
    search_->setBackgroundColor(ThemeRole::Background);   // a field, set into the bar
    search_->setAccessibilityLabel(fbx::xkit::tr("Search this document"));
    search_->setOnChanged([this](const std::string& s) { search(s); });
    search_->setOnSubmit([this](const std::string&) { step(1); });
    hits_label_ = text("", textSize(TextRole::Body), kDim);
    title_ = text("No document", textSize(TextRole::Body), kDim);
    title_box_ = std::make_shared<FlexRow>();

    turn_button_ = button(ICON_ROTATE_RIGHT, "Turn to the right", [this] { turn(1); });
    more_box_ = std::make_shared<FlexRow>();
    more_box_->setGap(6);

    bar_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{
        button(ICON_MENU, "Show or hide the side panel", [this] { const int to = side_ ? 0 : 1; showSide(to); AppSettings::save("side", std::to_string(to)); }),
        button("Open…", nullptr, [this] { openPicked(""); }), button("Print", nullptr, [this] { print(); }),
        button(ICON_CHEVRON_LEFT, "Previous page", [this] { goTo(view_->page() - (view_->two() ? 2 : 1)); }), page_button_,
        button(ICON_PLAY, "Next page", [this] { goTo(view_->page() + (view_->two() ? 2 : 1)); }),
        button("−", "Smaller", [this] { zoomStep(-1); }), zoom_, button("+", "Larger", [this] { zoomStep(1); }),
        more_box_, full_button_, title_box_, std::make_shared<Spacer>(0, 0, true),
        hits_label_, search_, button(ICON_CHEVRON_UP, "Previous match", [this] { step(-1); }), button(ICON_CHEVRON_DOWN, "Next match", [this] { step(1); })});
    bar_->setGap(6);
    bar_->setPadding(6);
    bar_->setCrossAxisAlignment(CrossAxisAlignment::Center);
    bar_->setBackgroundColor(kBar);
    XApplication::setTabFirst(bar_);

    side_choice_ = std::make_shared<SegmentedControlWidget>(std::vector<std::string>{fbx::xkit::tr("Pages"), fbx::xkit::tr("Contents")}, 0, [this](int i) { showSide(i + 1); AppSettings::save("side", std::to_string(i + 1)); }, 96.0f);
    contents_list_ = std::make_shared<ListViewWidget>();
    contents_list_->setPlain(true);
    contents_list_->setAccessibilityLabel(fbx::xkit::tr("Contents"));
    contents_list_->setOnOpen([this](size_t i) { if (i < contents_.size() && contents_[i].page >= 0) goTo(contents_[i].page); });
    contents_scroll_ = std::make_shared<ScrollViewWidget>(contents_list_);
    contents_scroll_->setFlexGrow(1);
    side_box_ = std::make_shared<FlexColumn>();
    side_box_->setFixedSize(212, 0);
    side_box_->setGap(8);
    side_box_->setPadding(8);
    side_box_->setCrossAxisAlignment(CrossAxisAlignment::Stretch);
    side_box_->setBackgroundColor(ThemeRole::Surface);
    body_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{view_});
    body_->setCrossAxisAlignment(CrossAxisAlignment::Stretch);

    note_ = std::make_shared<TextWidget>("", textSize(TextRole::Body));
    note_->setColor(fbx::xkit::media::onMedia);
    note_box_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{note_});
    note_box_->setPadding(10);
    note_box_->setBorderRadius(radius::control);
    note_box_->setBackgroundColor(fbx::xkit::media::scrim);
    note_box_->setKeepColors(true);
    note_box_->setVisibility(false);
    note_box_->setStackAnchor(StackAnchor::TopRight);
    empty_ = std::make_shared<TextWidget>(fbx::xkit::tr("No PDF open. Choose Open… to pick one, or drop one here."), textSize(TextRole::Subtitle));
    empty_->setColor(kOnPages);
    empty_box_ = std::make_shared<FlexRow>(std::vector<std::shared_ptr<Widget>>{empty_});
    empty_box_->setBackgroundColor(pdf::kBehindPages);   // what it's on: PageView paints that itself
    empty_box_->setKeepColors(true);
    empty_box_->setStackAnchor(StackAnchor::Center);

    XApplication::setOnShortcut([this](const InputMessage& m) { return key(m); });
    XApplication::setOnFrame([this] {
        open_now_.say({path_});
        frame();
    });
    XApplication::setOnEnding([this] { rememberPlace(); AppSettings::flush(); });
    XApplication::setOnCloseRequest([this] {
        rememberPlace();
        AppSettings::flush();
        XApplication::closeWindow();
    });
    reader_.on_opened = [this](pdf::Reader::Result r) { opened(std::move(r)); };
    reader_.on_tile = [this](const pdf::Tile& t, pdf::Picture p) { book_->add(t, std::move(p)); XApplication::requestFrame(); };
    reader_.on_text = [this](int page, std::shared_ptr<const pdf::PageText> t) { book_->add(page, std::move(t)); searchMore(); XApplication::requestFrame(); };
    return std::make_shared<StackWidget>(std::vector<std::shared_ptr<Widget>>{body_, empty_box_, note_box_, bar_});
}

void App::start(XBusClient& bus, const std::string& first) {
    bus_ = &bus;
    XApplication::setTitle(fbx::xkit::tr("PDF Viewer"));
    XApplication::setOnFullscreen([this](bool on) { showSide(side_); if (on) note("Esc leaves full screen"); });
    AppSettings::load("zoom", [this](const std::string& v) {
        if (v == "page") view_->setFit(Fit::Page);
        else if (const int z = std::atoi(v.c_str()); z > 0) view_->setZoom(static_cast<float>(z) / 100 * pdf::kActual);
        tellZoom();
    });
    AppSettings::load("two", [this](const std::string& v) { if (v == "1") setTwo(true); });
    AppSettings::load("side", [this](const std::string& v) { showSide(std::clamp(std::atoi(v.c_str()), 0, 2)); });
    AppSettings::load("recent", [this](const std::string& v) {
        for (size_t at = 0; at + 8 <= v.size(); at += 9)
            if (const std::string k = "at." + v.substr(at, 8); std::find(recent_.begin(), recent_.end(), k) == recent_.end()) recent_.push_back(k);
    });

    // A file dragged out of Files comes open. From elsewhere it's a path this sandbox can't
    // open: ask through the picker, starting in its folder.
    XApplication::setOnDrop("text/uri-list", [this](float, float, const std::string& data) {
        const std::string path = uriToPath(data);
        const auto fd = XApplication::takeDroppedFile();
        if (path.empty()) return;
        if (fd) openFd(fd.get(), path); else openPicked(folderOf(path));
    });
    // (This runs before the sandbox starts, so a path still opens.)
    if (!first.empty()) {
        const UniqueFd fd(::open(first.c_str(), O_RDONLY | O_CLOEXEC));
        if (fd) openFd(fd.get(), first);
        else note(fbx::xkit::trf("Couldn't open {0}", {nameOf(first)}));
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::string first;
    // xshell opens files with "--open <path>"; a bare path works too.
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--open") { if (i + 1 < argc) first = argv[i + 1]; break; }
        if (!a.empty() && a[0] != '-') { first = a; break; }
    }
    pdf::keepSystemFonts();
    static App app;
    auto root = app.build();
    return XApplication::Run(root, "/tmp/freebsdx.sock", /*sandboxed=*/false, /*is_shell=*/false, [first](XBusClient& bus) { app.start(bus, first); });
}
