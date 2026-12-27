#pragma once
// A PDF often names fonts without bringing them (Helvetica, a Korean one). The library that
// draws it asks for those here: the font folders are opened before the sandbox, for reading
// only, and a font's file is read through them.

namespace pdf {

// Before XApplication::Run. The library begins here too: it opens /dev/urandom as it does.
void keepSystemFonts();
// If it hasn't begun yet (the tests, with no sandbox).
void beginLibrary();

}  // namespace pdf
