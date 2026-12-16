# ImageViewer

Image Viewer for FreeBSD-X.

Opens what you pick, drop on it or open from Files; choose the folder your pictures are in
and it goes through it. It may read that folder and change nothing in it; take it back in
Settings > System > Folders Apps May Read.

Turns, flips, crops, resizes; brightness, contrast, colour, warmth; every step can be
undone. Saving makes a new file, with the photo's date, camera and colours; the original is
replaced only after asking. GIF, WebP and PNG animations move. SVG is drawn.

| Key | |
|---|---|
| Left, Right | the picture before, the next |
| Space | slideshow |
| + − 0 1 | larger, smaller, all of it, a pixel for a pixel (also a double click) |
| R, Shift+R | turn right, left |
| E, C, I | edit, crop, about the picture |
| Ctrl+Z, Ctrl+Y | undo, redo |
| Ctrl+S, Ctrl+Shift+S | replace the original (asks), save a copy |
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
