#include "system_fonts.h"

#include <fontconfig/fontconfig.h>
#include <fpdf_sysfontinfo.h>
#include <fpdfview.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <sys/capsicum.h>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace {

struct Folder { std::string path; int fd; };
// (Never freed: a page may still be drawn while the app ends.)
std::vector<Folder>& folders() { static auto* f = new std::vector<Folder>; return *f; }

// The file, if it's in one of the folders; -1 if it isn't.
int openKept(const std::string& p) {
    for (const auto& f : folders())
        if (p.size() > f.path.size() + 1 && p.starts_with(f.path) && p[f.path.size()] == '/')
            if (const int fd = ::openat(f.fd, p.c_str() + f.path.size() + 1, O_RDONLY | O_CLOEXEC); fd >= 0) return fd;
    return -1;
}

void keep(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return;
    cap_rights_t rights;
    cap_rights_init(&rights, CAP_LOOKUP, CAP_READ, CAP_SEEK, CAP_FSTAT, CAP_FSTATAT, CAP_MMAP_R, CAP_FCNTL);
    if (cap_rights_limit(fd, &rights) != 0 && errno != ENOSYS) { ::close(fd); return; }
    folders().push_back({path, fd});
}

std::string readFont(const std::string& path) {
    std::string bytes;
    const int fd = openKept(path);
    if (fd < 0) return bytes;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && st.st_size > 12 && st.st_size < (256 << 20)) {
        bytes.resize(static_cast<size_t>(st.st_size));
        for (size_t at = 0; at < bytes.size();) {
            const ssize_t n = ::pread(fd, bytes.data() + at, bytes.size() - at, static_cast<off_t>(at));
            if (n <= 0) { bytes.clear(); break; }
            at += static_cast<size_t>(n);
        }
    }
    ::close(fd);
    return bytes;
}

struct Font {
    std::shared_ptr<const std::string> file;
    size_t start = 0;   // where this one of a collection's begins
    std::string family;
    int charset = FXFONT_DEFAULT_CHARSET;
};

uint32_t u32(const std::string& b, size_t at) {
    if (at + 4 > b.size()) return 0;
    const auto* p = reinterpret_cast<const uint8_t*>(b.data() + at);
    return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
}
constexpr uint32_t kCollection = 0x74746366;   // 'ttcf'

const char* languageOf(int charset) {
    switch (charset) {
    case FXFONT_SHIFTJIS_CHARSET: return "ja";
    case FXFONT_HANGEUL_CHARSET: return "ko";
    case FXFONT_GB2312_CHARSET: return "zh-cn";
    case FXFONT_CHINESEBIG5_CHARSET: return "zh-tw";
    case FXFONT_GREEK_CHARSET: return "el";
    case FXFONT_VIETNAMESE_CHARSET: return "vi";
    case FXFONT_HEBREW_CHARSET: return "he";
    case FXFONT_ARABIC_CHARSET: return "ar";
    case FXFONT_CYRILLIC_CHARSET: return "ru";
    case FXFONT_THAI_CHARSET: return "th";
    default: return nullptr;
    }
}

// The nearest there is to what's asked for.
Font* match(int weight, bool italic, int charset, int pitch, const char* face) {
    std::unique_ptr<FcPattern, void (*)(FcPattern*)> want(FcPatternCreate(), FcPatternDestroy);
    if (!want) return nullptr;
    const auto name = [&](const char* s) { FcPatternAddString(want.get(), FC_FAMILY, reinterpret_cast<const FcChar8*>(s)); };
    if (face && *face) name(face);
    name(pitch & FXFONT_FF_FIXEDPITCH ? "monospace" : pitch & FXFONT_FF_ROMAN ? "serif" : "sans-serif");
    FcPatternAddInteger(want.get(), FC_WEIGHT, FcWeightFromOpenType(weight > 0 ? weight : 400));
    FcPatternAddInteger(want.get(), FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcPatternAddBool(want.get(), FC_SCALABLE, FcTrue);
    if (const char* l = languageOf(charset)) FcPatternAddString(want.get(), FC_LANG, reinterpret_cast<const FcChar8*>(l));
    FcConfigSubstitute(nullptr, want.get(), FcMatchPattern);
    FcDefaultSubstitute(want.get());
    FcResult result = FcResultNoMatch;
    std::unique_ptr<FcPattern, void (*)(FcPattern*)> got(FcFontMatch(nullptr, want.get(), &result), FcPatternDestroy);
    FcChar8 *path = nullptr, *family = nullptr;
    int index = 0;
    if (!got || FcPatternGetString(got.get(), FC_FILE, 0, &path) != FcResultMatch) return nullptr;
    (void)FcPatternGetInteger(got.get(), FC_INDEX, 0, &index);
    (void)FcPatternGetString(got.get(), FC_FAMILY, 0, &family);
    // Kept while a font of it is in use, and the last one after that.
    static auto* files = new std::unordered_map<std::string, std::weak_ptr<const std::string>>;
    static auto* last = new std::shared_ptr<const std::string>;
    const std::string p = reinterpret_cast<const char*>(path);
    std::shared_ptr<const std::string> file = (*files)[p].lock();
    if (!file) {
        file = std::make_shared<const std::string>(readFont(p));
        if (file->empty()) return nullptr;
        (*files)[p] = file;
    }
    *last = file;
    auto f = std::make_unique<Font>();
    f->file = file;
    // (An index's upper half is a variable font's named style.)
    if (u32(*file, 0) == kCollection) f->start = u32(*file, 12 + 4 * static_cast<size_t>(std::min<uint32_t>(index & 0xFFFF, std::max(1u, u32(*file, 8)) - 1)));
    if (f->start >= file->size()) return nullptr;
    f->family = family ? reinterpret_cast<const char*>(family) : "";
    f->charset = charset;
    return f.release();
}

unsigned long give(const std::string_view from, unsigned char* to, unsigned long room) {
    if (to && room >= from.size()) std::memcpy(to, from.data(), from.size());
    return from.size();
}

FPDF_SYSFONTINFO& answers() {
    static FPDF_SYSFONTINFO f = [] {
        FPDF_SYSFONTINFO a{};
        a.version = 1;
        a.EnumFonts = [](FPDF_SYSFONTINFO*, void*) {};   // (each looked for as it's asked for)
        a.MapFont = [](FPDF_SYSFONTINFO*, int weight, FPDF_BOOL italic, int charset, int pitch, const char* face, FPDF_BOOL*) -> void* {
            return match(weight, italic != 0, charset, pitch, face);
        };
        a.GetFont = [](FPDF_SYSFONTINFO*, const char*) -> void* { return nullptr; };
        a.GetFontData = [](FPDF_SYSFONTINFO*, void* font, unsigned table, unsigned char* to, unsigned long room) -> unsigned long {
            if (!font) return 0;
            const Font& f = *static_cast<const Font*>(font);
            const std::string& b = *f.file;
            const bool collection = u32(b, 0) == kCollection;
            // The whole file of a collection; from this font on; or one of its tables.
            if (table == kCollection) return collection ? give(b, to, room) : 0;
            if (table == 0) return give(std::string_view(b).substr(f.start), to, room);
            const size_t tables = f.start + 5 < b.size() ? size_t{static_cast<uint8_t>(b[f.start + 4])} << 8 | static_cast<uint8_t>(b[f.start + 5]) : 0;
            for (size_t i = 0; i < tables; ++i) {
                const size_t at = f.start + 12 + 16 * i;
                if (at + 16 > b.size()) break;
                if (u32(b, at) != table) continue;
                const size_t from = u32(b, at + 8), size = u32(b, at + 12);
                return from <= b.size() && size <= b.size() - from ? give(std::string_view(b).substr(from, size), to, room) : 0;
            }
            return 0;
        };
        a.GetFaceName = [](FPDF_SYSFONTINFO*, void* font, char* to, unsigned long room) -> unsigned long {
            if (!font) return 0;
            const std::string& n = static_cast<const Font*>(font)->family;
            return give({n.c_str(), n.size() + 1}, reinterpret_cast<unsigned char*>(to), room);
        };
        a.GetFontCharset = [](FPDF_SYSFONTINFO*, void* font) { return font ? static_cast<const Font*>(font)->charset : FXFONT_DEFAULT_CHARSET; };
        a.DeleteFont = [](FPDF_SYSFONTINFO*, void* font) { delete static_cast<Font*>(font); };
        return a;
    }();
    return f;
}

}  // namespace

void pdf::keepSystemFonts() {
    if (!folders().empty() || !FcInit()) return;
    // What fonts there are, all of it now.
    FcConfigSetRescanInterval(nullptr, 0);
    std::set<std::string> dirs;
    if (FcStrList* list = FcConfigGetFontDirs(nullptr)) {
        while (const FcChar8* d = FcStrListNext(list)) dirs.insert(reinterpret_cast<const char*>(d));
        FcStrListDone(list);
    }
    std::string last;
    for (const auto& d : dirs) {   // (in order, so a folder comes before those in it)
        if (!last.empty() && d.starts_with(last + "/")) continue;
        const size_t before = folders().size();
        keep(d);
        if (folders().size() > before) last = d;
    }
    beginLibrary();
}

void pdf::beginLibrary() {
    static std::once_flag once;
    std::call_once(once, [] {
        FPDF_LIBRARY_CONFIG c{};
        c.version = 2;
        FPDF_InitLibraryWithConfig(&c);
        FPDF_SetSystemFontInfo(&answers());
    });
}
