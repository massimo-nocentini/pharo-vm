# Building for WebAssembly (Emscripten)

The VM can be cross-built to WebAssembly with Emscripten.
The build runs from the root of this repository, out of tree, by default in `build-wasm/`.
It builds the StackVM, the interpreter (a JIT needs executable memory), for 64-bit images, with the FFI on libffi but no threads, and runs the stock Pharo 12 image by default.
Pharo 13, 14 and 15 images run too: a site is built with one (`WASM_IMAGE_ZIP`), may offer several, which its pages let the user choose from (`WASM_EXTRA_IMAGES`), and the pages open any of them from disk; the Smalltalk of the pages works with all of them (see Pharo versions).
The site that GitHub Actions builds offers Pharo 15 (the default), 14, 13.1, the batteries image, Pharo 15 with the projects of this VM's plugins and libraries, Delimcc and the Material Symbols, its icons in gray ([Batteries.md](Batteries.md)), and the Bloc image, Pharo 15 with Bloc and Toplo, whose spaces open as windows of the world ([Bloc.md](Bloc.md)).
Two VMs are linked from the same objects:

- a command-line VM for node, with access to the host file system, environment and exit status;
- a VM for a Web Worker, which a static web site runs: the Console, a Smalltalk REPL with Stop, Save, Download, Open, which starts an image of your own, and Images, which starts another image of the site or one saved in the browser, and its Notebook tab, cells of Smalltalk, which a second VM of their own runs, and of Markdown, which the page renders.

The site also has the world page: the Morphic world of the image in a canvas, drawn through the WebDisplayPlugin.
Both VMs link the libraries that the image calls through its FFI, built from pinned archives: FreeType 2.15.0 for the fonts of the world, and cairo 1.18.6 for Athens and Roassal, by default (the versions of the native VMs, `cmake/cairo-stack/pins.txt`); and, on request, libgit2 1.4.4 for Iceberg (`WASM_LIBGIT2=ON`), and the libraries of [docs/PangoPoppler.md](PangoPoppler.md): GLib 2.90.1, HarfBuzz 15.2.0, fontconfig, Pango 1.58.2 and PangoCairo for libpangocairo.st (`WASM_PANGO=ON`), and Poppler 26.11.0 with poppler-glib for libpoppler.st (`WASM_POPPLER=ON`).

Requirements:

- Emscripten 6.0.10 (emsdk).
  The port needs that version, and was tested only with it: the web driver replaces the stream operations of Emscripten's terminal device, which belong to the internals of its file system.
  Nothing checks the version: with another one, run `make wasm-check`, whose lanes 60 and 70 drive those operations in node.
- GNU make 3.81 or later (tested with 3.81, 4.2.1, 4.3 and 4.4.1) and CMake 3.13 or later (tested with 3.13.5 and 3.28.3).
- node, which stages the site, runs the tests and serves the pages (tested with 25.2.1).
- A native C compiler: the sources are generated in a native CMake tree, `build-wasm/host`.
- python3, 3.6 or later, which makes the fast interpreter (`WASM_FAST_INTERP`): the one of Emscripten (`EMSDK_PYTHON`), whose emcc needs a python too, or `python3` of the PATH.
- Network access for the first build (files.pharo.org and GitHub, and the sites of the archives of the libraries: github.com, download.savannah.gnu.org, www.cairographics.org and download.sourceforge.net, and with `WASM_PANGO` and `WASM_POPPLER` download.gnome.org, gitlab.freedesktop.org and poppler.freedesktop.org), unless the offline settings below give its inputs.
- With `WASM_PANGO`, GNU patch, which applies the patches of `cmake/emscripten/deps/*/patches` to the archives.
- A source tree whose path holds no blank.

Engines, as Emscripten's feature matrix gives them for the default settings:

- Both VMs have a 32-bit memory with 64-bit pointers (`WASM_NODE_MEMORY64=2` and `WASM_WEB_MEMORY64=2`), and use the exnref instructions of WebAssembly exception handling, for setjmp and longjmp.
- The node VM needs node 24.15 or later.
- The web VM needs Chrome or Edge 137, Firefox 131 or Safari 18.4, or later.
  `WASM_SJLJ=wasm-legacy` builds it for engines without exnref (Chrome 95, Firefox 100, Safari 15.2).
- The pages inflate what they download with DecompressionStream (Chrome 80, Firefox 113, Safari 16.4), and say so in a browser without it, so a `wasm-legacy` build needs Chrome 95, Firefox 113 or Safari 16.4, or later.
- The pages were tested in Chromium 153 and Firefox 155.
  Safari is untested.
- The world page also needs OffscreenCanvas: Chrome 69, Firefox 105, Safari 17.

## Building

    source /path/to/emsdk/emsdk_env.sh
    make wasm                 # everything, in build-wasm/
    make wasm-check           # the node test lanes
    make wasm-serve           # serves build-wasm/web at http://localhost:8080/

`make wasm` first generates the sources of the StackVM in `build-wasm/host`.
That native tree bootstraps a VMMaker image (a Pharo 13 image and VM from files.pharo.org, into which it loads the VMMaker packages of `smalltalksrc` and their dependencies from GitHub), and is configured with SSL, UUID and the SimdUTFPlugin off, since it builds nothing but the sources (the setting `-DFEATURE_PLUGIN_SIMDUTF=OFF` is recorded in `config-host.make`, so a host tree configured before it is configured again once, by the next `make wasm`, which then generates the sources again; `cmake -DFEATURE_PLUGIN_SIMDUTF=OFF build-wasm/host` turns it off by hand in such a tree). The CairoPlugin, which needs the SimdUTFPlugin, is off there with it (its default follows `FEATURE_PLUGIN_SIMDUTF`).
The TimSortPlugin is not off there (no `HOST_PLUGIN_FLAGS` entry), though the host tree builds no plugin, only the VMMaker VM, the VMMaker image and the sources: so CMake configures an existing host tree again by itself at the next `make wasm` (`cmake/plugins.cmake` changed), and that configure includes `cmake/timsort.cmake`, which needs the archive of timsort.c (33 KB), from the `WASM_DEPS_DIR` of the host or from GitHub, for nothing the host builds; an offline host tree without it stops there, where `cmake -DFEATURE_PLUGIN_TIMSORT=OFF build-wasm/host` turns it off.
The CMarkPlugin is not off there either, for the same reason (`cmake/cmark.cmake` takes the archive of cmark-gfm, 300 KB, the same way); `cmake -DFEATURE_PLUGIN_CMARK=OFF build-wasm/host` turns it off in an offline host tree without it.
Nor is the SimdCSVPlugin (`cmake/simdcsv.cmake` takes the archive of simdcsv, 340 KB, the same way in the host tree, and none in the Emscripten one); `cmake -DFEATURE_PLUGIN_SIMDCSV=OFF build-wasm/host` turns it off there.
Nor is the PCRE2Plugin (`cmake/pcre2.cmake` takes the archive of PCRE2, 2.2 MB, the same way in the host tree, which builds neither the plugin nor PCRE2, and in the Emscripten one); `cmake -DFEATURE_PLUGIN_PCRE2=OFF build-wasm/host` turns it off there.
Later, when a `.st` file of `smalltalksrc` changes, comes or goes, `scripts/refreshVMMaker.st` reloads the tree's packages into that image, and the sources are generated again.
Then `build-wasm/cmake` is configured with `emcmake` and the initial cache `cmake/Emscripten.cache.cmake`, and built.
It is configured again when a setting or that initial cache changes, and CMake configures it again by itself when a plugin of `src/emscripten/plugins` comes or goes.
The build downloads the pinned Pharo 12 image (`Pharo12.0-SNAPSHOT.build.1599.sha.7d5f14cb47.arch.64bit.zip`, checked against its SHA256) and the pinned archives of the libraries (see The libraries), and stages `build-wasm/node` and `build-wasm/web`.

The first `make wasm` took about 2.5 minutes from a clean clone with the downloads, and about 1.5 minutes offline, on the machine the port was made on: most of that time goes to the VMMaker image, which loads its packages and generates the sources in a single process.
A new build directory with the sources generated already (`WASM_GENERATED`) and the archives of the libraries at hand (`WASM_DEPS_DIR`), with libgit2, took 54 s there, on 112 processors, with the three images of the site of GitHub Actions to prepare, and 56 s with the pinned Pharo 12.
When nothing has changed, it takes under a second.

To build offline, give the inputs that the first build would download: a VMMaker image, the Pharo VM that runs it, the image zip (from https://files.pharo.org/image/120/), and a directory holding the archives of the libraries.
With a native build of this repository in `build/` that generated its sources, on Linux, and the zip and the archives in the source tree:

    make wasm WASM_VMMAKER_IMAGE=build/build/vmmaker/image/VMMaker.image \
              WASM_VMMAKER_VM=build/build/vmmaker/vm/pharo \
              WASM_IMAGE_ZIP=Pharo12.0-SNAPSHOT.build.1599.sha.7d5f14cb47.arch.64bit.zip \
              WASM_DEPS_DIR=deps-archives

An earlier `make wasm` has the same inputs in `build-wasm/host/build/vmmaker/` and `build-wasm/downloads/`.
`WASM_GENERATED` instead takes sources generated already (see Settings).

A site has a default image, the pinned Pharo 12 or the zip of `WASM_IMAGE_ZIP`, and may offer more images, each from a local zip, which its pages then let the user choose from (see The world page): `WASM_EXTRA_IMAGES` names them as `<id>=<zip>` words.
The site of GitHub Actions is built so, with the zips of files.pharo.org under their own names (from which the pages read the build of each image):

    make wasm WASM_IMAGE_ZIP=Pharo15.0-SNAPSHOT.build.117.sha.053a562682.arch.64bit.zip WASM_IMAGE_ID=p15 \
              WASM_EXTRA_IMAGES="p13=Pharo13.0-SNAPSHOT.build.749.sha.d7c6f761d5.arch.64bit.zip p14=Pharo14.0-SNAPSHOT.build.785.sha.74f3a1b398.arch.64bit.zip batteries=PharoBatteries-Pharo15.zip bloc=PharoBloc-Pharo15.zip" \
              WASM_EXTRA_SOURCES="Pharo15.0-64bit-4e572fe.sources Pharo15.0-64bit-b85960f.sources" WASM_LIBGIT2=ON

where `PharoBatteries-Pharo15.zip` is the zip of the batteries job of the same run ([Batteries.md](Batteries.md); `packaging/batteries/build.sh` makes it locally), which the pages list as "Pharo 15 (batteries)", and `PharoBloc-Pharo15.zip` that of the Bloc job ([Bloc.md](Bloc.md); `packaging/bloc/build.sh`), "Pharo 15 (bloc)".
Each extra image is unpacked into `build-wasm/image/stock-<id>/`, prepared for the world as the default one is (into `build-wasm/image/web-<id>/`, once, and again only when its zip or OSWindow-Web changes), and staged under `web/image/<id>/`; the default image keeps the URLs it had, `web/image/Pharo.image.gz` and the like.
`WASM_EXTRA_SOURCES` stages `.sources` files that no image of the site has, under `web/image/sources/`: an image saved in a browser from an image that the site served before still finds the source of its methods there.
`WASM_GIT_PROXY` is the site's default CORS proxy of git, `https://cors.isomorphic-git.org/` unless it is given (see libgit2).

The site must be served over HTTP: browsers run no workers from `file://` URLs.
It needs no special headers (no COOP or COEP, since nothing uses SharedArrayBuffer), so any static web server will do.

## This produces

- `build-wasm/node/pharo`: the command-line VM, a shell script that runs `pharo.js` (and `pharo.wasm`) next to it with node.
  `NODE` selects the node binary, and `NODE_OPTIONS_WASM` gives it options.
  Next to it are `THIRD-PARTY-NOTICES.txt` and the empty placeholders of the libraries of the FFI (`libcairo.so.2`, and `libgit2.so.1.4.4` with libgit2, `libglib-2.0.so.0`, `libgobject-2.0.so.0`, `libpango-1.0.so.0`, `libpangocairo-1.0.so.0`, `libfontconfig.so.1` and `libpangoft2-1.0.so.0` with Pango, `libpoppler-glib.so.8` with Poppler; see The FFI), and with Pango, in `fonts/`, the fonts of Pango and Poppler with their `fonts.conf`, which the launcher gives fontconfig in `FONTCONFIG_FILE` (unless the environment gives one).
- `build-wasm/web/`: the static site.
  It holds the Console page (`index.html`), the web VM (`pharo-web.js`, the factory `createPharoVM`, and `pharo-web.wasm`), the scripts of the pages and of the workers (see The web pages), the default image, its `.changes` and its `.sources`, gzipped, in `image/`, those of each extra image in `image/<id>/`, the `WASM_EXTRA_SOURCES` in `image/sources/`, the Smalltalk scripts of the pages in `st/`, `THIRD-PARTY-NOTICES.txt`, which the pages link to, and `manifest.json`, which lists the files the worker loads and says what the build has (`ffi`, `fonts`, `git`, `gitHttp`, `gitProxyDefault`, `world`, `libraries`, `webPackage`), with the catalog of its images (`images`, `imageId`, `extraSources`; see The web pages).
  The pages load every file with the build id in its URL (`?v=<id>`), so a new build is never mixed with a cached one.
  The browser downloads about 25 MB for the image it starts, and nothing of the others: an image of about 55 MB (15.4 MB gzipped), the 43 MB `.sources` (7.6 MB gzipped), and `pharo-web.wasm`, 2.4 MB in the default build (837 KB gzipped).
- `build-wasm/web/world.html`: the world page.
  With the world (`WASM_WORLD=ON`, the default, and a native Pharo VM, `WASM_HOST_PHARO`), `web/` holds the world image, which is the stock image with the OSWindow-Web package, prepared at build time; both pages boot it.
  Without it, `web/` holds the stock image, and the world page says that the build has no world image.
- `build-wasm/image/stock/`: the unpacked stock image (as `Pharo.image` and `Pharo.changes`, with its `.sources`); `build-wasm/image/stock.stamp` records the SHA256 of the zip it came from, and its path.
- `build-wasm/image/web/`: `Pharo-web.image` and `.changes`, the world image, and `OSWindow-Web.st`, the package filed out for `web-bootstrap.st`.
- `build-wasm/image/stock-<id>/` and `build-wasm/image/web-<id>/`: the same for each extra image.
- `build-wasm/host/`: the native tree that generates the sources, in `host/generated/64/{vm,plugins}`, and its VMMaker image (in `host/build/vmmaker/image`, or in `host/vmmaker-image` for a copy of `WASM_VMMAKER_IMAGE`).
- `build-wasm/cmake/`: the CMake tree of the WebAssembly build, with the unpacked archives of the libraries in `cmake/deps/<name>` and `THIRD-PARTY-NOTICES.txt` in `cmake/wasm/`.
- `build-wasm/downloads/` and `build-wasm/tests-run/`: the downloaded image zip and archives of the libraries, and the scratch directory of `make wasm-check`.
- `build-wasm/config.make`, `build-wasm/config-host.make` and `build-wasm/.make-wasm`: the recorded settings, and the mark of a directory that `make wasm` builds in.

The workflow `.github/workflows/build.yml` makes such a site and node VM on every push, with the images of Pharo 15 (build 117, the default), 14 (build 785) and 13.1 (build 749), which it downloads from files.pharo.org and checks against their SHA256, the `.sources` of Pharo 15 builds 41 and 50 (the images of the site before), and `WASM_LIBGIT2=ON` (the command above), so they have the FFI, FreeType, cairo, libgit2 and the Notebook.
It zips them as `PharoVM-<version>-WebAssembly-bin.zip`, with `serve.mjs` and the `README.md` and `node-try.sh` of `packaging/emscripten/dist` (the README says how to use them; `node-try.sh` runs the default image), and, for a push to `pharo-12`, publishes the zip with the release of the push.
For a push to `pharo-12` it also deploys `web/` to GitHub Pages once it has checked that every file of the manifest is there and of its size.

The node VM takes the usual arguments of the VM, for example on a copy of the stock image:

    mkdir -p build-wasm/try && cp build-wasm/image/stock/* build-wasm/try/
    build-wasm/node/pharo --headless build-wasm/try/Pharo.image --no-default-preferences eval '3 + 4'
    build-wasm/node/pharo --headless build-wasm/try/Pharo.image --no-default-preferences st --quit script.st

## The Console page

`index.html` runs the REPL of `st/web-repl.st` in the image, in a Web Worker.
It has two tabs, Console and Notebook (see The Notebook), and opens the one last used.
Each line typed is evaluated, and its value printed, or the error it raised, with up to five frames.
A syntax error says where it is, as in `Error: CodeError Undeclared variable x (line 1, column 1)` (`OCCodeError` in Pharo 15).
A Warning that nothing handles is reported (as `Error: Warning ...`), and the evaluation goes on.
The REPL is also the error handler of the other processes: an error in a process that an evaluation forked is reported, and only that process ends.
Output streams as the VM writes it, and the terminal keeps the last 20000 lines.

- Enter evaluates, and Shift+Enter adds a line.
  Up and Down recall the history, which is kept in the browser's localStorage when there is one.
- Stop (Esc, or Ctrl+C with nothing selected) interrupts the evaluation, also one that has not started yet.
  When nothing could be interrupted after the first prompt (the image registered no interrupt semaphore), or when the worker says nothing for 3 s after the Stop (a primitive that runs that long never yields), the worker is replaced and the VM starts again: the changes since the last Save are lost.
- The browser keeps any number of images, the saved images, each under a name (see The saved images below).
  The page boots the one that its URL names, `?slot=<id>` of a saved image or `?fresh=<id>` of an image of the site, else the image saved or booted last, else the site's default image; once the VM is ready, the URL names the image that runs (`history.replaceState`), and so does the link to the world page.
  No other parameter of the URL is read: they only choose among the user's own images and the site's, so a link is safe to share.
- Save evaluates `Smalltalk snapshot: true andQuit: false`.
  Whenever the image is saved, by Save or by the image itself, the worker keeps the image, its `.changes` and the files of its directory in the browser's IndexedDB: in the saved image that it booted, or in a new one, named after the image ("Pharo 15"), for an image started fresh or opened; the notice then says "The image is saved in this browser as '<name>'", with Rename for a new one.
  The next visit boots it ("Started the image saved in this browser").
  The `.changes` is stored again when it changed: about 0.5 s after the VM goes idle, at the latest 5 s after it was last stored, and when the VM exits.
  When the page goes away, the worker tries to store it too, but may not have the time.
- Save as asks for a name and saves into a new saved image of that name, which the VM saves into from then on; the image it came from stays as it was saved.
- The browser asks before the page goes while a save is being stored, or when code was changed since the image was last stored.
- Download gives the image and its `.changes` as last saved.
- Images opens the Images dialog: the images of the site to start fresh, each with its build and the size of its download, and the saved images, newest first, with their Pharo version, when they were saved, their size and the files they keep, to open, rename or delete, or to open on the world page; Open a file…; what the site uses of the browser's storage, and a button that asks the browser to keep the images from its cleanup (`navigator.storage.persist()`), until it does; and Delete all.
  Choosing an image restarts the VM on it, and the Notebook offers to restart on it too.
- Open, or a drop of files on the page, starts an image of your own: a Pharo `.zip` as files.pharo.org gives them, even with the files in a directory, or an `.image` with its `.changes`, and its `.sources` when it has one of its own.
- File in, or a drop of Smalltalk `.st` files alone on the page, writes them into `/pharo` and files them in with a line of the REPL (`CodeImporter evaluateFileNamed:`), which the terminal shows, as if typed: it waits for an evaluation that runs, and Stop interrupts it as any other; a control character in a name becomes `_`.
  The page unpacks the zip in the browser, with its progress, while the VM goes on, and checks the size and CRC-32 of every entry and that the image is a 64-bit Spur image.
  It refuses anything else, and says why (no image or several, not a whole zip, a damaged or encrypted entry, a method other than deflate, a split zip, a 32-bit image), and the session goes on as it was.
  The `.changes` and the `.sources` are those of the image's base name, or else the only ones of their kind.
  The image gets its own `.sources` when it has one, else the one of its name that the site serves (see Pharo versions).
  It becomes a new saved image, named after its file, once it has started, and never replaces one: one that crashes or quits before is not kept, and Restart boots the image of before again.
  Until it is kept, the URL and Images name no saved image as the one that runs.
  The page asks first only when something was evaluated since the last save ("What you did since the last save is lost").
- Delete deletes the saved image that runs, after asking ("Delete '<name>' from this browser, and start again?"), and starts again on the saved image used last of those left, else on the site's default image; the other saved images stay.
  When the saved image itself does not start, the notice offers Delete next to Restart.
- Restart starts the VM again from the image that runs, as last saved.
  Ctrl+D on an empty line ends the session (after asking), and Ctrl+L clears the terminal.
- When two tabs run the same saved image, the last one to save wins.
  The other tab says that its image was replaced ("Another tab has replaced the image saved in this browser ('<name>')"), and stops storing its `.changes` until it saves again; tabs on different saved images never interfere.
- Settings says whether Smalltalk code may use the network, for fetch, WebSockets, git and sockets (on by default, see `docs/WebFetch.md` and `docs/WebSocket.md`): while it is on, the WebSockets of an image talk to their servers with the cookies that this browser holds for them; and, when the VM has the smart-HTTP transport of libgit2 (`WASM_LIBGIT2=ON`), holds the CORS proxy of git's requests: the site's default, none, or a proxy of your own (see libgit2).
  A note at the start says where git's requests go ("Git requests go through the proxy at <origin> (this site's default)").
- For screen readers, a live region next to the status pill says how the VM goes: loading, starting, ready, and how it ended.

While the Notebook tab shows, Esc, Ctrl+C and Ctrl+L do nothing to the Console, and a drop of files goes to the Notebook.

On a site built with the world, the Console links to the world page when the image can open it, and offers to save first when something was evaluated since the last save.
An image that cannot yet (a stock image opened from disk, or one saved with an older version of OSWindow-Web) gets the offer "Prepare for the world", which files in the OSWindow-Web package (`CodeImporter evaluateFileNamed: '/pharo/st/web-bootstrap.st'`) and saves.

## The saved images

The Console and the world page keep the images of the user in the browser's IndexedDB, in the database of the site's directory, each in a slot of `vm-storage.js` (see The web pages): its image, its `.changes`, its `.sources` when it is not one that the site serves, the files of its directory, and its name.
Both pages, and the Notebook, see the same saved images, and the Images dialog of either page lists them.

- A slot is made by the first save of an image started fresh (named after its label, "Pharo 14"), by an image opened from disk once it has started (named after its file), and by Save as (the name given); a name already taken gets " (2)", " (3)", and so on.
  Rename changes only the name; Delete removes the slot, and Delete all every slot.
  Deleting the image that runs restarts the page (Delete all says so when it is among them); an image started fresh or opened, not saved yet, goes on after Delete all, which deletes nothing of it.
- A save stores, with the image, the files of `/pharo` that are neither the image's nor the site's: Iceberg's clones in `pharo-local` with their `.git`, the package cache, the Epicea sessions, `PharoDebug.log` and anything the user wrote there, as they were when the image saved, with their directories (empty ones too), symbolic links, modes and times.
  A boot of the slot writes them back before the image starts, so a clone made before a save is there after a reload, consistent with the image's Iceberg.
  The VM's `HOME` is among them, `/pharo/home`, which the worker makes at every boot: the global `.gitconfig` (see libgit2) and anything else the image keeps in its home are kept with the image, in each slot its own; a fresh image, an opened one and a slot saved before there was a home start with an empty one.
  (A slot saved before, whose files have a file or a link named `home` there, keeps it, and its VM the `HOME` of Emscripten, `/home/web_user`, which no save keeps.)
  At most 256 MiB and 50000 files are kept: beyond that, the save keeps the image but not its files, the slot keeps the files it had, and the notice says that the clones made since its last save would be lost on a reload.
  So does a save whose files the browser has no room for (they are written in the transaction of the image): the image is then saved again without them, so that the files never cost the image.
- Each slot records which Pharo it is, from the name of its `.sources` (or, for a slot saved before there were several, from the bytes of the image, at its next boot: until then the list says "Pharo ?"), where it came from (a fresh image of the site, an opened file, a Save as), when it was made and saved, and its sizes.
- The image saved before there were several (one per browser and site directory) is the slot `main`, as it was, named "Saved image": nothing is moved or copied, and the database keeps its version.
  No new slot is ever `main`: a page of the build of before, still open in a tab, saves into `main` without looking, and would overwrite an image made there since.
- A saved image takes about 60 MB, more with its clones, uncompressed.
  The Images dialog says what the site uses of the browser's storage, and offers to ask the browser to keep it from its cleanup; a save that exceeds the quota keeps nothing and says so ("Saved, but ...").

## The Notebook

The Notebook tab of the Console page holds cells of Smalltalk, which a second VM evaluates one at a time, and of Markdown, which the page renders (`notebook-lib.js`); the VM is the kernel, `st/web-notebook.st`, in a worker of its own, driven by `nb-kernel.js`.
The first visit to the tab starts it.
It boots the image of the Console, at each start of the kernel: the saved image that the Console runs, read-only, with its files, or the image of the site that it runs fresh, and never saves: a snapshot in a cell ends ok and leaves the saved image as it was.
When the Console saves, deletes or replaces its image, or starts another one, a notice offers to Restart the kernel on it.
Its git proxy and its network are the Console's, and follow Settings.
In a page opened from `file://`, or in a browser without the memory of the build, the tab starts no worker and says why.

- A code cell is parsed whole before anything runs: a syntax error runs nothing, and says its line and column.
  Then its statements are compiled and run one at a time, as one DoIt, so that a class can be defined and used in the same cell.
  The value of the last statement is shown, as its printString (cut at 64 K characters, and shown 30 lines high until it is opened); `^` ends the cell with its value.
- A variable that a cell assigns, and nobody declared, is a variable of the notebook (a WorkspaceVariable), which the next cells see; the temporaries of a cell are its own.
  `Notebook variables` answers their names, and `Notebook forgetVariables` forgets them.
- An error says its text, the statement, line and column of the cell, and the chain of frames, outermost first; `Notebook lastError` answers it.
- Shift+Enter runs a cell and selects the next one, Ctrl+Enter runs it in place, and Alt+Enter runs it and inserts a cell below.
  Esc is command mode, where `?` lists every shortcut: a and b insert a cell, d d deletes it (z undoes it), m and y make it text or code, Alt+Up and Down move it, o hides its output, i i interrupts and 0 0 restarts the kernel.
  Cells run in their order of request, each once the cell before is done, and their counts say in which order they ran.
- Run all runs every code cell from the top, and stops at the first one that does not end ok: an error, a syntax error or a Stop cancels the cells queued after it (a cell whose process terminates itself does not).
  The example notebook (More, Load example), 14 cells, stops at its error on purpose.

The class `Notebook` shows rich output in the cell of the process that calls it:

- `Notebook show: anObject` shows a display, a String as text, a Form, a Morph, a Roassal canvas or shape, or an AthensCairoSurface as an image, and anything else as its printString; `show:id:` replaces a display shown with the same id in the same cell, as a progress bar does.
- `Notebook text:`, `html:`, `svg:`, `markdown:`, `table:` and `table:header:` make displays; a table's Strings, numbers and Characters are escaped.
- `Notebook cairo: [ :canvas | ... ]` gives the block a new Roassal canvas to fill, and makes an SVG display of it, which cairo's SVG surface draws (`AthensCairoSVGSurface`, with `RSAthensRenderer`): the shapes fitted as `image:` fits them, on the canvas's color, and the labels as the paths of their glyphs, so it looks as the image draws it, without the page's fonts; the block may answer another canvas to draw instead, or a shape to add.
  It is vector output, and small: a tree of 15 nodes with labels is 26 KB of SVG, drawn in about 0.25 s.
- `Notebook image:` makes the display of what an object looks like, as the raw pixels of a Form, which the page turns into a PNG (the VM has no ZipPlugin to encode one); `Notebook png:` takes the bytes of a PNG.
- `Notebook clearOutput` clears the output of the cell so far.
- A cell whose value is a Form, a Morph, a Roassal canvas or shape, or an Athens cairo surface shows it as an image.

Output goes to the cell that produced it:

- What a cell writes on the Transcript, stdout and stderr lies between its start and its end: the kernel flushes them before each of its events, which are JSON lines on an Emscripten character device of their own, `/dev/nbevents`, with binary attachments.
- What a process that an earlier cell forked shows on the Transcript, or displays, goes to that cell, while it shows that run; an error that nothing handles in such a process is reported to that cell, and the process is terminated.
- While a cell runs, its output keeps the first and the last 512 KB of its streams and its first and last 500 outputs, with a note of what was left out; a display over 4 MB comes with its size only, and an image has at most 16 MiB of pixel data (4 Mi pixels of 32 bits) and 16384 pixels a side.

Stop (the button, i i, or Ctrl+C with nothing selected anywhere on the tab) signals the semaphore that the kernel registered with the WebHostPlugin: the cell that runs is terminated, and its ensure: blocks run, or the cell about to start does not run; the cells queued after it are cancelled.
A Stop that comes while no cell runs does nothing.
After a Stop, the page's watchdog gives the cell 3 s to end, more while it writes output, up to 10 s; after that the worker is terminated, the cell ends "killed", and a fresh kernel starts, without the variables.
Stop ends neither the processes that cells forked nor the system's: More, Stop background processes, terminates those that cells forked at the priority of the cells or below, but not the processes of the system that a cell made start (the Morphic UI process, the event loops of the drivers).
Restart starts a new kernel: the counts start at 1 again, and what ran before is marked stale; More, Restart & run all, then runs every cell.
More also has Add text cell, Clear all outputs (of the cells not running or queued), New notebook (which asks before it replaces one that has content), and Theme, which goes from the system's to light and dark, for the whole page, as the Console's button does.

The notebook is saved in this browser's localStorage, 0.6 s after a change and when the page is hidden or goes, under a key of the site's directory (`pharo-wasm.notebook:<dir>`), with the outputs of each cell capped at 64 KB (and without outputs when the whole would pass 2 MB); Ctrl+S saves at once.
When another tab of the site saves its notebook, a notice offers "Load theirs" or "Keep mine".
More, Export, gives it as `.st` (the chunk format that a fileIn reads, each cell a chunk marked by a `"%%"` comment, a Markdown cell's text in the comment), as `.json` (with the outputs) or as `.html` (below); Import takes a `.st` or a `.json` of at most 5 MB, 5000 cells and 1000 outputs per cell, and asks before it replaces a notebook that has content.
A `.st` file of another kind is read as Pharo's chunk reader reads it: its DoIts are the cells, and its method definitions and class comments are left out, with a warning.
More, Upload files, or a drop of files on the tab, writes them into the kernel's `/pharo`, now and into every new kernel of the page (the page keeps them in its memory, not across a reload): `'name.st' asFileReference fileIn` then files one in.
File in, on the toolbar, or a drop on the tab, uploads the files the same way and files the `.st` ones in at once: the kernel's `{"op":"file-in"}` request, which runs as a cell does, in a process of its own (Stop interrupts it, and a cell run meanwhile waits for it), and answers a `filed-in` event with the error, if any; the toast says what was filed in and what was only uploaded.

The page never inserts markup as given.
The HTML and SVG of `html:` and `svg:`, and those of imported notebooks, are parsed inertly (DOMParser) and rebuilt element by element from an allowlist: the ids and the `url(#...)` references are rewritten, the styles filtered, links kept only to http, https, mailto and the fragments, images only as data: URLs of PNG, JPEG, GIF or WebP, filters charged against a budget of their painting cost, HTML elements inside SVG dropped, and markup nested deeper than the browsers' parsers take in linear time refused.
Markdown, of the text cells and of `markdown:`, is built from elements and text nodes by a renderer of the page in time linear in its source.
The Content-Security-Policy of `index.html` is a second line of defence behind them: `default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self'; worker-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; frame-src 'none'`.
The kernel is not a sandbox: a cell can call it and write events of its own, which the page checks like any other.

Code cells are colored as they are typed, by the highlighter of `notebook-st.js`, which reads as Pharo's scanner does, in linear time, on any text, unterminated too.
Its kinds are comment, string, character, number (radixes, exponents, scaled decimals), quote (symbols, and literal and byte arrays and what is inside them), constant (`nil`, `true`, `false`), special (`self`, `super`, `thisContext`, `^`, `:=`), keyword, paren (brackets, period, cascade, the bars of temporaries, the `<>` of pragmas) and global:

| Kind | Light | Dark |
|---|---|---|
| comment | `#565d66` | `#9aa3ae` |
| string, character | `#336316` | `#a8cc7a` |
| number | `#962a5a` | `#f28db2` |
| quote | `#255e86` | `#82b8e8` |
| constant | `#7239ad` | `#c4a5ff` |
| special | `#984208` | `#f5a524` |
| keyword | `#0b645c` | `#5ccfbf` |
| paren | `#49515a` | `#a3abb5` |
| global | `#3445b4` | `#a3adff` |

Each color has a contrast of at least 4.5:1 on the editor, on the selection tint and on the line of an error: the lowest measured is 4.79:1, of a comment on the line of an error in the light theme.
The highlighter agrees with the image's own scanner on every token of every method of the images: 3,675,607 tokens of 138,191 methods on Pharo 12 (RBScanner), and 3,698,571 of 140,181 on Pharo 15 (OCScanner), in about 2 s each; lane 61 checks 5000 methods by default (`NB_SCAN_METHODS`).
The colors are an inert overlay behind the editor's textarea, in its box and font, painted when a cell comes near the visible part of the notebook and repainted line by line on an edit, for cells of up to 32 KB; an input method composes in the textarea.
Markdown cells are not colored, but their fenced code is when the fence names no language, or `st`, `smalltalk` or `pharo`, up to 32 KB per render.
A cell of 32 KB (885 lines) painted first in 32 ms (Chromium) and 37 ms (Firefox), and an edit repainted it in 16 ms and 13 ms on average; the slowest of the adversarial 500 KB inputs of the spec took 157 ms and 139 ms.

More, Export .html, downloads one page of what the notebook shows: the Markdown cells rendered (also those being edited, their Smalltalk fences colored), the code cells with their count, status bar and colored source (also cells not yet scrolled into view, up to 32 KB a cell and 1 MB in all, the rest plain), and their outputs as shown, without buttons: streams, values in full, errors with their bar and call history, displays and images as data: URLs, and hidden outputs in a closed `<details>`.
Its title is the first heading, else the notebook's.
It has no script and loads nothing: its Content-Security-Policy allows inline style and data: images and fonts only.
It is built in a document of its own from trees that the page already trusts, serialized and read back before it is saved: an output whose markup would parse into another tree is left out with a note.
It follows the light or dark preference, prints light, and fits 320 px.
The example notebook, run, exported in 146 ms (Chromium) and 199 ms (Firefox) to 28 KB; 40 cells of 31 KB each, 1.2 MB of sources, in 1.8 s and 1.9 s to 10 MB.

The kernel costs a second VM: on the machine the port was made on it was ready 1.9 s (Chromium) and 2.0 s (Firefox) after the first visit to the tab, about 0.9 s after the Console's prompt (1.0 s and 1.1 s after the page was opened); it reads 19.8 MB of the site's 42.8 MB `.sources` at every boot, which the REPL does not.
In node, the kernel booted in 1.9 s against 0.8 s for the REPL on Pharo 12, and in 2.2 s against 1.0 s on Pharo 15 (27.7 MB of its 46.1 MB `.sources` read).
Its worker has a linear memory of its own, as large as the Console's: 675 MiB once Pharo 12 has booted, 683 MiB for Pharo 15.
It fetches the `.sources` once per boot, and the image only when the Console runs no saved image.

## The world page

`world.html` boots an image with `--interactive`, and the world draws itself in the canvas.
The image is the one its URL names (`?slot=<id>` of a saved image, `?fresh=<id>` of an image of the site, as in the Console), else the image saved or booted last, else the default image of the world page (`WASM_WORLD_DEFAULT`: the batteries image on the site of CI; the Console's default is the site's).
On a first visit (nothing saved in this browser) to a site of several images, no VM starts: the Images dialog opens as the launcher, "Choose a Pharo image", with a button for each image of the site, its build and the size of its download, and the default one has the focus, so that Enter starts it; Escape does not close it.
A site of one image starts it at once, as before.
The canvas follows the size of the page, and the world has its size in CSS pixels.
On a high-density display the world draws in device pixels: the page reports the canvas in device pixels too, from which Pharo's world renderer takes `devicePixelRatio` for its `canvasScaleFactor`, as the desktop VMs do on a Retina display, and draws a Form that much larger, which the page shows one pixel per device pixel; it follows the ratio when the window moves to another screen, or with the zoom of the page.
The world's text is drawn with FreeType, in the stock fonts of the image (Source Sans Pro and Source Code Pro): text beyond Latin-1, emphasis such as the strike-out of deprecated classes, and exact font sizes are drawn as natively.
With cairo, Athens draws too: Roassal, the Canvas view of the Inspector, Epicea's Code Changes (whose graph Hiedra draws) and the color picker of the Settings.

- The mouse buttons, the wheel and the keyboard reach the world as the events of a desktop window would (numbered as SDL2, the driver of the desktop VMs, numbers them).
  Text typed with Shift, Option (macOS) or AltGr is text.
  On macOS Cmd is sent as Ctrl, Pharo's shortcut key.
  On Windows, Ctrl+Alt types the AltGr character of the key, when the key has one; elsewhere, Ctrl+Alt is a shortcut.
- What the world copies (Ctrl/Cmd+C or X) goes to the system clipboard, and Ctrl/Cmd+V pastes the system clipboard, through the browser's paste event.
  When the browser refuses a copy to the system clipboard, Ctrl/Cmd+V pastes the world's own copy instead, until the page loses the focus to another window or something else on the page is copied.
- The browser keeps some keys for itself, such as Ctrl/Cmd+W, T and N.
  Pharo's Ctrl+O, Ctrl+W would close the tab, so the page asks before it goes while the world has taken input since the last save.
- F6 (or Shift+F6) moves the keyboard from the world to the toolbar, and Tab goes back into the world.
- Stop (or Alt+. in the world) interrupts the busy process and opens a debugger on it.
  That is the UI process whenever it is ready to run, so that a loop evaluated in a Playground is interrupted even when another process of its priority is ready too: UserInterruptHandler alone may pick that one, and then no debugger opens, since the busy UI process would draw it.
  When the worker then says nothing for 3 s, it is replaced, as in the Console.
- Save asks the image to save itself, and the worker keeps it as the Console does, with the files of its directory (Iceberg's clones): the next visit, here or in the Console, boots it.
  Save as asks for a name, and saves into a new saved image of that name.
  Download gives the image and its `.changes`.
- Images, as in the Console: start an image of the site fresh, or a saved one, rename or delete one, or open it in the Console; the page asks first when the world has input that is not saved.
  Deleting the saved image that runs starts the saved image used last of those left, else the default image of the page (the launcher, on a site of several images).
- The canvas shows one OSWindow at a time: the newest one that has an event handler, such as the window of the Emergency Debugger of Pharo 12, takes the canvas and the input, and the world comes back when it closes.
- The status pill says Busy while the VM has not slept for a second, or while it does not answer at all (a long primitive).
- Open, or a drop of files on the page, starts an image of your own, as in the Console, after asking when the world has input that is not saved ("Open <name> as a new image?"); it becomes a new saved image once it has started.
- File in, or a drop of `.st` files alone, writes them into `/pharo`, lists their paths in a file of its own (`/pharo/.web-file-in-<n>`), and sends the world a file-in request (type 12, OSWindow-Web 9): `OSWebDriver>>#fileInPending` takes every list at once, on its event loop, then files the paths in on a process of its own, whose errors open in the world.
  An image without the OSWindow-Web package, a stock image say, or with an older version of it (the site has version 8), is prepared first: the worker boots it with the REPL, files in the package and saves, the pill says Preparing meanwhile, and then the world boots from the saved image.
  The stock image of the build was unpacked, prepared and painted in 4.3 s (Chromium) and 5.0 s (Firefox) after it was chosen.
- The Console button opens the Console page, on the image that runs.
  When the world has not drawn 30 s after the VM started, or the VM ended before it drew, the notice points to the Console, which can run the image or delete it.
- Settings, as in the Console: whether Smalltalk code may use the network and, when the VM has the smart-HTTP transport of libgit2, the git proxy (see libgit2), which this browser keeps for every page.
  The first git request of a VM through the site's public default says once that the proxy sees what is cloned, and a request that failed says why; both notices have a Settings button.

The first frame came 1.4 s (Chromium) to 2.0 s (Firefox) after the page was first opened on localhost, nothing cached, and a key took 40 to 57 ms (median) to reach the canvas.

## Other targets

`make wasm-check-browser` runs the Playwright specs of the pages (see Tests).
Without Playwright (`PLAYWRIGHT_MODULE`, or a `playwright` package that node finds from `tests/wasm/lib`) it fails, and says so.
It skips, and says why, `tests/wasm/world.spec.mjs` on a build without the world image, `ffi.spec.mjs` without the FFI, `git.spec.mjs` without libgit2, and `pango.spec.mjs` without Pango or an image of the site with its bindings: `web/manifest.json` says what the build has.
`make wasm-clean` removes the WebAssembly build (`build-wasm/cmake`, `node`, `web` and `tests-run`), and keeps the generated sources, the images and the downloads, the image zip and the archives of the libraries.
`make wasm-distclean` also removes `build-wasm/host`, `build-wasm/image` and the recorded settings, and, with `WASM_CLEAN_DOWNLOADS=1`, `build-wasm/downloads`.

GNU make reads `GNUmakefile` before `Makefile`.
In an in-source CMake build, the default goal and every goal that `GNUmakefile` does not define go to that build's `Makefile`, as before.

The WebAssembly tree can also be configured with CMake alone, from sources generated already:

    emcmake cmake -C cmake/Emscripten.cache.cmake -S . -B build-wasm-cmake -DGENERATED_SOURCE_DIR=$PWD/build-wasm/host
    cmake --build build-wasm-cmake

It stages `node/` and `web/` in its build directory, or in `WASM_STAGE_DIR`, and downloads the archives of the libraries into `downloads/` there.
Its cache variables are the settings `WASM_SJLJ`, `WASM_WEB_MEMORY64`, `WASM_NODE_MEMORY64`, `WASM_FAST_INTERP`, `WASM_TUNE`, `WASM_STACK_SIZE`, `WASM_INITIAL_MEMORY`, `WASM_MAXIMUM_MEMORY`, `WASM_OLD_SPACE_BASE`, `WASM_SLICE_MS`, `WASM_WORLD`, `WASM_FFI`, `WASM_FREETYPE`, `WASM_CAIRO`, `WASM_CAIRO_PDF`, `WASM_LIBGIT2`, `WASM_LIBGIT2_HTTP`, `WASM_IMAGE_ZIP`, `WASM_IMAGE_ID`, `WASM_EXTRA_IMAGES` and `WASM_EXTRA_SOURCES` (CMake lists there, separated by `;`, of absolute paths), `WASM_GIT_PROXY`, `WASM_DEPS_DIR` and `WASM_HOST_PHARO` below, `CMAKE_BUILD_TYPE` (`Debug` for `WASM_DEBUG=1`), `WASM_STAGE_DIR`, `NODE_JS_EXECUTABLE`, the node that stages `web/`, and `PHARO_WASM_PYTHON3`, the python3 that makes the fast interpreter (by default `EMSDK_PYTHON`, or the `python3` of the PATH, at each configure).
`WASM_HOST_PHARO` has no default there, so the world image is prepared only when it is given.
Two more are options for developers of the FFI, which `make wasm` does not give: `WASM_FFI_LIBC_ALL=ON` lists every function of the C library in the registry, not only those the images call (about 100 KB more of gzipped wasm), and `WASM_FFI_TEST_LIBRARY=ON` links the library of the FFI tests into the web VM too, as it always is into the node VM.

## Settings

Settings are given on the `make` command line and recorded in the build directory, in `config.make` (and the two VMMaker settings in `config-host.make`): changing one configures the build again, and repeating it changes nothing.
They are recorded, not remembered: every `make wasm...` command for a build directory must repeat them, since a setting left out goes back to its default.
To keep two builds, give each its own `WASM_BUILDDIR`:

    make wasm WASM_BUILDDIR=build-wasm-debug WASM_DEBUG=1

- `WASM_BUILDDIR`: the build directory (default `build-wasm`; not recorded).
  It must be one path, not empty, and neither it nor what its symbolic links resolve to may contain a blank or any of ``' " ` \ $ ; & | < > ( ) { } [ ] * ? % : #``; a relative one is taken from the current directory, whose path must then hold no blank either.
  It must not be `/`, `$HOME`, the source tree, a directory holding it, or a directory holding a `CMakeLists.txt` or a `.git`.
  And it must be new or empty, or marked by an earlier `make wasm` (with `.make-wasm`, or the `config.make` of an older version), or a `build-wasm*` directory of the source tree, where the inputs of an offline build can be put first.
  An empty `WASM_BUILDDIR=`, as an unset shell variable gives, is refused rather than taken for the default: leave the setting out instead.
- `WASM_DEBUG`: `1` for a Debug build (default `0`): `-O0 -g`, the C asserts of the VM, Emscripten's `-sASSERTIONS=2`, and a checked stack (`-sSTACK_OVERFLOW_CHECK=2`).
  The libraries keep their optimisation, with `-g`.
  The VM is many times slower with its asserts, so the time limits of the lanes fail by design (see Troubleshooting).
- `WASM_SJLJ`: how the VM's setjmp and longjmp are compiled (default `wasm`).
  `wasm` uses WebAssembly exception handling with exnref, `wasm-legacy` its legacy instructions (try, delegate and rethrow, for engines without exnref; Firefox logs them as deprecated), and `emscripten` calls out to JavaScript.
  The libraries are compiled in the same mode, since every object of a link must share it.
- `WASM_WEB_MEMORY64`, `WASM_NODE_MEMORY64`: the memories of the web VM and of the node VM (default `2`).
  `2` is a 32-bit memory with 64-bit pointers: the web VM is 15 to 18% faster with it, even with the generated interpreter, the fast interpreter has 32-bit addresses with it, and the web VM runs in engines without memory64.
  `1` is memory64, where a stray pointer traps rather than wrapping around into the memory, and the Console says so in a browser without it.
  A 32-bit memory holds at most 4 GB, whatever `WASM_MAXIMUM_MEMORY` says.
- `WASM_FAST_INTERP`: `ON` (the default) builds the fast interpreter of `src/emscripten/fastinterp`, `OFF` the generated one alone (see Faster interpreters).
- `WASM_TUNE`: `NARROW` (the default) computes the addresses of the linked modules that have a 32-bit memory in 32 bits, `OFF` leaves them as they are (see Faster interpreters); a Debug build is never tuned.
- `WASM_STACK_SIZE`: the C stack (default `8MB`); FreeType's autofitter needs more than Emscripten's default of 64 KB.
- `WASM_INITIAL_MEMORY`, `WASM_MAXIMUM_MEMORY`: the linear memory, its initial size (default `32MB`) and its maximum (default `4GB`); it grows between them.
- `WASM_OLD_SPACE_BASE`: where old space begins (default `0x20000000`, 512 MiB), a power of two above new space.
  Old space stays below twice that address, so it can grow to that size, 512 MiB by default, and twice it must fit in `WASM_MAXIMUM_MEMORY`: at most `0x40000000` (1 GiB) with the default, since the last page of a 32-bit memory of 4 GB is not given out, or `0x80000000` with `WASM_NODE_MEMORY64=1`, where the FFI does not work at addresses over 2 GiB.
  Past that window an allocation fails with an `OutOfMemory`, and an image that does not fit in it does not start.
  The environment variable `PHARO_WASM_OLD_SPACE_BASE` overrides it when the VM starts, for example `0x40000000` for 1 GiB.
  Changing the setting recompiles the VM core.
- `WASM_SLICE_MS`: the length of a slice of the VM in milliseconds (default `20`); `PHARO_WASM_SLICE_MS` overrides it when the VM starts.
- `WASM_WORLD`: `ON` (the default) prepares the world image with `WASM_HOST_PHARO`, on a build that has the world, and stages it in `web/`; `OFF` stages the stock image.
- `WASM_FFI`: `ON` (the default) builds the FFI, libffi and the registry of the libraries; `OFF` builds the VMs without any of them, on the image's NullFFIBackend, and so without any library.
- `WASM_FREETYPE`: `ON` (the default) builds FreeType, and the world image keeps the FreeType fonts of the image; `OFF` gives the world image bitmap fonts instead.
- `WASM_CAIRO`: `AUTO` (the default) builds cairo when FreeType is built, `ON` stops the configuration without FreeType, and `OFF` leaves it out.
- `WASM_CAIRO_PDF`: `ON` adds the PDF, PostScript and script surfaces of cairo, for AthensCairoPDFSurface (default `OFF`): 68 KB more of gzipped wasm, and cairo's configuration with zlib.
- `WASM_LIBGIT2`: `ON` builds libgit2, for Iceberg (default `OFF`): 258.6 KiB more of gzipped wasm.
- `WASM_LIBGIT2_HTTP`: with libgit2, `ON` (the default) gives it the smart-HTTP transport of `src/emscripten/gitSupport.c`; `OFF` leaves libgit2 with local repositories only.
- `WASM_PANGO`: `ON` builds GLib, GObject, GIO, FriBidi, HarfBuzz, expat, fontconfig, Pango, pangoft2 and PangoCairo, for libpangocairo.st, and builds cairo with fontconfig (default `OFF`; needs cairo): 0.9 MB more of gzipped wasm in each VM (2.4 MB raw in the web VM, 2.5 MB in the node VM), and, in the web VM, the fonts, 1.3 MB more gzipped (2.5 MB raw); see The libraries.
- `WASM_POPPLER`: `ON` builds libjpeg-turbo, Poppler and poppler-glib, for libpoppler.st, and turns on cairo's PDF surface (default `OFF`; needs `WASM_PANGO`): 0.8 MB more of gzipped wasm in each VM (2.5 MB raw in the web VM, 2.8 MB in the node VM).
  Poppler is under the GPL: a VM built with it is a combined work with a GPL library (see Licences).
- There is no `WASM_SDL2` any more: the VMs have no SDL2, nor the site the page `sdl.html` that drew the world through the image's own OSSDL2Driver (the world page draws it through OSWebDriver).
  `make wasm WASM_SDL2=ON` (or with `WASM_SDL2` in the environment) is refused, and so is a configuration with CMake alone that gives it, or whose cache has it true; `WASM_SDL2=OFF` changes nothing, and `make wasm` drops it from the cache of a build directory configured with it, rebuilding without SDL2.
- `WASM_DEPS_DIR`: a directory holding the pinned archives of the libraries, by their file names, instead of downloading them (see The libraries).
- `WASM_HOST_PHARO`: a native Pharo VM.
  By default, it is the VM that runs VMMaker: `WASM_VMMAKER_VM`, or the one that the host tree downloads, `build-wasm/host/build/vmmaker/vm/pharo`.
  With `WASM_GENERATED`, which skips the host tree, that is only `WASM_VMMAKER_VM`, or a VM left there by an earlier build of the same directory: give it otherwise.
  The lanes use it to load an image that the WebAssembly VM saved (S14b, which is skipped without it), to compare FreeType, cairo and libgit2 with the native VM (a note, never a failure), and to check the highlighter of the Notebook against the image's scanner.
  It also prepares the world image (`packaging/emscripten/st/prepare-web-image.st`, in about a second), and lanes 80 and 82 run `tests/wasm/st/osweb-native.st` and `tests/wasm/st/osweb-windows.st` with it; without it, `web/` gets the stock image.
- `WASM_IMAGE_ZIP`: a local image zip, instead of downloading the pinned Pharo 12 one into `build-wasm/downloads`: a copy of that one for an offline build, or a Pharo 13, 14 or 15 one (from https://files.pharo.org/image/150/ and its siblings), which the site then runs by default.
  Any zip holding one image, its `.changes` and a `.sources` is accepted; one that is not the pinned image gets a note with its SHA256.
  Under the name that files.pharo.org gives it (`...build.<n>.sha...`), the pages also show its build.
- `WASM_IMAGE_ID`: the id of the default image in the catalog of the site, which `?fresh=` names (default: `p<major>` of the name of its `.sources`, `p15` for Pharo 15, else `default`).
  An id is 1 to 16 lower-case letters, digits and dashes, not a dash first.
- `WASM_EXTRA_IMAGES`: more images for the site, as words `<id>=<zip>` separated by blanks (default none), for example `p13=Pharo13.zip p14=Pharo14.zip`; see Building.
  Each id is an id as above, given once, not the default's, and not `sources`; each zip must exist, and is accepted as given, without a pinned SHA256 (the workflow checks those it downloads).
  Paths with blanks are not supported.
  Each image is prepared for the world with `WASM_HOST_PHARO` as the default one is; two images whose `.sources` have the same name must have the same file.
- `WASM_WORLD_DEFAULT`: the id of the default image of the world page, the default image of the site or one of `WASM_EXTRA_IMAGES` that is prepared for the world (default: the default image of the site; `worldImageId` in the manifest).
- `WASM_EXTRA_SOURCES`: `.sources` files, separated by blanks, that the site serves under `web/image/sources/` for the images saved in a browser from an image that it served before (default none); one that an image of the site has already is not staged twice, and one of the name of an image's `.sources` but another content is refused.
- `WASM_GIT_PROXY`: the site's default CORS proxy of git's HTTP requests, which the pages use unless the user chose another or none in Settings (default `https://cors.isomorphic-git.org/`, the public proxy of isomorphic-git); `WASM_GIT_PROXY=` gives the site none.
  It must be an http:// or https:// URL without a user name, password or `#fragment`; a bare origin gets its `/`, and the manifest has it as the browser writes it.
  make checks it before it builds anything, also with `stage.mjs --check-git-proxy` when node runs, which refuses a port or a host that is none.
- `WASM_GENERATED`: a directory holding `generated/64`, the generated StackVM sources, which skips the host tree.
  For example, `make wasm WASM_BUILDDIR=build-wasm-2 WASM_GENERATED=build-wasm/host WASM_HOST_PHARO=build-wasm/host/build/vmmaker/vm/pharo` builds a second directory with the sources and the native VM of the first.
  The sources must come from this tree's `smalltalksrc`: the configuration refuses sources without the Emscripten hooks.
- `WASM_VMMAKER_IMAGE`, `WASM_VMMAKER_VM`: a VMMaker image, copied with its directory into `build-wasm/host/vmmaker-image` instead of bootstrapping one, and the Pharo VM that runs it (by default the one the host tree downloads, PharoVM 10.3.1 on Linux x86_64).
  The copy is refreshed from `smalltalksrc` the first time it is used, which takes about 12 s.
  These two are recorded in `config-host.make`: changing them configures the host tree again, and a new `WASM_VMMAKER_VM`, through the default `WASM_HOST_PHARO`, the WebAssembly tree too, unless `WASM_HOST_PHARO` is given.
- `WASM_PORT`: the port of `make wasm-serve` (default `8080`; not recorded).
- `WASM_JOBS`: the jobs of the CMake builds when `make` itself runs without `-j` (default: the number of processors; not recorded); with `-jN`, they share make's job slots.
- `WASM_CLEAN_DOWNLOADS`: `1` makes `make wasm-distclean` remove `build-wasm/downloads` too (default `0`; not recorded).
- `CMAKE`, `EMCMAKE`, `NODE`: the cmake, emcmake (default: from `$EMSDK`, else from the PATH) and node of the build, found on the PATH by the shell, and recorded.
  (make's own lookup would stop at the directories named `cmake` and `node` that `emsdk_env.sh` puts on the PATH.)

The other `WASM_` names of `GNUmakefile` (`WASM_GOALS`, `WASM_REQUESTED`, `WASM_CMAKE_FLAGS`, `WASM_MARK`, `WASM_SPECIAL_CHARACTERS`, `WASM_BUILDDIR_CHECKS`, `WASM_BUILDDIR_CHECKED` and `WASM_CHECK_BUILDDIR`) are internal, not settings, and `WASM_DIR` is a variable of the lanes (see Tests).

When the VM runs:

- `NODE`, `NODE_OPTIONS_WASM`: the node that `build-wasm/node/pharo` runs (default: `node` on the PATH), and its options, for example `--stack-size=900` or `--liftoff-only`.
- `PHARO_WASM_SLICE_MS`, `PHARO_WASM_OLD_SPACE_BASE`: override `WASM_SLICE_MS` and `WASM_OLD_SPACE_BASE`.
  An old-space base that is not a power of two above new space, or whose window does not fit in the memory, stops the VM with a message.
- `PHARO_WASM_STATS`: `1` makes the node VM print its slices on stderr when it ends: `[pharo-wasm] slices=N busy=N sleeping=N`.
- `PHARO_WASM_FFI_HIDE`, `PHARO_WASM_FFI_TRACE`, `PHARO_WASM_FFI_ADAPT`: the switches of the FFI (see The FFI).
- `PHARO_WASM_GIT_PROXY`: the CORS proxy of libgit2's HTTP requests in the node VM (see libgit2).
- `--maxFramesToLog`: the Smalltalk frames printed per process when the VM reports an error, 1000 by default on Emscripten (elsewhere, every frame); 0 prints every frame.
  A crash deep in a recursion would otherwise print hundreds of megabytes, which takes the VM minutes.
  The default is `PHARO_DEFAULT_MAX_FRAMES_TO_LOG`, in `include/pharovm/emscripten/sqPlatformSpecific.h`.

The environment of the web VM is its defaults and what its worker sets, never the host's: the variables above are for the node VM.

## How it works

### Slices

A browser worker, and node's event loop, need their thread back for input, timers and output, and the VM cannot run on a thread of its own: threads need SharedArrayBuffer, which needs cross-origin isolation, and JSPI is not available everywhere.
So the VM runs in slices and returns to its host between them (`src/emscripten/emscriptenMain.c`).
`main()` only gets the VM ready and returns with the runtime alive.
Every slice is then a call of `vm_resume()`: the first one starts the VM, and the later ones call `interpret()` again, which carries on from the state the interpreter saved in its globals.
A slice ends in `ioReturnToHostIfRequested()`, the last statement of `ioSynchronousCheckForEvents()` (`src/common/sqTicker.c`).
There the interpreter has nothing left on the C stack but returns, so the driver can `longjmp` back to `vm_resume()`; it forces an interrupt check first, so that the next slice runs the rest of the event check.
So the call must stay the last statement of the event check, and the callers of the event check must only return to the interpreter's loop: the lanes that run with 1 ms slices, and a check of Debug builds that every slice starts at the same depth of the C stack (`STACK DRIFT`), guard this.
A slice never ends inside an FFI callback, whose interpreter runs on the C (and JavaScript) frames of the callout (see The FFI).
`vm_resume()` answers BUSY (the slice was over: resume at once), SLEEPING (the image is idle: resume after `vm_wakeup_ms()`, or on input) or EXITED.
When the VM exits, `exit()` flushes the C streams and unwinds out of `vm_resume()` as an `ExitStatus`, which carries the status.
The node VM runs the slices from node's event loop (`packaging/emscripten/node/node-pump.js`), and the pages from their worker (`packaging/emscripten/web/vm-driver.js`).

Entering `interpret()` again is also what makes the VM fast.
V8 runs a function that is entered once in its baseline code (Liftoff), and uses its optimised code only when the function is called again: 20 loops of `inject:into:` over 100000 elements took 1217 ms in one activation, and 585 ms with the same objects re-entered every slice.

### Faster interpreters

Three settings, the defaults since 2026-11-24, make the interpreter faster without a change of the generated sources: `WASM_FAST_INTERP=ON`, `WASM_TUNE=NARROW` and, for the node VM, `WASM_NODE_MEMORY64=2`.
`make wasm WASM_FAST_INTERP=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1` builds the VMs of before, with the generated interpreter alone, and a node VM in which a stray pointer traps (see Memory).

- `WASM_FAST_INTERP=ON`: `cmake/emscripten/fastInterpreter.py` puts `src/emscripten/fastinterp/interpret.inc`, written by hand, in front of the generated interpreter, which keeps the rare bytecodes.
  It holds the top of the stack in a local, and 32-bit addresses in a VM with a 32-bit memory; it activates methods from what the method cache holds (4096 entries of 64 bytes, instead of 1024 of 32), and has the commonest primitives inline.
- `WASM_TUNE=NARROW`: the link folds small constants into the offsets of the loads and stores, and `packaging/emscripten/tools/wasm-narrow.mjs` narrows the address arithmetic to 32 bits: 1.03 to 1.04 alone in Chromium and Firefox, and more with the fast interpreter in Firefox and node.
  It is for the modules with a 32-bit memory, and not for a Debug build.
- `WASM_NODE_MEMORY64=2`: without it, the fast interpreter makes the node VM 1.11 times as fast.

The speed against the build of before, both with libgit2, Pango and Poppler (2026-11-24, geometric means of the medians of 7 interleaved runs on pinned cores, with their 95% intervals, over 22 measures, and over 20 programs that the interpreter was not developed with); no measure became slower:

| Engine | 22 measures | 20 programs |
|---|---|---|
| web VM, Chromium 156 | 1.37 (1.36 to 1.38) | 1.24 (1.24 to 1.25) |
| web VM, Firefox 155 | 1.85 (1.84 to 1.86) | 1.62 (1.61 to 1.63) |
| web VM, node 24.19 | 1.47 (1.46 to 1.48) | 1.31 (1.30 to 1.31) |
| web VM, node 25.2.1 | 1.53 (1.52 to 1.54) | 1.33 (1.32 to 1.34) |
| node VM, node 24.19 | 1.65 (1.64 to 1.66) | 1.42 (1.41 to 1.43) |
| node VM, node 25.2.1 | 1.72 (1.70 to 1.72) | 1.47 (1.45 to 1.48) |

The VMs start in the same time (the node VM 40 ms sooner); `pharo-web.wasm` is 24 KB larger (12 KB with `gzip -9`), and `pharo.wasm` 394 KB (49 KB).

The fast interpreter repeats what the generated one does, so a change of `smalltalksrc` that changes the generated code of what it repeats must be made there too, and the build stops until it is:

- `fastInterpreter.py` finds the code that it rewrites by its text, and knows the shape of the caches and the functions that use them;
- `src/emscripten/fastinterp/generated.txt` has a hash of the generated code of every bytecode that `handlers.inc` handles, of the sends and the returns, and of the primitives that `interpret.inc` has inline, with the functions that they call and that it repeats too (without comments and the numbers of labels).
  The message names what changed: compare the two with `fastInterpreter.py --pieces`, change the fast interpreter, and record the new code with `python3 cmake/emscripten/fastInterpreter.py --accept build-wasm/host/generated/64/vm/src/interp.c src/emscripten/fastinterp`;
- `checks.inc` has static assertions on the constants of the layout of objects, classes, methods, blocks, frames and caches, of the tags and of the poll of the heartbeat.

Lane 78 checks that each of these stops the build, and lane 77 that the interpreter does what Pharo and the native VM do.
Of 49 mistakes planted in the fast interpreter, in its overflows, float comparisons, class and selector checks of the cache, entries of methods that changed, bounds, write barrier, read-only checks, forwarders, returns, polls, primitives, jumps, closures and literals, the static assertions stopped one and lane 77 caught the 48 others: 9 made a VM that does not start, lanes 20 and 22 caught 9 more, and 30 passed them.

### The heartbeat

There is no heartbeat thread either.
Instead, `pollHeartbeat()` (the macro `PHARO_POLL_HEARTBEAT()`) counts down before the stack-limit check of every interpreted method activation, full block activation and backward jump: 14 sites in the generated StackVM, so that even a loop without sends polls.
Every 2000 polls, `ioHeartbeatPoll()` reads the clock, beats every 2 ms as the thread would, and asks for the end of the slice once it is over (`src/common/heartbeat.c`).
A primitive that returns early so that the image can run, as the PCRE2Plugin does at the end of a time slice (an INCOMPLETE answer), sets the countdown to 0 (`ioHeartbeatPollCountdown`), so that the next poll reads the clock: the few bytecodes between two such calls would not reach 2000 polls, and neither a Delay that is due nor the end of the slice would be seen until they did (docs/PCRE2.md, Blocking and time slices).
The clocks are brought up to date whenever they are read.
When the image is idle, `ioRelinquishProcessorForMicroseconds()` delivers the input that is ready and, unless that woke something up or the signal of an external semaphore is pending, ends the slice as SLEEPING until the next wakeup.
An event of the host that signals the image cuts that sleep short (`packaging/emscripten/host/host-events.js`, see `docs/WebFetch.md` and `docs/WebSocket.md`).
While the worker pauses the VM for its output (The web pages), no event reaches it: the requests stop reading at their windows, and the messages of WebSockets wait in their queues, which may overflow.
An idle image still wakes about every 16 ms, as it does natively: the Morphic UI process of the headless image waits on a Delay of at most 16 ms (`MinCycleLapse`) after each cycle.
Slang emits the poll from `StackInterpreter>>pollHeartbeat`, and `include/pharovm/common/sq.h` defines it to nothing on every other platform.
So the VM is built without threads: with `-pthread`, `include/pharovm/emscripten/sqPlatformSpecific.h` stops the build with an error.

### Memory

Linear memory starts at 0 and grows only at the top, so the fixed addresses of the 64-bit memory map cannot be used.
Under `__EMSCRIPTEN__` the Slang memory map puts the stack pages at 64 MiB and new space at 128 MiB.
`src/emscripten/memoryEmscripten.c` puts old space at `WASM_OLD_SPACE_BASE` (512 MiB) instead of the 2^40 that the memory map asks for, and keeps its segments below twice that address, so that the VM still tells young objects from old ones by their address bits.
A segment that would not fit there is refused, and Spur reports an `OutOfMemory`: "Cannot allocate N bytes of old space at P (...): old space must fit in [base, 2*base) (PHARO_WASM_OLD_SPACE_BASE moves it)".
It manages that address space on top of `sbrk()`: the ranges it skips are holes that cost nothing until they are used, freed segments become holes again, and a hole at the top grows with the break.
Everything stays below 4 GiB, so the same layout works with both memories.
With the default 32-bit memory, an address is the low half of a pointer, and nothing traps for its high half: a stray pointer of a bug reads or writes the memory below 4 GiB that its low half names, where it would trap with memory64 (`WASM_NODE_MEMORY64=1`, to look for one) or natively.
The VM has about 710 MB of linear memory once the image has booted (675 MiB for Pharo 12, 683 MiB for Pharo 15), which V8 on Linux commits only as it is touched.

Perm space is not supported: WebAssembly memory cannot reach its address, 2^41.
An image with perm space, or `--minPermSpaceSize`, does not start ("Cannot allocate N bytes of perm space at 0x20000000000: WebAssembly memory cannot reach it"), and the primitives that move objects there (90, 91 and 93) fail with `#'insufficient object memory'`.

### Primitives and plugins

There is no `dlopen`.
The VM core and every plugin are static libraries, and the plugins are built in: FilePlugin, NewFilePlugin, FileAttributesPlugin, FloatArrayPlugin, LargeIntegers, MiscPrimitivePlugin, LocalePlugin, SocketPlugin, BitBltPlugin, B2DPlugin, DSAPrims, JPEGReaderPlugin, JPEGReadWriter2Plugin, Matrix2x3Plugin, BMPReadWriterPlugin and ZipPlugin, and the plugins written for this platform in `src/emscripten/plugins`: WebHostPlugin, which Stop uses, WebDisplayPlugin, the display of the world, WebFetchPlugin, the HTTP requests of the image (see `docs/WebFetch.md`), and WebSocketPlugin, its WebSocket client connections (see `docs/WebSocket.md`).
UUIDPlugin is built in as well: it uses the `uuid_generate` of Emscripten's JavaScript library (`crypto.getRandomValues`), and Pharo 15 makes its UUIDs only with it.
So is SimdJSONPlugin, the JSON reader of `plugins/SimdJSONPlugin` (see `docs/SimdJSON.md`), with `FEATURE_PLUGIN_SIMDJSON` on, as it is by default: its C++ makes em++ link both VMs, with Emscripten's libc++ and libc++abi, and simdjson, which has no kernel for WebAssembly, runs its portable one (`fallback`).
So is SimdUTFPlugin, the transcoding and base64 of `plugins/SimdUTFPlugin` (see `docs/SimdUTF.md`), with `FEATURE_PLUGIN_SIMDUTF` on, as it is by default: it is C++ too, and simdutf has no kernel for WebAssembly either (`fallback`); it adds 98 KB to `pharo-web.wasm` (28 KB gzipped).
So is TimSortPlugin, the stable sorts of `plugins/TimSortPlugin` (see `docs/TimSort.md`), with `FEATURE_PLUGIN_TIMSORT` on, as it is by default: it is C (timsort.c), without its resumable sort, since WebAssembly cannot switch C stacks (its coroutine primitives fail with `#'unsupported operation'`, and `TimSort sort:with:backend: #plugin` signals `TimSortBackendUnavailable`; the sorts by a sortBlock run in the Smalltalk port, as they do by default on every VM); it adds 19 KB to `pharo-web.wasm` (6 KB gzipped).
So is the UtilsPlugin of `plugins/UtilsPlugin` (see `docs/UtilsPlugin.md`), with `FEATURE_PLUGIN_UTILS` on, as it is by default: fma, the splitting of strings, the points of Bézier curves, Knuth's generator and Vigna's SplitMix64, in C, with no dependency; it adds 13,337 bytes to `pharo-web.wasm` (3,718 with `gzip -9`). Its version 1.3 prints Floats (Ryu, with Pharo's rounding of ties) and reads decimal numbers (Eisel and Lemire's method) for the overrides of the submodule, without musl's `printf`, slower in WebAssembly than Pharo's own code, and `strtod`, 22 times as slow as `from_chars` there; it adds 32,876 bytes more (16,173 with `gzip -9`). Its version 1.4 hashes the blocks of SHA-256 for the overrides of `SHA256` (530 times as fast as Pharo's code there on 20 KB; 1,754 bytes, 336 with `gzip -9`) and reads method dictionaries for the overrides of `canUnderstand:` and `allImplementorsOf:` (8,758 bytes more, 3,812 with `gzip -9`).
So is the CMarkPlugin of `plugins/CMarkPlugin` (see `docs/CMark.md`), with `FEATURE_PLUGIN_CMARK` on, as it is by default: Markdown parsed by cmark-gfm 0.29.0.gfm.14 (C) into the tape of node records that the package `CMark` decodes, and rendered by cmark-gfm to HTML, XML, CommonMark, plain text, LaTeX or man; its C limits longjmp out of cmark-gfm with the VM's setjmp/longjmp flags, and its defaults are smaller here, a C budget of 128 MiB, an input of 16 Mi characters in the image and a kept result of 8 MiB, since the C heap grows into the window of old space and never gives it back (see Limitations); it adds 273,814 bytes to `pharo-web.wasm` (81,072 with `gzip -9`), and 269,824 to `pharo.wasm` (82,013).
So is the SimdCSVPlugin of `plugins/SimdCSVPlugin` (see `docs/SimdCSV.md`), with `FEATURE_PLUGIN_SIMDCSV` on, as it is by default: CSV indexed (the positions of its separators and line ends in a word array of the image) and rows built from such an index, for the package `SimdCSV`; its kernel is the portable one, 64 bytes at a time in 64-bit words, which is ours, as the rest of the engine is: the module has no code of simdcsv, whose kernels are AVX2 and NEON, its build fetches no archive, and there is no notice; it has no C heap (the answers are objects of the image); it adds 38,405 bytes to `pharo-web.wasm` (12,018 with `gzip -9`), and 37,451 to `pharo.wasm` (11,839).
So is the PCRE2Plugin of `plugins/PCRE2Plugin` (see `docs/PCRE2.md`), with `FEATURE_PLUGIN_PCRE2` on, as it is by default: the regular expressions of PCRE2 10.49 (C), its 8-bit library for ByteStrings and its 32-bit library for WideStrings, both matched in place, for the package `PCRE2` of the submodule `plugins/PCRE2Plugin/pcre2.st`; here without the JIT (`PCRE2_PLUGIN_JIT` is ignored), so that a search is cut by its time slice of 20 ms only between matches (an INCOMPLETE answer makes the next poll of the heartbeat read the clock, see The heartbeat), and with smaller defaults than natively, a heap limit of 16 MiB per call, budgets of 32 MiB for the compiled patterns and 64 MiB for one call, a nesting cap of 250 parentheses and a compile stack guard of 144 KiB (node's stack overflows first beyond that), since its C memory comes from the C heap (see Limitations); the 32-bit library shares the Unicode tables of the 8-bit one; it adds 560,583 bytes to `pharo-web.wasm` (165,557 with `gzip -9`), and 567,566 to `pharo.wasm` (164,918), measured against `-DFEATURE_PLUGIN_PCRE2=OFF` on 2026-12-02.
So is the CairoPlugin of `plugins/CairoPlugin` (see `docs/CairoPlugin.md`), with `FEATURE_PLUGIN_CAIRO` on, as it is by default in a build with cairo (`WASM_CAIRO`) and the SimdUTFPlugin: Athens drawing through cairo with named primitives instead of the FFI's callouts, for the package `VM-Plugins-Primitives-Cairo` of the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st`; it is compiled with cairo.h and linked to the same `pharo_cairo` as the FFI's registry, so both reach one cairo, and encodes the UTF-8 of its text primitive with the engine of the SimdUTFPlugin, of which the VM links one copy (`pharo_su_engine`); it adds 62,248 bytes to `pharo-web.wasm` (10,581 with `gzip -9`).
So are the Matrix2x3Plugin and the BMPReadWriterPlugin, with `FEATURE_PLUGIN_MATRIX2X3` and `FEATURE_PLUGIN_BMPREADWRITER` on, as they are by default on Emscripten (and off natively, where they are not built by the release and have not been tested): the primitives of 7 methods of `MatrixTransform2x3` (`localPointToGlobal:`, `globalPointToLocal:`, `localBounds:toGlobal:`, `globalBounds:toLocal:`, `composedWithLocal:into:`, `isIdentity`, `isPureTranslation`: the transforms of Morphic's canvases, of balloon drawing and of rotated morphs) and of the 24-bit lines of `BMPReadWriter`, which the stock image calls, and runs in Smalltalk without them.
No Pharo VM had built them; their C is translated from `smalltalksrc/VMMaker` by `scripts/plugins/regen.sh` (Slang, on a copy of the VMMaker image; `--check` says whether the checked-in C is still the translation), from classes changed so that the primitives answer what the Smalltalk code of those methods answers when they fail: the Matrix2x3Plugin computes in doubles in the order of that code (its determinant and its products of matrices were float arithmetic), rounds half away from zero as `Float>>#rounded` (it added 0.5 and truncated: -1.2 became 0), and refuses 2^60, which it made a wrong SmallInteger; the BMPReadWriterPlugin refuses a start index below 1, which wrote before the `Bitmap`, and accepts the line that ends at its last word (the last row of every BMP ran in Smalltalk); both refuse a read-only destination.
Lane 85 compares them with that code (649 answers of the Matrix2x3Plugin, 15 BMPs written and read); a larger comparison of 4961 answers, from 41 matrices and 35 points, gave the same answers with the plugin, without it and on a native VM (12.0.6), which has neither.
One answer differs, and the plugin's is right: the code of `isPureTranslation` without the primitive tests `a21 = 1.0` and `a22 = 0.0`, so that no matrix that only translates is one (and `isIdentity` is false for the identity); with the plugin, they are true for those, and Morphic takes the paths it has for them.
They add 5,297 bytes to `pharo.wasm` and 4,661 to `pharo-web.wasm`.
In the node VM, the measures of `MatrixTransform2x3` and BMP of the plugins' lane (`localPointToGlobal:` and `globalPointToLocal:` of 5000 points, the rectangles of 1000, 5000 compositions, a BMP of 256 by 256 pixels of 24 bits written and read) take 6.4 to 23 times less time (2026-11-28, node 24.19, medians of 7 interleaved runs on locked cores: 9.2 ms and 0.97 ms for the points, 11.1 and 0.48 for the rectangles, 8.7 and 1.37 for the compositions, 9.2 and 0.84 to write the BMP, 7.9 and 0.49 to read it), as in pharo-web run by node; the 20 and the 6 held-out programs of the bench did not move (geometric means 0.996, 95% interval 0.991 to 1.002, and 0.998, 0.993 to 1.007).
The MD5Plugin (`plugins/MD5Plugin`, `FEATURE_PLUGIN_MD5`) is off: its C, written for this tree from RFC 1321 with the primitives of the MD5Plugin of Squeak's CryptographyPlugins (whose C was taken out of this tree in 2019 by 7c96a0c4b, "The MD5 plugin only works in 32-bits", without more said), is right on 64 bits, but the MD5 of Pharo 15 keeps its state in a literal `ByteArray` of `MD5>>#initialize`, read-only and shared by every instance, and `MD5 class>>#new` answers an `MD5` instead of an `MD5NonPrimitive` once the plugin is there.
The plugin refuses to change a read-only state, so `MD5 hashMessage:` then fails (4 of the 9 tests of `MD5Test`); a plugin that changed it would make every later hash wrong.
With an `MD5>>#initialize` that copies its literal, the hashes of 145 lengths (0 to 130 bytes, the ends of blocks, 1 MiB) are those of `MD5NonPrimitive` and of Python's `hashlib`, and the MD5 of 1 MiB takes 192 times less time in the node VM (1.44 s and 7.5 ms), that of 2000 short strings 66 times less (220 and 3.3 ms), and `Hmd5` of the held-out programs 162 times less (136 and 0.84 ms); the other 19 did not move (0.995, 0.992 to 1.003).
The package `VM-Plugins-Primitives-Overrides` of vm-plugins-primitives.st has that `MD5>>#initialize`, and the batteries image loads it ([Batteries.md](Batteries.md)), but the other images of the site do not: one VM serves them all, so the plugin stays off.
It adds 3,633 bytes to `pharo.wasm` and 3,380 to `pharo-web.wasm`.
So is the ZipPlugin (VMMaker's InflatePlugin and DeflatePlugin), with `FEATURE_PLUGIN_ZIP` on, as it is by default on Emscripten (and off natively, where the release does not build it; it compiles there, and as an external plugin of the native VM 12.0.6 it passes the comparisons of lane 86): the primitives of `FastInflateStream>>#decompressBlock:with:`, `CRC class>>#update:from:to:in:`, `Adler32 class>>#update:from:to:in:`, `ZipWriteStream>>#deflateBlock:chainLength:goodMatch:`, `DeflateStream>>#updateHashTable:delta:` and `ZipEncoder>>#privateSendBlock:with:with:with:`, which gzip, zlib, zip archives, mcz files and PNG images go through.
Pharo 12 to 14 call them as they are.
Pharo 15 took the six primitives out, and the method `ZipWriteStream>>#deflateBlock:chainLength:goodMatch:` with them; the package `VM-Plugins-Primitives-Overrides` of vm-plugins-primitives.st puts them back, each with Pharo's code after it, which is the same in Pharo 12 to 15 and runs without the plugin. Without that package, Pharo 15 runs only its Smalltalk code.
Its C is translated by `scripts/plugins/regen.sh` (the class is `DeflatePlugin`) from classes changed so that the primitives read and write only inside their objects whatever the data, which for inflate may come from anywhere, and fail, before they change the receiver, where the Smalltalk code would not answer the same; that code then runs, and raises its own errors:
inflate checks each byte it reads against the size of the source, each index into a Huffman table (a negative one too), the bits a table asks for and the sub tables it chains (16 of each at most), the distance of a copy against the start of the collection, and refuses a copy of 0 bytes (which would not move on), positions before the start, bit buffers that 64-bit integers could not hold, and a read-only receiver or collection;
deflate checks the variables it reads before it writes anything (the positions, the counts, sizes, distinct tables, and hash tables that hold only positions before `blockPosition`), and the block encoder checks its bits and its streams.
The translation of the classes as they were read past the source and past the tables and wrote before the collection on corrupt data: `tools/sessions/slang/zip-fuzz.sh`, a fuzzer of the C under AddressSanitizer and UndefinedBehaviorSanitizer, stops on it within the first 20,000 random calls, and ran 1.6 million calls of each primitive (200,000 of deflate) on the new C without a report.
The layout of the receivers is found from their classes: Pharo 15 added `level` to `DeflateStream` (10 instance variables instead of 9), and the variables of `ZipWriteStream` follow those of `DeflateStream`.
Pharo 15 also gives a match of 258 bytes the code 285, as RFC 1951 does, where Pharo 12 to 14 send 284 with 5 extra bits of 31: deflate and the block encoder take that code from the `MatchLengthCodes` that the image's methods read (`ZipWriteStream>>#encodeMatch:distance:`, and the method that calls the block encoder), so that their bytes are those of the image's code in both, and fail when they find no such table.
The block encoder used to read the bits of `ZipEncoder` one variable too far, and so had always failed.
Lane 86 compares the plugin with the code of the six methods without their primitive, on Pharo 15 with the methods of the package filed in and on Pharo 12 and 14 as they are: the same bytes of gzip and zlib at every level, the same CRC-32 and Adler-32, the same bytes or the same error for 2438 truncated or corrupt streams, refusals that change nothing, the same PNGs, and the same results of the tests of Compression and of `PNGReadWriterTest`.
It adds 14,948 bytes to `pharo.wasm` and 14,380 to `pharo-web.wasm`.
In the node VM, with the methods of the package filed in, the workloads of the ZipPlugin take 3.7 to 33 times less time, and the reading of an mcz 1.12 times less (2026-11-28, node 24.19, medians of 7 interleaved runs on locked cores, before and after, with 95% intervals of the ratio):

| Workload | Without the plugin | With it | Ratio |
|---|---:|---:|---:|
| gzip of 282,793 bytes of text (106,402 bytes, the same) | 1136 ms | 34.6 ms | 32.8 (32.7 to 33.0) |
| gunzip of it, 4 times | 307.5 ms | 20.0 ms | 15.4 (15.3 to 15.5) |
| PNG of 256 by 256 pixels of 32 bits, written | 506 ms | 28.4 ms | 17.8 (17.7 to 17.9) |
| the same PNG, read | 193.3 ms | 45.5 ms | 4.25 (3.95 to 4.28) |
| `Hgzip` of the held-out programs | 118.9 ms | 9.70 ms | 12.3 (12.1 to 12.3) |
| an mcz of Microdown, written | 468 ms | 125 ms | 3.74 (3.72 to 3.83) |
| the same mcz, read | 442 ms | 394 ms | 1.12 (1.11 to 1.13) |

pharo-web run by node gives the same ratios (12.2, 15.2, 32.7, 17.8, 4.22, 3.74, 1.11).
The 19 other held-out programs did not move (geometric mean 0.997, 0.992 to 1.002), and neither did these workloads on the VM without the plugin with or without the methods of the package (0.999, 0.994 to 1.004).
`make wasm` has no setting for them: `cmake -DFEATURE_PLUGIN_SIMDJSON=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_SIMDUTF=OFF build-wasm/cmake` `cmake -DFEATURE_PLUGIN_TIMSORT=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_UTILS=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_CMARK=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_SIMDCSV=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_PCRE2=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_MATRIX2X3=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_BMPREADWRITER=OFF build-wasm/cmake`, `cmake -DFEATURE_PLUGIN_ZIP=OFF build-wasm/cmake` or `cmake -DFEATURE_PLUGIN_CAIRO=OFF build-wasm/cmake` leaves one out of that build directory, and `cmake -DFEATURE_PLUGIN_MD5=ON build-wasm/cmake` puts the MD5Plugin in (the CairoPlugin needs the SimdUTFPlugin: leaving the SimdUTFPlugin out leaves it out too, and putting it back puts it back); the C++ link driver, libc++ and libc++abi go when the first two are out.
`cmake/plugins.cmake` leaves out UnixOSProcessPlugin (fork) and SurfacePlugin on Emscripten (the image's SDL2 driver blits through it, and the VMs have no SDL2; Athens goes without it, see cairo), and the initial cache SqueakSSL.
The 20 primitives of `src/ffi` are in the builtin table of the VM's support code (`vmsupport_exports`, generated by `cmake/emscripten/genSupportTable.cmake`).

WebAssembly checks the type of every indirect call.
The interpreter calls every named primitive as `void (*)(void)`, while the plugins define many of them as `sqInt f(void)`, and such a call traps.
So at build time `cmake/emscripten/genPrimitiveTable.cmake` reads the `<X>_exports` table of the interpreter and of every plugin, and writes a translation unit that includes the unchanged source and adds a `void` trampoline for every primitive (every row with an accessor depth), in a `<X>_primitives` table of the same rows; the named-primitive lookup of `src/common/sqNamedPrims.c` answers from those tables.
No source of the interpreter or of a plugin changes, and natively nothing does.
Emscripten's own answer, `-sEMULATE_FUNCTION_POINTER_CASTS`, made a VM without the trampolines 3.3 to 5.5 times slower.
The links use `-sTABLE_BASE=1024`, so that no function pointer has the value of a quick primitive index (up to 519), which shares the primitive function slot.
They also use `-Wl,--fatal-warnings`: wasm-ld links a stub that traps for a direct call whose prototype differs from its definition, and only warns.
Lanes 10 and 50 check all this.

### The FFI

The VMs have FEATURE_FFI with the same-thread runner of `src/ffi` (no worker threads), on upstream libffi 3.8.0, the release with a WebAssembly port for 64-bit pointers (`src/wasm`), built from its pinned archive by `cmake/emscripten/deps/libffi.cmake`.
The image gets its TFFIBackend: callouts through uFFI, variadic ones with `fixedArgumentCount:`, structures by value, callbacks, and `Smalltalk os environment at:put:`.
Every object of libffi is compiled once for 64-bit pointers and serves both links, the node VM and the web VM, with either memory.
The FFI adds 18.1 KiB of gzipped wasm, and 10000 callouts of `strlen` took 302 ms in node.

There is no `dlopen`, so the libraries are linked in, and listed in a static registry, generated at build time (`cmake/emscripten/ffiRegistry.cmake`, `include/pharovm/emscripten/ffiRegistry.h`).
`src/externalPrimitives.c`, under `__EMSCRIPTEN__`, reduces the name the image gives to a library of the registry: its base name, without a leading `lib`, without what follows its first `.`, and without a version after a `-` (`libc.so.6` is `c`, `libgit2.so.1.4.4` is `git2`, `/x/libfoo-2.0.so.1` is `foo`).
Each library is a sorted table of functions, taken by name from a list, `cmake/emscripten/ffi/symbols/<library>.txt`, every name of which must be declared by the library's public headers, or the build stops; its `# unavailable` sections list the names the images bind that the library of the VM does not define.
The libraries of the registry (`cmake/emscripten/ffiLibraries.cmake`):

| Library | The image's | Functions | Built |
|---|---|---|---|
| `c`, with the aliases `m`, `dl`, `pthread`, `rt` and `LibC` | `libc.so.6` | 144 | always |
| `freetype` | `libfreetype.so.6` (FT2FFILibrary, and Alexandrie's AeFreeTypeLibrary) | 21 | `WASM_FREETYPE` |
| `cairo` | `libcairo.so.2` (CairoLibrary, and AeCairoLibrary) | 201 (205 with the PDF surface) | `WASM_CAIRO` |
| `git2` | `libgit2.so.1.4.4` (LGitLibrary) | 239 | `WASM_LIBGIT2` |
| `glib` | `libglib-2.0.so.0` (GLibLibrary) | 11 | `WASM_PANGO` |
| `gobject`, depends on glib | `libgobject-2.0.so.0` (GObjectLibrary) | 4 | `WASM_PANGO` |
| `harfbuzz` | `libharfbuzz.so.0` (Alexandrie's AeHarfbuzzLibrary), and the instance check of the bindings, through pango | 57 | `WASM_PANGO` |
| `pango`, depends on gobject, glib, harfbuzz | `libpango-1.0.so.0` (PangoLibrary) | 67 | `WASM_PANGO` |
| `pangocairo`, depends on pango, gobject, glib, harfbuzz, cairo | `libpangocairo-1.0.so.0` (PangoCairoLibrary) | 7 | `WASM_PANGO` |
| `fontconfig` | `libfontconfig.so.1` (PangoFontconfigLibrary) | 1 | `WASM_PANGO` |
| `pangoft2`, depends on pango, gobject, glib, harfbuzz, fontconfig | `libpangoft2-1.0.so.0` (PangoFt2Library) | 1 | `WASM_PANGO` |
| `poppler_glib`, with the alias `poppler-glib`, depends on gobject, glib, cairo | `libpoppler-glib.so.8` (PopplerLibrary) | 13 | `WASM_POPPLER` |
| `TestLibrary` | `libTestLibrary.so` | 122 | the node VM (and the web VM with `WASM_FFI_TEST_LIBRARY`) |

The lists are what Pharo 12 (build 1599) and Pharo 15 (build 41) bind, test packages included, and what Alexandrie, the canvas of Bloc, binds of cairo, FreeType and HarfBuzz (as Toplo v0.12.0 loads it: 198, 10 and 57 functions, but for its Quartz and Win32 surfaces, the Bloc image, [Bloc.md](Bloc.md)), and, for the C library, some more for the callouts of the tests and of the image's users; cairo's has 11 getters more (`cairo_get_matrix`, `cairo_get_dash`, `cairo_version`…), which the tests of the CairoPlugin bind to compare the state of cairo after a primitive with the state after Athens.
`packaging/emscripten/tools/ffi-symbols.st` lists them: run on an image, natively or in the node VM, it prints a line for each function a method binds, with the library of the registry it is bound in and the method (on Pharo 12: 752 rows, 663 functions of 15 libraries).
Lane 59 checks with it that the registry has every function of a library it registers.

A library may depend on others (`DEPENDS` of `pharo_wasm_ffi_library`): a symbol that its table lacks is looked up in theirs, in their order, as `dlsym` on the handle of a shared library finds the symbols of its dependencies.
The bindings of Pango and Poppler rely on it: before their first object they look `glib_check_version`, `g_free`, `g_object_unref`, `hb_version_atleast` and `cairo_create` up through libpango, libpangocairo and libpoppler-glib, and compare them with those of GLibLibrary, GObjectLibrary and CairoLibrary ([docs/PangoPoppler.md](PangoPoppler.md), "One GLib per process"); here they are the same functions, the VM has one of each.
The lists of these libraries are `cmake/emscripten/ffi/symbols/glib.txt`, `gobject.txt`, `harfbuzz.txt`, `pango.txt`, `pangocairo.txt`, `fontconfig.txt`, `pangoft2.txt` and `poppler-glib.txt`, which the native stack's `scripts/cairo-stack/check.sh` checks too (`fontconfig.txt` and `pangoft2.txt` on Linux); `cairo.txt` has the functions the bindings call through CairoLibrary beyond Athens (`cairo_set_source_surface`, `cairo_surface_set_mime_data`, and with the PDF surface `cairo_pdf_surface_set_size`, `_set_page_label` and `_set_metadata`).

The library finders of the image look for the file of a library before they load it, in the VM's directory: the sites and the node VM have empty placeholders of those files (`libcairo.so.2`, `libgit2.so.1.4.4`), which the worker writes into `/pharo` from `manifest.libraries`, and which the VM never reads.

libffi's `ffi_call` is JavaScript: it calls the function from JavaScript, which converts the arguments and the result by the types of the function's own WebAssembly signature.
So a declaration that does not match the C function, harmless natively, throws a TypeError, or traps, and would end the VM.
`emscriptenFFICall` (`src/emscripten/emscriptenSupport.c`) guards every callout: one that threw fails with `PrimErrFFIException`, and says why on stderr ("FFI callout failed, its declaration does not match function N: ..." or "FFI callout trapped in function N: ..."), and the VM goes on.
libffi's own return of a 64-bit integer that comes back as a Number is widened, signed or unsigned, in a copy of its `src/wasm/ffi.c`.

The declarations of the images do not always have the integer widths of C, and work natively, where an int passed for a long fills the register: `cairo_pattern_set_extend` takes an int that Pharo declares `ulong`, FreeType's `FT_Error` is an int that Pharo declares `long`, and `git_tree_entrycount` answers a `size_t` that Pharo declares `int`.
So the registry also carries the C signature of every function, which `cmake/emscripten/ffiSignatures.mjs` reads from the headers, and `src/emscripten/ffiAdapt.c` adapts a callout whose integer arguments or result differ in width from the function's, as an x86-64 caller would, instead of failing it.
It also calls a variadic function with its variable arguments as C takes them, also when the declaration has no `fixedArgumentCount:`; one with a float, or an integer narrower than an int, among its variable arguments fails, and says "FFI callout to a variadic function <name>: declare it with fixedArgumentCount:".
The adapter changes nothing else: a mismatch of an integer with a float, a struct, or more than 16 arguments goes to the guard.
In the test runs it adapted `abs`, `bsearch`, `sprintf` and `strlen` (lane 58), `cairo_pattern_set_extend` and `cairo_scaled_font_extents` (lane 65), and `git_oid_nfmt` and `git_tree_entrycount` (lane 66).

Three environment variables of the node VM switch the FFI for the tests, read at the first load or callout:

- `PHARO_WASM_FFI_HIDE`: a comma-separated list of reduced library names that the registry does not answer, so that the image finds them missing (`PHARO_WASM_FFI_HIDE=freetype`).
- `PHARO_WASM_FFI_TRACE=1`: a line on stderr for each function the first time a callout to it is adapted, `FFI callout adapted: <name> (declared <classes>, C <signature>)`.
- `PHARO_WASM_FFI_ADAPT=0`: adapt no callout.

A callback runs a nested interpreter on top of the C and JavaScript frames of its callout, so a slice never ends inside one: `src/ffi/sameThread/sameThread.c` keeps the depth of callbacks (`emscriptenCallbackDepth`), and `ioReturnToHostIfRequested()` returns to the host only at depth 0.
Callbacks are reentrant (lane 58 nests them 50 deep), but a callback that computes for long keeps the VM from its host meanwhile: no output, input or Stop reaches it until it returns, and a 2 s loop in a callback ended no slice (55 slices for the run, against 151 with the same loop outside a callback).
A callback declared with another type than the C function pointer traps in the indirect call that reaches it, and its callout fails; a callout that fails inside a callback, whose interpreter the exception unwound, stops the VM ("an FFI callout failed inside a callback, which it unwound").
There are no threads: `callbackFromAnotherThread` of the test library fails, and TFWorker does not run.

### The libraries

Every library is built by a file of `cmake/emscripten/deps` from its pinned release archive, and linked into both VMs as a static library:

| Library | Archive | Built with | Optimisation |
|---|---|---|---|
| libffi 3.8.0 | `libffi-3.8.0.tar.gz` | `WASM_FFI` | `-O2` |
| FreeType 2.15.0 | `freetype-2.15.0.tar.xz` | `WASM_FREETYPE` | `-O2` |
| zlib 1.4 | `zlib-1.4.tar.gz` | cairo or libgit2 | `-O2` |
| libpng 1.6.59 | `libpng-1.6.59.tar.gz` | cairo | `-O2` |
| pixman 0.46.4 | `pixman-0.46.4.tar.gz` | cairo | `-O2` |
| cairo 1.18.6 | `cairo-1.18.6.tar.xz` | `WASM_CAIRO` | `-O2` |
| libgit2 1.4.4 | `libgit2-1.4.4.tar.gz` | `WASM_LIBGIT2` | `-Os` |
| expat 2.11.0 | `expat-2.11.0.tar.xz` | `WASM_PANGO` | `-O2` |
| fontconfig 2.18.4 | `fontconfig-2.18.4.tar.xz` | `WASM_PANGO` | `-O2` |
| GLib 2.90.1 (GLib, GObject, GModule, GIO) | `glib-2.90.1.tar.xz` | `WASM_PANGO` | `-O2`, GIO `-Os` |
| FriBidi 1.0.18 | `fribidi-1.0.18.tar.xz` | `WASM_PANGO` | `-O2` |
| HarfBuzz 15.2.0 | `harfbuzz-15.2.0.tar.xz` | `WASM_PANGO` | `-O2` |
| Pango 1.58.2 (Pango, pangoft2, PangoCairo) | `pango-1.58.2.tar.xz` | `WASM_PANGO` | `-O2` |
| DejaVu fonts 2.37 | `dejavu-fonts-ttf-2.37.tar.bz2` | `WASM_PANGO` | |
| libjpeg-turbo 3.2.1 | `libjpeg-turbo-3.2.1.tar.gz` | `WASM_POPPLER` | `-O2` |
| Poppler 26.11.0 (Poppler, poppler-glib) | `poppler-26.11.0.tar.xz` | `WASM_POPPLER` | `-O2` |
| simdjson 5.0.5 | `simdjson-5.0.5.tar.gz` | `FEATURE_PLUGIN_SIMDJSON` | `-O3` |
| simdutf 9.4.0 | `simdutf-9.4.0.tar.gz` | `FEATURE_PLUGIN_SIMDUTF` | `-O3` |
| timsort.c fd70381 | `timsort.c-fd70381.tar.gz` | `FEATURE_PLUGIN_TIMSORT` | `-O3` |
| cmark-gfm 0.29.0.gfm.14 | `cmark-gfm-0.29.0.gfm.14.tar.gz` | `FEATURE_PLUGIN_CMARK` | `-O3` |
| PCRE2 10.49 (8 and 32 bits) | `pcre2-10.49.tar.bz2` | `FEATURE_PLUGIN_PCRE2` | `-O3` |

`cmake/emscripten/deps/fetch.cmake` looks for each archive in `WASM_DEPS_DIR`, then in `build-wasm/downloads`, where an earlier configure downloaded it, and otherwise downloads it there from its release URL.
The archive must have its pinned SHA256: one in `build-wasm/downloads` that has not is removed and downloaded again, and one in `WASM_DEPS_DIR`, or a download, that has not stops the configuration, with a message that names the file, both hashes and `WASM_DEPS_DIR`.
It is unpacked again only when the one unpacked had another hash.
No configure step of a library runs: what their autotools, meson or CMake would make is committed next to the file that builds them (FreeType's module list and options; the config headers and source lists of pixman, cairo and libgit2, which `cmake/emscripten/deps/cairo/README` and `libgit2/sources.cmake` say how to make again), and each file checks the version of the archive it was made for.
The libraries are compiled with flags of their own, not with the VM's warnings, definitions and Debug optimisation: `-m64`, the setjmp/longjmp flags of the VM, their optimisation and `-w`.
The VM links one zlib, which libpng, cairo's PDF surface and libgit2 share.
FreeType, libpng, zlib, pixman and cairo have the versions and SHA256 of the native VMs' cairo stack (`cmake/cairo-stack/pins.txt`, `docs/CairoStack.md`), which `scripts/cairo-stack/check-pins.sh` compares with these files in CI; a bump of cairo, pixman or FreeType makes the configuration of cairo again (`cmake/emscripten/deps/cairo/README`, done for cairo 1.18.6 with FreeType 2.15.0: the same files; and for pixman 0.46.4 with zlib 1.4: pixman's version and one source more, `pixman-region64f.c`).
simdjson, the parser of the SimdJSONPlugin, and simdutf, the engine of the SimdUTFPlugin, are the exceptions: `cmake/simdjson.cmake` and `cmake/simdutf.cmake` fetch them the same way, for the native VMs too, and compile simdjson's amalgamation `singleheader/simdjson.cpp` and simdutf's unity file `src/simdutf.cpp` (from the archive of its tag, since the single-header release has no licence file) in C++17 with `-O3 -fno-exceptions`; so is timsort.c, the sort of the TimSortPlugin (`cmake/timsort.cmake`, from the archive of its commit, which has no release), `src/timsort.c` in C with `-O3 -DNDEBUG`, its notice committed as `plugins/TimSortPlugin/LICENSE.timsort`, since the archive has no licence file; and so is cmark-gfm, the parser of the CMarkPlugin (`cmake/cmark.cmake`, from the archive of its tag, with no patch), the 27 files of its library and the 7 of its GFM extensions in C99 with `-O3 -DNDEBUG`, with the headers its CMake would generate written by hand in `plugins/CMarkPlugin/cmark-config`, and its `COPYING` as its notice; and so is PCRE2, the engine of the PCRE2Plugin (`cmake/pcre2.cmake`, the archive that the cairo stack pins, with no patch), 25 files of its `src/` and its character tables once for 8 bits and once for 32 bits in C99 with `-O3`, its `pcre2_ucd.c` once for both, with its `config.h` written by hand in `plugins/PCRE2Plugin/pcre2-config/private`, and its `LICENCE.md` and the `LICENSE` of sljit as its notices.

- FreeType: its 26 sources, with a module list of its own (TrueType, CFF, autofit, smooth and raster) and 12 options off: no zlib, png, bzip2, brotli or harfbuzz, no colour or variable fonts, no Mac fonts.
  The fonts are those the images embed: lane 64 draws text with FreeType and compares it with the golden files of Pharo 12 and Pharo 15, which are those of the native VM (with FreeType 2.12.1: the same 688 pixels, the same hash), and FreeType 2.14.3 and 2.15.0 draw the same.
  It adds 123.6 KiB of gzipped wasm, and about 0.3 s to the first frame of the world.
- cairo, with pixman, libpng and zlib, on the VM's FreeType (the build checks that cairo sees 2.15.0): its image surface only (with its PDF, PostScript and script surfaces with `WASM_CAIRO_PDF` or `WASM_POPPLER`), no fontconfig (but with `WASM_PANGO`: PangoCairo makes its font faces from fontconfig patterns, and the toy fonts of `cairo_select_font_face` are then found by fontconfig, rather than drawn with cairo's own twin font), and no renderers of COLR v1 and OT-SVG glyphs, which that FreeType cannot feed.
  AthensCairoSurface, in OSWindow-Web, copies cairo's pixels into a Form instead of going through SurfacePlugin, which the VMs leave out.
  Lane 65 compares shapes, gradients, FreeType text, a Roassal canvas and a Mondrian view with golden hashes, those of the native VM with cairo 1.17.4 but for the Mondrian, whose dotted line cairo 1.18.6 draws with 52 edge pixels lighter by 1 (the golden files say which).
  It adds 318 KiB of gzipped wasm.
  The CairoPlugin (see `docs/CairoPlugin.md`) is linked to this same `pharo_cairo`, so its primitives and the FFI's callouts draw with one cairo; lane 74 checks that they draw the same pixels.
- libgit2: see below.
- Pango and Poppler (`WASM_PANGO`, `WASM_POPPLER`; `cmake/emscripten/deps/pango.cmake` and `poppler.cmake`), with the versions, SHA256 and features of the native Linux stack ([docs/CairoStack.md](CairoStack.md), [docs/PangoPoppler.md](PangoPoppler.md)): GLib without GRegex (and so without PCRE2), NLS, tools and modules; fontconfig on expat; HarfBuzz on the VM's FreeType; Pango with fontconfig and FreeType (pangoft2), without libthai; Poppler with its cairo output, fontconfig and libjpeg-turbo, without NSS, GPGME, libcurl, OpenJPEG, lcms2, libtiff, brotli and Boost.
  `pango.cmake` reads their pins from `cmake/cairo-stack/pins.txt` itself, so a bump of the native stack is one of the VM too, and `check-pins.sh` checks that the harvested sources are of the pinned version.
  Their builds are too large to write by hand: `scripts/wasm-deps/regen-text-stack.sh` builds the stack for Emscripten with each library's own meson or CMake (meson, ninja, pkg-config and gperf, which `make wasm` does not need), and `scripts/wasm-deps/harvest.py` turns each build into `cmake/emscripten/deps/<library>/sources.cmake`, its sources and their definitions, include directories and options, and `gen/`, what the build generated (config headers, enumeration types, gperf hashes...), which `harvested.cmake` compiles; the script also writes cairo's configurations with fontconfig (`cairo/config-fc.h`, `config-pdf-fc.h` and their `cairo-features`), which PangoCairo needs, and the renamed symbols of libjpeg-turbo (`libjpeg-turbo/pharo-prefix.h`: the JPEGReadWriter2Plugin links another libjpeg, IJG 6b, with the same names).
  Run it again after a bump, and review the diff.
  The archives are patched first (`cmake/emscripten/deps/<library>/patches`, with GNU patch): GLib with Kleis Auke Wolthuizen's patches for wasm-vips (no GRegex, tools or NLS; the Emscripten platform; the casts of `G_DEFINE_TYPE` and `G_IMPLEMENT_INTERFACE`) and ours; Pango and poppler as their patches say.
  WebAssembly traps on a call through a function pointer of another type, which GLib and its users make (a `GDestroyNotify` called as a `GFunc`, a `GCompareFunc` as a `GCompareDataFunc`, an interface init function of one argument with two...): `scripts/wasm-deps/castscan.py` lists the casts of a build whose two types differ as WebAssembly signatures (with clang's `-Wcast-function-type`), and the patches give those that are called functions of the right type; a cast that the scan cannot see (a signal handler of fewer arguments than its signal, whose marshaller is not libffi's) would trap, and fails its callout with "FFI callout trapped".
  There are no threads: GLib runs on Emscripten's single-thread stubs of `pthread_*` (no `-pthread`, which would make the memory shared), and Pango's fontconfig thread does its work when it is queued (Pango's patch); `g_thread_new` fails.
  Poppler's C++ is compiled without exceptions, as Emscripten does by default: a throw aborts.
  The fonts: Pango and Poppler find their fonts through fontconfig, which the VMs give the DejaVu fonts (Sans and Serif, regular and bold, and Sans Mono: 2.5 MB, 1.3 MB gzipped) and `cmake/emscripten/deps/fonts/fonts.conf`, which maps the generic families, the base-14 fonts of PDF (Helvetica, Times, Courier) and any other family to them, and synthesizes the oblique faces: the web VM has them in its file system (`--embed-file`, at `/usr/share/fonts/pharo`), the node VM in `node/fonts`, and `src/emscripten/textSupport.c` gives fontconfig that `fonts.conf` when the image first loads Pango or Poppler, unless `FONTCONFIG_FILE` names another one.
  There is no font cache: fontconfig scans the five fonts when it starts (once per session), and writes nothing.
  The first text of Pango and the first PDF of Poppler drew as natively: `tests/cairo-stack/ci-text.st` prints `PangoCairo ok pango 1.58.2 family DejaVu Sans ink 345` (352 natively, with the fonts of the system) and `Poppler ok poppler 26.11.0 pages 1 text yes ink 872 base14 text yes ink 1113`, as on Linux; lane 76 runs it in both VMs, and the bindings' own tests.
  They add 0.9 MB (Pango) and 0.8 MB (Poppler) of gzipped wasm to each VM, and the fonts 1.3 MB to the web VM: `pharo-web.wasm` is 10.1 MB (3.9 MB gzipped) with both, against 2.5 MB (0.86 MB) without; the node VM starts about 25 ms later (`eval '3+4'`: 0.25 s against 0.23 s).

Some libraries were deliberately left out:

- harfbuzz: FreeType is built without it; Pango has its own (`WASM_PANGO`).
- fontconfig: cairo is built without it, since the image makes its font faces from the FT_Face of its own fonts, unless Pango needs it (`WASM_PANGO`).
- OpenSSL: the SqueakSSL plugin is off, and the libraries get no TLS of their own; the browser does the TLS of what goes through it, such as the requests of libgit2's smart-HTTP transport.
- libssh2: a browser opens no socket, so there is no SSH: libgit2 has no SSH transport, and OSWindow-Web makes Iceberg's remotes https:// ones.
- bzip2: FreeType reads no compressed fonts here (the images embed theirs), and nothing else asks for it.

### libgit2

`make wasm WASM_LIBGIT2=ON` links libgit2 1.4.4, the version that the native VMs ship, whose structures Pharo 12's LGit bindings match exactly (`git_fetch_options` is 208 bytes in 1.4.4 and 216 in 1.9), built at `-Os` from the 169 sources that a configure of upstream's CMake lists: no threads, SSH, HTTPS, NTLM, GSSAPI or iconv, the C library's regcomp, SHA1DC, and the bundled http-parser.
Iceberg then works on the file system of the VM, through the image's own bindings (65 FFI methods and 9 callback classes in lane 66): init, commit, status, diff, log, branches and file:// clones.

libgit2's own transports would resolve names, and `getaddrinfo` fails with `EAI_FAIL` (it is wrapped: Emscripten's ends a memory64 runtime), so a git:// remote fails with "failed to resolve address for <host>", and the VM goes on.
With `WASM_LIBGIT2_HTTP` (the default), `src/emscripten/gitSupport.c` registers a smart-HTTP transport for the http and https remotes instead: each request of git's smart HTTP protocol is a synchronous XMLHttpRequest of the worker, which blocks the VM until the response has come, and the browser does the TLS.
It serves both services, git-upload-pack (clone, fetch, pull) and git-receive-pack (push), each an advertisement of the refs (`GET .../info/refs?service=`) then the POST of a pack, which libgit2 writes whole before the request goes: it is sent with its length, never chunked, and can be sent again as it is.
Git servers, github.com among them, send no CORS headers, so a page of another origin reads them only through a CORS proxy: the proxy is a URL prefix put in place of the scheme of the remote's URL (`https://github.com/o/r.git` through `https://proxy.example/` is requested as `https://proxy.example/github.com/o/r.git/info/refs?...`).
The site has a default proxy, `WASM_GIT_PROXY` (the manifest's `gitProxyDefault`): by default the public proxy of isomorphic-git, `https://cors.isomorphic-git.org/` (`@isomorphic-git/cors-proxy` 3.0.3), which forwards only the requests of git's smart HTTP (the advertisements and the POSTs of both services, with the content type of their service; anything else gets 403 with an empty body), passes the `Authorization` header on, and sees what is cloned and pushed through it.
The Settings of the Console and of the world page choose among three:

- Site default: the site's proxy, whatever the site makes it; the dialog names it (or says that the site has none).
- None: the requests go to the git host itself, which works only for a host of the page's origin, or one that answers CORS.
- My proxy: a URL of your own, an http:// or https:// one without a user name, password or `#fragment` (a self-hosted proxy, say); the dialog says why it refuses another.

This browser keeps the choice in localStorage, under `pharo-wasm.gitProxy`: absent for the site's default, `none` for none, or the URL (anything else counts as none, as it did in the builds before the default).
Every page of the site and the Notebook use it, and a change reaches their running VMs at once, also from another tab; without localStorage it holds for the page.
It is never taken from a URL: the proxy sees the code and any credentials that pass through it, and a link must not choose where a user's git traffic goes; a `?gitProxy=` of the page's URL is ignored.
The first git request of a VM that goes through the site's default says so once per proxy, in a notice with a Settings button: "Git requests (Iceberg clones, Metacello github://) go through the public CORS proxy <origin>, which sees what you clone." (`pharo-wasm.gitProxyNoted` remembers the proxy told).
The Notebook's kernel says it, and why a request failed, in the Notebook's notice.
In the node VM the proxy is `PHARO_WASM_GIT_PROXY`, and there is none by default.

The transport follows redirects (the browser does, or curl in the node VM; for a request with credentials, the node VM follows them itself, up to 10, see Push and credentials), and takes the URL that the advertisement of the refs came from for the next requests of the remote, as libgit2's own HTTP transport does: GitLab and Codeberg redirect a remote named without its `.git` to it, and refuse the pack's POST to the old name with 422.
It does not follow an https:// remote to http://: curl in the node VM is not let go there (`--proto-redir =https`), and the URL is never kept for the next requests.

A request that fails says why, and what to do:

- The network is off in Settings (or `PHARO_WASM_NETWORK=0` in the node VM): "git http: network access is off in Settings", as `GIT_ERROR_HTTP`, and no request is made; the page says "Git's request to <host> was not made: network access is off."
- No answer without a proxy (CORS, the network): "git http: request failed (CORS or network): ... A web page cannot read git servers without a CORS proxy: choose one in Settings (Git HTTP proxy)", as `GIT_ERROR_HTTP`, which Iceberg does not retry: a CORS refusal fails the same every time, so the browser makes one request, not three.
  The page says "The browser blocked git's request to <host> (CORS): git over HTTPS needs a proxy here", with Settings.
- No answer through a proxy: "git http: request failed (CORS or network) through the proxy <origin>: the proxy is down or refuses this page, or the network is down; check Settings", as `GIT_ERROR_NET`, which Iceberg retries (a proxy may be down for a while); for a request with credentials it adds "or the proxy does not allow the Authorization header of the credentials" (its CORS preflight refused it); the page says "The git proxy <origin> did not answer".
- 401, when no credentials were given (see Push and credentials): "git http: <host> answered 401: the repository does not exist, or it is private, or it asks for a user name and a password or token, and none was given (store them for <host> in Iceberg's credentials, then try again)", with `GIT_EAUTH` (github.com answers 401 to a push without credentials, and to a clone of a private or missing repository); when the host refused those it got: "git http: <host> refused the user name and password or token (401)".
  Credentials that would go through the site's default proxy are refused before Iceberg is asked: "git http: <host> asks for a user name and a password or token (401), which this page sends only through a git proxy that you chose: the site's default, the public proxy <origin>, would see them. Choose it, or another, as My proxy in Settings (Git HTTP proxy), then try again"; and through a proxy of plain http:// on another computer.
  A 401 of another host than the remote's, after a redirect: "git http: <remote host> redirected the request to <host>, which asks for a user name and a password or token (401): the credentials of <remote host> are not sent to another host (use the URL of that host as the remote)", with `GIT_EAUTH`; and a request with credentials that the browser followed to another host through the proxy: "git http: <remote host> redirected a request that carried the user name and password or token to <host>, and the browser sent them there again, through the proxy <origin> (a web page cannot stop that): the request is stopped, and the credentials are forgotten. If <host> is not one of yours, revoke that token", with `GIT_EAUTH` (see Push and credentials).
- 403 from the proxy (whose 403 has no body, as the proxy of isomorphic-git answers it): "git http: the proxy <origin> refused the request to <host> (403): it forwards only the requests of git"; the page says "The git proxy <origin> refused the request to <host>".
  403 from the host: "git http: <host> answered 403: access denied (a private repository, or a rate limit)", or, after credentials, "git http: <host> answered 403: the user name and token may not do this (a push needs a token with the right to write to the repository)".
- 404: "git http: no git repository at <url> (404)", the URL that answered (the one a redirect went to, if any).
- 407: "git http: the proxy asks for credentials (407), which this VM does not support", with `GIT_EAUTH`.
- 413: "git http: the request is too large for [the proxy <origin> or for] <host> (413): a push of a pack this large cannot go this way".
- Any other status: "git http: unexpected http status code: <status>"; a 200 that is not the answer of a smart HTTP server: "git http: invalid content-type: ...".
- A push that the host answered 200, but whose report refuses the ref (`ng <ref> <reason>` of report-status, in the side band when there is one: a pre-receive hook that declined it, a protected branch of github.com, a token that may not change workflows): "git http: <host> refused the push of <ref>: <reason>; <host> says: <what the host said in the side band, its 'remote:' lines but those of progress>".
  libgit2 1.4.4 fails a push only when the pack was not unpacked, and gives a refused ref to a callback (`push_update_reference`) that Iceberg does not set: without this, `pushTo:` and the Push button would say nothing, and the commits would stay outgoing.

A 401, 403 or other status whose body is plain text (`text/plain`, not a page of HTML, of a proxy or a CDN) adds the first line of it, as "; <host> says: <text>", <host> the one that answered: github.com explains there what it refused ("Invalid username or token. Password authentication is not supported for Git operations.", "No anonymous write access.", "Permission to o/r.git denied to <user>.").

OSWindow-Web (version 4 and later) sets Iceberg's remotes to https, and version 7 sets its provider of credentials (see Push and credentials).
In the browsers, a clone through the proxy of the spec took 573 ms (Chromium) and 478 ms (Firefox), with 2 requests.

The clones live in the file system of the VM, in `/pharo/pharo-local/iceberg` say, and are kept with the image when it is saved in the browser (see The saved images): after a reload they are there as they were at the last save, consistent with the image's Iceberg; what was cloned or committed since is lost.

A commit needs a user, which libgit2 reads from the configuration of the repository, else from the global one, `$HOME/.gitconfig`.
In the browser `HOME` is `/pharo/home`, which is kept with the image like the clones, and has no `.gitconfig` at first: the first commit of an image shows Iceberg's dialog "Please provide Git missing properties", and with "Save properties as global?" checked it writes `/pharo/home/.gitconfig`, which every repository of that image then uses, also after a Save and a reload (unchecked, it writes the user into the repository's `.git/config`).
Each saved image has its own home, so a new image asks once again; the node VM reads the `HOME` of its environment, as a native VM does.
That dialog makes an LGitConfig, which frees itself when the garbage collector takes it.
In Pharo 13 and later LGitConfig has no free function of its own and inherits LGitExternalObject's `git_object_free`, which, called on a `git_config`, damages the configuration that the repository keeps: the next commit failed with "FFI callout trapped ... memory access out of bounds" (Firefox, the node VM) or crashed the tab (Chromium), and a native VM may crash too.
`packaging/emscripten/st/web-libgit.st`, which the site stages in `st/`, gives LGitConfig the `config_free:` and `freeFunctionSelector` of Pharo 12, which call `git_config_free`, when it still frees with `object_free:`; it leaves Pharo 12, a Pharo that frees configurations right, an image patched already and an image without LGit alone, and then compiles and logs nothing.
It is the one copy of that patch, and every image that the site runs gets it: the Console and the Notebook's kernel evaluate it at every boot (`web-repl.st` and `web-notebook.st`), whatever the image, a stock one opened from disk or a saved one of any build too, and `OSWebDriver class>>setUpLibGit` (OSWindow-Web 6) evaluates it where an image is set up for the world: at build time for the images of the site (which `node-try.sh` runs too), and on the world page for an image opened there or saved with an older OSWindow-Web, which it prepares again; the world boots its images as they are, prepared.
In an image with OSWindow-Web the two methods are extensions of that package, so that Monticello sees LibGit-Core unmodified and a load of LibGit-Core keeps them, and the `OSWindow-Web.st` of the site does not carry them.
The page prepares an image for the world by booting it as the Console does, which puts the two methods in LibGit-Core before `web-bootstrap.st` files the package in; `setUpLibGit` then finds them there (their comment names `web-libgit.st`) and compiles them again as extensions, once.
In an image without it, a stock one in the Console say, they go into the protocols of LibGit-Core that Pharo 12 has them in, rather than make a package OSWindow-Web of two methods, compiled without the announcements of the system, so that neither Monticello nor Iceberg sees LibGit-Core modified, nor Epicea a change (a load of another LibGit-Core removes them, and the next boot of the Console or of the Notebook compiles them again; the world does not evaluate `web-libgit.st` at its boots, but its images have the methods as extensions, which such a load keeps).
Their source goes to the `.changes` when they are compiled, about 400 bytes, once for each boot of an image that is not saved since (uFFI keeps only the pointer to the source of a callout that it generates at the first call); an image saved patched logs nothing more.
`web-libgit.st` also fixes `LGitConfig>>config_find_global_path:`, which every LibGit-Core from Pharo 12 to 15 declares `int git_config_find_global(String* out)`, where libgit2 1.4.4 takes a `git_buf *`, `{char *ptr; size_t reserved; size_t size}`, whose `ptr` it allocates and the caller disposes of.
Its one sender, `LGitConfig>>globalConfigurationPath`, gives it a zeroed String of 256 characters and answers it: libgit2 writes the `git_buf` into its first 24 bytes, so it answered 256 characters of binary junk, never the path nor nil (also when `HOME` has no `.gitconfig`, `GIT_ENOTFOUND`), and leaked the 256 bytes of the path at each call, natively and in the web VMs alike; given a shorter String, the callout overruns it in the heap of the image, and given one that is not zeroed, libgit2 writes through the junk it takes for `ptr` (a native VM crashes, a web VM traps the callout).
Nothing in Iceberg or LGit calls either method (Iceberg opens the global configuration with `git_config_open_global`, declared right): a user reaches them by evaluating them, `repository config globalConfigurationPath` say, in the Console, the Notebook or a Playground of the world.
`web-libgit.st` compiles both again where the callout still gives `git_config_find_global` something else than an `LGitBuf` (the 24-byte struct of LibGit-Core, which `getString:ifPresent:ifAbsent:` gives `git_config_get_string_buf`): the callout takes an `LGitBuf`, and `globalConfigurationPath` answers the path, `/pharo/home/.gitconfig` in the browser once Iceberg's dialog wrote it, or nil, and frees the buffer (`LGitBuf>>free`, `git_buf_free`, which 1.4.4 makes `git_buf_dispose`).
They go where `config_free:` goes, by the same rules: extensions of OSWindow-Web in an image that has it (OSWindow-Web 8, which takes them out of the snapshot of LibGit-Core, with Monticello's LibGit-Core still unmodified), else the protocols of LibGit-Core that the stock methods are in, without the announcements of the system; their source goes to the `.changes`, about 900 bytes, once for each boot of an image that is not saved since, as for `config_free:`; an image patched already compiles and logs nothing, and a load of LibGit-Core puts the stock methods back until the next boot of the Console or the Notebook, or the next preparation for the world.
The other callouts of LGit that take a `git_buf *` (`git_config_get_string_buf`, `git_object_short_id`, `git_diff_stats_to_buf`, and `git_patch_to_buf` in Pharo 15) declare it an `LGitBuf *`, and no image binds another function that fills a `git_buf`.
libgit2 adds 258.6 KiB of gzipped wasm; the default build is unchanged.

#### Push and credentials

A push, and a fetch or a clone of a private repository, needs credentials: on github.com, GitLab and Codeberg, HTTP Basic with a user name and a token as its password (SSH is out of reach of a browser).
The transport sends each request without them first, and takes a 401 as a challenge of Basic, whatever its `WWW-Authenticate` (the proxy of isomorphic-git drops that header); it then finds a user name and a password, and makes the same request again with `Authorization: Basic base64(user:password)`, as libgit2's own HTTP transport does:

1. the user name and the password of the remote's URL (`https://user:token@host/o/r.git`), once;
2. then libgit2's credentials callback (`git_transport_smart_credentials`, offered the plaintext type only, since Iceberg answers any other with an SSH key), which Iceberg answers from its store, `IceCredentialStore` (the credentials of the remote's host), else from its provider, `IceCredentialsProvider class>>providerType` (see below);
3. until the callback gives none (Iceberg's provider gives up at its third try), or five rounds: the 401 then fails as above.

Credentials that a host accepted go up front with the next requests of the same connection (the POST of the pack), never in a URL: every request goes to the URL without its user info, through a proxy or not.
They are only for the host of the remote's URL (its host and port): a 401 of another host, the one a redirect went to, fails with the message above, without asking Iceberg, which would give those of the remote's host (it looks them up by the remote's URL); use that host's URL as the remote.
A redirect of a request that carries them to another host: curl does not send them there (for such a request the node VM follows the redirects itself, and drops them for another host), nor does the browser across origins, so straight to the host they go nowhere else.
Through a proxy, though, a redirect stays on the proxy's origin (the proxy of isomorphic-git makes any `Location` a path of its own, `/<host>/<path>`), so the browser sends them again, and the proxy passes them on to that host: a synchronous `XMLHttpRequest` cannot refuse a redirect, nor say where it goes before it went.
Then the transport stops the request (its response is not used), forgets the credentials, and says which host may have got them, and the page says "<host> redirected a request with your user name and token to <other host>, and the git proxy <origin> sent them there: the request was stopped. Revoke that token if <other host> is not yours." (the worker's `failed`, credentials `redirected`).
So use a proxy that you trust, and a token of the least rights (see below).
The VM keeps them for one connection: it wipes them when libgit2 closes it (`git_remote_disconnect`, which a push and a fetch end with; libgit2 closes it when it connects again too), and when it frees the remote; `Module.onGitHttp` learns only whether a request carried some, never what.
The browser sets the header with `setRequestHeader` (a user name and password in the URL, or given to `open()`, go nowhere across origins), and asks the proxy first whether it takes it (a CORS preflight, which the proxy of isomorphic-git and that of the tests answer with `Authorization` among their allowed headers; a proxy that does not fails the request through it); in the node VM curl reads it from a file of mode 0600 in a directory of its own in `TMPDIR` (`-H @file`), which is removed after the request, so that it is not on the command line.

Iceberg's own provider, `IceTipInteractiveCredentialsProvider`, opens its dialog inside libgit2's callback, and waits: a web VM gets no input, and draws nothing, until a callback has returned (see The FFI), so that dialog would hang the page, and with nothing to answer it in the Console and the Notebook the VM spins until the page closes.
So `packaging/emscripten/st/web-libgit.st` (which the Console and the Notebook's kernel evaluate at every boot) makes that provider `IceNonInteractiveCredentialsProvider`, which gives the stored credentials and else none: in the Console and the Notebook, store them before a push,

    IceCredentialStore current
        storeCredential: (IcePlaintextCredentials new username: 'me'; password: '<token>'; yourself)
        forHostname: 'github.com'

and the world's images have `OSWebCredentialsProvider` (OSWindow-Web 7, `OSWebDriver class>>setUpGit`): inside the callback it gives the stored credentials, or none, and asks once the callout has returned, in the next cycle of the world: Iceberg's dialog ("Please log in to <host>", Token for github.com) opens after the push failed, and what it is given is stored (its checkbox, checked by default) or kept for the session of the image (forgotten before a save), so that the next push takes it at once.
Outside libgit2's callback, as when the Iceberg plugin of GitHub asks, it is Iceberg's own provider.
A provider chosen otherwise is left alone.
In the browsers, a push that has no credentials returned in 256 ms (Chromium) and 238 ms (Firefox), and the dialog opened after it.

`IceCredentialStore` keeps what it stores in plain text, in the image and in `FileLocator localDirectory / 'iceberg' / 'credentials.fuel'`, `/pharo/pharo-local/iceberg/credentials.fuel` in the browser: a Save keeps both in the browser's IndexedDB, which every page of the same origin shares (every GitHub Pages site of an account), and a Download carries them.
Use a token of its own for this, with the least rights (a fine-grained token of GitHub limited to one repository, say) and an expiry, and remove it from the store (or uncheck the store in the dialog) on a computer that is not yours.

The credentials go only through a proxy that the user chose: through My proxy, or straight to the host with None (TLS goes all the way to it), never through the site's default, a public proxy that the user did not choose, which, and the services in front of it (Cloudflare, for the proxy of isomorphic-git), could read them.
While the proxy is the site's default, the worker sets `Module.gitHttpCredentials` false, and the transport refuses credentials at the first 401, before Iceberg is asked (so no dialog asks for a token that would not be sent), with the message above; the page says "<host> asks for a user name and token, which this page sends only through a git proxy you chose: the site's default, the public proxy <origin>, would see them. Choose it, or your own, then try again", with Settings and a button "Use <origin> for them" (the world page's notice has that button alone), which makes the site's proxy My proxy (`PharoGitProxy.useForCredentials`, for every page of the site, as Settings would): the user then pushes again, through the proxy that they chose with that button.
The first request that carries credentials through a proxy says so once per proxy: "The user name and token that <host> asked for go through the git proxy <origin>, which can read them." (`pharo-wasm.gitCredentialsNoted` remembers the proxy told).
That choice, and that note, live in the `localStorage` of the origin, which every page of it can change, as it can read the store of credentials in IndexedDB: the origin is the boundary, not the page.
A user name and password in a remote's URL follow the same rule, and go in the header too, only after a 401.
But a token in a remote's URL does not stay with the transport: Iceberg keeps the URL in the repository's `.git/config` (under `/pharo`, saved in IndexedDB with the image, and in a Download), in the image (the remote), and prints it in `PharoDebug.log` and in the debugger's stacks; prefer Iceberg's store, or the world's dialog, and never share an image, a Download or a log that has such a URL.
A proxy of plain http:// is refused for credentials unless it runs on this computer (localhost, [::1], or a numeric 127.x.y.z: not a name that starts with 127.), where nothing else sees them.
The check is made again at each request that would carry credentials given before, with the proxy in effect then: through a proxy that may no longer have them, the request goes without them, and its 401 fails with the refusal.
The node VM has no such page: its proxy, `PHARO_WASM_GIT_PROXY`, is the user's own, and `Module.gitHttpCredentials` is not set.
The 401 that the transport answers with credentials is no failure for the page (`onGitHttp`'s `retried`), so it shows no notice for it.

#### Pull

A pull is a fetch (git-upload-pack) and Iceberg's own merge (`IceLocalBranch>>pullFrom:`, `IceMerge`), at the level of the definitions of the code, then a checkout of the result (`git_checkout_tree`): it needs nothing of the transport but the fetch, and credentials only for a private repository.
A fast-forward loads the commits that the server got into the image and the working copy; with branches that diverged, a push first fails with `IceRemoteDesynchronized` (libgit2 refuses it after the advertisement, before any POST), the pull makes a merge commit of two parents, and the push of the merge lands.
A merge that has conflicts asks how to resolve them in a dialog of Iceberg (`IceMergeResolutionRequest`, whose default action opens a modal `IceTipMergePresenter`, or `IceTipMergeMorph` in Pharo 12), which only the world shows: in the Console and the Notebook nothing would ever answer it, and the pull would never return.
So `web-libgit.st` compiles that default action again, once (Iceberg's own kept as `#webWorldDefaultAction`, in the same protocol and package, without the announcements of the system, so that Monticello does not see Iceberg modified): in a world it is Iceberg's, without one (Morphic's UIManager does not draw) it signals `IceMergeAborted` at once, "Merging <commit> into <commit>: the merge has conflicts, which Iceberg resolves in a dialog that only the world shows (world.html): pull there, or merge by hand; nothing was merged", with the head, the working copy and the image as they were (the fetch has brought the commits of the server, which are incoming).
Once: a default action whose source names `web-libgit.st` is left as it is.
Before OSWindow-Web 8 the file looked for 'compiled by web-libgit.st', which its own default action did not say (it said 'Compiled by' and broke the line), so each evaluation after the first compiled both methods again, and `#webWorldDefaultAction` became a copy of the default action of the file, which in a world sends `#webWorldDefaultAction`, itself: a merge with conflicts in the world recursed without end.
An image evaluated so twice and saved kept it, a stock image that the page prepared for the world above all (its boot as the Console, then `setUpLibGit`), and it cost about 1.3 KB of `.changes` at each later boot of the Console.
Where `#webWorldDefaultAction` sends itself, `web-libgit.st` now compiles it again from Iceberg's own default action, which it finds through the `.changes`: the preamble of each source logged there points to the source it replaced (`prior:`), so the versions of `#webWorldDefaultAction`, then those of `#defaultAction`, lead to the first one that does not name `web-libgit.st` (the copy that the first evaluation logged, or Iceberg's in the `.sources`); where there is none (a condensed `.changes`), the method aborts the merge as without a world, rather than recurse.
The world page prepares an image of version 7 again, booting it as the Console, so its saved images get it back at their next world boot, and the Console and the Notebook at their next boot.
The callouts of a pull and a push are adapted as those of the other flows (no other function than those of `adapted-66.txt`).

#### Clone from GitHub

Iceberg's "Clone from github.com" (`IceTipGitHubRepositoryPanel`) clones over git, then asks GitHub's REST API whether the repository is a fork, to add its parent as a remote too (`getGitHubRepository`).
That request goes through Zinc, which needs sockets and name resolution, which the web VMs do not have: it fails with `NameLookupFailure: cannot resolve 'api.github.com'`, which Iceberg does not catch, so the clone ended in that error and the repository it cloned was not registered.
Since OSWindow-Web 10, `web-libgit.st` keeps Iceberg's method as `#webGetGitHubRepository` and compiles a `getGitHubRepository` that answers nil on a `NetworkError`, as Iceberg does for a private repository: the clone has its remote, without that of the parent of a fork.
Once, in Iceberg's protocol and package, without the announcements of the system, as the default action of the merge above; the world page prepares an image of an older version again, so its saved images get it too.
"Clone remote repository" with the `https://` URL never asked the API, and Metacello's `github://` repositories clone over git only.
Iceberg's other uses of GitHub's API (its pull requests, the removal of remote branches) still fail so in the web VMs.

### What else differs

- The Release build defines NDEBUG, as CMake's Release flags do: with the asserts, a 1M-deep recursion took 34 s instead of 1 s.
- With `WASM_FFI=OFF`, the image uses its NullFFIBackend, and the support primitive that the image calls at every start to initialise its callbacks does nothing, silently.
- `getaddrinfo` is disabled (`EAI_FAIL`): Emscripten's version fails in wasm64 with a JavaScript TypeError, which ends the VM.
  Name resolution fails instead with an error that the image can catch; HTTP requests go through the fetch of the host instead (`docs/WebFetch.md`), and WebSockets through its `WebSocket` (`docs/WebSocket.md`).
- `aio` sets no `F_SETOWN` or `SIGIO`, and does not `fsync`.
- The microsecond clock has a resolution of 1 ms (`Date.now()`), and `ioHighResClock()` answers monotonic nanoseconds.
- The image attributes 1001, 1002 and 1003 are `unix`, `Emscripten` and `wasm64`, and the platform is `Unix64Platform`.
- The path of the VM is its argv[0] when no file has that name: `/pharo/pharo` in the pages, so that `Smalltalk vm directory` is `/pharo`.

### The web pages

The files of `web/`, from `packaging/emscripten/web`:

- `index.html`, the Console page, and `page.js`, which drives its VM; `notebook.js`, its Notebook tab, with `notebook-lib.js` (the Markdown renderer, the sanitizer of markup, the `.json` format), `notebook-st.js` (what is Smalltalk: the brackets, the highlighter, the `.st` format, the example) and `nb-kernel.js` (the client of the kernel).
- `world.html` and `world.js`, the world page, with `keymap.js` (the keys of the page as the keycodes, scancodes and modifiers of SDL2, which OSWindow numbers them as) and `display-worker.js` (the display of the WebDisplayPlugin, in the worker).
- `vm-worker.js`, the worker of every VM, with `vm-driver.js` (the slices, the stdio devices and `/dev/nbevents`), `vm-storage.js` (the saved images in IndexedDB, which the pages read too) and `catalog.js` (the images of the site, from the manifest, for the worker and the pages); `open-image.js`, which reads the images of the user's own; `images.js`, the Images dialog, and `git-proxy.js`, the git proxy of Settings and its dialog, which the Console and the world page share; `pharo-logo.png`.
- `pharo-web.js` and `pharo-web.wasm`, the VM; `manifest.json`; `THIRD-PARTY-NOTICES.txt`; `image/`, the images, their `.changes` and `.sources`, gzipped; `st/`, `web-repl.st`, `web-notebook.st`, `web-libgit.st`, `web-bootstrap.st` and `OSWindow-Web.st`.

`manifest.json` (`packaging/emscripten/tools/stage.mjs` says every key) lists the files of the default image in `files`, and the catalog of the site's images in `images`, also when there is one: for each its `id`, `label` ("Pharo 13.1"; an extra image whose label an image before it has, the default one first, gets its id after it, "Pharo 15 (batteries)"), `pharo` ("13.1", from the name of its `.sources`), `pharoBuild` (from the name of its zip), `world` and `webPackage`, and its `files`; the default one has `default: true`, and `imageId` is its id.
The images are sorted by release, the default one first among those of its release, then by id.
`extraSources` lists the `WASM_EXTRA_SOURCES`, and `gitProxyDefault` is the site's default git proxy (`""` for none).
`catalog.js` is its only reader in the pages and the worker, and makes a catalog of one image of the manifest of an older build.

The page compiles `pharo-web.wasm` once, and gives it to every worker it starts (`packaging/emscripten/web/vm-worker.js`).
The worker fetches the files of the image it boots, as `manifest.json` lists them, inflates them as they come (DecompressionStream), writes them into `/pharo` in memory, after the files that a saved image keeps and the placeholders of the libraries, and boots the image in one of three modes (`PharoVMDriver.vmArgs`): `console`, the REPL, `--headless /pharo/Pharo.image --no-default-preferences st --no-source /pharo/st/web-repl.st`; `notebook`, the same with `web-notebook.st`; and `world`, `--headless /pharo/Pharo.image --no-default-preferences --interactive`, with a display.
`--no-source` keeps the script, which is filed in at every boot, out of the `.changes`; it first evaluates `/pharo/st/web-libgit.st` (see libgit2).
What the VM writes to stdout and stderr is posted at the end of every slice, and the worker pauses the VM while more than 1 MiB of it is not acknowledged, until less than 512 KiB is: the page acknowledges what it rendered, or, while it is hidden and gets no animation frames, what it received.
Stdin is Emscripten's terminal device with its read and poll replaced: a read never blocks, and the REPL waits with `waitForData`, so the VM sleeps until the page sends a line.
Stop calls `vm_interrupt()`, which signals the semaphore that the REPL, or the kernel, registered with the WebHostPlugin.
When the image saves, the image file access handler tells the host (`Module.onPharoHost`), and after the slice the worker stores the image, its `.changes` and the files of `/pharo` in IndexedDB, in the slot that the VM is bound to: the one it booted, else a new one.
The database belongs to the directory of the site: `pharo-wasm` for a site at the root of its origin, and `pharo-wasm:/dir/` for one in `/dir/`; it stays at version 1, with its one object store, `files`.
A slot is `main` or an id of `newId()`; the keys of `main` are those of the single image of before (`meta`, `Pharo.image`, `Pharo.changes`, `Pharo.sources`), and those of another slot have the prefix `slot/<id>/`.
Each slot has `meta` (its record: the id of its last save, its slot, its sizes and dates, the build and the version of OSWindow-Web it was saved with, the name of its `.sources`, its Pharo version, the catalog entry it came from, and its origin), `Pharo.image`, `Pharo.changes`, `Pharo.sources` (only when it has its own), `Pharo.tree` (its files: `{v: 1, entries, data}`, one record whose entries `[path, kind, mode, mtimeMs, offset, length, linkTarget]` index one Blob of their bytes) and `Pharo.name`, which only a rename or the creation of the slot writes, so that a save never undoes a rename.
One more key, `last`, names the slot booted or saved last.
A save writes the whole slot in one transaction; a new slot always gets a new id, never `main`, which a page of the build of before would overwrite without a guard.
The `.changes` of a slot, stored on its own, is guarded by the per-save id of its slot, so that a tab never pairs its `.changes` with the image of another tab, and pages on different slots never interfere.
In the Console, the worker names the file `/pharo/.pharo-web-world` in `PHARO_WEB_WORLD_FILE`, and the REPL writes there whether the image has OSWebDriver, and its version, when it starts and before it saves: so the page knows whether the image can open the world.
A worker in `notebook` mode boots the image of the Console, a saved one too, but never stores anything: it ignores the VM's saves, `save`, uploads and preparations.

The messages between a page and its worker:

- page to worker: `init` (the compiled module, the manifest's URL, the build, the mode, the slice, whether to keep images, the image to boot: an upload, a saved slot or an image of the site, and the name of the slot it will make, a preparation, a display, the git proxy, the network), `input`, `eof`, `interrupt`, `save`, `saveAs` (the name of a new slot for the next save), `ack`, `fs`, `download`, `resetStorage` (one slot, the one bound, or all), `flush`, `display`, `gitProxy` (`null` for the site's default, `''` for none, or a URL), and `network` (whether the image may use it, at once, also before `ready`);
- worker to page: `progress`, `ready` (what was booted: the slot, the catalog entry, the Pharo version, and what was missing of what was asked; the proxy in effect and the site's; whether the network is on; and what the VM has), `output` (text of fds 1 and 2, bytes of fd 3), `state`, `tick`, `interrupted`, `edited`, `storing`, `saved` (the slot, whether it was made, the files kept or why not), `prepared`, `superseded`, `reset`, `exit`, `crash`, `fs-result`, `file`, `error`, `display` and `git` (the first request of the VM, and a failed one, with its host, proxy and status, from `Module.onGitHttp` of the transport).

The notebook kernel reads its requests on the VM's stdin, one JSON line each (`run {rid, name, code}`, `ping`, `stop-background`), and writes its events on `/dev/nbevents` (`hello`, `start`, `display`, `clear`, `stream`, `error`, `done`, `pong`, `stopped`, `bad-request`), which the worker posts as fd 3; the requests are checked strictly, and the page checks every event before it allocates anything for it.

What the user opens is read by `open-image.js`, which the pages load: it reads the central directory of a zip, inflates its entries with `DecompressionStream('deflate-raw')` (and takes stored ones as they are), pairs the files, and checks the image's header before the VM is touched.
The page gives the files to a new worker in `init.upload` (`{image, changes, sources}`).
A `.sources` of the image's own goes to `/pharo/<its name>` instead of the site's, which is then not fetched, and the saved image keeps it in IndexedDB under the key `Pharo.sources` of its slot.
A slot or an upload without one gets the `.sources` of its name that the site serves, of any of its images or of `extraSources`: the name its slot recorded, or the one that the bytes of the image hold (`Pharo<v>-<bits>bit-<commit>`), else the default image's; when the site does not serve that name, the VM gets none, and the page says that the source of the system's methods shows decompiled.
On the world page, `init.prepare` boots an image that has no OSWindow-Web, or an older version of it, with the REPL, which evaluates `CodeImporter evaluateFileNamed: '/pharo/st/web-bootstrap.st'. Smalltalk snapshot: true andQuit: false`; the worker answers `prepared {error, saved}`, and the page then boots the world from the saved image.

### The world

The Pharo world draws itself into a Form, and the VM only blits it.
SDL2's Emscripten driver expects the DOM of the main thread, and the image's SDL2 driver blits through SurfacePlugin; the world page needs neither, and the VMs have neither (`WASM_SDL2` is gone, see Settings).
The world image has the OSWindow-Web package (`packaging/emscripten/st/OSWindow-Web`): OSWebDriver, a backend window and a Form renderer, which a startUp: hook picks whenever the page gives a display, and the extension of AthensCairoSurface that copies cairo's pixels into a Form.
It keeps the FreeType fonts of the image, unless the build has no FreeType, and then gets bitmap fonts: `OSWebDriver>>setUpImage` takes the fonts the build gives from `webimage-fonts.txt`, and the manifest says which (`fonts`).
The package is at version 8 (`OSWebDriver class>>packageVersion`, the manifest's `webPackage`): version 2 kept the FreeType fonts, 3 added the AthensCairoSurface extension, 4 makes Iceberg's remotes https:// ones, 5 draws the world in device pixels on high-density displays, 6 gives LGitConfig the free function of Pharo 12, 7 gives Iceberg `OSWebCredentialsProvider`, which asks for the credentials of a push outside libgit2's callback, and 8 gives `git_config_find_global` the `git_buf` it fills, and Iceberg's own dialog of the merge back in a world where an earlier `web-libgit.st` made it call itself (see libgit2, and Pull); an image saved with an older version is prepared again when the world page opens it.
The native Pharo VM prepares it at build time, which is fast and keeps the world image independent of the VM being built; it is prepared again when a class of the package changes, comes or goes.

`src/emscripten/plugins/WebDisplayPlugin.c` is a builtin plugin of 13 primitives.
The image blits each damaged rectangle of its 32-bit Form into the frame, an RGBA copy, and presents the frame once per Morphic cycle.
The dirty rectangles (up to 64, then their bounding box) go to the page, and the slice ends, so that the canvas shows them at once.
The page's events come back as records of 8 integers, in a ring of 256 records, and each one signals the image's input semaphore.
The title, the cursor (1-bit Forms, as RGBA), the clipboard and the focus go to the page as well.
In the worker, `display-worker.js` paints the dirty rectangles, straight from the VM's memory, into the OffscreenCanvas that the page transferred to it.
`world.js` sends it the size of the canvas, in CSS pixels and in device pixels, and the input, which `keymap.js` maps to the keycodes, scancodes and modifiers that OSWindow takes (SDL2's).

A stock image cannot open the world page as it is: its world starts through OSSDL2Driver, the driver of the desktop VMs.
The world page prepares the stock images that it opens, and the Console offers to ("Prepare for the world"): both run `packaging/emscripten/st/web-bootstrap.st`, which files in the package and sets up the fonts, Iceberg's remotes and provider of credentials, and LGitConfig, and then save.

### Pharo versions

A local build runs the pinned Pharo 12 image (build 1599) by default.
The site of GitHub Actions offers Pharo 15 (Pharo15.0-SNAPSHOT build 117, `053a562682`), its default, Pharo 14 (Pharo14.0-SNAPSHOT build 785, `74f3a1b398`), Pharo 13.1 (Pharo13.0-SNAPSHOT build 749, `d7c6f761d5`), the batteries image (build 117 with more projects, `batteries`, [Batteries.md](Batteries.md)) and the Bloc image (build 117 with Bloc and Toplo, `bloc`, [Bloc.md](Bloc.md)), each prepared for the world, and serves the `.sources` of Pharo 15 builds 41 and 50 (`Pharo15.0-64bit-4e572fe.sources`, `Pharo15.0-64bit-b85960f.sources`), the images it had before, for the images that browsers saved from them.
Build 50 lacked `StMethodBrowser class>>#browseImplementorsOfAll:` and `#browseSendersOfAll:`, which the senders and implementors commands of its own browser send (a DNU, natively too); build 117 has them, and so has Pharo 14.
Lane 80 runs the world on every image of a site, and Pharo 12 and 15 images were also opened from disk on either page.
The VM is the same; what differs is the Smalltalk of the pages (`packaging/emscripten/st`), which works with all of them; the differences below were found between Pharo 12 and 15:

- Pharo 15's command line (Clap) takes a single file after `st`, with `--save` and `--quit` as its own options, and a file only after `st`: the world image is prepared with `st --save --quit prepare-web-image.st`, which finds its directories in `PHARO_WEB_ST_DIR` and `PHARO_WEB_IMAGE_DIR`.
- Pharo 15's chunk reader takes one method per `methodsFor:` section, so `web-repl.st`, `web-notebook.st` and the `OSWindow-Web.st` that `prepare-web-image.st` writes (the same from both versions) give each method its section, and define every class before its methods; `web-notebook.st` is ASCII, since Pharo 15 mangles the other characters of a file-in.
- Pharo 15 handles errors through `ErrorHandler default`, opens its world in `UIManager class>>startUp:` (so OSWebDriver registers for an earlier startup), and does not boot with an empty `.changes`: the pages give an image opened without one a `.changes` that holds only its version header, `"VERSION:1.0"!`.
- The libraries of the registry are those both images bind: they bind the same functions of cairo and FreeType, and each binds one function of libgit2 that the other does not.
- Pharo 13 writes a `pharo-local` directory next to the image when it is prepared at build time, which the build removes before the image is staged.

## Tests

`make wasm-check` runs `tests/wasm/run-lanes.sh`, which runs every `tests/wasm/lanes/*.sh` in order; `sh tests/wasm/run-lanes.sh 20 60` runs only the lanes whose names start with 20 or 60.
A lane that cannot run here is skipped, with the reason, and the run ends with the list of the lanes and of the checks that were skipped.
`make wasm-check` gives the lanes `NODE`, `WASM_DIR` (the build directory), `GEN` (the generated sources), `HOST_PHARO` (`WASM_HOST_PHARO`), `SRCDIR` and `TEST_DIR` (`build-wasm/tests-run`).
Run by hand, `run-lanes.sh` defaults them for `build-wasm`, except `HOST_PHARO`, which stays empty unless it is given: the checks that need a native Pharo VM are then skipped.
The lanes are meant for Release builds.
On the machine the port was made on, the 23 lanes passed in 13 minutes on the site of three images with libgit2 (lane 61 took 5 of them), and the 22 that a site of the pinned Pharo 12 with libgit2 runs (68-simdjson skips it) in 11 minutes; without libgit2, lane 66 is skipped.
Lane 69, added since, is not in those times: it took 255 s in a run of all the lanes on a build of the pinned Pharo 12 (with libgit2 off), and 257 s on its own with Pharo 15; lane 71, added later, took 196 s on its own with Pharo 15, lane 73 66 s, and lane 74 about 180 s (99 s before the review added its tests).
The times below are those of an earlier run, on a Pharo 12 build with libgit2 and `NOTEBOOK_IMAGES` of a Pharo 15 image (9 minutes of lane 61), but for lane 66, of the site of three images:

| Lane | What it checks | Checks | Time |
|---|---|---|---|
| 05-build-rules | the rules of `GNUmakefile` and `cmake/emscripten/webimage.cmake`, in small trees where stand-ins of cmake, emcmake, the Pharo VMs and the specs log what they are asked to do: what is configured, generated or prepared again when a setting (those of the interpreter and of its memory, which are the defaults, the libraries', `WASM_DEPS_DIR` and those of the images and the git proxy too), the initial cache, a `.st` file or a class of OSWindow-Web or `web-libgit.st` changes, comes or goes, the refusals of bad images, ids, `.sources` and proxies, an extra image prepared once in a work directory of its own, the fonts of the world image, the patch of libffi, the guard of `WASM_BUILDDIR`, the refusal of `WASM_SDL2`, and which specs `make wasm-check-browser` runs; then `stage.mjs` on a catalog of images (the default at its URLs of before, an extra one under `image/<id>/`, the labels, builds and order of `manifest.images`, an extra `.sources`, the checks of the ids, of the `.sources` and of OSWindow-Web, and a build id that follows the build of an image); it needs GNU make and cmake, and builds no VM | every rule | 13 s |
| 10-types | `tests/wasm/check-types.sh` compiles the generated interpreter with `sqVirtualMachine.c`, `client.c` and `sqExternalSemaphores.c` as one translation unit: every interpreterProxy slot and prototype must have the interpreter's type; both link commands of the CMake tree (Unix Makefiles or Ninja) carry `-Wl,--fatal-warnings`, and neither module has a signature mismatch stub | 0 errors | 1 s |
| 20-smoke | `tests/wasm/wasm-smoke.sh`, S1 to S22 with the node VM: the exact output of `eval` and `st`, the platform and the FFI backend, files, the environment (`setenv` through the FFI), Delays, preemption, deep recursion, a growing heap, a snapshot reloaded in WebAssembly and natively, exit statuses, time zones, the builtin plugins, the slices and where old space is placed | 28 | 24 s |
| 22-old-space | `tests/wasm/st/oldspace-window.st`, `oldspace-regrow.st` and `permspace.st` with the node VM: old space ends in an `OutOfMemory` at the end of its window, and the young objects stored at its top survive a scavenge; the largest window of a 32-bit memory, [1 GB, 2 GB), filled too, and a larger one refused; a freed segment at the top is used and grown again; the perm-space primitives fail | 5 | 18 s |
| 25-session-id | `tests/wasm/session-id.mjs`: a snapshot booted again within the same second gets a session ID of its own and refuses the old session's file handles; the C streams are flushed on exit | 8 | 2 s |
| 30-engines | S2, S8 and S9 again, in Liftoff code only (`--liftoff-only`) with a 900 KB stack, and in a worker thread with a 1 MB stack, the stack of a browser worker; S2t checks that V8 compiled nothing with TurboFan, and fails when the V8 flags of the lane do not reach node | 8 | 17 s |
| 40-bench | `tests/wasm/bench.sh`: the measures below, next to reference numbers; it fails when 300k-deep recursion takes 1 s, when `eval '3+4'` takes 1.5 s, or when 2 s of computing run in fewer than 10 slices | 8 | 13 s |
| 50-prim-audit | `tests/wasm/prim-audit.mjs` reads `pharo.wasm`: the named-primitive lookup answers the trampoline tables, every primitive is called through a `() -> ()` function, every function pointer is at least 1024, nothing goes through `-sEMULATE_FUNCTION_POINTER_CASTS`, the builtin modules are the expected ones (29 by default, with the SimdJSONPlugin, the SimdUTFPlugin, the TimSortPlugin, the UtilsPlugin, the CMarkPlugin, the SimdCSVPlugin, the PCRE2Plugin, the CairoPlugin, the Matrix2x3Plugin, the BMPReadWriterPlugin and the ZipPlugin; 30 with the MD5Plugin), and the 20 support primitives of `src/ffi` are there | every row (587 by default, of which the PCRE2Plugin's 16 (12 primitives and the 4 module functions), the Matrix2x3Plugin's 9, the BMPReadWriterPlugin's 4 and the ZipPlugin's 8, the UtilsPlugin's printing and reading of numbers, blocks of SHA-256 and 2 lookups in method dictionaries, and `primDigitGcd` of the LargeIntegers plugin; 593 with the MD5Plugin's 6) | < 1 s |
| 55-webdisplay-unit | `tests/wasm/webdisplay-unit.c` on the frame code of the WebDisplayPlugin, then its primitives on bad arguments in the node VM | 235 + 34 | 2 s |
| 56-memory-unit | `tests/wasm/memory-unit.c` drives `src/emscripten/memoryEmscripten.c` as Spur does, against a stub of `pharovm/pharo.h`: fixed spaces, segments that grow again where freed ones were and come back zeroed, old space that never leaves its window, and a first segment larger than the window | 55 + 2 | 1 s |
| 58-ffi | `tests/wasm/st/ffi.st` with the node VM: callouts to the C library and to the FFI test library, scalars, a variadic function, structures by value, callbacks, reentrant ones 50 deep, results declared wider than the function's, the declarations that the adapter adapts (traced with `PHARO_WASM_FFI_TRACE=1`), and exactly two guarded failures and one of the adapter, each with its one line on stderr; a bench of 10000 `strlen` callouts (`WASM_FFI_BENCH_MS`, default 10000); then a 2 s loop in a callback must end no slice (`PHARO_WASM_STATS`) | 3 (26 in `ffi.st`) | 9 s |
| 59-ffi-clean | the stock image and the world image boot, run `tests/wasm/st/ffi-session.st` (the image's own callouts: the environment, getpid, strerror, a qsort with a callback), save, and run it again on the saved image, then draw text with the image's default font, all without a line of the guard or anything on stderr; a negative control, one mismatched callout, shows that such a line would be seen; and `ffi-symbols.st` says that the registry has every function that the image binds in a library of the registry | 12 | 27 s |
| 60-vm-harness | `tests/wasm/vm-harness.js`: the web VM and the REPL through `vm-driver.js`, in node, with the default engine and then in Liftoff code only; the events of the host (`host-events.js`): 20 signals of a sleeping VM wake a process in a median under 5 ms (18 of them in that time), a signal while the output is paused waits for `resumeOutput()`, and the services shut down once at an exit and at a crash | 35 + 35 | 36 s |
| 61-notebook-harness | `tests/wasm/notebook-lib.test.mjs` on the libraries of the Notebook (the brackets, the highlighter and their fuzz, the `.st` and `.json` formats, the frames of `/dev/nbevents`, the PNGs, the sanitizer, in linear time) and, with `HOST_PHARO`, the highlighter against the image's own scanner; then `tests/wasm/notebook-harness.js`, the kernel through `vm-driver.js` (requests, values, errors, Stop, output credit, encodings, rich output, background processes, snapshots, the end of stdin; the FFI, cairo and FreeType of the build) and the page's client against the real `vm-worker.js` in worker threads (the queue, Stop and its watchdog, restarts, exits, floods, uploads, the saved image, the slot that the Console names), with the default engine and in Liftoff code only, on the stock image and on each image directory of `NOTEBOOK_IMAGES` | 28 + 65 + 65 per image | 548 s (2 images) |
| 62-web-repl-regress | `tests/wasm/web-repl-regress.js`, through `vm-driver.js` as lane 60: a Stop of an evaluation that has not started yet, a Warning that nothing handles, where a syntax error is, and the file in which the REPL tells the page about its image | 4 | 3 s |
| 64-freetype | `tests/wasm/st/ft-parity.st` on the stock and world images: FreeType 2.15.0 draws a line of the default font with the 688 pixels and the hash of the golden file of the image's version (`tests/wasm/golden/ft-p12.txt`, `ft-p15.txt`); with FreeType hidden (`PHARO_WASM_FFI_HIDE=freetype`) the image falls back to StrikeFont; a note of what FreeType costs a boot | 4 | 10 s |
| 65-cairo | `tests/wasm/st/athens-parity.st` on the world image: shapes, FreeType text, a repeated gradient, a Roassal canvas, a Mondrian and a PNG drawn by cairo 1.18.6, against the golden hashes (`athens-p12.txt`, `athens-p15.txt`); the functions the adapter adapts (`adapted-65.txt`); with `PHARO_WASM_FFI_ADAPT=0` the gradient fails as a primitive; the stock image, without SurfacePlugin, fails cleanly; with cairo hidden, a SymbolNotFoundError | 5 | 20 s |
| 66-libgit2 | `tests/wasm/st/iceflow.st` on the stock and world images: a repository, a package, two commits and a diff, the log, a branch, the status and a file:// clone through Iceberg, against the golden output of the native VM (`iceflow-p12.txt`, `iceflow-p15.txt`); `tests/wasm/st/git-identity.st` on each world image of the site, in an empty `HOME`: a first commit through Iceberg's dialog of the missing properties, global, then a full garbage collection and two more commits (`git-identity.txt`), LGitConfig frees with `config_free:`, whose callout is `git_config_free`, `globalConfigurationPath` answers nil before the dialog and `HOME/.gitconfig` after it, through extensions of OSWindow-Web, logged, that free the `git_buf`, the default action of `IceMergeResolutionRequest` is the one of `web-libgit.st`, with Iceberg's own in a world, a second set up compiles nothing, and a `#webWorldDefaultAction` that sends itself, as an earlier `web-libgit.st` left it, is Iceberg's own again after one more; the same flow on each stock image booted as the Console boots it (`web-repl.st`, a line of its REPL) and as the Notebook's kernel does (`web-notebook.st`, a cell), with `web-libgit.st` next to them, which their boot must have evaluated; each stock image booted as the page boots one that it prepares for the world (as the Console, then `web-bootstrap.st` with the site's `OSWindow-Web.st`), after which `config_free:`, `config_find_global_path:` and `globalConfigurationPath` must be extensions of OSWindow-Web, not in LibGit-Core, which Monticello sees unmodified, and `#webWorldDefaultAction` Iceberg's own, which does not send itself; and on each stock image the control, a commit of which fails once the LGitConfig is finalized when it frees with `object_free:`, and whose `globalConfigurationPath` answers 256 characters of a `git_buf`, not a path; the adapted functions (`adapted-66.txt`) and the control without the adapter; a git:// clone of an unresolvable host fails cleanly; with git2 hidden, a SymbolNotFoundError; with the smart-HTTP transport and a `git http-backend`, `tests/wasm/st/git-http-clone.st` clones over HTTP (curl) from `tests/wasm/lib/git-http.mjs` a remote named without its `.git`, which the server redirects, taking the redirect for the pack, and a missing repository fails with the 404 text; `tests/wasm/st/git-http-push.st` pushes to `git-http.mjs --push --auth`, which asks for HTTP Basic credentials as github.com does, from the stock image booted as the Console boots it (straight to the server) and from the world image (through the proxy of `git-http.mjs`): without credentials the push fails with the 401 of none given, with a wrong password stored with the refusal and what the server said, with the right one in Iceberg's store, with those of the URL of a remote, and with a provider that gives a wrong password then the right one, it pushes (a 401, then the same GET and the POST of the pack with an `Authorization`; two rounds for the latter), a second push through the same git_remote, once nothing is stored, fails with the 401 of none given (the close of the connection forgot the credentials), and the server's own git logs the commits, while no request line or log has the credentials, curl read them from a file (a wrapper of curl logs its arguments) and that file is gone; then a pull fast-forwards to a commit that the lane made on the server, and after a local commit and another on the server the push is refused, the pull merges (2 parents, both methods loaded) and the merge pushes, and a pull whose merge conflicts fails at once with `IceMergeAborted`, the repository as it was; `tests/wasm/st/git-http-hosts.st` (`git-http.mjs --mover`): credentials stored for a host that redirects (its advertisement, or the request that carries them, straight and through the proxy) never reach the git server, credentials never go through a proxy of plain http:// on another computer, and a push that a pre-receive hook declines fails with the transport's 'refused the push of refs/heads/master'; skipped without libgit2 | 13, and 5 for each image of the site (28 for three) | 111 s |
| 68-simdjson | the SimdJSONPlugin (`docs/SimdJSON.md`) with the node VM: it is built in, `plugins/SimdJSONPlugin/tests/load-simdjson.st` loads the groups `Core` and `Tests` of the submodule `plugins/SimdJSONPlugin/simdjson.st` with Metacello (`SimdJSONReader` a subclass of `SimdJSONMapper`), the plugin answers the platform `emscripten`, the implementation `fallback` and simdjson 5.0.5; `SimdJSONWriter` writes a value that the plugin writes in part and the image in part (a Set, a Fraction); `tests/wasm/st/simdjson-lane.st` runs the package `SimdJSON-Tests` but `SimdJSONSlowTests` with no failure; a document of 17 MiB is refused under the default input cap, read without it and written back; then the same tests in pharo-web through `vm-driver.js` and the REPL, as lane 60; skipped without `FEATURE_PLUGIN_SIMDJSON` or on an image older than Pharo 15 | 7 | 15 s |
| 69-simdutf | the SimdUTFPlugin (`docs/SimdUTF.md`) with the node VM: it is built in, `plugins/SimdUTFPlugin/tests/load-simdutf.st` loads the groups `Core` and `Tests` of the submodule `plugins/SimdUTFPlugin/simdutf.st` with Metacello, with its checks (no method on a Zn* class, every extension selector beginning with `simd`); `SimdUTF pluginInfo` answers protocol 1, simdutf 9.4.0, the kernel `fallback`, the platform `emscripten` and no forced kernel, and `SimdUTF backend` is `#plugin`; `tests/wasm/st/simdutf-lane.st` runs the package `SimdUTF-Tests` but `SimdUTFSlowTests` with no failure and no error, on the backend `#plugin` (its summary line names the backend and the tests skipped: without the plugin its tests would skip themselves); a ByteString of 32 MiB to UTF-8 and back, and 24 MiB of bytes to base64 and back, with old space at 1 GiB (`PHARO_WASM_OLD_SPACE_BASE=0x40000000`), results the plugin may have no room for (OVER_BUDGET, then the image grows); 1000 conversions of 1 MiB in a row in the default window of old space, which fill it with garbage (OVER_BUDGET, the memory cannot grow, the image collects the garbage); then the suite in pharo-web through `vm-driver.js` and the REPL, as lane 68; skipped without `FEATURE_PLUGIN_SIMDUTF`; every image of Pharo 12 to 15 runs it | 7 | 255 s |
| 70-worker-harness | `tests/wasm/storage.test.mjs` on `vm-storage.js` and `catalog.js` (the slots on the in-memory store: a new slot never `main`, which a page of before overwrites, a save, a load and a sync per slot, the guards per slot, rename, remove, `last`, a meta of before the slots, the tree and its paths; the catalog of a manifest with images and of one before them; `PharoGitProxy.parse`, a proxy written as the browser writes it, and `describe`, with the credentials refused through the site's default, those that went through a proxy, told once, and the 403 of the proxy, not of the host); then `tests/wasm/worker-harness.js`: `vm-worker.js` as staged, in worker threads behind a shim of the worker globals: the protocol, Stop, output credit, the downloads, persistence, two workers on one saved image, an image opened with a `.sources` of its own, the preparation of an image for the world and the versions of OSWindow-Web (from 5 to 6, LGitConfig then frees with `git_config_free`, which the set up of the preparation gives it, and a `config_free:` that `web-libgit.st` compiled in LibGit-Core becomes an extension of OSWindow-Web; from 6 to 7, Iceberg's provider of credentials then is `OSWebCredentialsProvider`; from 7 to 8, `config_find_global_path:` then gives `git_config_find_global` an `LGitBuf`, an extension of OSWindow-Web, which fails when the package is not raised to 8, and a `#webWorldDefaultAction` that sends itself is Iceberg's own again after the preparation, which boots the image as the Console), the placeholders of the libraries, and the notebook mode, which stores nothing; and, on sites of its own with a catalog of two images, `init.fresh` and `init.slot`, a slot per fresh image, Save as, two workers on two slots, `resetStorage` of a slot, a meta of before the slots, the files of `/pharo` kept with the image (and the image kept without them when the store has no room for them), the site's default git proxy (through which credentials may not go, `ready.gitCredentials`), the `.sources` a slot gets by name, and a save that never overwrites another image; and the network of the image, on and off (`init.network`, the message `network`, `ready.network`) | 21 + 49 | 147 s |
| 71-timsort | the TimSortPlugin (`docs/TimSort.md`) with the node VM: it is built in, `plugins/TimSortPlugin/tests/load-timsort.st` loads the groups `Core`, `Tests` and `SmalltalkTests` of the submodule `plugins/TimSortPlugin/timsort.st` with Metacello, with its checks (no method on a Zn* class, every extension selector beginning with `timSort`); `TimSort pluginInfo` answers protocol 1, timsort.c fd70381, the platform `emscripten`, no resumable sort and none live, `TimSort backend` is `#plugin`, `blockSortBackend` `#smalltalk` and `resumableBackends` empty; a sort by a sortBlock answers Pharo's result through the port while `primitiveBlockSortNew` fails with `#'unsupported operation'` and `sort:with:backend: #plugin` signals `TimSortBackendUnavailable`; `tests/wasm/st/timsort-lane.st` runs the packages `TimSort-Tests` and `TimSort-Smalltalk-Tests` with no failure and no error, on the backend `#plugin` (its summary line names the backends and the tests skipped); 2^20 SmallIntegers, a Float64Array of 32 MiB and a ByteArray of 16 MiB (128 MiB of C heap to widen it) sorted in the default window of old space; then the suite in pharo-web through `vm-driver.js` and the REPL, as lane 69; skipped without `FEATURE_PLUGIN_TIMSORT`; every image of Pharo 12 to 15 runs it | 7 | 196 s |
| 72-open-image | `tests/wasm/open-image.test.mjs` on `open-image.js` in node: zips (deflated and stored entries, data descriptors, UTF-8 names, directories and the files that the Finder adds, zip64), how the files are paired, every refusal, the image headers, drops, and the build's stock image zipped as files.pharo.org does and opened; `OPEN_ZIPS`, paths separated by colons, adds zips of your own | 11 | 3 s |
| 73-utils | the UtilsPlugin (`docs/UtilsPlugin.md`) with the node VM: it is built in; `plugins/UtilsPlugin/tests/ci-load.st`, the probe of the CI jobs, gets the known answer of every primitive on the stock image (Knuth's own check of his generator and the outputs of SplitMix64 included); `plugins/UtilsPlugin/tests/load-utils.st` loads the groups `Core` and `Tests` of the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st` with Metacello; `UtilsPlugin info` answers protocol 1 and the platform `emscripten`; `tests/wasm/st/utils-lane.st` runs `VM-Plugins-Primitives-Tests` (each feature on the plugin and on its Smalltalk twin, the differential tests and the primitives' contract) with no failure, no error and no test skipped, then again in pharo-web through `vm-driver.js` and the REPL, as lane 71; skipped without `FEATURE_PLUGIN_UTILS`; every image of Pharo 12 to 15 runs it | 6 | 66 s |
| 74-cairo | the CairoPlugin (`docs/CairoPlugin.md`) with the node VM, on the world image (or, in a build without it, the stock image with `plugins/CairoPlugin/tests/web-surface.st`, whose methods must be those of `packaging/emscripten/st/OSWindow-Web/AthensCairoSurface.extension.st`): it is built in; `plugins/CairoPlugin/tests/ci-load.st`, the probe of the CI jobs, binds it to the cairo of the registry and draws its scene with the same pixels by the FFI, by the one-for-one primitives and by the shape and text primitives (`CairoPlugin emscripten 1 cairo 1.18.6 ok`); `plugins/CairoPlugin/tests/load-cairo.st` loads the groups `Cairo` and `CairoTests` of the submodule `plugins/UtilsPlugin/vm-plugins-primitives.st` with Metacello, which binds the plugin and installs its groups; `CairoPlugin info` answers protocol 1, the platform `emscripten`, cairo 11806, `'static'` and no missing function; `tests/wasm/st/cairo-lane.st` runs `VM-Plugins-Primitives-Cairo-Tests` at a small scale (`CP_SCENE_SCALE=0.05`) with every group installed: no failure, no error and no test skipped (48 tests; the 3 of a VM without the plugin are not applicable); then `CairoPluginParityTest` and `CairoPluginPrimitiveTest` in pharo-web through `vm-driver.js` and the REPL, as lane 73, with the empty `/pharo/libcairo.so.2` in its files; skipped without `FEATURE_PLUGIN_CAIRO`, and fails, saying so, when the submodule is too old to have the packages (`CP_ST_REPO`, the `src` of a clone, replaces it) | 7 | 180 s |
| 75-cmark | the CMarkPlugin (`docs/CMark.md`) with the node VM: it is built in (`Smalltalk vm listBuiltinModules` has `'CMarkPlugin (i)'`); no strong symbol (`llvm-nm --defined-only --extern-only`, weak ones aside) is defined by two of the archives and objects of the link commands of `pharo.wasm` and `pharo-web.wasm` (a clean link does not prove it: wasm-ld takes an archive member only for an undefined symbol, and cmark-gfm has globals without the `cmark_` prefix, `houdini_*`, `_scan_*`, `create_*_extension`, `normalize_map_label`); `plugins/CMarkPlugin/tests/ci-load.st`, the probe of the CI jobs, on the stock image, gets its known parse trees and HTML and runs the landing of its C limits (`CMarkPlugin emscripten 0.29.0.gfm.14 1 ok`, `CMarkPlugin limits ok`); `plugins/CMarkPlugin/tests/load-cmark.st` loads the groups `Core` and `Tests` of the submodule `plugins/CMarkPlugin/cmark-gfm.st` with Metacello, with its checks (the plugin found, every extension selector beginning with `cmark`), and the image is saved; `CMarkPrimitives pluginInfo` answers protocol 1, the platform `emscripten`, a default C budget of 128 MiB and a kept result of at most 8 MiB; `tests/wasm/st/cmark-lane.st` runs `CMark-Tests` with no failure, no error and no test skipped (105 tests, its large inputs scaled down on `emscripten`), prints the free old space before and after it, and `Smalltalk growMemoryByAtLeast:` of 64 MiB must still succeed after it (the C heap, which never shrinks, left the window of old space room); when the stock image has `RSComposite`, the groups `Roassal` and `RoassalTests` too, and `CMark-Roassal-Tests` with no failure and no error (70 tests pass on Pharo 15; its 4 canvas tests skip without a world surface and its 4 exports without a cairo surface, each skip named); then `CMark-Tests` again in pharo-web through `vm-driver.js` and the REPL, as lane 73; skipped without `FEATURE_PLUGIN_CMARK`, and fails when the submodule is missing; written for every image of Pharo 12 to 15, run so far on Pharo 15 | 8 | 41 s |
| 76-pango-poppler | Pango and Poppler (`WASM_PANGO`, `WASM_POPPLER`), on the world image (or the stock one with `plugins/CairoPlugin/tests/web-surface.st`, as lane 74, with `AthensCairoCanvas>>getHandle` for Pharo 12): the registries have glib, gobject, harfbuzz, pango, pangocairo, fontconfig, pangoft2 (and poppler_glib), `node/` the placeholders and the fonts; `tests/cairo-stack/ci-text.st`, the probe of the native CI jobs, with the node VM: each library resolved by the image's finder in the VM's directory, the instance checks through the dependencies of the registry, 'Ag' drawn by PangoCairo on an Athens canvas, two PDFs rendered by Poppler (`PangoCairo ok pango 1.58.2 family DejaVu Sans ink 345`, `Poppler ok poppler 26.11.0 pages 1 text yes ink 872 base14 text yes ink 1113`), with nothing on stderr; the same in an empty `HOME`, which fontconfig leaves empty; the same in pharo-web through `vm-driver.js` and the REPL, with the fonts of its file system; and with `LIBPANGOCAIRO_DIR` and `LIBPOPPLER_DIR` (checkouts of the bindings), their `ci/run.sh` on the node VM: LibPangoCairo 93 of its 94 tests passed on Pharo 12, and 354 of 360 on Pharo 15 with the Microdown page of libpangocairo.st (its layout geometry, and `PangoImageFonts`, which registers the image's Source Sans Pro and Source Code Pro with fontconfig here as on Linux); the lane lets six tests fail, alone: `GLibTest>>testInstanceCheckMismatchOnCopiedCairo` expects a copy of `libcairo.so.2` to be a second cairo, which cannot be here, and `PangoMicrodownCompatTest>>testHttpInputFileIsFetchedAsBefore` serves a file from a `ZnServer`, without sockets here, as do `testAnHttpResponseIsLimited`, `testHttpRequestsAreTimed` and `testHttpResponsesCountAsFiles` of `PangoMicInputFileTest`, and its `testOnlyRegularFilesAreRead` expects a dangling symbolic link to be a missing file (`FileReference>>exists` answers true for one here); LibPoppler 45 of 45; skipped without `WASM_PANGO` | 4 + 2 | 25 s (300 s with the bindings) |
| 77-interpreter | `tests/wasm/st/interp-arith.st`, `interp-objects.st`, `interp-control.st` and `interp-methods.st`: every operator of the special selectors on some 60 numbers and other objects, as bytecodes of several kinds and as the primitive that `perform:` runs; `at:`, `at:put:` and `size` of 34 classes at their bounds, likewise; the write barrier of every kind of store into an old object; sends, quick methods, supers, the method cache when methods, classes and superclasses change or become others; jumps, temporaries and literals of every size, closures, contexts, exceptions, processes and preemption; bytecodes that the compiler does not make: the golden files `tests/wasm/golden/interp-*.txt`, which are the same for Pharo 12 to 15, in the node VM, in slices of 1 ms, in `pharo-web` through `vm-driver.js`, and on the native VM (and on a build with `WASM_FAST_INTERP=OFF` that `FASTINTERP_OFF_DIR` names) | 12 | 55 s |
| 78-fast-interp | `tests/wasm/fast-interp-guards.py`: one change of what the fast interpreter repeats or assumes of the generated one stops the build, with the message of its guard (405 changes); `tests/wasm/narrow.test.mjs`, the unit tests of `wasm-narrow.mjs`; the links are what the settings say; with `WASM_FAST_INTERP=OFF`, `WASM_TUNE=OFF` and `WASM_NODE_MEMORY64=1`, a tree configured there compiles the generated interpreter, unchanged, and links the node VM with memory64; the refusals of CMake, and the python3 that it takes, when the one of the configure before is gone too; it needs python3, emcc and the cmake of the build | 8 | 60 s |
| 79-simdcsv | the SimdCSVPlugin (`docs/SimdCSV.md`) with the node VM: it is built in (`Smalltalk vm listBuiltinModules` has `'SimdCSVPlugin (i)'`); `plugins/SimdCSVPlugin/tests/ci-load.st`, the probe of the CI jobs, on the stock image, gets the known answers of the four primitives (`SimdCSVPlugin emscripten fallback a9494a8 1 forced - ok`, and `forced refused avx2 ok` with `SIMDCSV_FORCE_IMPLEMENTATION=avx2`); `plugins/SimdCSVPlugin/tests/load-simdcsv.st` loads the groups `Core` and `Tests` of the submodule `plugins/SimdCSVPlugin/simdcsv.st` with Metacello, finds the plugin, and the image is saved; `SimdCSV pluginInfo` answers protocol 1, simdcsv `a9494a8`, the kernel `fallback` and the platform `emscripten`; `tests/wasm/st/simdcsv-lane.st` runs `SimdCSV-Tests` but its slow tests with no failure, no error and no test skipped (565 tests, on the plugin and on the Smalltalk backend, their large inputs scaled down on `emscripten`); a `ByteArray` of 32 MiB is counted and indexed with old space at 1 GiB (`PHARO_WASM_OLD_SPACE_BASE=0x40000000`); 200 times the rows of 1 MiB, dropped, leave old space no larger than the first 20; then `SimdCSV-Tests` again in pharo-web through `vm-driver.js` and the REPL, as lane 69; skipped without `FEATURE_PLUGIN_SIMDCSV`, and fails when the submodule is missing; written for every image of Pharo 12 to 15, and run on the four | 9 | 65 to 73 s |
| 80-world-harness | `tests/wasm/keymap.test.mjs`, then `tests/wasm/world-harness.mjs`, which plays the world page in node with a memory framebuffer, on the default image and then on every other world image of the catalog (`WORLD_IMAGE_ID`), and `tests/wasm/st/osweb-native.st` on the native VM | 16 + 16 per world image + 27 | 20 s (one image) |
| 81-webfetch | fetch for the image (`docs/WebFetch.md`): `tests/wasm/web-fetch.test.mjs`, the unit test of `host-events.js`, `web-fetch.js` and `node-pump.js`, and that of the server; the WebFetchPlugin is built in; `tests/wasm/st/webfetch-lane.st` against `tests/wasm/lib/fetch-http.mjs`: every answer and failure code of its six primitives in the node VM and in pharo-web, 64 requests and one more, 150 times the index of a closed request without a signal of its, a callback, 60 MB in one copy and a memory growth, a body that cannot be copied, a node without fetch, `PHARO_WASM_NETWORK=0` (fetch and git), a VM without the plugin, an exit and a trap with three open requests; with `WEB_FETCH_DIR`, a checkout of `web-fetch.st`, `tests/load-webfetch.st` and `tests/run-webfetch.st` of it: both suites, with the live tests of requests and of event sources over `/sse`, in the node VM, there with the network off, and in pharo-web, requests and event sources while a real FFI callback runs, and an image saved while processes wait for requests and an event source, and restarted; without it that is one skipped check | 12, 19 with `WEB_FETCH_DIR` | 25 to 105 s |
| 82-osweb-windows | `tests/wasm/st/osweb-windows.st` on the native VM: a second OSWindow without an event handler leaves the world shown, and the window of the Emergency Debugger (in Pharo 15, which has none, a window of the same kind) takes the canvas and the input, then gives them back | 11 | 10 s |
| 83-bloc | the Bloc image ([Bloc.md](Bloc.md)), when the build has one of id `bloc`: the registry has cairo, FreeType and HarfBuzz with functions that only Alexandrie binds, and `node/` the placeholders its finders look for; `packaging/bloc/smoke.st` on it in the node VM, which draws with Alexandrie (an element, a Toplo button, the welcome pane, into a PharoBlocMorphicForm) and runs 23 test packages, 2625 tests, the Morphic hosts drawing into PharoBlocMorphicForms; with no FFI callout failed or trapped (it names those the VM adapted, `PHARO_WASM_FFI_TRACE=1`) | 2 | 120 s |
| 84-websocket | WebSockets for the image (`docs/WebSocket.md`): `tests/wasm/ws-server.test.mjs` and `tests/wasm/web-socket.test.mjs`, the unit tests of the server and of `web-socket.js` (with the exit guard of `node-pump.js`); the WebSocketPlugin is built in; `tests/wasm/st/websocket-lane.st` against the WebSocket endpoints of `tests/wasm/lib/fetch-http.mjs`: every answer and failure code of its ten primitives in the node VM and in pharo-web (134 checks each), 32 sockets and one more, the signals of the three semaphores, 150 times the indexes of a released socket without a signal of its, back-pressure, closes that a server never answers, lingering sockets, a callback, 60 MB in one copy, a node without `WebSocket`, `PHARO_WASM_NETWORK=0`, a VM without the plugin, an exit and a trap with three sockets open (node ends within 3 s), a quiet exit with no exit guard, and the network turned off in pharo-web; with `WEB_FETCH_DIR`, `tests/load-webfetch.st` and `tests/run-websocket.st` of `web-fetch.st`: the suite of `WebFetch-WebSocket-Tests`, with the live tests, in the node VM, there with the network off, and in pharo-web, waits in a real FFI callback, and an image saved while processes wait, restarted; without it that is one skipped check | 14, 21 with `WEB_FETCH_DIR` | 50 to 90 s |
| 85-classic-plugins | the Matrix2x3Plugin, the BMPReadWriterPlugin and the MD5Plugin with the node VM, by the options of the build: `Smalltalk vm listBuiltinModules` has exactly those that are on; `tests/wasm/st/classic-plugins.st` calls each of their 9 primitives of the image through a method whose code answers `#fallback`, and compares `localPointToGlobal:`, `globalPointToLocal:`, their rectangle forms and `composedWithLocal:into:` with the code of those methods without the primitive (649 answers, for 11 matrices, 21 points, from halves and negative ones to 2^60, 1e300, a Fraction and a NaN, and 3 rectangles), checks `isIdentity` and `isPureTranslation`, a read-only result (`#'no modification'`), the BMPs written and read of 5 Forms of 32 bits against that code and as written, and that a start index of 0, a line past the end and a read-only `Bitmap` are refused; with the MD5Plugin, that the MD5 of the stock image fails (its state is a read-only literal), and, with `MD5>>#initialize` copying it, the hashes of 0 to 130 bytes, 1000 and 65536 against `MD5NonPrimitive`, three known digests, a read-only state and a short block refused; then `BMPReadWriterTest` and `ImageReadWriterTest` of the image (and `MD5Test` without the MD5Plugin) pass; skipped without the three | 11 (14 with the MD5Plugin) | 5 s |
| 86-zip | the ZipPlugin with the node VM, on the stock image or on the image of `ZIP_LANE_IMAGE` (a Pharo 12, 13 or 14): when the six methods that call it lack their primitive (Pharo 15), `tests/wasm/st/zip-plugin.st` files in `tests/wasm/st/zip-overrides.st`, the methods of `VM-Plugins-Primitives-Overrides`; then it compares, with the code of the same methods without the primitive: CRC-32 and Adler-32 of 308 lengths from 8 values and the check values of `'123456789'`, their answers to bad arguments, the bytes of `GZipWriteStream` and `ZLibWriteStream` for 8 data written in chunks of random sizes at every level of the image (Pharo 15: 0 to 9), byte after byte and with a preset dictionary (Pharo 15), 8 streams of Python's zlib, 2438 truncated or corrupt streams and random bytes (the same bytes or the same error), 21 inflaters, 16 deflaters and 10 encoders whose variables the primitives must refuse without changing them, `updateHashTable:delta:`, gzip read without the plugin, and the PNGs of 7 Forms of 32, 16, 8 and 1 bits; that each of the six primitives answers in a gzip, a zlib and a PNG round trip; then the tests of Compression and `PNGReadWriterTest` (275 on Pharo 15, 71 on Pharo 12) fail the same with and without it (none); skipped without the ZipPlugin | 15 | 65 s (40 s on Pharo 12) |
| 87-pcre2 | the PCRE2Plugin (`docs/PCRE2.md`) with the node VM: it is built in (`Smalltalk vm listBuiltinModules` has `'PCRE2Plugin (i)'`); no strong symbol is defined by two of the archives and objects of the link commands of `pharo.wasm` and `pharo-web.wasm` (as lane 75), and the Unicode tables of PCRE2 are there once (`_pcre2_ucd_*_8`, no `_32` copy: the 32-bit library shares the 8-bit one's); `plugins/PCRE2Plugin/tests/ci-load.st`, the probe of the CI jobs, on the stock image, gets the known answers of `primitiveInfo`, `primitiveCompile`, `primitiveScan` and `primitiveSubstitute`, a time-sliced search and a freed handle (`PCRE2Plugin emscripten 10.49 1 interp ok`); `plugins/PCRE2Plugin/tests/load-pcre2.st` loads the groups `Core` and `Tests` of the submodule `plugins/PCRE2Plugin/pcre2.st` with Metacello, with its checks, and the image is saved; `PCRE2Primitives pluginInfo` answers protocol 1, the platform `emscripten`, JIT state 2, a slice of 20 ms, a heap limit of 16 MiB and a nesting cap of 250; `tests/wasm/st/pcre2-lane.st` runs `PCRE2-Tests` with no failure and no error (123 run and 61 skip: the `#jit` runs, and the comparison of the engines; `PCRE2TestdataTest` runs PCRE2's own test data of the build tree), and `Smalltalk growMemoryByAtLeast:` of 64 MiB must still succeed after it; its slice step runs `(\w+\s?)*$` with MULTILINE and ANYCRLF over 16 KiB of lines of 14 `a`, `!` and LF with the limits of `PCRE2MatchContext strict` and the slice of 20 ms, through `primitiveScan`, until 3 INCOMPLETE answers: no call may take over 200 ms (max(200 ms, 1.5 x the worst call of 21.1 ms of the `engine-wasm` lane of the C tests, 2026-12-02); 24.0 ms there), and a process waiting on Delays of 2 ms runs meanwhile, and also during 20 searches that each answer END in one call; then `PCRE2-Tests` again in pharo-web through `vm-driver.js` and the REPL, as lane 79 (121 run and 63 skip: no host files for the test data); skipped without `FEATURE_PLUGIN_PCRE2`, and fails when the submodule is missing; written for every image of Pharo 12 to 15, run so far on Pharo 15 | 8 | 16 s |

The bench measured, on that machine with node 25.2.1, on a build with libgit2, Pango and Poppler (in parentheses, the same build with the generated interpreter and memory64, `WASM_FAST_INTERP=OFF WASM_TUNE=OFF WASM_NODE_MEMORY64=1`):

| Measure | This build | Native StackVM |
|---|---|---|
| `eval '3+4'`, wall time | 383 ms (507 ms) | 80 ms |
| 300k-deep block recursion | 173 ms (190 ms) | |
| 1M-deep block recursion | 860 ms (921 ms) | 766 ms |
| tinyBenchmarks bytecodes/s | 653.8M (357.2M) | 941.0M |
| tinyBenchmarks sends/s | 36.4M (21.6M) | 48.0M |
| `26 benchFib` | 12 ms (18 ms) | 8 ms |
| 20 x 100000 `inject:into:` | 155 ms (275 ms) | 120 ms |
| GC stress, 3M arrays | 1717 ms (2094 ms) | 1460 ms |

The generated interpreter is `interp.c`, the plain `switch` that Slang writes: `cmake/Emscripten.cache.cmake` sets `FEATURE_COMPILE_GNUISATION` OFF.
The native builds compile the "gnuified" `gcc3x-interp.c` instead, whose dispatch is `goto *jumpTable[currentBytecode]` (`include/pharovm/unix/sqGnu.h`); WebAssembly has no indirect jump, so LLVM turns its 176 `goto *` into one shared `br_table` and adds a second dispatcher for the irreducible control flow, and that build is 2.1 to 2.4 times slower (measured on the same machine, with the generated interpreter alone and node 25.2.1: 154.5M against 360.3M bytecodes/s, 9.5M against 21.5M sends/s; in headless Chromium 163M against 394M bytecodes/s).
A dispatch by tail calls (`[[clang::musttail]]` with `-mtail-call`, every bytecode a function) was measured too and loses to the switch: 208M bytecodes/s in node 25 and 157M in Chromium through the function table, 293M and 367M with direct tail calls.

The lanes take these settings:

- `WASM_CHECK_TIMEOUT`: the seconds that a run of the VM, or of a unit test, may take (default 120); the harnesses that boot several images stop after 300 or 600 s.
  A run that is stopped then fails its check, or its lane, which says that it timed out.
- `WASM_CHECK_TRIES`: the runs that a check that measures a time may take while that time is over its limit (default 3).
  The best run counts: a loaded machine slows a run down, never speeds one up.
- `WASM_BENCH_RECURSION_MS` (1000), `WASM_BENCH_EVAL_MS` (1500) and `WASM_BENCH_SLICES` (10): the limits of the bench.
  `WASM_BENCH_BYTECODES` (100000000) and `WASM_BENCH_SENDS` (6000000) are those of the tinyBenchmarks warnings, which fail the bench only with `WASM_BENCH_STRICT=1`.
- `WASM_FFI_BENCH_MS`: the limit of lane 58's bench of 10000 callouts, in ms (default 10000).
- `NOTEBOOK_IMAGES`: image directories, separated by colons, on which lane 61 runs too, after the build's stock image: a Pharo 15 one on a Pharo 12 build, say.
  `NB_SCAN_METHODS`: the methods of the image whose tokens lane 61 compares with the highlighter (default 5000).
  `NB_CASES`: a regular expression; lane 61 then runs only the cases of `tests/wasm/notebook-harness.js` whose names match it.
- `WEB_FETCH_DIR`: a checkout of the package WebFetch, whose suites lane 81 runs, and the suite of its `WebFetch-WebSocket` lane 84 (and `webfetch.spec.mjs` and `websocket.spec.mjs`, in the browser).
- `FASTINTERP_OFF_DIR`: the directory of a build with `WASM_FAST_INTERP=OFF`, on whose node VM lane 77 runs its programs too.
- `WASM_CC`: the compiler of lanes 10, 56 and 78, instead of `emcc -m64` from the PATH or `$EMSDK`; an exported `CC` or `CFLAGS` is ignored.
  Lane 55 compiles with it too.
  Run by hand, `GEN=build-wasm/host/generated/64 sh tests/wasm/check-types.sh` takes the clang or emcc of `CC` (default `emcc -m64`), and exits 0 without errors, 1 for type errors or a failing compiler, and 2 when it cannot check (a `CC` that is not clang, or no generated interpreter in `GEN`).

`run-lanes.sh` empties its `TEST_DIR` only when it is a scratch directory: the default `build-wasm/tests-run`, an empty directory, or one that it used before.
One run at a time uses a `TEST_DIR`: a second `make wasm-check` of the same build waits for the first one.
The runner exits 2 when it may not use its `TEST_DIR`, or cannot make its lock there.

The browser specs drive the pages in real browsers through Playwright, which is not a build dependency, served by `packaging/emscripten/tools/serve.mjs` without COOP or COEP headers (`tests/wasm/lib/pw.mjs`).
Each browser gets a context of its own, so its IndexedDB and localStorage start empty, and every spec ends with a check that no page or worker logged an error.
No spec may send a request to the public git proxy that a site has by default: the server of `pw.mjs` serves `manifest.json` with the fields of `t.manifestOverride` merged in, by default a `gitProxyDefault` of a dead local proxy (`http://127.0.0.1:9/`), which a spec may change before it opens a page, and every request to `cors.isomorphic-git.org` is aborted and counts as an error.
The specs that open images zip the build's stock image, `<web>/../image/stock`, so the web directory they test must have that directory next to it.
`make wasm-check-browser` runs, in order:

- `tests/wasm/page.spec.mjs`, the Console: evaluation, the keys, history, Stop, Save, Download, the persistence, two tabs, Open with good and damaged zips (each a new saved image), drops, `?slot=`, Delete of one saved image, Images and Save as, Settings and the git proxy (the site's default, None, a proxy of one's own, the notes, and that a `?gitProxy=` is ignored), the tabs, and the Content-Security-Policy; `OPEN_ZIPS` (paths separated by colons, Pharo downloads say) makes it open those zips too.
  46 checks per browser.
- `tests/wasm/notebook.spec.mjs`, the Notebook tab: the lazy start, Run all on the example, rich outputs, the keys, Stop and its watchdog, the coloring, its contrast and its budget, the caps of the outputs, the sanitizer, the command keys, Upload, the layouts at 390, 360 and 320 px, Restart, Import and Export, autosave across tabs and reloads, Export .html opened from `file://`, the image of the Console, and no worker from `file://` or without memory64.
  `NB_OPEN_ZIP` names a Pharo zip (of the other version, say) that the Console opens last: the kernel then boots it, and Run all on the example passes on it too; and the kernel boots the Console's `?slot=` after a switch.
  58 checks per browser.
- `tests/wasm/webfetch.spec.mjs`, the fetch of the image in the pages (`docs/WebFetch.md`): CORS and its absence, gzip, redirects, the preflights, the CSP, Stop in the Console, the Notebook and the world, and the setting of the network for fetch, git and the sockets; both suites of the package with `WEB_FETCH_DIR`, the live tests of event sources among them, and Stop of an event source.
  17 checks per browser, 19 with the package, with the one that no page or worker logged an error (Chromium; not run in Firefox).
- `tests/wasm/websocket.spec.mjs`, the WebSockets of the image in the pages (`docs/WebSocket.md`), against the WebSocket server of the tests reached as `localhost`: echo, the subprotocol, the `Origin` and a cookie of the handshake, the refusal of the site's hostname, Stop in the Console and in the UI process of the world, a process of the Notebook, a morph that a reader updates, 1500 messages printed one by one, and the setting of the network with a WebSocket of the image and a socket of the SocketPlugin open; the suite of `WebFetch-WebSocket` with `WEB_FETCH_DIR`; and the measures of `docs/WebSocket.md`. In Chromium only: it skips the other browsers of `BROWSERS`.
  15 checks per browser, 16 with the package (Chromium; not run in Firefox).
- `tests/wasm/world.spec.mjs`, the world page, on a build with the world image.
  It boots the world with `st /pharo/st/world-probe.st` too (`tests/wasm/st/world-probe.st`), which writes `/pharo/probe.json` (the menus, windows, Playground text, debuggers and fonts of the world), and reads it through `window.PharoWorld`, which the world page gives tests: `stats` (the workers started, the frames and when they came, the times from a key to the next frame), `state` (the status pill), `unsaved`, `choice`, `images`, `readFile(path)` and `fs(op, path, fields)`.
  It checks that FreeType draws the world, and, with cairo, that the Inspector's Roassal canvas, Code Changes and the color picker draw.
  On a site of several images it checks the launcher (Enter starts the default, Escape does not close it) and starts the other images fresh; then Save, `?slot=`, Save as, Images (open, rename, delete), the link to the Console, a file of `/pharo` kept across a Save and a reload, a `.gitconfig` of `/pharo/home` too, which is the `HOME` of the world (the probe says it), and Settings with the notes of git.
  With the Bloc image (id `bloc`), it starts it fresh: its welcome window, a space of Bloc, draws a light pane in many colours, and a click on its Mini browser button opens Toplo's mini browser, another space ([Bloc.md](Bloc.md)).
  45 checks per browser on the site of three images, 43 on a site of one, 46 with the Bloc image.
- `tests/wasm/ffi.spec.mjs`, on a build with the FFI: a qsort callback, setenv, an adapted callout and a mismatched one in the Console.
  6 checks per browser.
- `tests/wasm/git.spec.mjs`, on a build with libgit2 and its transport, and a git with `git http-backend` (`tests/wasm/lib/git-http.mjs` serves the repositories, redirects a remote named without its `.git`, takes a push only with HTTP Basic credentials, and runs a CORS proxy that behaves as isomorphic-git's, all on 127.0.0.1, the proxy being the site's default of the spec): by default a clone goes through the site's proxy, and the one-time note says so once; a first commit asks for the user, which Iceberg's dialog of the missing properties (made but not opened) sets globally, and after a full garbage collection, which frees its LGitConfig with `git_config_free` and with no error in the terminal, the next commit works; that user is in `/pharo/home/.gitconfig` after a Save and a reload, and the next commit does not ask; the clone is kept with the saved image, and fetched again after a reload, without the note; with None a clone fails with "request failed (CORS or network)" after one request, and the notice points to Settings; a clone, a fetch and the clone of a redirected remote through the proxy of Settings, and a clone again after a reload; every request reached the git server through the proxy; with the site's default proxy a push fails at its first 401, before Iceberg is asked, the proxy gets no credentials, and the notice offers that proxy, whose button makes it My proxy; then a push without stored credentials fails with the 401 of none given, and with those of Iceberg's store it pushes (a 401, then the GET and the POST with an `Authorization`, through the proxy, no URL with the credentials, the server's git logs the commit, no `failed` for the 401 answered with credentials, and the credentials through the proxy are told once); a pull fast-forwards to a commit of the server, and after a local commit and another on the server the push is refused, the pull merges and the merge pushes; a pull whose merge conflicts fails at once with `IceMergeAborted`; credentials stored for the mover of `git-http.mjs` (localhost) never reach the git server after a redirect of the advertisement, and a request with them that the mover redirects through the proxy, which the browser follows with them, is stopped, with the worker's `redirected` and a notice that says to revoke the token; in a context of the browser without the routes of the tests, a push with credentials through the proxy makes the browser send a CORS preflight that asks for `Authorization`, and lands; in the world (booted with `tests/wasm/st/git-world.st`, whose evaluations run in its UI process), a push without credentials returns at once, Iceberg's dialog opens after it, and what it is given (Ok, made by the spec) is stored and pushes; the Settings of the world page; and, back in the Console, the stock image of the build opened from disk, whose boot gave LGitConfig `git_config_free` in a protocol of LibGit-Core (no package OSWindow-Web, LibGit-Core not modified for Monticello), with which the dialog, a full garbage collection and the next commit work, and the same in a cell of the Notebook, whose kernel boots that image as it was kept.
- `tests/wasm/pango.spec.mjs`, on a build with `WASM_PANGO` and `WASM_POPPLER` and the batteries image (`PANGO_IMAGE_ID`): the Console starts it fresh, and its REPL answers Pango's version, lays out markup with a bold word wider than without, answers Poppler's version, and reads with `PopplerDocument` a one-page PDF that `AthensCairoPDFSurface` wrote, whose text holds what was drawn; it passed in Chromium 156 on a site of Pharo 15 build 117 and the batteries image.
  23 checks per browser, with the one that no page or worker logged an error; with the VM of before the credentials, the four of the push and the pull fail (and the Settings of the world, which then finds the site's default); with the transport of before the checks of the host, the redirected credentials are not stopped; with a proxy that does not allow `Authorization`, the push of the preflight check fails; with the `web-libgit.st` of before, the pull with a conflict never returns; with Iceberg's own provider of credentials in the world, its push never returns (the worker answers no request: the VM is stuck in a slice inside the callback); without the evaluation of `web-libgit.st` at the boot, the last two fail on a stock Pharo 13 or later (Chromium crashed the tab, Firefox failed the commit after the garbage collection).

`tests/wasm/pages-regress.spec.mjs` holds regression checks of the pages (the live regions, input methods, output while the page is hidden, the questions before the page goes, Delete after a failed boot, two sites of one origin, a closed database connection, a browser without DecompressionStream, a notebook cell of 5 MB of output while hidden, the world's progress bar, F6, a refused clipboard write, a world that does not open, and the image saved by a build of before the saved images, which Images lists as "Saved image" and the world boots), and runs the same way; `make wasm-check-browser` does not run it.
`PLAYWRIGHT_MODULE` names the Playwright package, and `BROWSERS` the browsers (default `chromium`); Playwright's own variables, such as `PLAYWRIGHT_BROWSERS_PATH`, apply:

    PLAYWRIGHT_MODULE=/path/to/node_modules/playwright BROWSERS=chromium,firefox make wasm-check-browser

or for one spec, on any staged site:

    PLAYWRIGHT_MODULE=/path/to/node_modules/playwright BROWSERS=chromium,firefox node tests/wasm/page.spec.mjs build-wasm/web

On the site of three images with libgit2, in Chromium and Firefox together, the Console spec passed its 92 checks, the Notebook spec its 116, the world spec its 90, `pages-regress.spec.mjs` its 37, the git spec its 46 in 88 s and the FFI spec its 12 in 7 s; on a site of the pinned Pharo 12 with libgit2, the same, but the world spec's 86.
`SHOTS=1` saves screenshots of the pages, light and dark, at 1280 and 360 px, in `build-wasm/tests-run/shots`.

## Limitations

- StackVM only: 1.3 (sends) to 1.4 (bytecodes) times slower than the native StackVM, and 3.7 times (bytecodes) to 6 times (sends) slower than the native JIT on tinyBenchmarks, in node 25; on the machine the port was made on, the JIT of the VMMaker VM ran 2470M bytecodes/s and 219M sends/s.
- No `dlopen`, and no external plugins: every plugin is built in, and the FFI reaches only the libraries and functions of its registry (see The FFI); a library the image loads by another name, or a function that no list names, is not found.
- A declaration that does not match its C function other than in the width of an integer fails as a primitive, where natively it may work; a callback declared with another type than C's traps, and fails its callout.
- A callback keeps the VM from its host until it returns: no output, input or Stop meanwhile.
- No name resolution (`getaddrinfo` is disabled), and sockets are of little use in browsers; HTTP and HTTPS work with the package WebFetch and, when its adapter is installed, with Zinc (`docs/WebFetch.md`), and WebSocket clients with its package `WebFetch-WebSocket` (`docs/WebSocket.md`).
- No `fork`, OSProcess, SSL, SSH, threads or TFWorker, no SDL2, and no external surfaces (SurfacePlugin is left out): the spaces of Bloc open in its Morphic host, which draws into Forms with the package PharoBloc-Web of the Bloc image ([Bloc.md](Bloc.md)).
- libgit2 reaches http:// and https:// remotes only, through a CORS proxy for a server of another origin (by default a public one, which sees what is cloned); credentials (a push, a private repository) go only through a proxy that the user chose, or none, and Iceberg asks for them in the world only after the operation failed (see libgit2).
  Through a proxy, a host that redirects a request with credentials to another host gets them sent there once by the browser before the transport stops (see Push and credentials); a merge with conflicts is resolved in the world only (the Console and the Notebook abort it).
  Not tried against github.com, GitLab or Codeberg with a real token: the tests push to a local `git http-backend` that asks for Basic credentials, and github.com was seen to answer a wrong token through the proxy of isomorphic-git.
- A saved image keeps the files of its directory, its clones too, as they were at its last save: what was cloned or committed since is lost on a reload.
  At most 256 MiB and 50000 files are kept; beyond, the save keeps the image and the files of the save before, and says so.
  The files come back with their modes and modification times, but not their change times (ctime), which are those of the restore: git takes the files of a restored clone as possibly changed, and reads them again at a status (until its index is written again), which is slower but finds no change.
- Old space is at most 512 MiB by default, and perm space is not supported (see `WASM_OLD_SPACE_BASE`).
  Spur asks for more old space than an object needs (512 MiB for a 256 MB ByteArray), so a single object of 256 MB already fails with the default base, in both VMs.
  Objects that the scavenger moves to a full old space get no `OutOfMemory`: the VM aborts, as a native one does when the system has no more memory to give.
  An endless recursion gets there in a second or two (about 2 million contexts a second, of some 230 bytes each, with node's default engine); in the Notebook the cell ends `crashed`, and the next run starts a new kernel.
  The VM has about 710 MB of linear memory once booted, and the Notebook's kernel as much again.
- The SimdJSONPlugin parses no JSON value of more than 16 Mi characters or bytes (`SimdJSONReader maxInputUnits`): simdjson takes some 14 times the size of what it parses from the C heap, which grows into the window of old space and never gives it back.
  The cap applies to each value, before any parse, so a stream of small values (NDJSON) of any length is read by the plugin; a larger value signals a `SimdJSONResourceError`.
  For larger documents raise the cap, and old space with it (`PHARO_WASM_OLD_SPACE_BASE=0x40000000`); reading one blocks the page meanwhile (see `docs/SimdJSON.md`).
- The SimdUTFPlugin has no cap and no C memory: a conversion allocates its result in old space, at its exact size, so the window of old space bounds it (a source and its result of some 100 MB each with the default base), and the image grows the memory when the result does not fit (see `docs/SimdUTF.md`).
  A conversion is one primitive call, which blocks the page meanwhile: with simdutf's `fallback` kernel it converts 250 MB/s to 2.9 GB/s, so 100 MB take up to 0.4 s.
- The TimSortPlugin sorts in place and allocates nothing in old space, but timsort mallocs its merge buffer (up to 4 bytes an element) and the engine a buffer of 8 bytes an element for the buffers of 1, 2 and 4-byte elements, from the C heap, which grows into the window of old space and never gives it back (lane 71 sorts a ByteArray of 16 MiB with 128 MiB of it); when malloc fails the image sorts in Smalltalk.
  A sort is one primitive call, which blocks the page meanwhile (10^6 SmallIntegers in about 0.2 s); the sorts by a sortBlock run in the Smalltalk port, as on every VM by default, and no resumable C sort exists here (see `docs/TimSort.md`).
- The CMarkPlugin takes cmark-gfm's memory from the C heap too (some 13 bytes an input byte while a document is parsed, and the tape of 64 bytes a node), which grows into the window of old space and never gives it back: so its defaults are smaller here than natively, a C budget of 128 MiB per call (against 4 GiB), an input of at most 16 Mi characters checked by the image before any call (`CMarkOptions maxInputSize`, against 32 Mi) and a kept result of at most 8 MiB.
  A parse over its C budget answers `CMarkMemoryLimit`, not an abort; larger documents need an explicit `cBudget:` and `maxInputSize: nil`, and a larger old space (`PHARO_WASM_OLD_SPACE_BASE=0x40000000`).
  A parse or a render is one primitive call, which blocks the page meanwhile (see `docs/CMark.md`, Blocking).
- The PCRE2Plugin takes PCRE2's memory from the C heap too (the compiled patterns, the match data and the backtracking frames of its interpreter, the scratch of substitutions), every allocation counted against a budget: so its defaults are smaller here than natively, 32 MiB of compiled patterns (against 512 MiB), 64 MiB for one call (against 1 GiB) and a heap limit of 16 MiB per search (against 256 MiB); over a budget a compile answers OVER_BUDGET and a search -48, not an abort (`PCRE2 budgetCompiled:transient:` raises them, up to 256 MiB each).
  There is no JIT here: a search is cut by its time slice only between matches, so a pattern that backtracks catastrophically over a long subject without matching is one primitive call, bounded by the match limit times the length of the subject; use `PCRE2MatchContext strict` for untrusted patterns or subjects (see `docs/PCRE2.md`, Blocking and time slices).
- The clock has a resolution of 1 ms, and browsers clamp nested timers, which wake a sleeping VM, to 4 ms: 200 Delays of 1 ms took 1135 ms in Chromium and 1333 ms in Firefox.
  In Firefox, `performance.now()`, the monotonic clock of the VM and of its heartbeat, steps by 1 ms in a worker of a page that is not cross-origin isolated (the pages are not), against 0.1 ms in Chromium.
- A long primitive (a huge `LargePositiveInteger` operation, say) does not yield: Stop then replaces the worker after 3 s, losing what was not saved.
- Stop ends the evaluation, not the processes that it forked: one that never waits keeps the VM busy until Restart.
- The saved images live in the browser of one site directory, shared by all its tabs and pages: two tabs that save the same saved image, the last save wins.
  They are not compressed (about 60 MB each, more with their clones), and the browser may clear them when the storage runs short, unless it was asked to keep them (Images).
- A tab of a build of before the saved images, still open when the site is updated, deletes every saved image with its Reset, which knew of one only, until it is reloaded.
- The Notebook:
  - its cells have no stdin: a cell that reads it says so, and waits until it is stopped;
  - a process that a cell forks and that waits on stdin in the background takes the bytes of the page's next request, which the kernel then refuses as a bad request: the cell sent never ends, until Stop and the watchdog, or Restart;
  - a block of an earlier cell that returns with `^` (a non-local return) has no cell to return to, and fails with BlockCannotReturn in the cell that calls it; an exception or a context kept from an earlier cell cannot be resumed;
  - what a background process writes on `Stdio stdout` or `Stdio stderr` (not on the Transcript) goes to the cell that runs then, or to the kernel's messages;
  - a cell can write events of its own on the kernel's device, a done of its own count say, which ends that cell early; the page checks every event, and the cells after it get their own results;
  - a huge output of right-to-left text takes long to lay out in Chromium: 500000 characters written in one line took 9.7 s (Hebrew) and 24.3 s (Arabic) to show, against 0.14 s for Latin text, and 1.0 s and 0.9 s in Firefox.
- Pango and Poppler (`WASM_PANGO`, `WASM_POPPLER`) are off by default in `make wasm`, and on in the site and the release zip of GitHub Actions: they add 3 MB of gzipped download to the web VM, fonts included, and with Poppler, under the GPL and linked into the modules, those modules are distributed under the GPL 3 (THIRD-PARTY-NOTICES.txt says so).
  They have the DejaVu fonts only (Sans and Serif, regular and bold, Sans Mono), which every family falls back to: no CJK, Indic or emoji glyphs, and the oblique faces (and the bold Sans Mono) are synthesized.
  Neither has threads: a GLib function that starts one (`g_thread_new`, a GTask in a thread, GThreadPool) fails, which no binding calls.
  WebAssembly traps on a call through a function pointer of another type: the casts of GLib, Pango and Poppler that are called so are patched, but a path that no test took may still trap, which fails its callout ("FFI callout trapped"), not the VM.
  Poppler aborts the VM on a C++ exception (it is compiled without them, and throws none but on a failed allocation), and decodes JPEG without SIMD.
- Safari is untested.
- Input methods commit their text when the composition ends, touch gestures are not supported, and touch screens are untested.

## Licences

`THIRD-PARTY-NOTICES.txt`, in `node/` and `web/` and linked from the pages, gives the licences of the software that the WebAssembly modules contain besides the VM, which is under the MIT License (`LICENSE`).
`cmake/emscripten/stage.cmake` assembles it at configure time: `packaging/emscripten/THIRD-PARTY-NOTICES.head.txt`, then, for each library linked into the VM, its version, the URL of its archive and the SHA256 of that archive, with the full text of the licence files the library declares (`pharo_wasm_dep_fetch(... LICENSES ...)`), then the runtime of Emscripten: its JavaScript support code, the C library (musl) and the compiler runtime (compiler-rt), and, with a C++ plugin (the SimdJSONPlugin, the SimdUTFPlugin), the C++ library libc++ and libc++abi.
simdjson and simdutf carry code of PyTorch (their detection of the instruction sets), whose BSD 3-Clause notice `cmake/thirdPartyNotice.cmake` copies out of their sources into `build-wasm/cmake/notices/` (`LICENSE.simdjson-isadetection`, `LICENSE.simdutf-isadetection`), listed in the section of each.
A default build has 180762 bytes, 172803 without the CMarkPlugin (171117 before FreeType's `freetype-NOTICE.txt`, which adds 1694, and 8 fewer since zlib 1.4, whose version, written four times, is shorter than 1.3.2): 102491 without the C++ plugins (measured before that notice), 48808 more with the SimdJSONPlugin (simdjson with its notice of PyTorch, libc++ and libc++abi), 15176 more with the SimdUTFPlugin (simdutf's two licences and its notice of PyTorch), and 4642 more with the TimSortPlugin (the PSF notice of timsort.c); the CMarkPlugin adds 7959 (the `COPYING` of cmark-gfm, 7567 bytes, and its item); the PCRE2Plugin adds 5889 (PCRE2's `LICENCE.md` and sljit's `LICENSE`, and its item); libgit2 adds 61442 (measured before the SimdUTFPlugin).

Most libraries are under permissive licences: libffi and pixman under MIT licences, FreeType under the FreeType License (the notices give its credit line, and the MIT notice of its `src/base/fthash.c`, in `freetype-NOTICE.txt`), zlib under the zlib licence, libpng under its own, simdjson and simdutf under the Apache License 2.0 or the MIT License, at your choice (with the BSD 3-Clause notice of the PyTorch code they carry), timsort.c, a port of CPython's sort, under the PSF License Agreement for Python, version 2, cmark-gfm under the BSD 2-Clause licence, with its houdini, buffer and utf8proc parts under MIT licences (all in its `COPYING`), PCRE2 under the BSD 3-Clause licence with the PCRE2 exception, and sljit, its JIT compiler, under the BSD 2-Clause licence (listed with PCRE2, though the WebAssembly modules have no JIT), Knuth's `rng-double.c` and Vigna's `splitmix64.c` (in the UtilsPlugin, unchanged) in the public domain, Ryu (in the UtilsPlugin) under the Apache License 2.0 or the Boost Software License 1.0, at your choice, libc++ and libc++abi under the Apache License 2.0 with LLVM Exceptions (their older code also under the University of Illinois/NCSA or the MIT licence), and the http-parser that libgit2 bundles under an MIT licence.
Pango (`WASM_PANGO`) brings GLib, Pango and FriBidi, under the GNU LGPL 2.1 or later, HarfBuzz and fontconfig under MIT licences, expat under the MIT licence and the DejaVu fonts under the Bitstream Vera licence; Poppler (`WASM_POPPLER`) brings libjpeg-turbo, under the IJG licence and a BSD licence, and **Poppler, under the GNU GPL version 2 or (at your option) later**, with Xpdf-derived parts under the GPL version 2 or 3: unlike the native VMs, where libpoppler-glib is a shared library that the image loads, the WebAssembly VM links it statically, so a build with `WASM_POPPLER` is a combined work that may be distributed under the GPL version 3 only (the VM's MIT licence allows it), with its sources (this repository and the pinned archives) offered as the GPL requires ([docs/PangoPoppler.md](PangoPoppler.md), "Licence").
The LGPL libraries are linked statically too: whoever distributes such a build gives the means to relink it with a modified library, which the sources of this repository and the pinned archives are.
The notices give the licence files of each (`COPYING`, `COPYING3`...).

Two components are under the LGPL or the MPL:

- cairo, available under the GNU LGPL 2.1 or the MPL 1.1; the notices give its `COPYING`, `COPYING-LGPL-2.1` and `COPYING-MPL-1.1`.
- LibXDiff, which libgit2 includes (its `src/xdiff`), under the LGPL 2.1 or later; libgit2 itself is under the GPL 2 with the linking exception of its `COPYING`, which also holds the text of the LGPL 2.1, and the notice of LibXDiff's sources is added to it (`xdiff-NOTICE.txt`).

Their sources, as those of every library, are those of the pinned archives that the notices name, with their SHA256, built as `cmake/emscripten/deps` of this repository says, and are available on request from whoever distributed the build.

## Troubleshooting

- `... lacks the Emscripten hooks of the Slang sources ... it was generated by a VMMaker image older than this tree`: the sources given (`WASM_GENERATED`, or `GENERATED_SOURCE_DIR` on the CMake-only route) predate this tree's `smalltalksrc`.
  Run `make wasm` without `WASM_GENERATED`, which refreshes the VMMaker image and generates the sources again.
  Sources generated by an older version of this tree may have the hooks but not every later change: lane 25-session-id, for one, fails on sources generated before the session-ID fix.
- `emcmake (...) not found: source emsdk_env.sh of the Emscripten SDK ..., or set EMCMAKE`: the shell has not sourced `emsdk_env.sh`.
- `CMake Error: The source directory ".../cmake/Emscripten.cache.cmake" is a file, not a directory.`, or `The source directory ".../host" does not exist.`: the CMake is older than 3.13, which `-S` and `-B` need.
- `download.cmake: cannot download ...`, or a VMMaker bootstrap that cannot reach the network: build offline (see Building).
- `Cannot download <library> <version> (<file>) from <url>: ...; to build offline, put <file> in a directory and give it as WASM_DEPS_DIR`: the archive of a library could not be downloaded; get it elsewhere, check its SHA256, and give its directory as `WASM_DEPS_DIR`.
- `<archive> is not <library> <version> (<file>): its SHA256 is ..., not ...`: the file of that name in `WASM_DEPS_DIR`, or the one downloaded, is not the pinned archive; put the pinned one there, or remove it from `WASM_DEPS_DIR` to download it.
- `WASM_DEPS_DIR: ... does not exist`: give an existing directory, or leave the setting out.
- `WASM_CAIRO=ON needs FreeType, which WASM_FREETYPE=OFF leaves out`: give `WASM_CAIRO=AUTO` or `OFF`, or keep FreeType.
- `WASM_EXTRA_IMAGES: '...' is not <id>=<zip>`, `... the id of '...' is not 1 to 16 lower-case letters or digits or dashes (not first)`, `... is sources`, `... an id is given twice` or `... does not exist`, and `WASM_IMAGE_ID (...) is not ...`: give each extra image as `<id>=<zip>`, with an id of its own, and a zip that exists at a path without blanks.
  `WASM_EXTRA_SOURCES: '...' does not exist or is no .sources file`: name `.sources` files that exist.
  `WASM_GIT_PROXY (...) is not an http:// or https:// URL without a user name or password or a #fragment`, or `WASM_GIT_PROXY (...) is refused: stage.mjs: ...` (a port or a host that is none): give such a URL, or `WASM_GIT_PROXY=` for none.
- `stage.mjs: the images <id> and <id> have two different <name>.sources`: two images of the site have `.sources` of one name that differ; `--extra-sources ... is not the <name> of the site`: a `WASM_EXTRA_SOURCES` file has the name of an image's `.sources` but not its content; `... is not ...: the images of the world must be prepared with the same OSWindow-Web`: an extra world image was prepared by another tree (make it again); `--extra-image <id> has the id of the default image`: give `WASM_IMAGE_ID` or the extra image another id.
- `WASM_BUILDDIR (...) is not empty, and make wasm never built there`, and the other refusals of `WASM_BUILDDIR`: name a new or empty directory, or create `<dir>/.make-wasm` to build in a directory anyway.
  `WASM_BUILDDIR is empty`: leave the setting out for `build-wasm`.
  `WASM_BUILDDIR (...) holds a blank`, or `... is relative to the current directory, ..., whose path holds a blank`: name a path without blanks, or an absolute one.
- `make wasm cannot find its source tree (...): the path of the tree must hold no blank`: move the source tree to a path without blanks.
- `internal error: invalid --jobserver-auth string 'fifo:...'` from `make -jN wasm`: that make is not the one that CMake chose for the trees (their `CMAKE_MAKE_PROGRAM`), and the two do not share job slots in the same way (make 4.4 over trees configured with make 4.3, say); use that make, or run without `-j`.
- The page says that it must be served over HTTP: it was opened from a `file://` URL.
  Run `make wasm-serve`, or serve `build-wasm/web` with any static web server.
- The Console says that the browser has no 64-bit WebAssembly memory: the build has `WASM_WEB_MEMORY64=1`.
  Build with the default, `2`.
- The page says that the browser cannot inflate the files of Pharo: the browser has no DecompressionStream (see the engines above).
- Firefox warns that the WebAssembly `try` instruction is deprecated: the build has `WASM_SJLJ=wasm-legacy`.
- The world page says that the build has no world image: the build had `WASM_WORLD=OFF`, or no `WASM_HOST_PHARO`, as with `WASM_GENERATED` alone (CMake said `WASM_HOST_PHARO is not set: the world image is not prepared, and web/ gets the stock image`).
- `FFI callout failed, its declaration does not match function N: ...` or `FFI callout trapped in function N: ...` on stderr (the worker's console in a page), and a primitive failure: the image declares that function otherwise than C does, in a way that the adapter does not adapt; `PHARO_WASM_FFI_TRACE=1` in the node VM shows the calls it does adapt.
- A `SymbolNotFoundError` for a function of a library: the function is in no list of the registry, or the build has not that library (`manifest.json` lists the libraries of the site, and the configuration prints `wasm deps: ffi ON, freetype ON, cairo ON (auto), ...`).
- Iceberg says `There is no libgit2 available in your system!`: the build has no libgit2; build with `WASM_LIBGIT2=ON`.
- A clone says `git http: request failed (CORS or network): ... choose one in Settings (Git HTTP proxy)`: no proxy is chosen (Settings says None, or the site has no default), and the remote sends no CORS headers; choose the site's default or a proxy of your own in Settings.
  `git http: request failed (CORS or network) through the proxy <origin>: ...`: the proxy did not answer, or did not let the page read its answer; try again later, or choose another proxy.
  `git http: the proxy <origin> refused the request to <host> (403)`: the proxy forwards only git requests of public repositories, or not to that host; `git http: <host> answered 401: ...` or `... 403: ...`: the repository is private, missing, or the host limits its rate; `git http: no git repository at <url> (404)`: the URL of the remote is wrong.
  The page names the proxy that the requests go to in its notes and in Settings.
- With `WASM_DEBUG=1`, the time checks of the lanes (S6b, S8 and the bench) and the checks of an empty stderr (S2, S13) fail: the VM is many times slower with its asserts (lanes 20, 30, 40 and 80 alone took 17 minutes, and failed so), and Emscripten's assertions print "Heap resize call ..." and "program exited (with status: 0), but keepRuntimeAlive() is set ..." when the image quits.
  In lane 80, the world harness fails its keystroke median, and its cases that wait for the world (Stop, the save) can time out.
- `run-lanes: waiting for the run N ...`: another run uses that `TEST_DIR`; if it is gone, remove the lock that the message names.
- An `OutOfMemory` for a large object, and the VM logs `Cannot allocate N bytes of old space at P ...: old space must fit in [base, 2*base)`: raise the old-space base, for example with `PHARO_WASM_OLD_SPACE_BASE=0x40000000` (1 GiB of old space).
- `Cannot allocate N bytes of perm space at 0x20000000000: WebAssembly memory cannot reach it (perm space is not supported)`: the image has perm space, or the VM was given `--minPermSpaceSize`; neither works in WebAssembly.
- A crash prints at most 1000 frames per process: pass `--maxFramesToLog=<n>` for more, or `--maxFramesToLog=0` for all of them.
