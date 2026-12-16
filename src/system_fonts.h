#pragma once
// A PDF often names fonts without bringing them (Helvetica, a Korean one), and the
// library that draws it then opens the system's by path, which the sandbox refuses: its
// text came out as nothing at all. So the font folders and the library's own tables are
// opened before the sandbox, for reading only, and opening a file in one of them goes
// through those.

namespace pdf {

// Before XApplication::Run.
void keepSystemFonts();

}  // namespace pdf
