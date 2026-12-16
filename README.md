# PDFViewer

PDF Viewer for FreeBSD-X.

All the pages below one another, or two side by side; small ones and the contents at the
side; search, selecting and copying text; files with a password. Opens a file again at the
page where you stopped.

| Key | |
|---|---|
| Ctrl+F, F3 | search, the next one |
| Ctrl+A, Ctrl+C | select all, copy |
| Ctrl+G | go to a page |
| Left, Right, Space, Page Up, Page Down | through the pages |
| Ctrl+ +, −, 0 | larger, smaller, 100% |
| Ctrl+1, Ctrl+2 | as wide as the window, the whole page |
| Ctrl+R | turn (Shift: the other way) |
| D | two pages side by side |
| Ctrl+O, Ctrl+P | open, print |
| F, Esc | full screen, leave it |

Part of **FreeBSD-X**, a GUI platform for FreeBSD. The full workspace is a
multi-repo project assembled with the [`repo`](https://gerrit.googlesource.com/git-repo)
tool:

```sh
repo init -u https://github.com/freebsd-x/manifest.git
repo sync
```

## License

Released under the MIT License — see [LICENSE](LICENSE).
