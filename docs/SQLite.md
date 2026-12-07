# SQLite: SQLite 3.54.1 in the VM

The SQLitePlugin gives Pharo 12 to 15 (64-bit) [SQLite](https://sqlite.org) 3.54.1, statically linked into the plugin, and the package `SQLite` (the submodule `plugins/SQLitePlugin/sqlite.st`) is its Smalltalk side, with an API of its own.
SQLite is the amalgamation `sqlite3.c` with FTS5, R*Tree, the math functions and the session extension (changesets) compiled in; JSON is in SQLite's core.
It is **single-threaded** (`SQLITE_THREADSAFE=0`): a statement steps on the VM thread, its rows come back to the image in batches, a batch ending between rows after a time slice, and a progress handler cuts a statement that runs past the timeout the image set; a cut statement fails, it does not resume.
It runs the same way natively (Linux, macOS, Windows; x86_64 and arm64) and in the WebAssembly VMs, where it is built in.

**There is no default timeout**, as in plain SQLite: a statement runs until it ends unless its connection or the statement has a timeout (`db timeout: 2 seconds`).
On the web VM nothing stops a step either: a Stop pressed during a step that does not end within about 3 s replaces the worker and loses the unsaved changes, so set a timeout there for long or untrusted queries.
Natively a runaway statement (an endless recursive CTE, say) blocks the image until it ends or the process is killed: nothing else stops a running step (see Blocking, time slices and timeouts).

There is no FFI library and no fallback: without the plugin, everything that needs SQLite signals `SQLiteUnavailable`.
Nothing of SQLite is exported from the plugin, so it never clashes by name with a system `libsqlite3` that another package loads through the FFI (Pharo-SQLite3); it can clash by file locks (see Platform behaviour).
sqlite.st has no class named `SQLite3...` and no compatibility layer with Pharo-SQLite3; every method it adds to a class of Pharo begins with `sqlite`.

Files, in `plugins/SQLitePlugin`:

- `src/common/SQLitePlugin.c`: the glue, the only file that includes the VM's headers and the only file of `src/common`: the module functions and the 40 primitives, their argument checks and the objects they answer (C99);
- `src/engine/`: the engine, which wraps SQLite and includes no VM header: `slTable.c` (the handles), `slConn.c` (connections, their hardening, limits and close cascade, the busy and progress handlers), `slStmt.c` (prepare, bind, the batch loop), `slBlob.c` (backups, blobs, serialize, deserialize), `slSession.c` (sessions and changesets), `slFunc.c` (the authorizer and the fast `instr`, `replace`, `unhex` and two-argument `trim`, `ltrim` and `rtrim`), `slText.c` (UTF-8), `slClock.c` (the monotonic clock), `slEngine.c` (the module, statistics, the typed configuration wrappers); `slPrivate.h` is the only header that includes `sqlite3.h`;
- `include/common/slEngine.h`: the interface between the two, with no VM type and no SQLite type;
- `LICENSE.sqlite-plugin`: SQLite's blessing and the plugin's licence, installed next to the plugin;
- `sqlite.st/`: the Smalltalk side, a git submodule of [sqlite.st](https://github.com/massimo-nocentini/sqlite.st) (`git submodule update --init plugins/SQLitePlugin/sqlite.st`): Tonel packages in `src/` with `BaselineOfSQLite`; its `README.md` is the guide of the API;
- `tests/`: the C tests (`run-c-tests.sh`, `enginetest.c`, `stacktest.c`, `gluetest.c` with `fakevm.c`, `fuzz_engine.c`, `windowsNames.h`, `fixtures/`), the probe of the CI jobs (`ci-load.st`), the Smalltalk loader and runner (`load-sqlite.st`, `run-st-tests.sh`).

## Building

The plugin is on by default on every 64-bit target: `FEATURE_PLUGIN_SQLITE=ON`.
It is refused on 32-bit targets, where `-DFEATURE_PLUGIN_SQLITE=ON` stops the configuration: handles are SmallIntegers above 2^56.
`-DFEATURE_PLUGIN_SQLITE=OFF` leaves it out, with the archive of SQLite.

    cmake -S . -B build -DFLAVOUR=CoInterpreter              # the plugin is in
    cmake -S . -B build -DFEATURE_PLUGIN_SQLITE=OFF           # no plugin

`cmake/sqlite.cmake` takes the amalgamation `sqlite-amalgamation-3540100.zip` of sqlite.org (2,990,966 bytes) with the function of the WebAssembly libraries (`cmake/emscripten/deps/fetch.cmake`), as cmark-gfm's and PCRE2's:

- from `WASM_DEPS_DIR` when that directory holds the archive, which builds offline (the archive itself or an **absolute** symbolic link: a dangling relative link falls back to a download, silently), else from `<build>/downloads`, else from sqlite.org at configure time;
- **two hashes**, checked on whichever file was used: its SHA256 (`0a9c8e34…6ad1f9`), as for every archive, and the SHA3-256 that sqlite.org publishes on its download page (`92281c86…df28e30`), through the keyword `SHA3_256` of `pharo_wasm_dep_fetch`, so that the pin traces to the published value;
- the URL carries the year and the 7-digit version (`3540100`), so it is written out; the configuration stops unless it names the file derived from `PHARO_SQLITE_VERSION` (3.54.1 -> 3540100);
- `-DSQLITE_SOURCE_DIR=<dir>` takes an amalgamation directory instead (an extraction of the same zip): no hash then, only the tree check;
- the tree check: `sqlite3.c` and `sqlite3.h` must be there, and `sqlite3.h` must say `#define SQLITE_VERSION "3.54.1"`.

No patch is applied, and no other pin must agree: no library of the VM or of the cairo stack links SQLite (`cmake/cairo-stack/pins.txt` lists MSYS2's `sqlite` only as a package that owns no DLL of the closure).
3.54.1 is the newest release (2026-10-16); it carries the ten CVE fixes of 3.54.0, five of them in FTS3, FTS5, R-Tree and the session extension (four apply: FTS3 is not compiled in).

The library is `pharo_sqlite`, static, in `<build>/deps` (never in `build/vm`, which is packaged whole): `sqlite3.c` alone, compiled from the C file, never with a build system of the archive, with `-O2 -g0` natively and **`-Os -g0` on Emscripten** (it saves 604 KB raw and 166 KB gzipped per page load against `-O3`, for 1 to 2 % of speed), `-std=c99` without extensions (`sqlite3.c` defines `_GNU_SOURCE` itself; nothing is included ahead of it), hidden visibility, position-independent natively, and the amalgamation directory before every other include directory, since Linux and MSYS2 may have a `/usr/include/sqlite3.h`.
It compiles in 20 to 28 s natively (one translation unit, the plugin's critical path), 9 s with emcc; clang gives 7 warnings with `-Wextra` there and emcc about 10, none with `-Wall` alone: there is no `-Werror` on `sqlite3.c`.

The compile options, the list `pharo_sqlite_options` of `cmake/sqlite.cmake` (PUBLIC: the engine sees the same `sqlite3.h` API), which the C tests read from that file:

| Option | Why |
|---|---|
| `SQLITE_THREADSAFE=0` | every call runs on the VM thread: no mutex, and no pthread symbol at all; SQLite then forces `SQLITE_MAX_WORKER_THREADS` to 0 |
| `SQLITE_DEFAULT_MEMSTATUS=1` | the hard heap limit and `sqlite3_memory_used` work only with it (with 0, an 8 MiB limit was ignored); its cost was not measurable |
| `SQLITE_DQS=0` | a double-quoted string is an identifier, never a string literal; the error message says so |
| `SQLITE_OMIT_LOAD_EXTENSION` | no `dlopen`, none on WebAssembly, no `-ldl` |
| `SQLITE_OMIT_DEPRECATED`, `SQLITE_OMIT_SHARED_CACHE` | smaller; `cache=shared` is ignored |
| `SQLITE_LIKE_DOESNT_MATCH_BLOBS` | sqlite.org's recommendation |
| `SQLITE_DEFAULT_WAL_SYNCHRONOUS=1` | a WAL commit never corrupts the database on a power loss, and may lose the last ones |
| `SQLITE_STRICT_SUBTYPE=1` | in sqlite.org's always-tested set |
| `SQLITE_TRUSTED_SCHEMA=0` | functions and virtual tables that are not innocuous do not run from a schema (views, triggers, defaults) |
| `SQLITE_MAX_EXPR_DEPTH=1000` | never 0: with 0 a left-deep expression of 24,999 terms took 12.4 MB of C stack |
| `SQLITE_USE_ALLOCA` | in the smoke-tested set; harmless with glibc, musl and MSVC |
| `SQLITE_MAX_MMAP_SIZE=0` | no memory-mapped I/O on any target: with it, any SQL could run `PRAGMA mmap_size=268435456`, and a file truncated under a cursor then killed the VM with SIGBUS where the same case without mmap answers `SQLITE_CORRUPT`; SQLite now ignores `PRAGMA mmap_size` |
| `SQLITE_ENABLE_FTS5`, `SQLITE_ENABLE_RTREE`, `SQLITE_ENABLE_MATH_FUNCTIONS`, `SQLITE_ENABLE_SESSION`, `SQLITE_ENABLE_PREUPDATE_HOOK` | the extensions; the session extension needs the preupdate hook |

Never defined (the C tests check both lists against the file): `SQLITE_DEFAULT_MEMSTATUS=0`, `SQLITE_MAX_EXPR_DEPTH=0`, `SQLITE_OMIT_PROGRESS_CALLBACK` (the only way to cut a statement), `SQLITE_OMIT_UTF16` (a UTF-16 database file made elsewhere would read as a malformed schema), `SQLITE_OMIT_JSON`, `SQLITE_OMIT_DECLTYPE` (`SQLiteStatement>>declaredTypes` answers them, through `primStatementInfo:`; the typed accessors convert by value), `SQLITE_ENABLE_STMT_SCANSTATUS` (+37 % natively), `SQLITE_DEBUG`, `SQLITE_DEFAULT_UNIX_VFS`.
`SQLITE_ENABLE_API_ARMOR` is not set: the plugin validates every handle itself.
`SQLITE_ENABLE_LOCKING_STYLE` is left to SQLite, which turns it on for macOS.
The release never aborts: the only `abort()` calls of `sqlite3.c` are under `SQLITE_THREAD_MISUSE_ABORT` or in test code, and out of memory is `SQLITE_NOMEM`.

The plugin target keeps the default visibility (the VM finds its entry points with `dlsym`), the engine is hidden by `SL_API` and SQLite by its library's preset (`SQLITE_API` stays empty): `libSQLitePlugin` exports exactly `setInterpreter`, `getModuleName`, `initialiseModule`, `shutdownModule`, the 34 primitives and their 34 accessor depths (72 names), and nothing named `sqlite3_`, `sqlite3session_`, `sqlite3changeset_`, `sqlite3changegroup_` or `sl_`; it imports no `sqlite3_` name and no `pthread_` name.
On Linux it links `m` (the math functions) and nothing else of its own.
Its newest glibc symbol is `fmod@GLIBC_2.38` (the math functions; then `exp`, `log`, `log2`, `pow` at 2.29 and `stat`, `fstat`, `lstat` at 2.33): the zip already needs 2.38 to start (its `libffi.so.8`, `libSDL2`, `libSDL3` and `libssh2`), so the plugin raises no floor, and the CI step fails if it ever needs more than the VM and its bundled libraries.
`LICENSE.sqlite-plugin` is installed next to the plugin (in `Contents/Resources` on macOS); its first line is `SQLite 3.54.1 is in the public domain.`, which CI checks.

Platforms:

- Linux x86_64 and Emscripten (the node and web VMs of `make wasm`) are built and tested here; the Windows objects (x86_64 and aarch64: `sqlite3.c`, the engine, and the glue against the VM's Windows headers) are compiled here by the `cross-win` lane of the C tests, with no export directive in any object;
- macOS (x86_64 and arm64), the link, load and run on Windows, and Linux aarch64 are written for, but **untested** until CI runs (see What only CI or the user can verify).
  Each native job of `.github/workflows/build.yml` loads the plugin of its zip with `tests/ci-load.st` (step "Load the SQLitePlugin of the zip": a file database in a probe directory, so that the platform's VFS and locks are used), checks the licence, the exported and imported names and, on Linux, the glibc version; Windows has an MSYS2 step "Check the exports of the SQLitePlugin" over `objdump -p`.
  Build with `-DFEATURE_PLUGIN_SQLITE=OFF` if the build breaks there.

In the WebAssembly VMs the plugin is built in (`SQLitePlugin (i)`).
It adds 997 KB to `pharo-web.wasm` (997,466 bytes; 433,307 with `gzip -9`) and 1,045 KB to `pharo.wasm` (1,045,426 bytes; 455,961 with `gzip -9`), measured against the same build with `-DFEATURE_PLUGIN_SQLITE=OFF` (Emscripten 6.0.10, 2026-12-03); a driver of the same API had predicted +945 KB raw and +414 KB gzipped: the real delta is 5 to 11 % larger.
It is the largest builtin plugin (the PCRE2Plugin adds 561 KB): about +8.5 % raw and +9.7 % gzipped on `pharo-web.wasm` (11,800,634 and 4,475,591 bytes without it).
The native tree in which `make wasm` generates the sources builds no plugin, but it configures this one and so takes the archive (3.0 MB) from its `WASM_DEPS_DIR` or sqlite.org (docs/WebAssembly.md).

## Loading the Smalltalk side

The Smalltalk code is in the submodule `sqlite.st`, as Tonel packages that Metacello loads with `BaselineOfSQLite`.
Its groups: `Core` (the package `SQLite`, which needs no other project), `Tests` (`SQLite-Tests`), `Benchmarks` (`SQLite-Benchmarks`, opt-in) and `default` (`Core` and `Tests`).
They run on Pharo 12, 13, 14 and 15, 64-bit, with the same code (the baseline says `for: #common` only).

    Metacello new
        baseline: 'SQLite';
        repository: 'tonel://<repository>/plugins/SQLitePlugin/sqlite.st/src';
        load: #( 'Core' ).

or `github://massimo-nocentini/sqlite.st:master/src`, or, from the command line, `tests/load-sqlite.st`, which the test runner and lane 88 use:

    SQLITE_PLUGIN_DIR=plugins/SQLitePlugin SQLITE_GROUPS='Core Tests' \
    pharo --headless Pharo.image --no-default-preferences st --save --quit plugins/SQLitePlugin/tests/load-sqlite.st

It loads the groups of `SQLITE_GROUPS` (`Core Tests` by default) from `SQLITE_ST_DIR` (by default the submodule), checks the protocol, runs a known statement through the primitives and through the API, checks that no method uses an undeclared variable and that every extension selector begins with `sqlite`, and prints `SQLite: loaded, protocol 1, plugin SQLitePlugin 1.0 sqlite 3.54.1 <platform> <host>`, or `SQLite: loaded, no plugin`, then the test packages; `SQLITE_EXPECT_PLUGIN=yes|no` makes the wrong one an error.
The submodule's commit is the version of the Smalltalk code that goes with this plugin.

## API

The guide is sqlite.st's `README.md`; in short:

    | db |
    db := SQLite open: FileLocator imageDirectory / 'app.db'.
    db timeout: 10 seconds.                                   "none by default"
    db execute: 'CREATE TABLE IF NOT EXISTS person (id INTEGER PRIMARY KEY, name TEXT NOT NULL, born TEXT)'.
    db execute: 'INSERT INTO person (name, born) VALUES (?, ?)' with: { 'Ada'. Date year: 1815 month: 12 day: 10 }.
    db execute: 'INSERT INTO person (name) VALUES (:name)' with: { #name -> 'Grace' } asDictionary.
    db lastInsertRowId.                                        "2"
    db query: 'SELECT id, name FROM person WHERE id > ?' with: #(0) do: [ :row |
        row first. (row at: 2). (row at: #name) ].
    db valueOf: 'SELECT count(*) FROM person'.                 "2"
    db transaction: [
        db execute: 'UPDATE person SET name = upper(name)'.
        db transaction: [ db execute: 'DELETE FROM person WHERE id = 1' ] ].   "the inner one is a SAVEPOINT"
    db execute: 'INSERT INTO person (name) VALUES (?)' withAll: #( #('Edsger') #('Barbara') ).
    db immediateTransaction: [
        | n | n := db valueOf: 'SELECT count(*) FROM person'.
        db execute: 'INSERT INTO person (name) VALUES (?)' with: { 'person ' , n printString } ].
    db close

- `SQLite`: `open:` (a String path, a relative one resolved against the working directory, `FileSystem workingDirectory`, at the first open and kept absolute, so that `reopen` after a restart from another directory opens the same file; or a `FileReference` or `FileLocator` of the disk, a locator resolved again at each open; `':memory:'`, `''` and `file:` URIs pass as they are; on Windows a drive path goes as `\\?\C:\...` through the VFS `win32-longpath`, so paths of any length work), `open:options:` (`#readOnly #uri #noFollow #dotfileLocks`), `open:do:`, `memory`, `openUntrusted:` and `openUntrusted:limits:checkTimeout:` (read-only, `SQLiteLimits strict` or the limits given, `cell_size_check` on, and a `quick_check` before use, bounded by 10 s or the check timeout given: for files from elsewhere; a check answer other than `ok` signals `SQLiteCorrupt`, while a check that times out, is busy or runs out of memory signals that error itself; the check takes time in proportion to the file, about 1 s for 700 MB natively), `deserialize:`, `fromBytes:`, `isAvailable`, `version`, `host` (`#native`, `#node`, `#web`), `persistence` (`#durable`, `#noFsync`, `#onImageSave`), `pluginInfo`, `statistics`, `heapLimit` / `heapLimit:`, `defaultLimits`, `releaseAll`.
- `SQLiteConnection`: `execute:` (a script of any number of statements, encoded to UTF-8 once and walked by byte offsets), `execute:with:` (one statement: a second statement in the text signals `SQLiteArgumentError` before anything runs, since SQLite would ignore it), `execute:withAll:` (one prepared statement in one transaction), `insert:with:` (the rowid, read in the same critical section), `query:`, `query:with:`, `query:do:`, `query:with:collect:`, `rowsOf:`, `valueOf:`, `prepare:` / `prepare:do:`; transactions `transaction:`, `immediateTransaction:` (the form for a read-modify-write), `exclusiveTransaction:`; `lastInsertRowId`, `changes`, `totalChanges`, `isInTransaction`, `info`, `tableNames`, `columnNamesOf:`; `limits:`, `limitAt:put:`, `timeout` / `timeout:`, `timeSlice` / `timeSlice:`, `busyTimeout` / `busyTimeout:`; switches `foreignKeys:`, `allowAttach:`, `defensive:`, `trustedSchema:`, `floatDigits:`; `serialize`, `deserialize:`, `exportBytes`, `backupTo:`, `backupTo:progress:`, `newBackupTo:`, `blobOn:column:row:` (and `writable:`, `do:`), `newSession`, `trackChangesDuring:`, `apply:`, `apply:policy:`; `close`, `isOpen`, `reopen`, `critical:`.
  The one-shot forms with values keep their prepared statements in a cache of 32 per connection (`statementCacheSize:`; 0 disables it): preparing per row costs 1.33 µs in C against 0.32 µs with a reused statement.
- `SQLiteStatement` (`bind:`, `execute`, `executeWith:`, `executeMany:`, `cursor`, `cursorWith:`, `reset`, `clearBindings`, `textMode:`, `expandedSql`, `columnNames`, `declaredTypes`, `parameterNames`, `isReadOnly`, `release`), `SQLiteCursor` (`next`, `do:`, `collect:`, `select:`, `detect:ifNone:`, `inject:into:`, `upToEnd`, `rowCount`, `close`), `SQLiteRow` (`at:` an index or a column name, exactly then in any case, the first of duplicate names; `values`, `asDictionary`, typed accessors `integerAt: floatAt: stringAt: utf8At: booleanAt: dateAt: timeAt: dateAndTimeAt: isNullAt:`, an inspector tab), `SQLiteLimits`, `SQLiteBackup`, `SQLiteBlob`, `SQLiteSession`, `SQLiteChangeset`, `SQLiteConflictPolicy`.
- Errors: `SQLiteError` (`code`, `extendedCode`, `messageText`, `sql`, `position` in characters, `transactionRolledBack`) and its subclasses chosen by SQLite's primary code (`SQLiteBusy`, `SQLiteLocked`, `SQLiteConstraintViolation` with its `kind`, `SQLiteReadOnly`, `SQLiteCantOpen`, `SQLiteCorrupt`, `SQLiteFull`, `SQLiteIOError`, `SQLiteTooBig`, `SQLiteNoMemory`, `SQLiteMisuse`, `SQLiteRange`, `SQLiteAuth`, `SQLiteInterrupted`) or by the plugin's status (`SQLiteTimeout`, `SQLiteTextError`, `SQLiteArgumentError`), plus `SQLiteTransactionLost`, `SQLiteClosed` (`#closed`, `#released`, `#restart`), `SQLiteUnavailable` and `SQLiteInternalError` (a bug): 22 classes.

**Lost transactions.** Not only a timeout rolls back a whole transaction: a single-row write that fails with `SQLITE_NOMEM` or `SQLITE_FULL` without a statement journal does too.
Every primitive that runs SQL reports autocommit before and after the call, and every `SQLiteError` says whether the call rolled the transaction back (`transactionRolledBack`); after such an error inside `transaction:`, the block's later statements signal `SQLiteTransactionLost` instead of running in autocommit, and `transaction:` neither commits nor rolls back, re-signalling the original error.

**Lifecycle.** `close` closes a connection with its statements, blobs, backups and sessions at once; what nobody holds is released by its finalizer (`FinalizationRegistry`), which only frees a handle of the current session; quitting the image closes every connection (a clean close checkpoints a WAL and removes its `-wal` and `-shm` files); an image save without quit closes nothing.
A connection does not survive a restart of the image (its transaction, temporary tables, `:memory:` database and PRAGMAs are gone): any use of it, or of its statements, then signals `SQLiteClosed` with the reason `#restart`, and `reopen` opens it again from its path and options and applies the limits in effect again (the last `limits:` and every later `limitAt:put:`, in order) and its switches; its old statements stay closed and its statement cache is emptied.
A connection of `SQLite fromBytes:` cannot be reopened once closed (its temporary file was deleted at close, also by a quit): `reopen` signals `SQLiteClosed` instead of creating an empty database there.
Nothing is ever reopened or re-prepared behind the image's back.
After `fork()` (OSProcess) the child must not use a connection opened before the fork; the plugin cannot detect it.

## Values and text

Reading, the storage class of the value decides (no declared-type magic):

| SQLite | Smalltalk |
|---|---|
| INTEGER in [-2^60, 2^60 - 1] | SmallInteger (no allocation) |
| INTEGER outside it | LargePositiveInteger or LargeNegativeInteger of 8 bytes |
| REAL | a SmallFloat64 exactly when the VM has one for it (the glue copies the VM's test, its three cases), else a BoxedFloat64 (NaN, infinities, very large or small magnitudes) |
| TEXT, every code point at most U+00FF | ByteString |
| TEXT, a code point above U+00FF | WideString (an instance of the class of the `wideProto` argument) |
| TEXT, invalid UTF-8 | U+FFFD for each invalid byte (the text mode `#string`, the default); `#strict` signals `SQLiteTextError` (the cursor ends there: the statement was reset); `#utf8` answers every TEXT as the ByteArray of its bytes |
| BLOB | ByteArray |
| NULL | nil |

Lengths come from `sqlite3_column_bytes`, so text and blobs keep their NULs ('ab' NUL 'cd' has 5 characters).
An INTEGER column always answers an Integer.
SQLite's own silent changes stay visible: `9223372036854775807 + 1` is REAL, NaN cannot be stored, -0.0 becomes +0.0 in a REAL column, and 17 significant digits (`floatDigits:` 4 to 23, 17 by default) round-trip every double.

Binding: nil (NULL), true and false (1 and 0), Integers of 64 bits (others: `SQLiteArgumentError`), Floats (not NaN; the infinities and -0.0 are accepted), ByteStrings, ByteSymbols, WideStrings and WideSymbols (TEXT, encoded to UTF-8 in C; a surrogate or a value above U+10FFFF is refused), ByteArrays (BLOB), `aByteArray sqliteUtf8` (TEXT as it is, after the plugin validated it), and, converted by the image before the call, `Date`, `Time` and `DateAndTime` as ISO-8601 text (`'YYYY-MM-DD'`, `'HH:MM:SS.SSS'`, `'YYYY-MM-DD HH:MM:SS.SSS'` in UTC: sortable, and read by SQLite's `date()`, `time()` and `julianday()`).
Anything else signals `SQLiteArgumentError` unless the connection has a converter for its class (`db bindConverter: [ :fraction | fraction asFloat ] forClass: Fraction`; a ScaledDecimal is a Fraction).
A zero-filled blob of n bytes is `zeroblob(?)` with n bound.

Text is converted in C, 70 to 200 times faster than the image's `utf8Encoded` and `utf8Decoded`: an all-ASCII ByteString is given to SQLite as it is, a Latin-1 ByteString or a WideString is encoded in one pass, and a TEXT value is decoded in two passes (measure, then fill a String of the exact class and size).

**UTF-8 validity** is the one of Unicode's Table 3-7: no overlong form, no surrogate (`ED A0..BF xx`), nothing above U+10FFFF, no truncated sequence; each byte of anything else is one invalid character.
SQLite itself makes such text (`char(55296)` answers the bytes `ED A0 80`, and `CAST(x'C080' AS TEXT)` is TEXT) and counts it by lead bytes (`length(CAST(x'C080' AS TEXT))` is 1, `unicode(x'EDA080')` 65533): so **for invalid text, the plugin's character counts and offsets differ from SQLite's `length`, `substr` and `instr`**.
A value read can always be bound back: the decoder never makes a code point that the encoder refuses.

## Primitive contract

This section is the contract of the 41 primitives of protocol 1 (module `SQLitePlugin`: the 34 of the first version, the four registrations of the image's blocks and the callback kit's three, below); the class side of `SQLitePrimitives` calls them, each with `<primitive: 'primitiveX' module: 'SQLitePlugin' error: ec>`.
Offsets are 0-based; a "bytes" argument (SQL, a path, a schema, table or column name) is a ByteString, ByteSymbol, WideString, WideSymbol or ByteArray (UTF-8), without a 0 unit.

**Answers and failures.** SQLite's extended result codes (every connection is opened with `SQLITE_OPEN_EXRESCODE`: 0, 100 ROW, 101 DONE, positive errors) and the plugin's statuses are answers, as SmallIntegers. The statuses: `-1` TIMEOUT, `-2` NEED_GC, `-3` TABLE_FULL, `-4` BAD_VALUE, `-5` BAD_UTF8, `-6` (reserved), `-7` BACKUP_DESTINATION (the connection is the destination of a live backup: nothing was called), `-8` COLUMNS_CHANGED, `-9` (reserved: there is no user-interrupt signal), `-10` STALE_CURSOR, `-99` INTERNAL (a consistency check of the engine failed: a bug, counted).
A primitive fails only for misuse, and then writes nothing. The checks come in this order:

1. the count of the arguments: `bad number of arguments` (5);
2. a handle: not a SmallInteger, or of another kind than the primitive takes: `bad argument` (3); stale, freed, forged, of a previous session or load: `not found` (11);
3. the kinds of the objects: ByteArray and Array arguments by exact class, every word array (`infoWords`, `limitsWords`, `headerWords`) a `WordArray` exactly (a Float, a WideSymbol, a Bitmap or another words object would be overwritten: refused), the values a bind takes as TEXT a ByteString, ByteSymbol, WideString or WideSymbol exactly, one level down for bind, combine and apply; an object that the primitive writes must differ from every other argument (rule R8); no 0 unit in SQL or a name: `bad argument`;
4. integers are SmallIntegers in range and option bits allowed: `bad argument`; offsets and counts in range: `bad index` (4);
5. destinations mutable: `no modification` (8), and large enough: `bad argument`.

Input word arrays (limits, the input slots of a header) are copied into C at entry and checked before anything is written (rule R9); headers and info words are written only at return.
An object of a format the glue does not recognise (a forwarder after `becomeForward:`, a pointer object where bytes are expected) fails with `bad argument`, never a status, so that the VM follows the forwarders to the accessor depth (1 for `primitiveBind`, `primitiveChangesetCombine` and `primitiveChangesetApply`, which read one level down; 0 for the others) and runs the primitive again.
Object memory exhausted while building an answer: `insufficient object memory` (9). The VM runs such a primitive again after a scavenge and after a full GC before the image sees the failure, so every primitive is safe to run again after it failed: a fetch keeps its row pending, the others are stateless.
No answer is given with a failure code set (rule R11): the glue checks after every allocation.
Answers are built with `instantiateClassindexableSize`, which never runs a GC, and stored with `storePointerofObjectwithValue`; the C side never keeps an oop or a pointer into object memory after a call, and SQLite always gets copies.
Text without a `wideProto` argument (statement info, last error, connection info, an apply's conflict log) that is not Latin-1 comes as a ByteArray of its UTF-8, which the image decodes.
On WebAssembly every primitive that ran SQLite code sets the heartbeat's poll countdown to 0, so the next poll reads the clock.

**Handles.** Connections, statements, blobs, backups and sessions are handles into a table of C memory: `(1 << 56) | (kind << 57) | (nonce << 40) | (generation << 20) | index`, kind 0 connection, 1 statement, 2 blob, 3 backup, 4 session; every handle is at least 2^56 and below 2^60, never equal to a status.
A slot used for the first time gets a random generation, a freed slot's generation is incremented, and the nonce changes at every load and every `primReleaseAll`: a stale handle never reaches SQLite (across a VM restart it matches only by chance, about 2^-36: the image's session check is the real guard).
The table starts at 64 slots and doubles up to 2^20; beyond, the primitives that make handles answer `-3`.
Closing a connection (explicitly, by `primReleaseAll`, or at unload) first deletes its sessions, finishes every backup of which it is the source or the destination, closes its blobs and finalizes its statements, then calls `sqlite3_close`: a child handle is then `not found`, so finalizers run in any order.
Each connection's state that SQLite's callbacks see lives in a block of C memory that never moves (the table may grow under a running statement).

Plugin information and statistics:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveInfo` | `primInfo` | an Array of 20: protocol 1; `'SQLitePlugin 1.0'`; `'3.54.1'`; `sqlite3_sourceid()`; `'native'` or `'emscripten'`; the host `'native'`, `'node'` or `'web'`; the persistence `'durable'`, `'noFsync'` or `'onImageSave'`; `sqlite3_threadsafe()` (0); the compile options (Strings); the progress period (1000 VM opcodes); the default rows per batch (256); the maximum (4096); the default byte cap (1 MiB); the default time slice (50 ms natively, 20 on Emscripten); the hard heap limit's cap and its current value; the limit caps and the limits set at open (Arrays of 14, by the limit index below); the maximum of handles (2^20); the default VFS (`'unix'` or `'win32'`) |
| `primitiveStatistics` | `primStatistics` | an Array of 22 SmallIntegers: live connections, statements, blobs, backups, sessions; opens, failed opens; prepares; fetch calls; rows delivered; batches ended by the slice; TIMEOUT answers; BUSY answers; NEED_GC answers; `insufficient object memory` failures; invalid UTF-8 bytes replaced; stale lookups; children closed by a cascade; close fallbacks; plugin bugs; `sqlite3_memory_used`; `sqlite3_memory_highwater` |

Connections:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveOpen` | `primOpen: path flags: flags vfs: vfsOrNil` | a connection handle, SQLite's code of a failed open (its text is `sqlite3_errstr`'s), `-3`, `-4` (a URI chose a refused VFS or `nolock=1`), or 7. `flags`: bit0 read-only, bit1 create, bit2 URI, bit3 memory, bit4 no-follow. `vfsOrNil`: nil, `'unix-dotfile'`, `'unix-excl'` or `'memdb'` (on Windows nil, `'win32-longpath'` or `'memdb'`); anything else (`unix-none` above all) fails |
| `primitiveRelease` | `primRelease: handle` | true when a live object of any kind was released (a connection with its cascade), false otherwise; never a failure for a SmallInteger |
| `primitiveReleaseAll` | `primReleaseAll` | the number of connections closed; every handle is stale afterwards |
| `primitiveLastError` | `primLastError: db` | `{ errcode. extended errcode. errmsg. error offset in bytes (-1 none) }`; read in the same critical section as the call that failed |
| `primitiveErrorString` | `primErrorString: code` | `sqlite3_errstr(code)`; `code` within the range of a C `int` |
| `primitiveConnectionInfo` | `primConnectionInfo: db` | an Array of 12: `changes64`, `total_changes64`, `last_insert_rowid`, autocommit (a Boolean), `sqlite3_txn_state` (0..2), `sqlite3_db_readonly` of main (-1, 0, 1), the file name of main (`''` for memory), the page cache bytes, the live statements, blobs, backups and sessions of the connection |
| `primitiveSetLimit` | `primSetLimit: db index: i value: v` | the previous value. `i`: 0 `LENGTH`, 1 `SQL_LENGTH`, 2 `COLUMN`, 3 `EXPR_DEPTH`, 4 `COMPOUND_SELECT`, 5 `VDBE_OP`, 6 `FUNCTION_ARG`, 7 `ATTACHED`, 8 `LIKE_PATTERN_LENGTH`, 9 `VARIABLE_NUMBER`, 10 `TRIGGER_DEPTH`, 11 `SCHEMA`, 12 `TRIGGER_STEPS`, 13 `PARSER_DEPTH` (mapped to SQLite's constants by name); `v < 0` only queries; above the cap clamped to it, in 64 bits before any cast; `ATTACHED` also never above the connection's ATTACH grant (`primDbConfig` 9); `COMPOUND_SELECT` 0 is set as 1 (SQLite's "no limit") |
| `primitiveDbConfig` | `primDbConfig: db option: i value: v` | the value in effect. `i`: 0 `ENABLE_FKEY`, 1 `ENABLE_TRIGGER`, 2 `ENABLE_VIEW`, 3 `DEFENSIVE`, 4 `TRUSTED_SCHEMA`, 5 `ENABLE_ATTACH_CREATE`, 6 `ENABLE_ATTACH_WRITE`, 7 `FP_DIGITS` (4..23: SQLite silently ignores 3), 8 `ENABLE_COMMENTS`, 9 `ALLOW_ATTACH` (the plugin's own, 0..10: the ATTACH grant, the only switch of ATTACH and `VACUUM INTO`; it sets `ATTACHED` to its value and both ATTACH switches to value > 0); `v < 0` only queries |
| `primitiveSetHeapLimit` | `primSetHeapLimit: bytes` | the previous limit; 0 is the cap, above the cap clamped, negative fails |

Statements:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitivePrepare` | `primPrepare: db sql: sql from: offset flags: flags timeout: ms info: infoWords` | a statement handle; 0 when the rest of the text holds no statement (whitespace, comments, semicolons); SQLite's code; `-1` (a schema load ran past `ms`; 0 none); `-3`; `-4`; `-7`. `offset` > 0 only for a ByteArray (a script is encoded once). `flags`: bit0 PERSISTENT, bit1 NO_VTAB, bit2 FROM_DDL. `infoWords` (a WordArray, at least 8): `[0]` the tail offset (bytes for a ByteArray, characters for a String), `[1]` the error offset (same unit; `16rFFFFFFFF` none), `[2]` columns, `[3]` parameters, `[4]` read-only, `[5]` isexplain |
| `primitiveStatementInfo` | `primStatementInfo: stmt` | an Array of 7: the SQL, the expanded SQL or nil, the column names, the declared types (nil for none), the parameter names (`'?1' ':r' '@s' '$b'`, nil for an anonymous `?`), busy, read-only |
| `primitiveBind` | `primBind: stmt values: anArray kinds: kindsOrNil info: infoWords` | 0; SQLite's code (25 RANGE, 18 TOOBIG, 7 NOMEM); `-4` or `-5` with `infoWords` `[0]` the 1-based parameter and `[1]` the reason (2 an Integer outside int64, 3 NaN, 4 a code point UTF-8 cannot hold, 5 invalid UTF-8 in a kind-1 ByteArray); `-7`. `anArray` has exactly the parameter count, of nil, Booleans, Integers, Floats, ByteStrings, ByteSymbols, WideStrings, WideSymbols (TEXT) and ByteArrays (BLOB), anything else `bad argument`; `infoWords` a WordArray of at least 2; `kindsOrNil`: nil or a ByteArray, 0 by class, 1 a ByteArray bound as UTF-8 TEXT after validation. The statement is reset first; nothing stays bound after a non-zero answer |
| `primitiveStep` | `primStep: stmt into: values max: maxRows limits: limitsWords header: headerWords wide: wideProto` | below |
| `primitiveReset` | `primReset: stmt clear: aBoolean` | `sqlite3_reset`'s code (it repeats the last step's error), or `-7`; the pending row is dropped and the execution counter incremented; true also clears the bindings |

`primitiveStep` fetches up to `maxRows` (1..4096) rows into `values`, a mutable Array of at least `maxRows` x the statement's current column count, **a new one for every call**, row r (0-based) in slots `r * ncols + 1 .. (r + 1) * ncols`; every store is also bounded by the Array's real size.
`limitsWords` (a WordArray, at least 8, read at entry): `[0]` byte cap (0: 1 MiB), `[1]` time slice in ms (0 none, `16rFFFFFFFF` the default), `[2]` the remaining timeout in ms (0 none), `[3]` the text mode (0 replace, 1 strict, 2 raw UTF-8), `[4]` the execution the cursor started with (0: do not check), `[5..7]` 0.
`headerWords` (a WordArray, at least 10, written at return): `[0]` rows written, `[1]` flags (bit0 the slice ended the batch, bit1 the byte cap, bit2 `maxRows`, bit3 a row is pending, bit4 the deadline fired, bit5 an allocation stopped the batch, bit6 invalid UTF-8 was replaced, bit7 the statement was reset, bit8 BUSY or LOCKED came after rows of this execution: never retry), `[2]` elapsed µs (with the time of failed attempts), `[3]` estimated bytes, `[4]` autocommit before the call, `[5]` after, `[6]` the column of a strict-mode UTF-8 error, `[7]` progress callbacks, `[8]` the execution counter after the call, `[9]` 0.
`wideProto` is an empty words object of the class for TEXT above U+00FF (`WideString new`); not a Float, not a String.
Answers: `100` ROW (more may follow), `101` DONE (the statement was reset), `-1` TIMEOUT (the rows before it are valid; reset; the header says whether the transaction was rolled back), `-2` NEED_GC (k >= 1 rows; the pending row comes first at the next call), `-5` BAD_UTF8 (strict; reset; not resumable), `-7`, `-8` COLUMNS_CHANGED (SQLite re-prepared the statement after a schema change and the column count or the names changed: the rows before it use the old columns, the changed row is pending; read the statement info again and call with a new `values`), `-10` STALE_CURSOR (the statement was reset or rebound since the cursor started), 5 or 6 and their extended codes (BUSY, LOCKED: not reset), 7 (a TEXT or BLOB that SQLite could not convert for lack of memory, or a buffer of the plugin's own for the row that SQLite's heap refused: the row is not delivered, never as `''`; reset), or another code (reset).
At least one row comes per call when one is available: a row larger than the byte cap comes alone.
A batch ends between rows (at `maxRows`, the byte cap or the slice), so the statement stays resumable; a fetch that cannot build its first row fails with `insufficient object memory` and keeps the row pending. With an op (a connection that calls back) it answers the op made fresh again with `requestArgs` the bytes of the row instead: `CallbackKitOperation>>run:` makes room and steps again (the callback kit never fails a primitive with `insufficient object memory`).
Example: `SELECT 1, 'a'` with `maxRows` 256 answers 101, header `[0]` = 1, `values` = `#(1 'a' nil ...)`.

Backups, blobs and database images:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveBackupInit` | `primBackupInit: dst schema: dName from: src schema: sName` | a backup handle (until it is finished, the plugin refuses every SQL call on `dst` with `-7`: using a backup's destination between steps crashed SQLite), SQLite's code, `-3`, `-4`, or `-7` when either connection is already a backup destination |
| `primitiveBackupStep` | `primBackupStep: backup pages: n header: headerWords` | 0 (more to copy), 101 DONE, 5 or 6 (retry later), or another code; `n` 1..1024 (a whole copy in one call would be one step without a deadline); header (a WordArray of at least 4) `[0]` remaining, `[1]` page count, `[2]` elapsed µs. A backup is finished at DONE or a fatal code (its handle is still to be released) |
| `primitiveBlobOpen` | `primBlobOpen: db schema: s table: t column: c row: rowid writable: aBoolean` | a blob handle, SQLite's code (1 "no such column"), `-3`, `-4`, `-7` |
| `primitiveBlobRead` | `primBlobRead: blob at: offset into: aByteArray at: index count: n` | `sqlite3_blob_read`'s code (4 when the row changed: the blob expired and can only be released), or `-7`; ranges checked against the ByteArray and `INT_MAX` |
| `primitiveBlobWrite` | `primBlobWrite: blob at: offset from: aByteArray at: index count: n` | `sqlite3_blob_write`'s code (1 past the end: a blob cannot grow) |
| `primitiveBlobInfo` | `primBlobInfo: blob reopen: rowidOrNil` | `{ the code of sqlite3_blob_reopen (0 for nil). sqlite3_blob_bytes }` |
| `primitiveSerialize` | `primSerialize: db schema: name` | a new ByteArray of the database image (a deserialized database without a C copy), or SQLite's code (1 no such schema, 7), `-4`, `-7` |
| `primitiveDeserialize` | `primDeserialize: db schema: name from: aByteArray readOnly: aBoolean` | `sqlite3_deserialize`'s code (5 while a statement reads that schema), `-4`, `-7`; the bytes are copied into SQLite's heap; a corrupt image is taken, and its first query answers 11 |

Sessions and changesets:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveSessionCreate` | `primSessionCreate: db schema: name` | a session handle (its size tracking on), SQLite's code, `-3`, `-4`, `-7` |
| `primitiveSessionAttach` | `primSessionAttach: session table: nameOrNil` | `sqlite3session_attach`'s code (nil: every table) |
| `primitiveSessionConfig` | `primSessionConfig: session enable: e indirect: i` | `{ enabled. indirect. isempty. memory used. changeset size }`; `e`, `i`: -1 query, 0, 1 |
| `primitiveSessionChangeset` | `primSessionChangeset: session patchset: aBoolean` | a new ByteArray, SQLite's code, `-7` |
| `primitiveChangesetInvert` | `primChangesetInvert: aByteArray` | a new ByteArray, or SQLite's code (a patchset: 11) |
| `primitiveChangesetCombine` | `primChangesetCombine: anArray patchset: aBoolean` | a changegroup of the ByteArrays of `anArray` in one call: a new ByteArray, or SQLite's code |
| `primitiveChangesetDecode` | `primChangesetDecode: aByteArray wide: wideProto` | an Array of changes, each `{ table. 'insert', 'update' or 'delete'. indirect. old values or nil. new values or nil. a ByteArray per column: bit0 old value present, bit1 new value present }` (an UPDATE leaves unchanged columns absent), or SQLite's code (11 for a corrupt changeset) |
| `primitiveChangesetApply` | `primChangesetApply: db changeset: aByteArray tables: namesOrNil policy: policyBytes flags: flags limits: limitsWords log: logArray header: headerWords` | `sqlite3changeset_apply_v2`'s code (0; 4 when the policy aborted), `-1` TIMEOUT, `-4`, `-7`. `namesOrNil`: nil applies every table, an Array only the tables it names (`#()` none). `policyBytes` (a ByteArray of at least 6), at conflict type t = 1 DATA, 2 NOTFOUND, 3 CONFLICT, 4 CONSTRAINT, 5 FOREIGN_KEY: 0 OMIT, 1 REPLACE (DATA and CONFLICT only), 2 ABORT. `flags`: bit0 NOSAVEPOINT, bit1 INVERT, bit2 IGNORENOOP, bit3 FKNOACTION. `limitsWords` as step's, `[2]` the timeout. `logArray` receives `{ type. operation (nil for FOREIGN_KEY). table }` per conflict while it has room. header (a WordArray of at least 6): `[0]` conflicts, `[1]` entries logged, `[2]` elapsed µs, `[3]` flags (bit0 log full, bit1 an entry could not be allocated, bit2 the deadline fired), `[4]` autocommit before, `[5]` after |

Text helpers:

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveUtf8Encode` | `primUtf8Encode: aString` | a new ByteArray of its UTF-8, or `-4` for a surrogate or a value above U+10FFFF |
| `primitiveUtf8Count` | `primUtf8Count: aByteArray from: a to: b` | the characters of `[a, b)` as the decoder counts them, so that a byte offset converts to a character index; `bad index` unless 0 <= a <= b <= size |

The image never gets a pointer, an oop kept across calls, or a statement moved behind its back: every state that the plugin keeps between calls is in the handle's slot.

**The image's blocks (Phase 2, the callback kit).** Functions, aggregates, window functions, collations, an authorizer and a progress block written in Smalltalk run through the callback kit (`plugins/CallbackKit`, `docs/CallbackKit.md`: its rules, the fetch-time rule, the two clocks and gate G-C's numbers; the engine's `slCallback.c`). The first registration on a connection makes it *call back* for good; then `primitivePrepare` and `primitiveStep` take one more argument, a `CallbackKitOperation` (or nil: today's call), and run SQLite on the operation's own C stack (4 MiB). When SQLite calls a block, the primitive answers the operation; the image evaluates the request in the caller's Process (`CallbackKitOperation>>run:`) and sends the same primitive again with the answer, which resumes SQLite where it asked. A connection that does not call back runs today's code whatever op it is given, and the 6-argument sends of today's `sqlite.st` keep working. The destinations of a step (values, header, wideProto) and of a prepare (info words) are those of the first send, kept in the op. With an op, a step's timeout excludes the time spent in the image while its time slice does not (header `[2]` is then the time spent in SQLite when the call has a timeout or a progress block, the only calls whose image time is measured; else it includes the blocks' time), and every callback saves and restores the connection's deadline, so the statements a block runs on the same connection have their own. While an op is live its statement and its connection are busy: release, reset, bind, a step of that statement and release-all fail with `inappropriate operation`, and the plugin refuses to unload; during the authorizer or the progress block the connection itself is refused (SQLite's rule). A block that cannot be asked (a call without an op, a changeset apply, a blob open, a session's attach or changeset on such a connection) makes a function fail, an aggregate's final NULL, a collation answer 0 and stop its statement, the authorizer deny (sqlite.st's `SQLiteAuth` then says that the authorizer could not be asked: remove it around the call), and the progress block is skipped. A collation asked by a session's changeset or a changeset apply, outside any op, undoes the call (`SQLITE_ABORT`, which sqlite.st explains too): the changeset is not given, the apply is rolled back to its savepoint and leaves no transaction open, and neither poisons an enclosing transaction, which still commits (with `SQLITE_CHANGESETAPPLY_NOSAVEPOINT` the apply's writes stay, so that transaction rolls back at its COMMIT). During an authorizer or a progress block, the blobs, sessions and backups of its connection are refused like its statements, and a statement's release or a blob's, session's or backup's close signals `SQLiteMisuse` and changes nothing. A collation whose block fails answers 0 from then on and the progress handler stops its statement at its next check; inside the sorter, where no check runs, after 262,144 zeros the plugin calls `sqlite3_interrupt`, which stops **every** running statement of the connection; a transaction in which such a collation wrote cannot commit (the commit hook turns its COMMIT into a ROLLBACK).

In the image the API is sqlite.st's group `Callbacks` (package `SQLite-Callbacks`, which needs the group `Callbacks` of `plugins/UtilsPlugin/vm-plugins-primitives.st`, the image's half of the kit): `SQLiteConnection>>createFunction:arguments:do:` (and `...flags: #(#deterministic #innocuous) do:`), `createAggregate:arguments:init:step:final:` (and `...inverse:value:final:` for window functions), `createCollation:do:`, `authorizer:`, `progressEvery:do:`, `removeFunction:arguments:`, `removeCollation:`; its `README.md` ("Blocks inside SQLite") is the guide. A connection with no block sends the 6-argument primitives as before; one with blocks runs each prepare and each batch as one operation, inside the connection's Mutex for the whole operation (so a block's statements on the same connection nest, and another process waits `busyTimeout`, then `SQLiteBusy` `#inUse`), keeps the accumulators of the aggregates with the statement's execution, maps the busy refusals to `SQLiteMisuse`, and at quit (`SQLiteRegistry closeAll`) aborts the operations of a connection whose process is stopped in a block before it closes it, so its WAL is checkpointed. On WebAssembly every registration signals `CallbackKitUnavailable` (lane 88's `callbacks` check).

| Primitive | Smalltalk | Answer |
|---|---|---|
| `primitiveCreateFunction` | `primCreateFunction: db name: name arguments: n flags: flags kind: kind tag: tag` | SQLite's code; `-4` (a surrogate in the name); 7. `kind` 0 scalar, 1 aggregate, 2 window; `n` -1 (any) .. 1000; `flags` bit0 deterministic, bit1 innocuous (else `SQLITE_DIRECTONLY`: views, triggers and the schema cannot call it); `tag` the image's registry index (>= 1), 0 removes the function. The plugin's `instr(X,Y)`, `replace(X,Y,Z)`, `trim`, `ltrim`, `rtrim(X,Y)` and `unhex(X,Y)` are refused (`bad argument`). Requests: a scalar's arguments; an aggregate's `{1 step, 2 final, 3 value or 4 inverse. the group id. the arguments}`, the group id an Integer >= 1 kept by SQLite for the group (0 for a group without rows); step and inverse answer nil |
| `primitiveCreateCollation` | `primCreateCollation: db name: name tag: tag` | SQLite's code; `-4`; 7. Requests `{a. b}` (Strings); answers an Integer whose sign is the order; `tag` 0 removes it |
| `primitiveSetAuthorizer` | `primSetAuthorizer: db tag: tag` | 0. Asked after the plugin's own authorizer for what it allows: `{action code. arg1. arg2. database. trigger or view}` (Strings or nil), answers 0 ok, 1 deny, 2 ignore (anything else denies); `tag` 0 removes it; the statements prepared before are authorized again at their next step |
| `primitiveSetProgress` | `primSetProgress: db period: ms tag: tag` | 0. Asked at most once per `ms` (1 .. 2^31 - 1) of SQLite time during an operation: `{microseconds of SQLite time in this call. progress callbacks}`; false stops the statement (SQLite's 9 `SQLITE_INTERRUPT`); `tag` 0 removes it |
| `primitiveCallbackClose` | `primCallbackClose: anOp` | the callback kit's: resumes a live op with aborts until SQLite returns, frees it (its answer, an Integer), or nil when it is not live; fails `#'inappropriate operation'` (nothing closed) while an op of the same connection started inside one of its blocks is live: the statements of a connection end innermost first (an outer statement aborted under a running inner one would keep both statements' writes) |
| `primitiveCallbackResume` | `primCallbackResume: anOp answer: anObject` | the callback kit's lighter resume (Phase 2 SPEC 4.6): anObject answers the pending request of anOp, a live op of `primitiveStep` or `primitivePrepare`, which goes on without the resend of its 7 arguments; answers anOp at the next request, else what that primitive answers at its end, and fails as it would (the kit's checks of a resend included); a fresh op or one of another plugin: `#'inappropriate operation'`. Accessor depth 2 |
| `primitiveCallbackInfo` | `primCallbackInfo` | the callback kit's: `{backend ('coroutine' or 'none'). live ops. 64. callbacks answered. ops aborted. {{'SQLite step' 4194304} {'SQLite prepare' 4194304}}. op layout version. switch}` |

## Hardening

Every connection is opened hardened, whatever the image asks:

- `SQLITE_DBCONFIG_DEFENSIVE` on (no `writable_schema` edits, no `journal_mode=OFF` either), `TRUSTED_SCHEMA` off;
- **ATTACH and `VACUUM INTO` are off by default**: the authorizer refuses every ATTACH of a file while the connection's ATTACH grant (`allowAttach:`, 0 at open) or its ATTACHED value is 0, and `ENABLE_ATTACH_CREATE` and `ENABLE_ATTACH_WRITE` are off. With SQLite's defaults, `ATTACH '<any path>'` creates a database file wherever the process may write and reads any SQLite file, and `VACUUM INTO '<path>'` writes one anywhere. Plain `VACUUM`, which attaches a temporary database, still works. **`connection allowAttach: n`** (1 to 10) opts in, per connection: n attached databases, created and written; `allowAttach: 0` refuses every new ATTACH of a file and `VACUUM INTO` again, but **a database attached under the grant stays attached, readable and writable, until `DETACH` or `close`/`reopen`** (SQLite checks its ATTACH switches only when it opens a file): `DETACH` them first to restore the hardening completely. `reopen` applies the grant again. A statement prepared while ATTACH was allowed is prepared again at its next step once `allowAttach: 0` or `limitAt: #attached put: 0` shuts it (the plugin sets its authorizer again, which expires the connection's statements; one that is running runs to its end), so an ATTACH prepared before is refused too. It is the **only** switch: the authorizer keys on the grant, not on the limit; the `#attached` limit never exceeds the grant (the plugin clamps it, `limitAt: #attached put:` above it signals `SQLiteArgumentError`, a lower value is kept through `limits:` and `reopen`), `SQLiteLimits` (so `limits:`, `SQLite defaultLimits:` and `SQLiteLimits strict`) holds no `#attached`, and `limits:` neither turns ATTACH on nor takes it back;
- the authorizer (C, at prepare time; no call into the image) denies `PRAGMA hard_heap_limit`, `soft_heap_limit`, `mmap_size`, `writable_schema`, `temp_store_directory`, `data_store_directory` and `busy_timeout` with a value (reading it is allowed) (`SQLiteAuth`, code 23): `hard_heap_limit` lowered the limit for the whole process, so that another connection's next insert failed (the heap limit is changed only by `SQLite heapLimit:`); `temp_store_directory` (and on Windows `data_store_directory`) set a directory of the whole process, where every other connection's temporary files (or relative paths) then went; `busy_timeout = 3000` replaced the plugin's busy handler by SQLite's, which slept 3 s inside the step, where no timeout could cut it;
- a `file:` URI (with `#uri`), at open and in ATTACH, may not choose a VFS outside the allowed list nor set `nolock=1`: both dropped the locks between two connections of one image, and the second COMMIT lost the first's update (`SQLiteArgumentError` at open, `SQLiteAuth` in ATTACH; an ATTACH of a non-literal name is refused on a URI connection); `immutable=1` is allowed ("no locks; the file must not change");
- the VFS: the default (`unix`, `win32`), `unix-dotfile` (`#dotfileLocks`: correct locks across processes of the node VM and native ones, but every lock is exclusive, so two readers exclude each other, there is no WAL, and a crash leaves a `<db>.lock` directory), `unix-excl`, `memdb`, and on Windows `win32-longpath`; never `unix-none`;
- every SQL limit that the image sets is clamped to the platform's cap (below);
- no extension loading, no memory-mapped I/O.

`SQLite openUntrusted:` adds sqlite.org's layers for files from elsewhere: read-only, `SQLiteLimits strict`, `PRAGMA cell_size_check=ON` and a `quick_check` before any use (anything but `ok` closes it and signals `SQLiteCorrupt`).
`SQLiteLimits strict` has sqlite.org's small limits (`LENGTH` and `SQL_LENGTH` 100,000, `COLUMN` 100, `EXPR_DEPTH` 10, `COMPOUND_SELECT` 3, `VDBE_OP` 25,000, `FUNCTION_ARG` 8, `LIKE_PATTERN_LENGTH` 50, `VARIABLE_NUMBER` 10, `TRIGGER_DEPTH` 10, `SCHEMA` 100, `PARSER_DEPTH` 100) and a timeout of 1 s: use it for untrusted SQL.

## Limits and memory

The plugin sets these limits at every open, and clamps any value that the image sets to the cap of its platform (`sqlite3_limit` can only lower SQLite's compile-time maxima):

| Limit | SQLite's default | Native cap | WebAssembly cap | Why |
|---|---|---|---|---|
| `LIKE_PATTERN_LENGTH` | 50,000 | **200** | **100** | LIKE and GLOB cost about value length x pattern length inside one VM opcode, which no timeout can cut (below); the cap also bounds their C stack |
| `EXPR_DEPTH` (bounds views and subqueries too) | 1000 | 1000 | 250 | 998 chained views need 800-850 KB of V8 stack; at 250 the deepest legal chain fails cleanly |
| `LENGTH` (one value) | 1,000,000,000 | 256 MiB | 32 MiB | single values (`printf`, `randomblob`, `zeroblob`, `group_concat`) reached 574-735 MiB and ran 0.5-0.9 s without a progress callback; the limit stops them at once with `SQLITE_TOOBIG`. SQLite raises a value below 30 to 30 |
| `SQL_LENGTH` | 1,000,000,000 | 16 MiB | 4 MiB | parse memory |
| `ATTACHED` | 10 | 10 | 10 | 0 at open (Hardening); only `allowAttach:` raises it, and the limit stays under its grant |
| `PARSER_DEPTH` | 2500 | 2500 | 2500 | its own limit index, so that `SQLiteLimits strict` can lower it to 100 |
| `TRIGGER_DEPTH` | 1000 | 400 | 200 | a chain of distinct triggers, or of `ON DELETE CASCADE` foreign keys, compiles one nested program per level in C: 916 triggers and 789 foreign keys overflowed V8's stack. It also bounds the frames of a recursive trigger (399 natively, 199 on WebAssembly) |
| `COLUMN` | 2000 | 600 | 300 | a chain of virtual generated columns (`g1 AS (g0 + 1)`, `g2 AS (g1 + 1)`, ...) codes every earlier column inside the next: 1,920 overflowed a 2 MiB thread and 854 V8's stack. The two caps are chosen together, since the chains nest in each other and in a view chain (below) |
| hard heap limit (process-wide) | none | 1 GiB | 64 MiB | the C heap of WebAssembly grows into the window of old space and never shrinks |

The other limits keep SQLite's defaults as their caps (`COMPOUND_SELECT` 500, `VDBE_OP` 250,000,000, `FUNCTION_ARG` 1000, `VARIABLE_NUMBER` 32766, `SCHEMA` 10,000,000, `TRIGGER_STEPS` 65,000).
`COMPOUND_SELECT` is at least 1: SQLite reads 0 there, and only there, as "no limit" (a UNION of 70,000 terms then overflowed a 2 MiB thread), so the plugin sets 1 when the image asks for 0.
The parser's own stack stops `(1+(1+...))` at 831 levels and `((...(1)...))` at 2,493, natively and on WebAssembly.
There is no opt-in to longer LIKE or GLOB patterns: a longer pattern fails with `SQLiteError` 1 ("LIKE or GLOB pattern too complex").
SQLite's LIKE prefix optimisation stays (an index on the column serves `LIKE 'abc%'`).

The deep SQL that the caps allow fits the stacks, for the shapes the C tests know: they run 37 deep shapes (LIKE and GLOB at and above the cap, a view chain at the depth limit and above it, the parser's depths, JSON 1000 levels deep, compound SELECTs of 500 terms, CTE chains and subquery nesting of 250, 1000 and 4000, `abs()` nested, a recursive trigger at `TRIGGER_DEPTH` and above it, chains of triggers, of foreign-key actions and of generated columns at their caps and above them, and the three nested: a trigger chain at the cap whose last trigger reads the generated-column chain at the cap through the view chain at the depth limit, FTS5 parentheses) natively on a 2 MiB thread stack (macOS's `--worker` and MinGW's default; the deepest took 1.56 MB, the three nested) and on WebAssembly under `node --liftoff-only --stack-size=900` (the browsers' worker model; the three nested also fit in 650 KB, which leaves 250 KB to the VM's frames): each answers or fails with an error, and a control at SQLite's own defaults overflows (a signal natively, a RangeError in node).
SQLite has no stack guard of its own, so a recursion that none of these limits bounds, or a nesting of several that the tests do not try, could still overflow; the shapes above are those that the reviews found.
The WebAssembly VMs' 8 MB shadow stack is linked first, so an overflow traps and never corrupts data.

Memory:

- `SQLITE_DEFAULT_MEMSTATUS=1` and `sqlite3_hard_heap_limit64` set at load to the cap: **1 GiB natively, 64 MiB on WebAssembly**, shared by every connection of the process. Over it SQLite answers `SQLITE_NOMEM` (`SQLiteNoMemory`), not an abort. `SQLite heapLimit:` may lower it, never above the cap; SQL may not change it (the authorizer). The soft limit (advisory: page caches stop growing and sorts spill earlier near it) always equals the hard limit: `sqlite3_hard_heap_limit64` lowers it and never raises it, so the plugin sets both, else a limit lowered and then restored left every page cache small for the rest of the process.
- The plugin's own buffers (UTF-8 copies of SQL, names and paths, deserialize copies, the values of one row and, for a row of more than 64 columns, the glue's array of its objects) come from SQLite's allocator and count against the same limit; when one of a step is refused, the step answers 7 (`SQLiteNoMemory`) with the statement reset, never a failure of the primitive, which the VM would read as a full object memory.
- One row's payload is bounded by the hard heap limit, not by `LENGTH x COLUMN`: SQLite copies each result column. Its objects can take up to 4 times that payload, since TEXT with a code point above U+00FF, or with invalid UTF-8, becomes a WideString of 4 bytes per character (U+FFFD for each invalid byte): so one row can demand about 4 GiB of object memory natively and 256 MiB on WebAssembly. The byte cap of a batch counts what the glue builds (characters, or 4 bytes per character of a WideString), not the UTF-8 bytes.
- `temp_store` stays FILE: natively a sort of 10 M rows peaked at 4.9 MiB of SQLite heap (383.5 MiB with `temp_store=MEMORY`); on the web VM spill files go to MEMFS `/tmp`, the worker's JavaScript heap, not the wasm heap.
- On WebAssembly a connection takes about 58 KB (the 1,120th `:memory:` open in one process answers 7); each connection's page cache takes up to 2 MB by default (`PRAGMA cache_size` lowers it); `SQLite memory` databases hold at most about 60 MiB, **about 30 MiB if they must be serialized** (the copy needs the room twice: a 35.9 MiB one could not be), and a deserialized database cannot grow past about 32 MiB. Export and import through files instead: `exportBytes` (a backup into a temporary file, read and deleted) and `SQLite fromBytes:` (a temporary file, deleted at close), in `/tmp` on WebAssembly and `FileReference newTempFilePrefix:suffix:` natively; lane 88 moves a database of 40 MiB both ways.
- `primStatistics` gives `sqlite3_memory_used` and its high-water mark; `primConnectionInfo:` the page cache of a connection.

## Blocking, time slices and timeouts

A statement steps on the VM thread: while SQLite runs one step, nothing else of the image runs, natively and on WebAssembly.
A single step can be long: an aggregate over 10 M rows took 0.84 s, the first row of a GROUP BY 2.77 s and of an ORDER BY 3.21 s, `CREATE INDEX` 6.80 s and `count(DISTINCT)` 40.4 s natively (about 11 ns per VM opcode natively, 19-20 ns on WebAssembly).
Between steps the image runs: rows come back in batches, so a long scan returns to the image often.

Two settings, passed in each call:

- **the time slice** (`timeSlice:`, by default **50 ms natively, 20 ms on WebAssembly**; 0 none) ends a batch **between rows**, never inside a step and never interrupting: the cursor stays resumable, and yields to the other processes after a batch that the slice ended. A batch also ends at `rowsPerBatch` rows (256 by default, at most 4096) and at the byte cap (1 MiB). A cursor whose first pull is `nextBatch` (as lazy sequences read it), and `valueOf:`, start smaller: the first call fetches `firstBatchRows` rows (16 by default, 1 to 4096), each later call twice as many, up to `rowsPerBatch` (16, 32, 64, 128, then 256), so that reading only the first rows (a lazy `take: 10`, or `valueOf:` of a query with many rows) does not pay for a whole batch: 0.066 to 0.013 ms natively, 0.32 to 0.15 ms on WebAssembly. A cursor first read by `next`, `atEnd` or `do:`, `rowsOf:` and `execute:` keep full batches from the first call.
- **the timeout** (`timeout:` on a connection, its statements inheriting it, or on `SQLiteLimits`; **nil by default: no timeout anywhere**, native, node or web, as plain SQLite): the time that one execution of a statement may spend in SQLite, from its first fetch after a reset to its end, summed over its calls (the time the image spends between batches does not count). The image passes the time that remains in each call; a progress handler, called every 1000 VM opcodes (one check every 11 µs natively, 17 µs on WebAssembly), reads the clock only while a deadline is armed and, past it, makes SQLite stop with `SQLITE_INTERRUPT`, which the plugin reports as TIMEOUT only when its own deadline fired. `SQLiteTimeout` is signalled; a budget used up between two batches signals it without a call.

So **a call lasts at most the slice plus one step** of SQLite, and a step lasts at most the timeout (if one is set) plus the longest single opcode, which no progress callback interrupts.

Without a timeout nothing bounds a step: **on the web VM a long step blocks the worker**, and a Stop pressed during it arms the page's watchdog, which replaces the worker when the step does not end within about 3 s and loses every change that was not saved (a long step without a Stop only blocks the page until it ends), so set a timeout there (for example `connection timeout: 2 seconds`) for long or untrusted queries; **natively a runaway statement** (a typo such as `WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM c) SELECT count(*) FROM c`) **blocks the image until it ends or the process is killed**.
The tests, lane 88, the CI probe and the batteries smoke set their own timeouts (10 s for every connection of the tests, every statement of the probe and the smoke's query; at most 60 s in lane 88's own steps), so nothing in CI or the batteries runs unbounded.

What stops a running statement, per platform: only a timeout that the image set; the plugin installs **no signal handler** (no `SIGUSR2` or the like) and calls `sqlite3_interrupt` only for a failed collation inside the sorter (the image's blocks, above); the interrupt key (Cmd-. or Alt-.) works between batches only, when the image runs; on the web VM the page's Stop is a message handled between slices, and 3 s after an unanswered Stop the page replaces the worker.

Measured on 2026-12-03 (the `engine` and `engine-wasm` lanes of the C tests, `enginetest --measure`, on the machine of the benchmarks; WebAssembly first, native in brackets; the first run, then the final run of the day where they differ):

- the slice: `SELECT x, r FROM t ORDER BY r` over a file table of 1,000,000 rows, 256 rows a call: the first call takes 414 to 415 ms [271 to 290 ms] because it runs the whole sort, and every later call at most 2.0 to 2.2 ms [2.0 to 2.1 ms] over 3,908 calls, so the slice never had to end a batch; lane 88 allows any later call 200 ms (max(200 ms, 1.5 x 2.0 ms), the threshold written on 2026-12-03);
- the overshoot of a timeout: `count(DISTINCT r)` over that table (3.1 to 5.4 s [1.7 to 2.2 s] uncut) cut at 20, 50, 100 and 200 ms overshot by at most 0.5 ms [0.6 ms]; the ORDER BY's sorter, whose sort and merge are long opcodes, by up to 17.8 ms [14.9 ms] over the runs of the day; an endless recursive CTE cut at 30 ms, by 13 to 15 µs [4 to 9 µs] at the median;
- the cost of the progress handler: +0.1 to +0.3 % [+0.0 to +0.2 %] without a deadline, +1.5 % [+0.3 to +0.5 %] with one armed.

Long single opcodes, bounded by other means than the deadline:

- the sorter's sort and merge: about 84 ms at 1 M rows and 724-824 ms at 10 M rows natively;
- huge single values: bounded by `LENGTH` (`SQLITE_TOOBIG` at once);
- `instr(X, Y)` and `replace(X, Y, Z)`: SQLite's built-ins compare the pattern at every position, so one call took over 70 s (X = 2,000,000 `a`, Y = 1,000,000 `a` then `b`, legal under the caps) in one opcode; the plugin replaces them, on every connection, with linear-time ones (the Two-Way algorithm; SQLite's answers, character positions for TEXT and bytes for BLOBs, compared with SQLite's own on 80,000 random calls by the C tests; deterministic and innocuous, so usable in indexes, views and triggers);
- `unhex(X, Y)` and `trim(X, Y)`, `ltrim(X, Y)`, `rtrim(X, Y)`: SQLite's built-ins check every character of X against every character of the set Y, so one call took 117.8 s (`ltrim` of 200,000 `a` with a set of 200,000 `b` then `a`) and `unhex` 8 s from about 120 characters of SQL under `SQLiteLimits strict`, in one opcode; the plugin replaces the two-argument forms, on every connection, with ones in O((|X| + |Y|) log |Y|) time (an O(|Y| log |Y|) sort of the set Y, then O(log |Y|) per character of X: a table of the one-byte characters of Y and a sorted array of the longer ones; SQLite's answers, its splitting of Y into characters, byte comparisons for `trim` and decoded characters for `unhex`, the first character of Y that matches winning, `SQLITE_TOOBIG` at the same lengths, compared with SQLite's own on 103,000 random calls by the C tests, X up to 4,000 bytes; the reviewer's inputs now take under 5 ms natively, building them included (the C tests' time cases, two runs of 2026-12-03: at most 4.2 ms with gcc and 3.5 ms with clang; 10.3 ms with ASan, 4.6 ms on WebAssembly); deterministic and innocuous); the one-argument forms were already linear and stay SQLite's;
- **LIKE and GLOB stay SQLite's**, and their time is **not interruptible**: it grows as the value's length times the pattern's, about 2.2 ns per value character per pattern character. At the caps, the slowest patterns measured took 44 ms over 100,000 characters and 437 ms over 1,000,000 natively (cap 200; 2.2 ns per value character per pattern character with clang, 1.9 with gcc), and 25 ms and 225 ms on WebAssembly (cap 100), GLOB the same; a value at the `LENGTH` cap (256 MiB natively, 32 MiB on WebAssembly) would take, by the same rate, about 2 minutes natively and 7 s on WebAssembly in one step. Bound them with `LENGTH` (`SQLiteLimits strict`: 100,000 characters and patterns of 50, well under 10 ms) for untrusted SQL or data; a longer pattern than the cap fails at once.

Operations with no deadline at all, since they run no SQL: a backup step (sqlite.st steps 100 pages at a time, the plugin allows at most 1024: at most 64 MiB per call at 64 KiB pages), and `serialize` and `deserialize` (copies, bounded by the database's size).
`PRAGMA integrity_check` and `quick_check` are cut by the timeout like any statement (their B-tree walk calls the progress handler); `integrity_check(N)` bounds the errors reported, not the work, which is in proportion to the file (about 1 s for 700 MB natively).
Sorts, aggregates and index builds cannot be sliced, only cut by the timeout.

A cut statement fails, it does not resume: it restarts from its first row at its next execution.
A cut **write** inside an explicit transaction rolls back the **whole** transaction, earlier statements included (`transactionRolledBack` true, and `transaction:` then signals `SQLiteTransactionLost` for its later statements); a cut SELECT inside a transaction leaves it open; a cut `CREATE INDEX` leaves nothing; a cut changeset apply leaves nothing of itself (inside a transaction, its savepoint is undone, or the whole transaction when the cut lands in one of its writes: `transactionRolledBack` says which).

## Busy databases and processes

The plugin never sleeps inside SQLite (`sqlite3_busy_timeout`, which the authorizer refuses to SQL as `PRAGMA busy_timeout = n`, would block the VM, and in one image the holder of the lock is a Smalltalk process that cannot run meanwhile; on WebAssembly it would block the worker): its busy handler answers at once, and `SQLITE_BUSY` reaches the image, which retries with a `Delay` of a time slice, the other processes running meanwhile, until `busyTimeout` (5 s by default) has passed, then signals `SQLiteBusy`. `SQLITE_LOCKED` is never retried: with no shared cache it comes from another statement of the same connection (`DROP TABLE` inside `query:do:`), which cannot advance while the caller waits, so `SQLiteLocked` comes at once.
**Only a retry that can succeed is made**:

- never for `SQLITE_BUSY_SNAPSHOT` (517, a write on a stale WAL snapshot), and never when the header says that rows of this execution were delivered before the BUSY (a retried `INSERT ... RETURNING` delivered its rows twice);
- from a step or an apply, only when the connection was in autocommit before the call (SQLite released its locks), or its transaction holds no lock **after the BUSY** (`sqlite3_txn_state` NONE: nothing read or written yet, such as the first read of `transaction:` while another connection commits; SQLite gives back a lock that the busy statement failed to complete, so for a statement on one schema this is the state before the call), or the statement is `BEGIN IMMEDIATE`, `BEGIN EXCLUSIVE`, `COMMIT`, `END` or `RELEASE`. Two first statements of a deferred transaction hold a lock after their BUSY although the state was NONE before the call, and are **not** retried (`SQLiteBusy` with `mustRollback` at once): **an `apply:` busy on its write** (the changeset apply reads the tables before it writes, and that read lock stays held inside the outer transaction: in DELETE mode, retrying it while the other connection's COMMIT waits for that lock would deadlock), and **a statement that locked one schema and then was busy on another** (an attached database). Use `immediateTransaction:` around an `apply:` that runs in a transaction, which takes the write lock first (and its BEGIN is retried); in autocommit an `apply:` is retried;
- from a prepare (a schema read) and a backup step, always;
- otherwise (a statement inside a deferred transaction that has read or written: `sqlite3_txn_state` READ or WRITE) `SQLiteBusy` comes at once with `mustRollback` true: `transaction:` rolls back, which releases its read lock, so that the other side's COMMIT can succeed. Two deferred transactions that both read and then write would otherwise wait for each other forever; **`immediateTransaction:` is the form for a read-modify-write**.
- A statement that has result columns and writes (`... RETURNING`) runs to its end at its first fetch, inside `immediateTransaction:` in autocommit, its rows kept by the cursor.

A transaction belongs to the connection, not to a process.
So every batch fetch, every call whose answer is read from the connection afterwards (a failure and its message), `close`, `reopen` and the whole of a `transaction:` block run inside the connection's `Mutex` (`connection critical:`); a cursor holds it for one batch only, so another process may use the connection between batches (its `DELETE` truncates a running iteration, its `COMMIT` succeeds under an open read cursor).
**No wait for that Mutex is unbounded**: after `busyTimeout`, `SQLiteBusy` with the reason `#inUse` ("the connection is in use by another process ..., for example one stopped in a debugger inside transaction:"), since a process stopped in a debugger inside `transaction:` owns the Mutex, and a Playground line or an inspector on a row would otherwise block the UI.
A block of `transaction:` that forks a process using the same connection and waits for it gets the same error in that process.
`backupTo:` holds both connections' Mutexes for the whole copy, taken in the order of their handles, so the image's other processes wait instead of reaching the destination's refusal (`-7`).
A cursor left open keeps its statement mid-step, and so the connection's read lock (SHARED in rollback mode): another connection's COMMIT then answers BUSY until the cursor is closed or collected; the block forms close their cursors in an `ensure:`.
Each batch gets a new Array, and rows are built before any user block runs, so cursors of several processes never share a buffer; two cursors of equal SQL get different statements.

## Platform behaviour

- **Two copies of SQLite in one process** (this plugin and a system `libsqlite3` through Pharo-SQLite3, or a macOS framework): POSIX locks are per process and per file, so one copy closing a descriptor drops the other's locks. The same holds when the image reads the database file itself (`FileReference` streams): a holder's COMMIT then failed with `SQLITE_IOERR` and another process's committed row was lost. Use `backupTo:` or `VACUUM INTO` (after `allowAttach:`), never a file copy, while a connection has the file open. Windows locks with `LockFileEx`, mandatory, and is not affected.
- **Web VM**: databases are files of MEMFS, kept with the image's directory in the browser's storage at an image save, so **a COMMIT is durable only at the next image save**; a reload or a crash loses what came after the last save; at most 256 MiB and 50,000 files are kept, and a database beyond what remains **reverts silently to its version of the save before** at the next reload, with only the save's notice. Keep the default rollback journal (DELETE), never `journal_mode=MEMORY` or `OFF` for files under `/pharo`: a save in the middle of a transaction then keeps a hot journal, which the next open rolls back, instead of a torn file. Two tabs that save the same image: the last save wins. Export with `exportBytes` and a download; import with `SQLite fromBytes:`. `SQLite persistence` answers `#onImageSave`.
- **Node VM**: files of the host (NODERAWFS), with **no fsync** (Emscripten's `fsync` does nothing: a COMMIT does not survive a power loss) and **no locks between processes** (`fcntl` locks do nothing): one node process per database file, or `SQLite open: path options: #(#dotfileLocks)`, which locks correctly against node and native processes. `SQLite persistence` answers `#noFsync`. Temporary files go to `SQLITE_TMPDIR`, `TMPDIR` or `/tmp` of the host.
- **Native**: `#durable`; the default journal; WAL works between processes and connections of one process (`PRAGMA journal_mode=WAL`), not on network file systems (it needs shared memory), and SQLite advises against its locking over NFS or SMB.
- **macOS**: SQLite's locking styles per volume (`SQLITE_ENABLE_LOCKING_STYLE`, on for macOS); `F_FULLFSYNC` only with `PRAGMA fullfsync=ON`.
- **Windows**: paths of any length through `\\?\` and `win32-longpath` (a path of 252 to 259 characters with the default VFS opened, read, then failed at its first write: the journal's name is longer); no `#dotfileLocks` (`SQLiteArgumentError`).
- **Image restart**: every connection of the previous session is closed (`SQLiteClosed` `#restart`); `reopen` opens a file database again. A `:memory:` database does not survive: `serialize` it before the save and `SQLite deserialize:` it after, if it must.

## Sessions and changesets

A `SQLiteSession` (`newSession`, `newSessionOn:`; `trackChangesDuring: aBlock` attaches every table, runs the block and answers its changeset) records what its connection changes in the tables it is attached to (a table needs a PRIMARY KEY) and answers a `SQLiteChangeset`, or the smaller patchset, which cannot be inverted.
A changeset is a value (`bytes`): `changes` decodes it into `SQLiteChange` objects (table, operation, indirect, old and new values; an UPDATE's unchanged columns are absent, told apart from NULL), `inverted` undoes it, `,` combines two, `applyTo:` applies it.
An apply runs in C, with a C conflict policy (`SQLiteConflictPolicy`: `onData:`, `onNotFound:`, `onConflict:`, `onConstraint:`, `onForeignKey:` with `#omit`, `#replace` (data and conflict only, else `SQLiteArgumentError` before the call) or `#abort`, the default; `tables:`, `ignoreNoop:`, `noSavepoint:`, `fkNoAction:`); no Smalltalk runs inside it, and its conflicts are logged (`log`, at most `logSize`).
The connection's timeout bounds an apply: 200,000 inserts (4,888,903 bytes) applied in 136 ms natively and 234 ms on WebAssembly, and cut at 5 ms they left 0 rows.

**Changesets from untrusted sources are an attack surface**: the session extension carried CVE-2026-119379, a heap overflow in `sqlite3changeset_apply` fixed in 3.54.0. Apply them with a timeout; the C tests run SQLite's own `sessionfuzz` corpus (339 changesets) natively and on WebAssembly, and a libFuzzer target feeds random changesets to apply, decode, invert and combine.

## Tests

`sh plugins/SQLitePlugin/tests/run-c-tests.sh --sqlite <sqlite-amalgamation-3540100.zip or tree> [--sqlite-src <sqlite-src-3540100.zip>] [--vm-build DIR] [--emsdk DIR] [--mingw-headers DIR] [--build DIR] [--only LIST] [--fuzz-seconds N] [--glue-rounds N]` compiles `sqlite3.c` in every lane with exactly the options and flags of `cmake/sqlite.cmake` (read from the file), never with a build system of the archives, and the plugin's files with `-Wall -Wextra -pedantic -Werror` (`-Wshorten-64-to-32` with clang, `-Wconversion` with gcc); it writes only under `--build`, exits 1 on a failure and 2 on a usage error.
Its static rules come first: the glue's proxy calls in an allowed list (R1), `sqlite3.h` included by `slPrivate.h` only (R2), no VM header in the engine (R3), forbidden names (`sqlite3_column_text16`, `SQLITE_STATIC`, `sqlite3_busy_timeout`, `sqlite3_interrupt`, `abort`, ...; R4), primitives = rows of the exports table = accessor depths (34 each, R5), the option list of `cmake/sqlite.cmake` with the always and never lists (R6), one `.c` in `src/common` (R7), the variadic configuration calls only in `slEngine.c` through typed wrappers (R10: a variadic `int` where SQLite reads a pointer trapped in wasm64), no free of a buffer that SQLite owns (R13), and the SHA256 of every SQLite source the lanes compile or read (V).
Its lanes:

| Lane | What |
|---|---|
| `engine`, `engine-gcc`, `engine-uchar`, `engine-asan` | `tests/enginetest.c` against the engine and `sqlite3.c`: clang `-O2` (with `--measure`), gcc with `-Wconversion`, `-funsigned-char` (AArch64's char), ASan and UBSan with leak detection: open and hardening, URIs, pragmas, handles and the close cascade, prepare and scripts, binds, every row of the value table, batches (the sink refusing the n-th allocation for every n: no row lost or delivered twice), time slices and timeouts, busy and WAL, memory limits, backups, blobs, images, sessions, the extensions, files in every journal mode, the text helpers, and the cases of the reviews |
| `engine-wasm` | the same in emcc `-m64`, linked `-sMEMORY64=2` as the shipped VMs, `sqlite3.c` at `-Os`, run twice under node: NODERAWFS (the node VM) and MEMFS (the web VM); the digests of the answers equal the native lanes' |
| `stack-native`, `stack-wasm` | `tests/stacktest.c`: the 37 deep shapes at the caps, on a 2 MiB thread natively and under `node --liftoff-only --stack-size=900`, and a control that must overflow |
| `fuzzcheck` | (`--sqlite-src`) SQLite's `test/fuzzcheck.c` over `fuzzdata1.db` .. `fuzzdata8.db` (46,391 cases and their query invariants), built with upstream's options and with the plugin's, natively and on WebAssembly: 0 errors each |
| `sessionfuzz` | (`--sqlite-src`) SQLite's `test/sessionfuzz.c` over its 339 changesets, natively and on WebAssembly: 0 crashes |
| `speedtest1` | (`--sqlite-src`) SQLite's `test/speedtest1.c` `--testset main,cte,rtree/20,orm,fp,json,star,app --verify`, natively and on WebAssembly: equal verification hashes; the times are printed, never compared |
| `glue` | `tests/gluetest.c` with `fakevm.c` (ASan), the glue as a shared module and as a builtin one, against the VM headers of `--vm-build`: every primitive's checks in contract order, R8, R9, R11 (the fake VM asserts it on every return), R12 (every failing call is run again and must answer the same), exact classes, immutable destinations, allocators refusing every n-th object, both float paths, forwarders, then random calls |
| `symbols` | a shared `libSQLitePlugin` built as CMake builds it exports exactly the 84 names, nothing of SQLite or the engine, imports no `sqlite3` name and no `pthread_` name but the callback kit's `pthread_self` and `pthread_equal`, and needs at most glibc 2.38 |
| `fuzz` | `tests/fuzz_engine.c`, libFuzzer with ASan and UBSan: random SQL from a small grammar and random bytes, random binds, limits, text modes, batch sizes, slices and forced allocation failures, random changesets |
| `cross-win` | compile only, `clang --target=x86_64-w64-mingw32` and `aarch64-w64-mingw32` with MSYS2's headers: `sqlite3.c`, the engine, the glue after `windowsNames.h`; no `.drectve` export in any object |

The run of 2026-12-03 with `--sqlite-src`, `--emsdk`, `--mingw-headers` and `--vm-build` (Linux x86_64, clang 18, gcc, Emscripten 6.0.10) passed every lane in 329 s (the rerun after the decisions of 2026-12-03, fast `unhex`/`trim`, exact classes, the ATTACH grant, and after their verification: prepared statements expired when ATTACH is shut):

- the static rules R1 to R7, R10, R13 and V;
- `engine` 1,306,976 checks, `engine-gcc`, `engine-uchar` and `engine-asan` 1,306,969 each, `engine-wasm` 1,306,817 (NODERAWFS) and 1,306,810 (MEMFS), 0 failures (103,000 calls of `unhex`/`trim`/`ltrim`/`rtrim` equal to SQLite's in each), the digests of the answers equal in every lane;
- `stack-native` and `stack-wasm`: 37 cases each, 0 failures (the deepest native case 1,561,248 bytes of 2 MiB, the three nested chains); both controls overflowed (signal 11; RangeError);
- `fuzzcheck`: 0 errors out of 46,391 tests in each of its four builds (native and WebAssembly, upstream's options and the plugin's, 8 to 18 s each);
- `sessionfuzz`: 339 cases, 0 crashes, natively and on WebAssembly;
- `speedtest1`: the same verification hash natively and on WebAssembly (14.4 s and 41.4 s);
- `glue`: `gluetest` 224,533 checks (shared) and 224,606 (builtin), 0 failures, each with 100,000 random calls;
- `symbols`: exactly the 86 names (84 before the kit's resume), no SQLite import, no pthread import but the kit's two, GLIBC_2.38, for the plugin of the test and the one of the VM build;
- `fuzz`: 47,404 runs in 61 s, clean;
- `cross-win`: x86_64 and aarch64, `sqlite3.c`, the engine and the glue, 0 warnings, the DLL glue's object exporting exactly the 84 names.

The Smalltalk tests, `SQLite-Tests`: 198 tests in 19 classes (`SQLiteOpenTest`, `SQLiteValuesTest`, `SQLiteStatementTest`, `SQLiteCursorTest`, `SQLiteTransactionTest`, `SQLiteTimeoutTest`, `SQLiteBusyTest`, `SQLiteConcurrencyTest`, `SQLiteLifecycleTest`, `SQLitePersistenceTest`, `SQLiteBackupTest`, `SQLiteBlobTest`, `SQLiteSerializeTest`, `SQLiteSessionTest`, `SQLiteExtensionsTest`, `SQLiteChecklistTest` (the behaviours that Pharo-SQLite3's tests check, rewritten for this API), `SQLitePrimitiveContractTest`, `SQLitePackageTest`, `SQLiteUnavailableTest`).
Every connection of the tests has a timeout of 10 s and a busy timeout of 1 s, and every wait and retry loop has a deadline: the test watchdog of Pharo cannot stop a test while the VM is inside a primitive.
`SQLitePackageTest` checks that no method of an `SQLite*` package sends one of the 17 selectors whose literals the regex override tests of vm-plugins-primitives.st harvest as patterns, so that SQL, LIKE and GLOB literals never reach Rx.
`sh plugins/SQLitePlugin/tests/run-st-tests.sh <vm-dir> <image>` loads `Core Tests` into a copy of the image and runs them, with `SQLITE_EXPECT_PLUGIN=yes|no` (yes by default when `<vm-dir>` or its `lib/` has the plugin, so that a run where everything skipped cannot pass), and leaves a JUnit file.
On 2026-12-03, with the native VM of this branch, on copies of Pharo 12, 13, 14 and 15 images: 198 run and 198 passed on each (about 10 s); with a VM without the plugin (`SQLITE_EXPECT_PLUGIN=no`), 18 passed and 180 skipped ("SQLitePlugin not available") on each.

Lane 88 of `make wasm-check` runs the probe, the load, `SQLite-Tests`, the 40 MiB export and import, the deep shapes, the slice and timeout checks in the node VM and the tests again in pharo-web (docs/WebAssembly.md): on 2026-12-03 its 9 checks passed in 21 s (189 tests run and 2 skipped, in node and in pharo-web; the 40 MiB database exported in 219 ms and imported in 23 ms in node; 37 deep shapes; the slice's slowest later call 3 ms against the threshold of 200 ms; `count(DISTINCT)` cut after 102 ms by a timeout of 100 ms), after a `make wasm-check` of 21 min whose other 37 lanes passed (83-bloc skipped: no Bloc image); rerun alone after the decisions of the same day (an incremental `make wasm`), 9 checks in 23 s, 193 tests run and 2 skipped in each VM, `count(DISTINCT)` cut after 101 ms; again after their verification, 9 checks in 23 s, 196 tests run and 2 skipped in each VM, `count(DISTINCT)` cut after 102 ms. On 2026-12-07, on the integrated Phase 2 VM with sqlite.st ca8ce4f (the batched cursors and the callbacks), 10 checks in 45 s (the `callbacks` check added): 213 tests run and 2 skipped in each VM, the six registrations refused, `count(DISTINCT)` cut after 103 ms.

## Benchmarks

`SQLiteBenchmark run` (package `SQLite-Benchmarks`, group `Benchmarks`, not loaded by default) prints a table.
On 2026-12-03, Pharo 15, Linux x86_64, Intel Xeon Gold 6238R at 2.20 GHz, SQLite 3.54.1 (`-O2` natively, `-Os` in wasm):

| | native VM | node VM (WebAssembly) |
|---|---|---|
| read 200,000 rows of 6 columns (small and 62-bit integers, a REAL, ASCII and Greek text, 16-byte blobs or NULL), one row per call | 1,470 ns per row | 6,740 ns |
| the same in batches of 16 | 547 ns | 1,570 ns |
| the same in batches of 256 (the default) | 480 ns | 1,140 ns |
| the same in batches of 4096 | 489 ns | 1,140 ns |
| 100,000 inserts of 3 columns in one transaction, one reused statement | 2.2 µs per row | 8.7 µs |
| 100,000 primary key lookups through `valueOf:with:` (the statement cache) | 11.2 µs per lookup | 38.1 µs |
| an FTS5 query (`alpha AND beta NOT gamma`) over 20,000 documents of 12 words | 1.0 ms per query | 2.15 ms |

Most of the time per row is the image's (building the rows, the calls); the plugin answers a whole batch in one call.
With blocks (gate G-C, `docs/CallbackKit.md`), a Smalltalk function costs 377 ns per row over the same expression in C, a collation of 100,000 rows 763 ms (1.55 million comparisons), natively on Cog; a connection without blocks pays nothing measurable (within about 2 % over several link layouts).
`primitiveStep` is a batch primitive of the contract of `docs/BatchedCursors.md`, and `SQLiteCursor>>#nextBatch` is the batch source through which lazy.st reads a query (`db lazyQuery: ...`).
256 rows per batch stays the default on WebAssembly too: 4096 is not faster. The first batches of a cursor first read by `nextBatch` grow from 16 rows (`firstBatchRows`): a full scan read so costs the same as in full batches (0.985x to 1.003x), a scan of 100 rows read to its end by `nextBatch` 7 to 8 % more (3 calls instead of 1).

## Licences

SQLite is in the public domain: no notice is required, and neither archive has a licence file. For consistency with the other plugins, `plugins/SQLitePlugin/LICENSE.sqlite-plugin` gives SQLite's `SQLITE_SOURCE_ID` of the pin, the URL of sqlite.org's copyright page, the blessing of `sqlite3.h`, and the plugin's licence; it is installed next to the plugin natively and is SQLite's notice in `THIRD-PARTY-NOTICES.txt` on WebAssembly (1,159 bytes with its item).
The plugin's glue and engine are under the MIT License of the VM; sqlite.st is under the MIT License.

## Limitations

- The image's blocks are functions, aggregates, window functions, collations, an authorizer and a progress block, natively only (WebAssembly and shadow-stack hosts have no callback-kit backend: sqlite.st's registrations signal `CallbackKitUnavailable`, the plugin's operations fail with `unsupported operation`, and a `reopen` there of a connection that has blocks signals `CallbackKitUnavailable` and leaves it closed, so that an authorizer is never dropped silently); no hooks (update, commit, WAL) or virtual tables written in Smalltalk, no FTS5 tokenizers or auxiliary functions, no R*Tree geometry callbacks, no Smalltalk conflict handlers for changesets (the C policy replaces them). The plugin's own C authorizer and its `instr`, `replace`, `unhex`, `trim`, `ltrim` and `rtrim` are internal.
- Not in version 1: a Glorp driver, a compatibility package with Pharo-SQLite3, the streaming changeset functions and changeset iterators, `sqlite3_interrupt` from the image, extension loading, the UTF-16 API, column metadata, GEOPOLY, FTS3/4, DBSTAT, STAT4, an OPFS file system on the web, a worker thread.
- No default timeout (above): a long step blocks the image, and on the web VM a Stop pressed during a step that does not end within about 3 s loses the unsaved state.
- LIKE and GLOB are not interruptible: their time is the value's length times the pattern's, up to the caps (above).
- On WebAssembly the C heap is 64 MiB for all of SQLite (about 30 MiB for a database that must be serialized), and a database of the web VM is durable only at an image save.
- `SQLiteCursor` holds the connection's read lock until it is closed or collected; a statement in `#strict` text mode cannot be resumed after a UTF-8 error.
- SQLite ends a `--` comment at a line feed only: SQL in a method whose source ends its lines with CR is best commented with `/* ... */`.

## What only CI or the user can verify

- macOS x86_64 and arm64: the compile (`sqlite3.c` under `-std=c99`, the glue and the engine, `slClock.c` included, under `-std=gnu99`, unlike the C tests, which compile the engine with `-std=c99`), link and load of the plugin, file I/O, the locking styles per volume and `F_FULLFSYNC`; the CI step's `nm -gU` checks on a real dylib.
- Windows x86_64 and arm64: the link and load of the DLL and its name (`SQLitePlugin.dll` or `libSQLitePlugin.dll`), file I/O and `LockFileEx` with antivirus and indexers, sharing modes, paths over 260 characters through `win32-longpath` and `\\?\`, and the DLL's export and import tables (only the objects are compiled here, by `cross-win`, and the CI step's grep was run on fixtures).
- Linux aarch64; the glibc floor on the release runner and the glibc check on ubuntu-24.04-arm.
- The browsers' worker stacks (Chrome, Firefox, Safari): the WebAssembly caps assume about 1 MB, as `node --liftoff-only --stack-size=900` models.
- An image save in a browser during a write transaction or in WAL mode (a Playwright check; Chromium's system libraries are missing on the machine of these tests).
- Lane 88's timings on GitHub's runners.
- The batteries job and the WebAssembly job's checkout of the submodule: both need sqlite.st on GitHub.
- sqlite.org's availability from the CI runners: each configure fetches the zip (at least 8 downloads a run); a failed fetch stops with a clear message, and an `actions/cache` keyed on `PHARO_SQLITE_SHA256` would avoid them.
