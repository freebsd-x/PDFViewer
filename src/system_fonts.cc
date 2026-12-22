#include "system_fonts.h"

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <poppler/cpp/poppler-document.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <sys/capsicum.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

struct Folder { std::string path; int fd; };
// (Never freed: the library may still open a font while the app ends.)
std::vector<Folder>& folders() { static auto* f = new std::vector<Folder>; return *f; }

// The file, if it's in one of the folders; -1 if it isn't.
int openKept(const char* path) {
    if (!path || path[0] != '/') return -1;
    const std::string_view p = path;
    for (const auto& f : folders())
        if (p.size() > f.path.size() + 1 && p.starts_with(f.path) && p[f.path.size()] == '/')
            if (const int fd = ::openat(f.fd, path + f.path.size() + 1, O_RDONLY | O_CLOEXEC); fd >= 0) return fd;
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

template <typename F>
F* next(const char* name) { return reinterpret_cast<F*>(::dlsym(RTLD_NEXT, name)); }

}  // namespace

// A sanitizer's runtime has fopen and open of its own (to watch them), linked into the
// program: two of each won't link. There, only FreeType's are the program's.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(memory_sanitizer) || __has_feature(thread_sanitizer)
#define FBX_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define FBX_SANITIZED 1
#endif

// The library's calls come to these, being the program's own.
extern "C" {

#ifndef FBX_SANITIZED
FILE* fopen(const char* __restrict path, const char* __restrict mode) {
    static auto* real = next<FILE*(const char*, const char*)>("fopen");
    if (FILE* f = real(path, mode)) return f;
    if (errno != ECAPMODE || !mode || mode[0] != 'r' || std::strchr(mode, '+')) return nullptr;
    const int fd = openKept(path);
    if (fd < 0) { errno = ECAPMODE; return nullptr; }
    FILE* f = ::fdopen(fd, "r");
    if (!f) ::close(fd);
    return f;
}

int open(const char* path, int flags, ...) {
    static auto* real = next<int(const char*, int, ...)>("open");
    int mode = 0;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, int);
        va_end(args);
    }
    const int fd = real(path, flags, mode);
    if (fd >= 0 || errno != ECAPMODE || (flags & (O_ACCMODE | O_CREAT | O_TRUNC)) != O_RDONLY) return fd;
    const int kept = openKept(path);
    if (kept < 0) errno = ECAPMODE;
    return kept;
}
#endif  // FBX_SANITIZED

// (FreeType opens its files inside itself, so it's handed the whole font.)
FT_Error FT_New_Face(FT_Library library, const char* path, FT_Long index, FT_Face* face) {
    static auto* real = next<FT_Error(FT_Library, const char*, FT_Long, FT_Face*)>("FT_New_Face");
    const FT_Error failed = real(library, path, index, face);
    if (!failed) return 0;
    const int fd = openKept(path);
    if (fd < 0) return failed;
    auto* bytes = new std::string;
    struct stat st{};
    if (::fstat(fd, &st) == 0 && st.st_size > 0 && st.st_size < (256 << 20)) {
        bytes->resize(static_cast<size_t>(st.st_size));
        for (size_t at = 0; at < bytes->size();) {
            const ssize_t n = ::pread(fd, bytes->data() + at, bytes->size() - at, static_cast<off_t>(at));
            if (n <= 0) { bytes->clear(); break; }
            at += static_cast<size_t>(n);
        }
    }
    ::close(fd);
    const FT_Error e = bytes->empty() ? failed : ::FT_New_Memory_Face(library, reinterpret_cast<const FT_Byte*>(bytes->data()), static_cast<FT_Long>(bytes->size()), index, face);
    if (e) { delete bytes; return e; }
    (*face)->generic.data = bytes;
    (*face)->generic.finalizer = [](void* f) { delete static_cast<std::string*>(static_cast<FT_Face>(f)->generic.data); };
    return 0;
}

}  // extern "C"

void pdf::keepSystemFonts() {
    // What fonts there are, all of it now.
    if (FcInit()) {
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
    }
    keep("/usr/local/share/poppler");
    // The library looks for its tables when the first document is opened, and forgets
    // them with the last: so one, empty, is kept open.
    static const char kEmpty[] = "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n2 0 obj<</Type/Pages/Kids[]/Count 0>>endobj\n"
                                 "trailer<</Root 1 0 R>>\n%%EOF\n";
    // A page's text goes through the system's character sets, read from the disk the first
    // time and kept after that. Not read before the sandbox, every page's text was empty:
    // nothing was found, and nothing copied.
    (void)poppler::ustring::from_utf8("a").to_utf8();
    [[maybe_unused]] static auto* kept = poppler::document::load_from_raw_data(kEmpty, sizeof(kEmpty) - 1);
}
