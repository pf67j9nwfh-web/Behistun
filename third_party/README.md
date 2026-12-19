# Third-party code

Behistun's own code is under the MIT license (`LICENSE`). This folder holds what comes from others.

| Path | What | License |
|---|---|---|
| `gl4es/behistun.patch` | changes to gl4es (github.com/ptitSeb/gl4es, commit 8b1a3da5d2331d0f88b70be25963182d46eed857) | MIT, `gl4es/LICENSE` |
| `../bin/gl/arm64/libgl4es.dylib` | gl4es at that commit with the patch, built for arm64 by `tools/build_metal_gl.sh` | MIT, `gl4es/LICENSE` |
| `../bin/gl/arm64/libEGL.dylib`, `libGLESv2.dylib` | ANGLE, unmodified, from Electron 33.2.0 for macOS arm64 (`tools/build_metal_gl.sh` takes them from the release) | BSD 3-clause, `angle/LICENSE`; with the components it is built with in `angle/NOTICES.txt`; Electron: `angle/ELECTRON-LICENSE` |

The three libraries let ppcx run guest OpenGL on Metal where this Mac's OpenGL has no hardware renderer
(a macOS virtual machine; `translator/src/glmetal.c`). On a Mac with hardware OpenGL they are not
loaded. `bin/gl/NOTICES.txt` gathers all of the above and is installed next to them
(`/Library/Behistun/gl/NOTICES.txt`).

To rebuild: `tools/build_metal_gl.sh OUTDIR`, copy `OUTDIR/arm64/*.dylib` to `bin/gl/arm64/`, then
`tools/binstamp.sh --update gl`.
