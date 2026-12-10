# The Glamorous Toolkit image

The Glamorous Toolkit image is based on the official [Glamorous Toolkit](https://github.com/feenkcom/gtoolkit) release (`v1.1.737`, `GlamorousToolkit-image-without-world.zip`, Pharo 13.1), prepared with [Sparta-Cairo](https://github.com/feenkcom/sparta) (`f265faecdefa`) and two compatibility packages from this repository (`packaging/gtoolkit/src`) so it runs cleanly on standard Pharo VMs and the WebAssembly VM while remaining compatible with native Glamorous Toolkit VMs:

- `PharoGToolkit-Web`:
  - `ByteArray class>>#primitiveCopyFrom:at:to:at:size:`: preserves `<primitive: 'primitiveCopyFromAtToAtSize'>` for `gtoolkit-vm`, and falls back to `libc` `memcpy` (`LibC>>#gtFallbackMemcpyDest:src:size:`) with full bounds and type checks on standard Pharo VMs and the WebAssembly VM.
  - `PharoGToolkitMorphicForm` + `BlMorphicFormSurfaceRenderer>>#initializeSurface:` + `BlMorphicSpaceHostMorph>>#initialize`: on a VM without `SurfacePlugin` (the WebAssembly VM), renders Bloc spaces into a pinned 32-bit `Form` (`ARGB32`) that `Sparta-Cairo` draws into via `cairo_image_surface_create_for_data` and BitBlt copies as any `Form`; native VMs with `SurfacePlugin` keep `BlExternalForm`.
  - `BlMorphicWindowHostSpace>>#cursor:` and `BlMorphicHostSpace>>#cursor:`: keep the hand position stable across `showTemporaryCursor:` and guard `nil` cursors.
  - `BlMorphicEventHandler>>#convertKeyFromEvent:`, `#handleKeyDown:`, `#handleTextInputEvent:` and `BlMorphicSpaceHostMorph>>#handleTextInputEvent:`: map Pharo 13's OSWindow `KeyboardKey` names for modifier keys (`Shift`, `Ctrl`, `Alt`, `Meta`), `PageUp`/`PageDown`, `CapsLock`, and `F1`–`F12` so all Bloc/GT shortcuts (`Shift+Arrow` selection, `Ctrl+G` InspectIt, `Ctrl+D`, `Ctrl+A`, `Shift+Enter` Spotter) work in `BlMorphicWindowHost`; preserve `Backspace` and `Delete` key-down events; and forward non-ASCII `TextInputEvent`s (Unicode typing).
  - `PharoGToolkitParagraph` + `BrTextEditorParagraphElement>>#buildParagraph`: implements the `SkiaParagraph` protocol (`layoutWithWidth:`, `paintOn:at:`, `cursorRectangleForCharacter:`, `rectanglesForChars:width:height:`, `charOffsetForPoint:`, `charOffsetForPoint:lineIndex:`, `charOffsetAbove:ifFound:ifNone:`, `charOffsetBelow:ifFound:ifNone:`, `lineEndAt:`, `lineHeightAt:`, `lineHeightForCharacter:`, `lineIndexForCharacter:`, `lineIndexForPoint:`, `lineWidthAt:`, `placeholderRectangles`) on `Sparta-Cairo` when `libSkia` is absent, including mid-word wrapping, text decorations (underline/strikethrough/overline with solid/double/dashed/dotted/wavy styles), and placeholder alignments.
  - `PharoGToolkitWeb` + `BlSpartaSkiaCanvasBuilder class>>#isSupported` + `BrGlamorousFonts class>>#initializeFontsOn:`: clears cached Sparta canvas builders on session startup so each VM selects its best supported backend (`BlSpartaSkiaCanvasBuilder` when `libSkia` is available, `BlSpartaCairoCanvasBuilder` otherwise), caches `libSkia` availability once per session, and skips Skia's `fontFace` registration on `SpartaCairoCanvas` (which resolves `Source Sans Pro` and `Source Code Pro` via `FreeTypeFontProvider`).
  - `SpartaCairoScaledFont>>#makeTextRunNoRelease:` and `SpartaCairoFreetypeFontBuilder`: UTF-8 encoding for non-ASCII `ByteString` and `WideString` runs, safe zero-length glyph arrays, and generic font family mappings (`sansSerif`, `serif`, `monospace`, `fixed`, `variable`).
  - `GtHomeMultiCardGetStartedSection>>#gtBookCard`, `GtHomeNotifications>>#availableNotifications`, and `GtHome>>#createVersionLabel`: degrade cleanly when the on-disk `'Glamorous Toolkit Book'` Lepiter database (`gt-extra`) is absent (hiding the missing book card and tour banner, and falling back to inspecting `GtImage instance` from the version button).
- `PharoGToolkit-Welcome`: opens `GtWorld` sized to fit the browser world on the first graphical start (registered after `BlBlocUIManager` so `Smalltalk isInteractive` is active), and adds **Help > Glamorous Toolkit** to the world menu.

The image also files in `VM-Plugins-Primitives-Overrides-LibGit` from the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st` so `LGitLibrary>>#initializeStructures` recomputes `LGit` structure layouts when run under `libgit2` 1.9.

The site of GitHub Actions offers it as "Pharo 13.1 (gtoolkit)" (id `gtoolkit`), and the release attaches it as `PharoGToolkit-<version>-Pharo13.1.zip`.

## In the browser

The world page starts the image as it starts any other, and `GtWorld` opens as a Morphic window (`BlMorphicWindowHost` -> `BlMorphicFormSurfaceRenderer` -> `PharoGToolkitMorphicForm` -> `SpartaCairoCanvas`).

- The WebAssembly VM's Cairo FFI symbol table (`cmake/emscripten/ffi/symbols/cairo.txt`) exports the Cairo reference-counting functions bound by `Sparta-Cairo` (`cairo_reference`, `cairo_get_reference_count`, `cairo_surface_reference`, `cairo_surface_get_reference_count`, `cairo_font_face_reference`, `cairo_font_face_get_reference_count`, `cairo_scaled_font_reference`, `cairo_scaled_font_get_reference_count`, `cairo_pattern_reference`, `cairo_pattern_get_reference_count`).
- No `libSkia`, `libGlutin`, or `SurfacePlugin` is required: all Bloc, Brick, and GToolkit elements render through `Sparta-Cairo` over the compiled-in `cairo` and `FreeType` libraries.

## Building

    sh packaging/gtoolkit/build.sh <vm-dir> GlamorousToolkit-image-without-world.zip PharoGToolkit.zip

wraps `packaging/batteries/build.sh` ([Batteries.md](Batteries.md)) with `load.st` and `smoke.st` of `packaging/gtoolkit` and image name `Pharo13.1-gtoolkit`.
If `GTOOLKIT_SPARTA` is not set, `build.sh` shallow-clones `https://github.com/feenkcom/sparta.git` at pinned commit `f265faecdefa1a325646d885e62a60f1c6250e89` into a temporary directory.

`smoke.st` checks the classes, overrides, welcome state, cursor handling, draws seven widgets (`BlElement`, `BrButton`, `BrEditor`, `GtPharoSnippetCoder`, `GtInspector`, `GtWorldElement`, and direct `SpartaCairoCanvas` drawing into `PharoGToolkitMorphicForm`), and runs unit checks on `PharoGToolkitParagraph` and `ByteArray class>>#primitiveCopyFrom:at:to:at:size:`.

## Tests

- Lane 93 (`tests/wasm/lanes/93-gtoolkit.sh`), when the build has an image of id `gtoolkit`: verifies the `cairo` and `freetype` FFI registry entries (including `Sparta-Cairo` reference-count symbols) and placeholders, runs `packaging/gtoolkit/smoke.st` in the node WebAssembly VM with `PHARO_WASM_FFI_TRACE=1` (verifying `PharoGToolkitMorphicForm needed: true` and zero FFI failures or traps), and runs `tests/wasm/gtoolkit-world-harness.mjs` on `pharo-web.js` + `display-worker.js` (first frame, FreeType fonts, auto-opened `GtWorld` painted via `Sparta-Cairo`, GT Playground, resize + 2x HiDPI, mouse-move burst, image save, and zero stderr/engine errors).
- `tests/wasm/world.spec.mjs`: when the site catalog includes `gtoolkit`, boots `world.html?fresh=gtoolkit`, verifies the `Glamorous Toolkit` window opens and paints multi-coloured content via `Sparta-Cairo` into `PharoGToolkitMorphicForm`, with no engine or display errors.

## Limitations

- Native Rust libraries bundled with desktop Glamorous Toolkit (`libSkia`, `libGlutin`, `libPixels`, `libBoxer`, `libProcess`, `libWebView`) are not present in the WebAssembly VM; features that strictly require those native libraries (such as embedded WebViews, Rust file watchers, or Skia-only SVG elements) are unavailable in the browser.
- The on-disk `gt-extra` Lepiter books (including the Glamorous Toolkit Book) are not bundled into the WebAssembly virtual filesystem; the local knowledge base, Playground, Coder, and Inspector remain available.
