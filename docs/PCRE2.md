# PCRE2: regular expressions with PCRE2 10.49

The PCRE2Plugin gives Pharo 12 to 15 the regular expressions of [PCRE2](https://github.com/PCRE2Project/pcre2) 10.49, with PCRE2's own syntax and API, and the package `PCRE2` (the submodule `plugins/PCRE2Plugin/pcre2.st`) is its Smalltalk side.
Its point is **fast regexes, Latin-1 and UTF-32 matching without conversion**: PCRE2 is compiled twice into the plugin, as its 8-bit library for ByteStrings, ByteSymbols and ByteArrays and as its 32-bit library for WideStrings, and a Pharo string is matched where it is, its offsets being character indices.
The JIT compiles the patterns natively (Linux, macOS, Windows; x86_64 and arm64), with PCRE2's interpreter where executable memory is refused; the WebAssembly VM has the interpreter only.

Pharo's own regular expressions (`RxMatcher`, `String>>#matchesRegex:`, `copyReplacingRegex:...`, `asRegex`) are neither used nor changed: every method that pcre2.st adds to a class of Pharo begins with `pcre2`.
There is no FFI library and no fallback: without the plugin, everything that compiles or matches signals `PCRE2Unavailable`.

Files, in `plugins/PCRE2Plugin`:

- `src/common/PCRE2Plugin.c`: the module functions and the 16 primitives (C99, with the VM's headers and the callback kit's `cbkGlue.h`); the only file of `src/common`;
- `src/engine/`: the engine, which includes no VM header: `pcEngine.c` (the width-independent part: checks, conversions of patterns, budgets, statistics, messages, UTF-8 counting), `pcWidth.inc` (compile, the scan loop, substitution and the name table, written once with PCRE2's generic names and compiled as `pcWidth8.c` and `pcWidth32.c`), `pcTable.c` (the handles), `pcTrack.c` (the allocator that PCRE2 sees), `pcClock.c`, `pcPrivate.h` (the defaults of each platform);
- `include/common/pcEngine.h`: the interface between the two, with no VM type and no PCRE2 type;
- `pcre2-config/private/config.h`: PCRE2's `config.h`, written by hand;
- `pcre2.st/`: the Smalltalk side, a git submodule of [pcre2.st](https://github.com/massimo-nocentini/pcre2.st) (`git submodule update --init plugins/PCRE2Plugin/pcre2.st`): Tonel packages in `src/` with `BaselineOfPCRE2`; its `README.md` is the guide of the API;
- `tests/`: the C tests (`run-c-tests.sh`, `enginetest.c`, `gluetest.c` with `fakevm.c`, `fuzz_engine.c`, `jitrefuse.c`, `windowsNames.h`, `fixtures/`), the probe of the CI jobs (`ci-load.st`), the Smalltalk loader and runner (`load-pcre2.st`, `run-st-tests.sh`).

## Building

The plugin is on by default on every 64-bit target: `FEATURE_PLUGIN_PCRE2=ON`.
It is refused on 32-bit targets, where `-DFEATURE_PLUGIN_PCRE2=ON` stops the configuration: handles are SmallIntegers above 2^56.
`-DFEATURE_PLUGIN_PCRE2=OFF` leaves it out, with the archive of PCRE2.

    cmake -S . -B build -DFLAVOUR=CoInterpreter              # the plugin is in, with the JIT
    cmake -S . -B build -DPCRE2_PLUGIN_JIT=OFF                # the plugin without the JIT (the interpreter only)
    cmake -S . -B build -DFEATURE_PLUGIN_PCRE2=OFF            # no plugin

`cmake/pcre2.cmake` takes the archive `pcre2-10.49.tar.bz2` (SHA256 `53c156e1…7831d384`), the one that the cairo stack pins for GLib and libgit2, with the function of the WebAssembly libraries (`cmake/emscripten/deps/fetch.cmake`), as cmark-gfm's:

- from `WASM_DEPS_DIR` when that directory holds the archive, which builds offline, else from `<build>/downloads`, else from GitHub at configure time; its SHA256 is checked whatever its origin;
- `-DPCRE2_SOURCE_DIR=<tree>` takes a PCRE2 10.49 source tree instead (an extraction of the same archive), which must have `LICENCE.md` and `deps/sljit/LICENSE`.

Three checks stop the configuration: the line `pcre2 ...` of `cmake/cairo-stack/pins.txt` must give the version, the SHA256 and the URL of `cmake/pcre2.cmake` ("pin different PCRE2 archives": a bump of one forces the other); the tree's `src/pcre2.h.generic` must say `PCRE2_MAJOR 10` and `PCRE2_MINOR 49`; and every source must be there.
The version check also guards the list of shared Unicode tables (below): a bump must check that list against the new `pcre2_ucd.c`.
No patch is applied: the newest of the archive's `patches/` (GHSA-r9hj-j2rw-4q3m, large JIT stack allocations, which concerns `pcre2_jit_stack_assign`, used by the plugin) is already in 10.49.

The libraries are `pharo_pcre2_8` and `pharo_pcre2_32`, static, in `<build>/deps` (never in `build/vm`, which is packaged whole): 25 files of PCRE2's `src/` and a copy of `pcre2_chartables.c.dist` each, compiled from the C files, never with PCRE2's own CMake or scripts, with `-O3 -g0 -std=c99`, `HAVE_CONFIG_H PCRE2_STATIC NDEBUG PCRE2_CODE_UNIT_WIDTH=<w>` (`_DEFAULT_SOURCE` on Linux, for sljit's `MAP_ANONYMOUS`), hidden visibility, and `<build>/pcre2-gen` (the generated `pcre2.h`) before any system directory, since Linux and MSYS2 have a `/usr/include/pcre2.h`.
`pcre2_dfa_match.c`, `pcre2_convert.c`, `pcre2_serialize.c` and `pcre2_maketables.c` are left out: nothing the plugin calls needs them.
`config.h` sets `SUPPORT_PCRE2_8`, `SUPPORT_PCRE2_32`, `SUPPORT_UNICODE`, `SUPPORT_JIT` (natively, unless `PCRE2_PLUGIN_JIT` is OFF), `LINK_SIZE 4` (the 8-bit library then holds patterns as large as the 32-bit one: with 2 it refuses a pattern of 5,000 alternatives; measured as fast as 2: compile 0.83 against 0.84 s for 900,000 compiles, find-all 0.54 against 0.56 s with the interpreter, 0.113 s each with the JIT), `NEWLINE_DEFAULT 2` (LF, as upstream: the image passes its own default with each compile) and `PARENS_NEST_LIMIT 250`; never `PCRE2_DEBUG` or `SLJIT_DEBUG`, under which library paths call `abort()`.
Both libraries take about 25 s of CPU (15 s wall) on the machine of the benchmarks.

**Shared Unicode tables.** The tables of `pcre2_ucd.c` do not depend on the width (about 121 KB), but PCRE2 names them per width (`_pcre2_ucd_records_8`, `_pcre2_ucd_records_32`, ...).
`pcre2_ucd.c` is compiled once, in `pharo_pcre2_32`, and every file of `pharo_pcre2_32` gets `-D_pcre2_<name>_32=_pcre2_<name>_8` for its 11 width-independent names (`pharo_pcre2_ucd_shared`: `ucd_records`, `ucd_stage1`, `ucd_stage2`, `ucd_caseless_sets`, `ucd_turkish_dotted_i_caseset`, `ucd_nocase_ranges`, `ucd_nocase_ranges_size`, `ucd_digit_sets`, `ucd_script_sets`, `ucd_boolprop_sets`, `unicode_version`); the only definition that depends on the width, `_pcre2_dummy_ucd_record_32` (the record of values above U+10FFFF), keeps its name, and `pharo_pcre2_8` takes the tables from `pharo_pcre2_32`.
No file of the plugin includes `pcre2_internal.h`.
The proof is the `upstream` lane of the C tests (PCRE2's own `pcre2test` outputs, Unicode included, identical for both widths with libraries built so), `nm` of the plugin (each table defined once, under its `_8` name) and lane 87's symbols check in the WebAssembly link.

The plugin target keeps the default visibility (the VM finds its entry points with `dlsym`), the engine is hidden by `PC_API` and PCRE2 by its libraries' preset: `libPCRE2Plugin` exports exactly `setInterpreter`, `getModuleName`, `initialiseModule`, `shutdownModule`, the 17 primitives and their 17 accessor depths (0, but 2 for `primitiveScanCallouts` and `primitiveCallbackResume`), and nothing named `pcre2_`, `pc_` or `sljit_`, so that it never meets the PCRE2 inside the cairo stack's libglib and libgit2, or MSYS2's `libpcre2-8-0.dll` on Windows.
On Linux it links `Threads::Threads` (sljit's allocator takes a mutex).
Natively `libPCRE2Plugin.so` is 1.6 MB (1,610,448 bytes; 1,465,072 stripped) on Linux x86_64 with clang 18.1.3.
`LICENSE.pcre2-plugin` (PCRE2's `LICENCE.md`) and `LICENSE.sljit` are installed next to it (in `Contents/Resources` on macOS); not `LICENSE.pcre2`, which is the cairo stack's notice for its own PCRE2 in the same directory.

Platforms:

- Linux x86_64 and Emscripten (the node and web VMs of `make wasm`) are built and tested here; the Windows objects (x86_64 and aarch64, PCRE2 with its JIT, the engine and the glue against the VM's Windows headers) are compiled here by the `cross-win` lane of the C tests;
- macOS (x86_64 and arm64), the link, load and run on Windows, and Linux aarch64 are written for, but **untested** until CI runs (see What only CI can verify).
  Each native job of `.github/workflows/build.yml` loads the plugin of its zip with `tests/ci-load.st` (step "Load the PCRE2Plugin of the zip"), with the JIT and with `PHARO_PCRE2_NO_JIT=1`, checks the licences and the exported names.
  Build with `-DFEATURE_PLUGIN_PCRE2=OFF` if the build breaks there.

In the WebAssembly VMs the plugin is built in (`PCRE2Plugin (i)`), both widths, without the JIT (`PCRE2_PLUGIN_JIT` is ignored there).
With the shared tables it adds 561 KB to `pharo-web.wasm` (560,583 bytes; 165,557 with `gzip -9`) and 568 KB to `pharo.wasm` (567,566 bytes; 164,918 with `gzip -9`), measured against the same build with `-DFEATURE_PLUGIN_PCRE2=OFF` (Emscripten 6.0.10, 2026-12-02; before the tables were shared, a driver of the same API measured about 641 KB and 170 KB).
The native tree in which `make wasm` generates the sources builds no plugin, but it configures this one and so takes the archive (2.2 MB) from its `WASM_DEPS_DIR` or GitHub (docs/WebAssembly.md).

## Loading the Smalltalk side

The Smalltalk code is in the submodule `pcre2.st`, as Tonel packages that Metacello loads with `BaselineOfPCRE2`.
Its groups: `Core` (the package `PCRE2`, which needs no other project), `Tests` (`PCRE2-Tests`), `Benchmarks` (`PCRE2-Benchmarks`, opt-in) and `default` (`Core` and `Tests`).
They run on Pharo 12, 13, 14 and 15, 64-bit.

    Metacello new
        baseline: 'PCRE2';
        repository: 'tonel://<repository>/plugins/PCRE2Plugin/pcre2.st/src';
        load: #( 'Core' ).

or `github://massimo-nocentini/pcre2.st:master/src`, or, from the command line, `tests/load-pcre2.st`, which the test runner and lane 87 use:

    PCRE2_GROUPS='Core Tests' \
    pharo --headless Pharo.image --no-default-preferences st --save --quit plugins/PCRE2Plugin/tests/load-pcre2.st

It loads the groups of `PCRE2_GROUPS` (`Core Tests` by default) from `PCRE2_ST_DIR` (by default the submodule) and prints `PCRE2: loaded, protocol 1, plugin PCRE2Plugin 1.0 pcre2 10.49 <platform> <jit|interp>`, or `PCRE2: loaded, no plugin`, then the test packages.
It exits with 1, before the image is saved, when a load fails, the protocol is not 1, `PCRE2_EXPECT_PLUGIN` is `yes` and the image finds no plugin (or `no` and it finds one), a known compile and scan do not give the known answer, a method of a PCRE2 package uses an undeclared variable, or an extension selector does not begin with `pcre2`.
To change the Smalltalk code, commit in the submodule, push it to pcre2.st, and commit the new submodule commit here, with the plugin changes it goes with.

## API

The `README.md` of the submodule is the guide (each example was run on Pharo 12 to 15); the class comments have the details. This is the summary.

```smalltalk
| re m |
re := PCRE2 compile: '(?<y>\d{4})-(?<m>\d\d)-(?<d>\d\d)'.
m := re firstMatchIn: 'due 2026-12-02, paid 2026-12-24'.
m string.               "'2026-12-02'"
m at: 1.                "'2026'"
m at: 'm'.              "'12'"
m interval.             "(5 to: 14)"
(re matchesIn: 'due 2026-12-02, paid 2026-12-24') collect: [ :each | each at: 'd' ].   "#('02' '24')"
re copy: 'due 2026-12-02' substituting: '${d}/${m}/${y}'.          "'due 02/12/2026'"
(PCRE2 compile: '\s*,\s*') split: 'a , b,c'.                         "#('a' 'b' 'c')"
(PCRE2 compile: 'caf\w' options: #(#caseless)) search: 'CAFÉ'.      "true: UCP makes É a word character"
(PCRE2 compile: '\p{Greek}+') firstMatchIn: 'abc αβγ' asWideString.  "a match with interval (5 to: 7)"
(PCRE2 compile: '[^λ]+') firstMatchIn: 'abc'.                        "'abc': the ByteString is widened"
(PCRE2 compile: '(\w+)') copy: 'hello world' substituting: '\u$1' options: #(#extended).  "'Hello World'"
PCRE2 escape: 'a.b*c(1)'.                                            "'a\.b\*c\(1\)'"
(PCRE2 compile: '(a+)+$') matchContext: PCRE2MatchContext strict; search: (String new: 40 withAll: $a), '!'.
   "signals PCRE2LimitExceeded (limitName #match)"
```

- `PCRE2` (class side) is the facade: `compile:`, `compile:options:` (a `PCRE2Options` or an Array of its unary messages, `#(#caseless #multiline)`), `escape:` (the pattern that matches a string literally, also with `#extended`; it works without the plugin), `isAvailable`, `pluginInfo` (a Dictionary of `primitiveInfo`, nil without the plugin), `version`, `jitAvailable`, `useJit`/`useJit:`, `statistics`, `releaseAll`, `budgetCompiled:transient:`, `defaultMatchContext`/`defaultMatchContext:`.
- `PCRE2Regex`: `matches:` (the whole subject), `matchesPrefix:`, `search:`; `firstMatchIn:`, `firstMatchIn:startingAt:`, `matchAt:in:`; `matchesIn:`, `matchesIn:do:`, `matchesIn:collect:`, `matchingRangesIn:` (Intervals, no match objects), `countIn:`; `copy:substituting:`, `copy:substitutingFirst:`, `copy:substituting:options:` (`#extended #unsetEmpty #unknownUnset #literal #first`), `copy:replacingMatchesWith:` (plain text), `copy:translatingMatchesUsing:` (a block of a `PCRE2Match`); `split:`, `split:limit:` (empty pieces kept, groups ignored, an empty match splits too); `captureCount`, `captureNames`, `namedGroups`, `jitStatus`, `isWindowable`; `matchContext:`; `release`.
  Indices are 1-based and intervals inclusive.
- `PCRE2Match`: `string`, `at:` (a group number or name, nil when unset), `interval`, `intervalAt:`, `start`, `stop`, `isSet:`, `groups`, `namedGroups`, `isEmpty`, and for UTF-8 subjects `byteInterval` and `byteString`.
- `PCRE2Options`: PCRE2's compile options (`caseless multiline dotAll extended extendedMore ungreedy anchored endAnchored literal dupNames noAutoCapture firstLine ...`), its extra options (`matchWord matchLine asciiDigits asciiWords caselessRestrict turkishCasing ...`), `ucp:` (true by default: `é` is `\w`, `É` matches `é` caselessly), `newline:` (`#anycrlf` by default, since Pharo's text uses CR; `#lf #cr #crlf #any #nul`), `bsr:`, `utf32:`, `invalidUtf: #skip` (PCRE2's `MATCH_INVALID_UTF`), `jit:`, `maxPatternLength:`, `parensNestLimit:`.
- `PCRE2MatchContext`: `matchLimit:`, `depthLimit:`, `heapLimit:` (KiB), `jitStackLimit:` (KiB), `timeSlice:` (ms; 0 turns the windows off), `timeout:` (a Duration of time spent in the plugin: the sum of the calls of one search, checked between them, so that the blocks and the other processes that run between two calls never count; with the interpreter a stretch without a match is one call, not cut), `useJit:`; `default` and `strict` (match limit 100,000, heap 4,096 KiB, timeout 1 s).
- Conveniences on String (and so Symbol) and Text, the receiver being the subject: `pcre2Matches:`, `pcre2Search:`, `pcre2AllMatches:`, `pcre2AllRangesOf:`, `pcre2Matches:do:`, `pcre2Substitute:with:`, `pcre2Replace:with:`, `pcre2Split:`; the receiver being the pattern: `pcre2Regex`, `pcre2RegexIgnoringCase`; `ByteArray>>#pcre2Utf8`. Their patterns are kept compiled in `PCRE2RegexCache` (the last 64, under a Mutex, emptied at a new session and by `PCRE2 releaseAll`).
- Errors, all `PCRE2Error`: `PCRE2Unavailable`, `PCRE2CompileError` (PCRE2's code and message, the 1-based position, the mode), `PCRE2LimitExceeded` (`limitName`: `#match #depth #heap #jitStack`) with `PCRE2MatchTimeout`, `PCRE2UtfError` (the position of the bad byte or character), `PCRE2SubstituteError` (the position in the template), `PCRE2SubjectError`, `PCRE2ArgumentError`, `PCRE2MatchError`, and `PCRE2InternalError` (a bug of the plugin or of pcre2.st: a primitive failure, or the answers that only a wrong call can give).

The replacement syntax is PCRE2's: `$n`, `${n}`, `${name}`, `$$`; with `#extended` also `\n \t \x{hh}`, the case forcing `\U \L \u \l \E`, `${n:-default}` and `${n:+set:unset}`.

Compiled codes live in C memory, as handles: `release` frees a regex's codes at once, finalization frees them when the regex is collected (`FinalizationRegistry`; the finalizer holds the handle and the session only), `PCRE2 releaseAll` frees all of them, and a regex compiles again when it is used after that, after a restart of the image, or after a stale handle (the search goes on from where it was, without delivering a match twice).
Each search has its own buffer, so that a block may use the same regex again, from the same or another process.

## Modes and widths

A code is compiled for one mode, and a regex compiles one code per mode, lazily, the first time a subject needs it (`PCRE2 compile:` compiles the pattern's own mode at once, so that a syntax error shows):

| mode | library | the plugin adds | subjects |
|---|---|---|---|
| 0 Latin-1 | 8-bit | `NEVER_UTF` | ByteString, ByteSymbol, ByteArray (raw bytes): one byte one character |
| 1 UTF-8 | 8-bit | `UTF` | `PCRE2Utf8` (a private read-only copy of a ByteArray of UTF-8) |
| 2 wide | 32-bit | `NEVER_UTF` | WideString, WideSymbol: every 32-bit value is a character |
| 3 UTF-32 | 32-bit | `UTF` | WideString with `utf32: true`; a subject with values that are not code points is matched again in mode 2 |

Every mode also gets `NEVER_BACKSLASH_C` and `USE_OFFSET_LIMIT` (the windows below need it); UCP is the image's choice (on by default).
In modes 0, 2 and 3 offsets are character indices, so no subject is converted and no offset is mapped.
In mode 1 they are bytes: a `PCRE2Match` answers its character interval lazily, through one `PCRE2Utf8Index` per search that counts only the bytes between the last answer and the next one, forward or backward (`primitiveUtf8Count`), so that a walk over all the matches and their groups is linear. A character there is a valid UTF-8 sequence or a byte that does not start one (with `invalidUtf: #skip`), as `PCRE2Utf8 class>>decode:` decodes it (U+FFFD), so the intervals index the decoded String.
A ByteArray pattern is Latin-1 for modes 0 and 2, but UTF-8 for mode 1: `(PCRE2 compile: #[233]) search: aPCRE2Utf8` signals a compile error (a cut character), and `#[195 169]` is `Ã©` on a ByteString but `é` on a `PCRE2Utf8`; a String pattern is encoded to UTF-8 by the plugin for mode 1.

**WideStrings.** In Pharo 12 to 15 a slot of a WideString holds the code point only, without leading-char (language tag) bits, so its 32-bit words go to the 32-bit library as they are, unmasked.
In mode 2 any 32-bit value, surrogates, values above 16r10FFFF and 16rFFFFFFFF included, is an ordinary character (PCRE2 gives values above 16r10FFFF a dummy Unicode record); valid code points get their Unicode properties through UCP.
Modes 0 and 2 need ASCII group names and `\x{hhhh}` instead of `\N{U+hhhh}`; modes 1 and 3 have both, mode 3 (`utf32: true`) at the cost of PCRE2's check of the subject once per call. Since `PCRE2 compile:` compiles the pattern's own mode at once, mode 0 for a ByteString whatever `utf32:` says, such a pattern must be a WideString with `utf32: true` (`'\N{U+3BB}' asWideString`), which compiles mode 3.

**Widening.** A pattern that the 8-bit library cannot hold (a WideString pattern with a character above 255, or a pattern that 8-bit compiles refuse with error 134, `\x{100}`) still matches ByteStrings: the regex marks its mode 0 impossible and uses its 32-bit code, and the plugin widens the subject into tracked C memory for the first call of the search (header flag bit3, statistics "widened subjects").
When that call does not finish the search, the image goes on with `subject asWideString`, made once, so that the conversion is linear in the search, not in its calls: the only conversion of a subject, and only in that case.
A substitution into a ByteString with such a code answers a ByteString again when the result fits.
The reverse, an 8-bit code with a WideString subject, is a misuse (`bad argument`).

## Primitive contract

This section is the contract of the 17 primitives of protocol 1 (module `PCRE2Plugin`: the 12 of the first version, every accessor depth 0, then the callouts' `primitiveCalloutEnumerate` and `primitiveScanCallouts` and the callback kit's `primitiveCallbackClose`, `primitiveCallbackInfo` and `primitiveCallbackResume` of Phase 2; `primitiveScanCallouts` and `primitiveCallbackResume` of accessor depth 2); the class side of `PCRE2Primitives` calls them, each with `<primitive: 'primitiveX' module: 'PCRE2Plugin' error: ec>`.

Offsets are 0-based code units, ranges half-open `[start, end)`, and `16rFFFFFFFF` is unset.
Subjects, patterns and replacements have at most 2^32 - 2 units.

**Statuses and failures.** PCRE2's outcomes (no match, compile errors, limits, UTF errors, budget refusals) are answers, as SmallIntegers. A primitive fails only for misuse, and then writes nothing. The checks come in this order:

1. the count of the arguments: `bad number of arguments` (5);
2. a handle that is not a SmallInteger: `bad argument` (3); a handle that is not live (stale, freed, forged, of another session or of another load of the plugin): `not found` (11);
3. the kinds of the objects (bytes or words; a CompiledMethod is refused), the **exact class of every object, the class the image passes** (below: of what the primitive writes and of what it only reads), and **R8**: every object that the primitive writes is a different object from every other argument of the call: `bad argument`. The words that a primitive also **reads** as input are checked here too: scan's `buffer` and substitute's `stateWords` must hold at least their 12 header or state words (`PC_HEADER_WORDS`, `PC_STATE_WORDS`), else `bad argument`, before the integers of step 4 and the mutability of step 5 (so an immutable 5-word buffer answers `bad argument`, not `bad index` or `no modification`); step 5 then asks only for the room of the answers beyond them.
   Any other class of the right format and size is refused before anything else is looked at, and never read or written: a `WideSymbol`, `ByteSymbol`, `Bitmap`, `WideString` (as word array), `BoxedFloat64` or `LargePositiveInteger` would otherwise be overwritten (the Symbol table, a Float's value, a LargeInteger corrupted), since Pharo 12 to 15 do not make Symbols or boxed numbers read-only (glue-2, as in the SQLitePlugin); and an input of another class (a subclass of `ByteString`, a `WordArray` subject, a `Bitmap` of limits) is not what pcre2.st passes, so it is a misuse too (the same parity as the outputs, as the SQLitePlugin's TEXT and word arrays). The glue checks the classes without its own class table: `classString` and `classByteArray` of the interpreter proxy, and `isMemberOf` (the name of the exact class, no subclass) for `WordArray`, `WideString`, `WideSymbol` and `ByteSymbol`, after the cheaper comparisons;
4. the integers are SmallIntegers in range, the option bits allowed: `bad argument`; offsets and resume words in range: `bad index` (4);
5. the destinations are mutable: `no modification` (8), and large enough: `bad argument`.

**The classes of the arguments** (exactly these, no subclass; pcre2.st's `PCRE2Primitives class>>units:` copies any other String, or a subclass of `ByteArray`, into one of them before a call):

- `primitiveCompile`: `pattern` a `ByteString`, `ByteSymbol` or `ByteArray` (8-bit units) or a `WideString` or `WideSymbol` (32-bit units); `mode` and `options` SmallIntegers; `contextWords` a `WordArray`; `infoWords` a `WordArray` (written);
- `primitiveScan`: `handle` a SmallInteger; `subject` of the classes of a pattern (bytes only for an 8-bit code); `start`, `options` and `max` SmallIntegers; `limitsWords` a `WordArray`; `buffer` a `WordArray` (written);
- `primitiveSubstitute`: `handle` a SmallInteger; `subject` and `replacement` of the classes of a pattern (bytes only for an 8-bit code); `options` a SmallInteger; `limitsWords` a `WordArray`; `dest` a `ByteString` or `ByteArray` for an 8-bit code, a `WideString` for a 32-bit one (written); `stateWords` a `WordArray` (read and written);
- `primitiveNameTable`: `handle` a SmallInteger; the destination a `ByteArray` (written);
- `primitiveUtf8Count` and `primitiveUtf8Skip`: `bytes` a `ByteArray`; the offsets and the count SmallIntegers;
- `primitiveFree` and `primitiveErrorMessage`: a SmallInteger; `primitiveSetBudgets`: two SmallIntegers; `primitiveInfo`, `primitiveStatistics` and `primitiveFreeAll`: no argument.

Until 2026-12-05 the inputs were any bytes or words object (a `WordArray` subject, a `LargePositiveInteger` pattern, a `ByteString` for `primitiveUtf8Count`); pcre2.st from f33e0eb on passes the classes above, so its callers see no difference but for a subclass of `ByteString`, `WideString` or `ByteArray`, now matched as a copy of its units (a substitution on a subclass of `ByteArray` answers a `ByteArray`, no longer a `ByteString`). An older pcre2.st (2d22877, the one of the images released before) passes such a subclass as it is: with this plugin every public operation on it (a subject, a pattern or a replacement of a subclass) fails with `PCRE2InternalError` `#'bad argument'`; those images need pcre2.st f33e0eb or later for subclass inputs (the exact classes are the user's decision of 2026-12-05; `PC_PROTOCOL` is not bumped, which would disable PCRE2 in every older image).

**R9**: the glue copies every input word array (context, limits, the input slots of the scan header and of the substitute state) into C locals before it writes anything, and writes the header and the state only at its return. The engine checks again what it depends on, and before every copy into `dest` or `buffer` that `copiedUpTo <= start <= end <= length` and that the target is inside the destination; a violation answers status 99 (`PC_E_INTERNAL`, counted as a plugin bug), never a write.

No primitive allocates in object memory but `primitiveInfo`, `primitiveStatistics` and `primitiveErrorMessage` (with `instantiateClass:indexableSize:`, after all their reads); scan, substitute and compile write into objects the image made. So no pointer into object memory moves during a call, and nothing is pinned. The match data that the engine keeps between calls holds a stale pointer to the last subject, which is never used (rule R11: the match data is read only after a `pcre2_match` of the same call).

| primitive | Smalltalk | answer |
|---|---|---|
| `primitiveInfo` | `primInfo` | an Array of 19 (below) |
| `primitiveStatistics` | `primStatistics` | an Array of 20 (below) |
| `primitiveCompile` | `primCompile: pattern mode: mode options: options context: contextWords info: infoWords` | a handle, or a status |
| `primitiveScan` | `primScan: handle subject: subject from: start options: options limits: limitsWords max: max into: buffer` | 0 END, 1 FULL, 2 INCOMPLETE, or a negative PCRE2 code |
| `primitiveScanCallouts` | `primScan: ... into: buffer op: anOperation` (8 arguments, Phase 2 SPEC 4.5; a primitive of its own, so that `primitiveScan` keeps its code and its accessor depth 0) | the same checks, then, with an operation of the callback kit, a scan whose callouts ask the image: the op while a callout waits for its answer (request `{number. string or nil. position. start of the match. capture top. capture last. offsets (2 x capture top, -1 unset). mark or nil. pattern position. next item length. flags}`, offsets in code units; the answer an Integer, clamped to int32: 0 go on, > 0 fail here, < 0 end the scan with that code, -37 for an aborted op and for -1, -2 and -1001 .. -1006, which PCRE2 and the engine answer for other things); matched on the op's 512 KiB stack over a C copy of the subject, with a match context, match data and JIT stack of its own, never windowed; the records reach `buffer` (checked at every resume) at the end; a nil op is refused (`#'bad argument'`); a code whose callouts a scan runs is freed only when that scan ends, so a block may release it, free every code, or compile any number of codes |
| `primitiveCalloutEnumerate` | `primCalloutEnumerate: handle into: words` | the number of the code's callouts; 5 words each in `words` (a mutable `WordArray`): number, string offset (16rFFFFFFFF for a numbered one), string length, pattern position, next item length |
| `primitiveCallbackClose`, `primitiveCallbackInfo`, `primitiveCallbackResume` | `primCallbackClose: anOp`, `primCallbackInfo`, `primCallbackResume: anOp answer: anObject` | the callback kit's (docs/CallbackKit.md); the kind is `'PCRE2 scan'` |
| `primitiveSubstitute` | `primSubstitute: handle subject: subject replacement: replacement options: options limits: limitsWords into: dest state: stateWords` | 0 END, 1 OVERFLOW, 2 INCOMPLETE, or a negative PCRE2 code |
| `primitiveFree` | `primFree: handle` | true when a live code was freed, else false (never a failure for a SmallInteger) |
| `primitiveFreeAll` | `primFreeAll` | the number of codes freed; every handle is stale afterwards (a new nonce) |
| `primitiveNameTable` | `primNameTable: handle into: aByteArray` | the bytes written (the destination must be a ByteArray exactly, any other class is `bad argument`): PCRE2's raw table, 8-bit entries a big-endian 2-byte group number and the NUL-terminated name, 32-bit entries native-endian words, the group number first |
| `primitiveErrorMessage` | `primErrorMessage: code` | a new String with PCRE2's message, or nil for an unknown code |
| `primitiveUtf8Count` | `primUtf8Count: bytes from: a to: b` | the characters of `bytes[a, b)`: valid UTF-8 sequences (shortest form, no surrogate, at most U+10FFFF), and each byte that does not start one (which `PCRE2Utf8 class>>decode:` makes U+FFFD); `bad index` unless 0 <= a <= b <= size |
| `primitiveUtf8Skip` | `primUtf8Skip: bytes from: a count: n` | the offset after `n` characters from `a` (at most the size); `bad index` unless 0 <= a <= size, `bad argument` unless `n` is a SmallInteger >= 0 |
| `primitiveSetBudgets` | `primSetBudgetsCompiled: c transient: t` | true; 0 is the default, larger values are clamped to the caps |

**primitiveInfo**, slot by slot: 1 the protocol (1); 2 `'PCRE2Plugin 1.0'`; 3 `'10.49'`; 4 `'native'` or `'emscripten'`; 5 the JIT state (0 works, 1 no executable memory, 2 not compiled in, 3 disabled by `PHARO_PCRE2_NO_JIT`); 6 the JIT's target (`'x86 64bit (little endian + unaligned)'`; `''` without it); 7 the Unicode version (`'17.0.0'`); 8 the LINK_SIZE (4); 9 to 11 the default match limit, depth limit and heap limit (KiB); 12 the default time slice (ms); 13 the default JIT stack maximum (KiB; 0 without the JIT); 14 the maximum pattern length (units); 15 and 16 the current compiled and transient budgets (bytes); 17 the capacity of the handle table (2^20); 18 the cap of the parentheses nesting limit; 19 the compile stack guard (KiB).
A native Linux VM answers `#(1 'PCRE2Plugin 1.0' '10.49' 'native' 0 'x86 64bit (little endian + unaligned)' '17.0.0' 4 10000000 10000000 262144 50 8192 1048576 536870912 1073741824 1048576 300 512)`.

**primitiveStatistics**: live handles, live compiled bytes, live JIT bytes, transient live bytes, transient peak bytes, compiles, compile errors, codes with JIT code, JIT compile failures, scan and substitute calls, matches found, JIT stack retries, interpreter fallbacks, widened subjects, INCOMPLETE answers, budget refusals, handles freed, stale lookups, window retries, plugin bugs.

**primitiveCompile.**
`mode` is 0 to 3 (above); the pattern is bytes or words: mode 0 takes bytes as they are and narrows words (a character above 255 is status 3), mode 1 takes a ByteArray as UTF-8 and encodes a ByteString (Latin-1) or words to UTF-8 (a surrogate or a value above 16r10FFFF is status 3), modes 2 and 3 take words and widen bytes.
`options` are PCRE2's compile option bits `ALLOW_EMPTY_CLASS ALT_BSUX CASELESS DOLLAR_ENDONLY DOTALL DUPNAMES EXTENDED FIRSTLINE MATCH_UNSET_BACKREF MULTILINE NEVER_UCP NO_AUTO_CAPTURE NO_AUTO_POSSESS NO_DOTSTAR_ANCHOR NO_START_OPTIMIZE UCP UNGREEDY ALT_CIRCUMFLEX ALT_VERBNAMES EXTENDED_MORE LITERAL ALT_EXTENDED_CLASS ENDANCHORED ANCHORED`, and `MATCH_INVALID_UTF` in modes 1 and 3; the plugin's own (`UTF`, `NEVER_UTF`, `NO_UTF_CHECK`, `NEVER_BACKSLASH_C`, `USE_OFFSET_LIMIT`) are refused; `AUTO_CALLOUT` is allowed since the callouts of Phase 2 (refused before: pcre2.st 2d22877's contract test expects the refusal). With `LITERAL` the plugin adds neither `NEVER_UTF` nor `NEVER_BACKSLASH_C`, which PCRE2 refuses with it (error 192).
`contextWords` (at least 8 words): [0] the newline (0 the build's LF, 1 CR, 2 LF, 3 CRLF, 4 ANY, 5 ANYCRLF, 6 NUL), [1] `\R` (0 default, 1 Unicode, 2 ANYCRLF), [2] the maximum pattern length (0 the default; clamped to it), [3] the parentheses nesting limit (0 is 250; clamped to the cap of slot 18), [4] the extra options (`ALLOW_SURROGATE_ESCAPES` in UTF modes, `BAD_ESCAPE_IS_LITERAL MATCH_WORD MATCH_LINE ESCAPED_CR_IS_LF ALT_BSUX CASELESS_RESTRICT ASCII_BSD ASCII_BSS ASCII_BSW ASCII_POSIX ASCII_DIGIT PYTHON_OCTAL NO_BS0 NEVER_CALLOUT TURKISH_CASING`; `ALLOW_LOOKAROUND_BSK`, which lets `\K` make a match end before its start, is refused), [5] the JIT (0 none, 1 `PCRE2_JIT_COMPLETE`, with `JIT_INVALID_UTF` under `MATCH_INVALID_UTF`), [6] and [7] 0.
`infoWords` (a mutable `WordArray` of at least 16 words), written at return: [0] the offset of a compile error (in characters for a pattern the plugin converted, in bytes for a ByteArray in mode 1) or the index of the character that is not representable; [1] the capture count; [2] the name count; [3] the name entry size (units); [4] `ALLOPTIONS`; [5] `EXTRAOPTIONS`; [6] the JIT status (0 JIT code, decided by `JITSIZE > 0`; 1 not asked, disabled or `(*NO_JIT)`; 2 not compiled in; 3 no executable memory; 4 another failure, too large for the JIT or the transient budget); [7] the result of `pcre2_jit_compile`; [8] the JIT size; [9] the compiled size; [10] the highest back reference; [11] the minimum length; [12] whether it can match empty; [13] the maximum lookbehind; [14] the newline in effect; [15] flags: bit0 windowable (below), bit1 `HASCRORLF`, bit2 the pattern converted by the plugin, bit3 reserved (0).
The answer is a handle, `(1 << 56) | nonce16 << 40 | generation20 << 20 | index20`, or a status: 1 OVER_BUDGET, 2 TABLE_FULL (2^20 live codes), 3 NOT_REPRESENTABLE, PCRE2's compile error 101 to 220 (119 and 133 for patterns nested too deep), or PCRE2's negative UTF code (-3 to -28) for a pattern that is not valid UTF.

**primitiveScan.**
`start` from 0 to the subject's size (`bad index`). `options`: `NOTBOL NOTEOL NOTEMPTY NOTEMPTY_ATSTART NO_JIT ANCHORED ENDANCHORED`, kept for every `pcre2_match` of the call (only `NOTEMPTY_ATSTART` changes between matches); everything else (`PARTIAL_*`, `NO_UTF_CHECK`, ...) is `bad argument`.
`limitsWords` (at least 8 words): [0] the match limit, [1] the depth limit, [2] the heap limit (KiB), [3] the time slice (ms: 0 none, `16rFFFFFFFF` the default), [4] the JIT stack maximum (KiB), [5] flags (bit0 no JIT, bit1 no windows, bit2 the subject was validated), [6] and [7] 0; a 0 in [0], [1], [2] or [4] is the default.
The validated flag is honoured only for a code in a UTF mode, a read-only subject and (mode 1) a start on a character boundary; otherwise PCRE2 checks the subject as usual. It is never an error.
**The flag is a promise that the plugin cannot verify**: that an earlier call checked these very units and that nothing changed them since. PCRE2 then runs with `NO_UTF_CHECK`, and a subject that is not valid UTF makes it read outside the subject and, in mode 1, outside its Unicode tables (the 8-bit library looks up `GET_UCD` without a bound: one call crashes the VM). So forging the flag in a direct call of `PCRE2Primitives`, or changing a subject between the calls of a search, is unsafe, as any misuse of a primitive is.
pcre2.st sets it only for read-only units that no object outside PCRE2 references, so that the image side can never let the checked units change: a `PCRE2Utf8` keeps a private read-only copy of its bytes from its creation (`bytes` answers a copy, the substrings of its matches are copies, its matches keep the `PCRE2Utf8`), so a search sets the flag from its second call; in mode 3 the operation goes on with its own read-only copy of the WideString after the first call, and sets the flag from the call after the one that checked the copy (the third).
Inside pcre2.st the same read-only bytes are what a search hands to the plugin (the private sends `PCRE2Utf8>>#pcre2Units`, `PCRE2Regex>>#subjectUnits:` and `PCRE2Match>>#units`) and what the `PCRE2Utf8Index` of a search's matches (`PCRE2Match>>#utf8Index`) counts characters in; none of them answers the bytes to other code or writes them. `copy` and `veryDeepCopy` of a `PCRE2Utf8` share its bytes (they are read-only); a copy that Fuel materializes, or that its `storeString` makes, keeps its own private read-only copy.
Changing those private units takes a misuse: `beWritableObject` on what a private send or `instVarNamed:` answers, a write, and (since the plugin honours the flag only for a read-only subject) `beReadOnlyObject` again before the next call of the search; it is the same misuse as forging the flag.
The copy of mode 3 costs time: copying a 16M-character WideString takes about 234 ms (345 ms with the GC it causes), so a find-all of `\w+` over a read-only WideString with `utf32: true` takes 814 ms against 585 ms before (about 40% more; a writable WideString was copied before too: 827 against 809 ms). A `PCRE2Utf8` pays for its copy once, when it is made (2 ms for 16.6 MB of UTF-8), and its searches cost what they did (576 against 578 ms).
`max` from 1 to 65535; `buffer` a mutable `WordArray` of at least `12 + max * 2 * pairs` words (`pairs` = captures + 1).
The header, `buffer[0..11]`: [0] the matches written; [1] the next start; [2] the next options (0 or `NOTEMPTY_ATSTART`); [3] pairs; [4] flags (bit0 JIT code ran, bit1 a JIT stack retry, bit2 the interpreter fallback, bit3 the subject widened, bit4 windows, bit5 a budget refusal, bit6 the UTF check skipped by the validated flag); [5] the offset of a UTF error; [6] the window size (in and out: the image passes back the value of the previous call of the same search, 0 at its start); [7] the elapsed microseconds; [8] reserved, 0 in and out (another value is `bad index`); [9] the window retries of the call; [10] and [11] 0.
The records follow from `buffer[12]`: `pairs` (start, end) pairs per match.
The answer: 0 END (no further match), 1 FULL (`max` matches; call again from [1] with [2] or'ed into the options and [6]), 2 INCOMPLETE (the time slice is over; the same), or a negative PCRE2 code (-47 match limit, -53 depth limit, -63 heap limit, -46 JIT stack after both retries, -48 no memory, the UTF errors -3 to -23, -27, -28 and -36, -75 for `\K` in a lookaround reached by recursion); the matches before an error are valid.
`\d+` in `'a12b345'` with `max` 16: 0, with `buffer[0]` = 2 and the records `1 3 4 7`.

**primitiveSubstitute.**
Each match of the scan loop is expanded by exactly `pcre2_substitute(code, subject, length, start, word | MATCHED | REPLACEMENT_ONLY | OVERFLOW_LENGTH, ...)` with the start offset, subject pointer, length and option word of the `pcre2_match` that found it (never `GLOBAL`: the loop iterates, cut by time slices like a scan), into tracked scratch memory, and the engine copies the gaps, the expansions and the tail into `dest`.
`replacement`: bytes or words; words with an 8-bit code are `bad argument`, bytes with a 32-bit code are widened.
`options`: those of the scan plus `SUBSTITUTE_GLOBAL` (whether to go on after the first substitution; never passed to PCRE2), `SUBSTITUTE_EXTENDED`, `SUBSTITUTE_UNSET_EMPTY`, `SUBSTITUTE_UNKNOWN_UNSET`, `SUBSTITUTE_LITERAL`.
`dest`: mutable, a `ByteString` or a `ByteArray` for an 8-bit code, a `WideString` for a 32-bit one (exactly: not a Symbol, a LargePositiveInteger, a BoxedFloat64 or a WordArray).
`stateWords` (a mutable `WordArray` of at least 12 words), read at entry and written at return: [0] the next start, [1] the next options, [2] the subject is copied up to here, [3] the units written to `dest`, [4] the substitutions so far, [5] on OVERFLOW the units that the pending step writes from [3], [6] the offset in the replacement of a replacement error, [7] the window size, [8] the flags of the scan header's [4], [9] the phase (0 matching, 1 the tail only), [10] reserved (0), [11] the elapsed microseconds of the call (the monotonic clock of the scan header's [7]; ignored on input).
The image starts with [0] = [2] = the start offset and every other word 0; it may pass the same `options` to every call, since a `NOTEMPTY_ATSTART` there applies at [0] in the first call only (the one with [7] = 0; every call answers [7] >= 1), as the state's [1] does after it. At entry `[2] <= [0] <= length`, `[3] <= ` the units of `dest`, `[1]` is 0 or `NOTEMPTY_ATSTART`, `[9]` and `[10]` are 0 or 1, `[4] <= length + 1` and `[7] <= 65536`, else `bad index` and nothing is written.
The answer: 0 END (`dest[0, [3])` is the result), 1 OVERFLOW (grow `dest` to at least `[3] + [5]`, keep what is written, call again with the state; the pending match is matched again), 2 INCOMPLETE (call again), or a negative PCRE2 code (-35, -49 unknown group, -55 unset group, -57 to -61 replacement syntax, -69, -70, -76, and the limits of a scan). -56 and -71 to -74 can only come from a wrong call of the engine: they count as plugin bugs.
`(\d+)-(\d+)-(\d+)` and `'$3/$2/$1'` on `'date 2026-12-02'`, global: `'date 02/12/2026'`; `x*` and `-` on `'abc'`: `'-a-b-c-'`; `b*` and `-`: `'-a--c-'`.

**Handles.** A table of C memory holds the codes, from 64 slots doubling up to 2^20; a freed slot is reused last (a FIFO free list) and its generation (20 bits) is incremented; the nonce (16 bits, never 0) is drawn at each load of the module from the session id and the clock, and again by `primitiveFreeAll`, never equal to the previous one. A handle is checked for its tag bit, the nonce, the index, the slot and the generation before PCRE2 sees it: a stale handle of the previous session or load is `not found`, and pcre2.st recompiles.

Module functions: `initialiseModule` reads `PHARO_PCRE2_NO_JIT`, probes the JIT allocator and draws the nonce; `shutdownModule` frees every code, context, match data and JIT stack, and the unused JIT memory of both widths. The plugin assumes the VM's single thread.

## Memory and limits

Every allocation of PCRE2 goes through the engine's tracking allocator (one general context per width; a 16-byte header with the size), which refuses one that would pass the cap set before each call: PCRE2 then answers its own error (compile 121, match -48), and the answer carries flag bit5. There is no `setjmp`, and with the settings of `config.h` no path of PCRE2 calls `abort()` or `exit()`.

| | Native | WebAssembly |
|---|---|---|
| compiled budget (the C bytes of the live codes and their JIT code) | 512 MiB, cap 4 GiB | 32 MiB, cap 256 MiB |
| transient budget (one call: match data, heap frames, compile workspace, JIT compiler, widening and substitution scratch) | 1 GiB, cap 4 GiB | 64 MiB, cap 256 MiB |
| match limit L | 10,000,000 | 10,000,000 |
| depth limit | 10,000,000 (the JIT ignores it) | 10,000,000 |
| heap limit | 262,144 KiB (256 MiB) | 16,384 KiB (16 MiB) |
| JIT stack maximum | 8,192 KiB | none |
| time slice | 50 ms | 20 ms |
| maximum pattern length | 1 Mi units | 256 Ki units |
| parentheses nesting cap | 300 | 250 |
| compile stack guard | 512 KiB | 144 KiB |

The match limit is the same on both, so that an answer does not depend on the platform. A pattern can only lower the limits (`(*LIMIT_MATCH=n)`), larger values are clamped (the heap limit and the JIT stack to the transient budget), and PCRE2's peak heap use is about 1.6 times the heap limit.
A compile that would pass the compiled budget is freed and answers OVER_BUDGET, after which pcre2.st collects the garbage (finalizing dead codes) and tries once more.
The match data (one per width) is recreated when a code needs more pairs, and dropped after a call whose heap frames pass 1 MiB (256 KiB on WebAssembly).
The JIT stack (one per width) is made the first time a code fails with PCRE2's 32 KiB machine stack (-46), with the call's maximum, and assigned from then on to that code's calls only; when the maximum changes it is made again. A code that still fails with it goes on in the interpreter for the rest of the call (flag bit2).
`pcre2_jit_free_unused_memory` of both widths runs after 1 MiB of JIT code was freed.

**Compiling recurses.** PCRE2's compiler takes about 530 (clang `-O3`) to 610 (gcc `-O3`) bytes of C stack per nesting level, plus about 36 KiB, and its JIT compiler about 120 more for lookarounds.
So the parentheses nesting limit of the image is clamped to 300 natively, where a compile and JIT compile of six kinds of groups nested 300 deep take 218,360 bytes (clang) and 218,561 (gcc), under half the guard; and the engine installs a compile recursion guard that answers error 133 ("parentheses are too deeply nested (stack check)") when the stack has grown by 512 KiB since the compile began.
In WebAssembly the shadow stack takes about 112 bytes per level, but the JavaScript engine's own stack overflows first (node's V8, 984 KB, at about 1,750 levels: the VM would die), so the guard is 144 KiB (about 1,050 levels), and the cap 250 uses at most 66,769 bytes. Browsers' stacks were not measured.
PCRE2 itself counts the nesting in 16 bits and the capturing groups up to 65,535, so very deep patterns give 119, 122 or 197 before the guard.
Matching does not recurse in C: the interpreter keeps its backtracking frames on the heap (the heap limit), and DFA matching, which recurses, is not built.

## JIT and its fallback

| Target | JIT | executable memory (sljit's own allocator) | verified |
|---|---|---|---|
| Linux x86_64 | yes | RWX `mmap` | here and CI |
| Linux aarch64 | yes | RWX `mmap` | CI only |
| macOS x86_64 | yes | RWX `mmap`, `MAP_JIT` if refused | CI only |
| macOS arm64 | yes | `MAP_JIT`, `pthread_jit_write_protect_np` | CI only |
| Windows x86_64 and arm64 (MSYS2 clang) | yes | `VirtualAlloc(PAGE_EXECUTE_READWRITE)` | compiled here, run in CI only |
| WebAssembly (node, web) | no | none | here |

The engine always calls `pcre2_match`, never `pcre2_jit_match`: a code without JIT code runs in the interpreter with the same answers, so the fallback needs no path of its own.
The process-wide state (`primitiveInfo` slot 5) comes from `pcre2_jit_compile_8(NULL, PCRE2_JIT_TEST_ALLOC)` when the module is loaded: 0 when executable memory can be had, 1 when it cannot; 2 is a build without the JIT (WebAssembly, `PCRE2_PLUGIN_JIT=OFF`); 3 is `PHARO_PCRE2_NO_JIT=1` (any non-empty value but `0`) in the environment of the VM, read once at load, which turns the JIT off for every compile.
Per code, `info[6]` says whether it has JIT code and why not, and `PCRE2Regex>>#jitStatus` answers `#jit`, `#interpreter` or `#none` per mode. `PCRE2 useJit: false`, `PCRE2Options>>#jit:` and `PCRE2MatchContext>>#useJit:` choose the interpreter from the image. `PCRE2 useJit:` is the default of `PCRE2Options`, read when a code is compiled: it changes neither the codes compiled before nor the regexes that `PCRE2RegexCache` keeps for the conveniences; `PCRE2 releaseAll` (which also empties the cache) makes every regex compile again under the new setting. `PCRE2MatchContext>>#useJit:` applies at match time.
State 1 is rare with the shipped VMs: the CoInterpreter maps its own code zone executable (with `MAP_JIT` on macOS, and stops if refused), so a system that refuses executable memory stops the VM before any plugin loads. It occurs with StackVM builds, with systems that refuse only a second mapping, and in the C tests' `engine-jitrefused` lane. The CI step requires `jit` on every native job: `interp` there means that the JIT was refused, which has to be looked at.
On macOS arm64 the engine puts the thread back in execute mode (`pthread_jit_write_protect_np(1)`) after the probe and after every JIT compile, free and release of JIT memory, so that it returns to the Cogit as it found it; sljit already ends those paths so.

## Blocking and time slices

PCRE2's match limit counts per start position, so an unanchored search over a long subject can take minutes (with the default limit, 16 KiB of a catastrophic subject took 28 s in the interpreter and 3.75 s with the JIT). A primitive call therefore ends after its time slice, and the image calls again: Ctrl+. works between calls, other processes run, and the WebAssembly worker returns to its host.

**With the JIT** the call is cut into windows of start positions (`pcre2_set_offset_limit`): W positions at a time, W from 1 at the start of each search (the image passes it on between the calls of one search), doubled after a window faster than a quarter of the slice and halved after one slower than half of it, at most `clamp(L / 1000, 1, 65536)`.
A window of W > 1 positions runs with the match limit L / W, so that all its positions together cost at most one position at the full limit; a window that reaches that limit is tried again from the same position with half the W, down to 1, where the full limit applies and a -47 is final, at the position where an unwindowed search reports it. The answers are those of the unwindowed scan (the C tests check it on 48 patterns, with W forced to 1, 2, 3 and 64 and adaptive).
A window never ends on the LF of a CR LF pair (the newlines CRLF, ANY and ANYCRLF) nor before a UTF-8 continuation byte. A limit that falls on a pair ends the window before the pair's CR, and the next window starts on that CR, where `pcre2_match` skips the LF after a failed attempt at the CR exactly as an unwindowed search does; when the unit before the CR is the LF of another pair, the window ends on the CR and the next one tries it again. So a run of CR LF pairs (a Windows file with blank lines) is cut into windows like any other text; continuation bytes join the window (an invalid one matches nothing, so it costs no more than a failed attempt).
**Small match limits make the windows small and slow.** Wmax = L / 1000 ties the windows to the match limit (a window of W positions runs with L / W, and one position must keep at least the work of a thousand match calls), so a limit far below the default cuts a search into many windows of few positions, each one `pcre2_match` call; the answers stay those of the unwindowed scan, only the time grows. Measured in C (`Z\d+` over a 64 MiB ByteString without a `Z`, JIT, 50 ms slices, windowed against unwindowed): L = 10,000,000 (the default) 0.007 s against 0.005 s; L = 100,000 (`PCRE2MatchContext strict`) 0.061 s against 0.005 s (2 calls); L = 10,000 0.589 s against 0.006 s (12 calls); L = 1,000 5.516 s against 0.006 s (111 calls).
Wmax stays L / 1000 (a floor on W would leave a window less than one match call per position).
So keep the match limit at 100,000 (`strict`) or above, where the cost is small (61 ms for 64 MiB), and bound the time of a search with `timeout:` (the time spent in the plugin) and the time slice rather than with a smaller match limit: with the JIT, where the windows are, T(100,000) is about 0.3 ms (0.31 to 0.32 ms in the `engine` lane's catastrophic case), already a small fraction of a 50 ms slice, so a smaller limit hardly shortens a call and multiplies the windows. Where a small limit is wanted for a long subject nonetheless, `timeSlice: 0` turns the windows off (one call, which no slice cuts).

So a call with JIT code lasts about **the time slice + T(L)**, T(L) being one start position at the full match limit: 27 to 30 ms on the machine of the benchmarks with the JIT and the default limit; the C tests' worst call of 64 catastrophic positions after 10,000 cheap ones was 50.5 to 72.7 ms with 50 ms slices, and the CI probe's sliced search takes at most 52 to 54 ms a call.

**Without JIT code** (WebAssembly always; natively with `PHARO_PCRE2_NO_JIT`, the interpreter fallback, `NO_JIT`, a code the JIT refused) there are no windows: PCRE2's interpreter fast-forwards to the next candidate start over the whole rest of the subject, past any offset limit, so windows would rescan the same text again and again. Each step is one `pcre2_match` over the rest of the subject with the full limit, and a call ends at its slice **between matches**. A search that finds no match for a long stretch is one call, bounded only by about `n x T(L)` for a subject of n positions (T(L) about 0.25 s natively and 0.33 s on WebAssembly with the default limit).
Codes that are not windowable behave the same with the JIT: anchored ones (`ANCHORED` or `FIRSTLINE` in `ALLOPTIONS`, explicit or implied by `^`, `\A` or `.*` with DOTALL), those whose pattern contains `\G`, `COMMIT`, `SKIP` or `NOTEMPTY_ATSTART` (a conservative scan of the pattern), and calls with `ANCHORED` or `ENDANCHORED` at match time.
`PCRE2Regex>>#isWindowable` answers whether a regex's ByteString searches are windowed: a windowable code with JIT code, and a match context (its own or `PCRE2 defaultMatchContext`) that uses the JIT with time slices (not `useJit: false`, not `timeSlice: 0`). **For untrusted patterns or subjects, use `PCRE2MatchContext strict`** (match limit 100,000, heap 4 MiB, a timeout of 1 s): T(100,000) is 3.2 to 3.6 ms on WebAssembly.

In the WebAssembly VM the heartbeat reads the clock only every 2000 polls, which the few bytecodes between two calls do not reach: so every scan and substitute call sets the countdown of the poll to 0 (`sliceOver` in `PCRE2Plugin.c`; not only after INCOMPLETE answers, since without the JIT one call that answers END, FULL or an error can last long too), and the next poll reads the clock, sees a Delay that is due, and ends the host's slice (`WASM_SLICE_MS`) when it is over (docs/WebAssembly.md, The heartbeat). Natively the heartbeat thread beats during the call, and nothing is done.
Lane 87 checks it: `(\w+\s?)*$` with MULTILINE and ANYCRLF over 16 KiB of lines of 14 `a`, `!` and LF, with the strict limits and 20 ms slices, gives 3 INCOMPLETE answers with no call over **200 ms** (the threshold: max(200 ms, 1.5 x the worst call of 21.1 ms that the `engine-wasm` lane measured on 2026-12-02); 24.0 ms there on 2026-12-02), and a process waiting on Delays runs meanwhile; it also runs during 20 searches that each answer END in one call.

The image side: a search loops over the calls (`PCRE2ScanOperation`), checks `timeout:` between them (`PCRE2MatchTimeout`), and after an INCOMPLETE answer sends `Processor yield`, so that processes of the same priority run too; the time slice itself is the primitive's.
`timeout:` bounds the time spent **inside the primitive**: the operation sums the elapsed microseconds that the plugin measured for each call on its monotonic clock (`CLOCK_MONOTONIC`, `QueryPerformanceCounter` on Windows): a scan's header [7], a substitution's state [11]; never the wall clock between the calls (so a step of the system clock, by NTP or a resume after sleep, changes nothing), so that a block of `matchesIn:do:` that does real work, or a process that runs after a `Processor yield`, cannot time out a search whose own work is fast (the review's case: 10,000 matches of `\d+` in 2 ms with a block that waits 300 ms every 1,000 matches timed out after 4,096 matches under `strict`; `PCRE2LimitsTest>>#testTimeoutCountsOnlyThePlugin`). Without JIT code there is no call boundary within a stretch without a match, so neither the slice nor `timeout:` cuts it.
`timeSlice: 0` turns the slices and the windows off: one call to the end.

## Tests

- **C tests**: `sh plugins/PCRE2Plugin/tests/run-c-tests.sh --pcre2 <pcre2-10.49.tar.bz2 or tree> --vm-build <native VM tree> --emsdk <emsdk> --mingw-headers <MSYS2 clangarm64 headers> [--build DIR] [--only LIST] [--fuzz-seconds N] [--glue-rounds N]` (about 10 min). It builds PCRE2 in every lane exactly as `cmake/pcre2.cmake` does (the shared tables included) and applies the strict warning set to the plugin's files only.
  Static rules first: R1 (the glue calls only allowed functions of the interpreter proxy, none of the allocators of eden), R2 (`pcre2.h` in the engine's three files only), R3 (no VM header in the engine), R4 (no `printf abort exit pcre2_jit_match pcre2_serialize pcre2_dfa_match pcre2_set_callout pcre2_substring_`), R5 (primitives, rows of the table of builtin exports and accessor depths are the same 12), R6 (`PCRE2_DEBUG` and `SLJIT_DEBUG` never defined), R7 (one `.c` in `src/common`), R10 (no `pcre2_internal.h`) and V (the SHA256 of the 164 files of the tree that the lanes use, `tests/fixtures/pcre2-sources.sha256`).
  Lanes: `engine` (clang `-Wall -Wextra -pedantic -Werror -Wshorten-64-to-32`), `engine-gcc` (`-Wconversion`), `engine-uchar` (`-funsigned-char`), `engine-asan` (ASan, UBSan, leaks), `engine-nojit`, `engine-jitrefused` (every `PROT_EXEC` mapping refused by `--wrap=mmap`: JIT state 1), `engine-wasm` (emcc `-m64`, `-sMEMORY64=2`, node): `enginetest.c` with the same digests of the answers in every lane; `cross-win` (x86_64 and aarch64 MinGW objects, no `-export:` but the 28 names); `glue` (`gluetest.c` against a fake VM, under ASan, as a shared and as a builtin plugin, 100,000 random calls: every contract check, the exact classes of the written objects (G10) and of the read ones (G11), R8, R9 and the state checks with nothing written, and no write into a Symbol, a Bitmap, a BoxedFloat64 or a LargePositiveInteger); `symbols` (exactly the 28 names exported); `upstream` (PCRE2's own `pcre2test` and `pcre2_jit_test` on libraries built this way: 46 runs, the outputs byte-identical to PCRE2's for both widths; test 23 is not run, since the plugin refuses `\C`); `fuzz` (`fuzz_engine.c` with libFuzzer, ASan and UBSan, 60 s per width, after the regression inputs of `tests/fixtures/fuzz8`).
  On 2026-12-02, after the review fixes, the rules and all 12 lanes passed (611 s, the glue lane run again after a test fix) on the machine of the benchmarks: `engine`, `engine-gcc` and `engine-uchar` 10,852 checks each, `engine-asan` 10,848, `engine-nojit` and `engine-jitrefused` 7,039, `engine-wasm` 7,037, 0 failures, with the same digests of the answers in every lane (4,142 compiles, 92,212 scan answers); `cross-win` 59 objects per target, 0 warnings; `upstream` 46 `pcre2test` runs identical, `pcre2_jit_test` passed; `gluetest` 242,186 checks as a shared plugin and 242,203 as a builtin one, 0 failures; `fuzz` 406,426 runs (8-bit) and 282,578 (32-bit) in 60 s each, no crash, leak or sanitizer report.
  On 2026-12-05, with the exact classes of the inputs: the rules, `glue` (`gluetest` 343,168 checks as a shared plugin and 343,185 as a builtin one, 0 failures; with the glue before, the new checks of G11 and G7 fail 176 and 175 times), `symbols` and `cross-win` passed (the engine is unchanged).
  On 2026-12-04, after the decisions D1 to D4 (the exact classes of the outputs in the glue), the rules and all 12 lanes passed again (625 s): the engine lanes as above (10,852, 10,848, 7,039 and 7,037 checks, the same digests), `cross-win` 0 warnings, `upstream` identical, `gluetest` 342,494 checks as a shared plugin and 342,511 as a builtin one, 0 failures (with the glue before D4 it fails G10 and AddressSanitizer stops it), `fuzz` 849,892 runs (8-bit) and 763,683 (32-bit).
- **Smalltalk tests**: `sh plugins/PCRE2Plugin/tests/run-st-tests.sh <vm-dir> <image>`, on Pharo 12, 13, 14 and 15; `PCRE2_TESTDATA_DIR=<pcre2-10.49>/testdata` adds PCRE2's own test data, and `PCRE2_EXPECT_PLUGIN=no` runs with a VM that has no plugin. `PCRE2-Tests` has 19 test classes and 204 runs (the tests of the engine run once with the JIT and once with the interpreter): on 2026-12-05, with the plugin and `PCRE2_TESTDATA_DIR` 204 passed; with `PHARO_PCRE2_NO_JIT=1` and no test data 133 passed and 71 skipped (the `#jit` runs and the two of `PCRE2TestdataTest`); without the plugin 28 passed and 176 skipped, on each of the four (5 to 10 s a run, the load included). `PCRE2PrimitiveContractTest>>testInputClasses` and `testUtf8` fail with the glue before the exact classes of the inputs. `PCRE2TestdataTest` runs `testinput1`/`testoutput1` (2,474 subjects in mode 0 and in mode 2) and `testinput4`/`testoutput4` (1,288 subjects in mode 3 and in mode 1, 1,355 in mode 2, of which 171 differences are allowed, each with its reason: caseless matches above 127 that need UCP outside UTF, group names that are not ASCII, `\N{U+...}`) with no difference, in each engine; `PCRE2RxDifferentialTest` compares 30 patterns on 100 random ASCII subjects with Pharo's Rx.
- **WebAssembly**: lane 87 (`tests/wasm/lanes/87-pcre2.sh`, docs/WebAssembly.md): 8 checks in about 19 s; the suite on node runs 130 and skips 66 (the `#jit` runs and one engine comparison), with PCRE2's test data; in pharo-web 128 and 68 (2026-12-04, after the review fixes of the decisions); on 2026-12-07, on the integrated Phase 2 VM with pcre2.st b72d4b2 (the match cursors and the callouts' tests), 151 and 85 on node (the 84 `#jit` runs and one engine comparison) and 148 and 88 in pharo-web, 8 checks in 30 s; the slice step's 20 searches answering END took 382 ms with 10 ticks of the waiting process (0 before the glue reset the countdown after every call).
- **CI**: the steps "Load the PCRE2Plugin of the zip" of each native job (and "Check the exports of the PCRE2Plugin" on Windows).

## Benchmarks

`PCRE2Benchmark run` (group `Benchmarks`) finds all the matches of four patterns in 1 MB subjects: a ByteString, a WideString with a Greek word now and then, and that text as UTF-8; with PCRE2's JIT, its interpreter and Pharo's Rx (`allRangesOfRegexMatches:`); milliseconds, best of 3, Rx once.
Pharo 15, the native CoInterpreter VM of this branch (clang 18.1.3), Linux x86_64, an Intel Xeon Gold 6238R at 2.2 GHz, 2026-12-02:

| subject | pattern | JIT | interpreter | Rx | matches |
|---|---|---:|---:|---:|---:|
| ByteString | `\d+` | 7.6 | 31.9 | 324.8 | 17566 |
| WideString | `\d+` | 8.0 | 31.5 | 319.2 | 17720 |
| UTF-8 | `\d+` | 11.5 | 36.8 | | 17720 |
| ByteString | `[A-Za-z]+@[a-z]+\.com` | 3.6 | 26.3 | 1606.6 | 5287 |
| WideString | `[A-Za-z]+@[a-z]+\.com` | 4.0 | 24.2 | 1494.9 | 5322 |
| UTF-8 | `[A-Za-z]+@[a-z]+\.com` | 5.9 | 29.1 | | 5322 |
| ByteString | 100 words | 39.1 | 185.3 | 17911.9 | 142133 |
| WideString | 100 words | 41.1 | 181.5 | 18086.8 | 143425 |
| UTF-8 | 100 words | 63.9 | 234.0 | | 143425 |
| ByteString | `pharo`, caseless | 3.3 | 4.6 | 533.8 | 14202 |
| WideString | `pharo`, caseless | 1.9 | 2.5 | 527.5 | 5294 |
| UTF-8 | `pharo`, caseless | 3.4 | 4.2 | | 5294 |

The JIT is 40 to 460 times as fast as Rx, the interpreter 10 to 210 times. A WideString costs about what a ByteString does: neither is converted.
Compiles, in microseconds (mean of 100; JIT, interpreter, Rx): `\d+` 13.2, 4.9, 4.1; the e-mail pattern 12.2, 5.5, 39.0; the 100 words 71.5, 23.8, 123.3; caseless `pharo` 11.0, 5.0, 3.9: the JIT pays for itself after a few hundred characters of subject.
In the C tests, a find-all of `\w+` over 16 MiB of UTF-8 takes 0.123 s with the validated flag, the same as one call with an unlimited buffer, and 4.07 s when every call of 4,096 matches checks the UTF again.
macOS, Windows and arm64 are not measured; nor is the WebAssembly VM beyond its lane.

## Phase 2: match cursors and callouts

- **`PCRE2MatchCursor`** (`matchCursorIn:`, `rangeCursorIn:`; `next`, `nextBatch`, `close`, `atEnd`, `do:`) is the pull form of a scan: its batches grow from 16 matches a call of `primitiveScan` to 4096, so that `take: 1000` makes 6 calls (0.30 ms on Cog against 0.99 ms for the non-local exit from `matchesIn:do:`, whose one call finds 4096 matches), and a full walk costs what `matchesIn:do:` costs. It is a batch source of the contract of `docs/BatchedCursors.md`, through which lazy.st reads a search (`aRegex lazyMatchesIn: aString`).
- **Callouts** (pcre2.st's group `Callouts`: `PCRE2MatchContext>>#callout:`, `PCRE2Options>>#autoCallout:`, `PCRE2Regex>>#callouts`) run a Smalltalk block at each callout of the pattern through the callback kit (`docs/CallbackKit.md`), with `primitiveScanCallouts` and `primitiveCalloutEnumerate` above. A search with callouts runs on a 512 KiB stack of its own over a C copy of the subject (counted against the transient budget), with its own match context, match data and JIT stack, and without time windows (a retried window would run the callouts twice): its match limit and its blocks bound it. A callout costs 754-777 ns natively (gate G-C's T4, 1.5x its 0.5 µs target, accepted by the user); without callouts pcre2.st's benchmarks stay within 2 % (cell medians over 5 link layouts -2.2 % to +2.4 %). On WebAssembly, where the kit has no backend, `callout:` signals `CallbackKitUnavailable`.
- Two contract tests of an older pcre2.st (2d22877, the one of the images released before Phase 2) fail on this plugin on purpose, while its library code works: `PCRE2PrimitiveContractTest>>#testUtf8` (the exact classes of the inputs, above) and `#testCompileChecks`, which expects `PCRE2_AUTO_CALLOUT` to be refused at compile; the plugin allows it since the callouts (work package D6). pcre2.st b72d4b2 has both tests updated.

## Licences

PCRE2 is under the BSD 3-Clause licence with the PCRE2 exception (`LICENCE.md`; © University of Cambridge, Philip Hazel; the JIT © Zoltan Herczeg), and its JIT compiler sljit under the BSD 2-Clause licence (`deps/sljit/LICENSE`).
Native builds install them as `LICENSE.pcre2-plugin` and `LICENSE.sljit` next to the plugin (`Contents/Resources` on macOS), which CI checks (both present, and the first line of `LICENSE.pcre2-plugin` is the `PCRE2 Licence` of `LICENCE.md`); on WebAssembly both are in `THIRD-PARTY-NOTICES.txt` (through the `LICENSES` of the fetch).
The cairo stack's PCRE2, inside libglib and libgit2, is a separate copy of the same archive, with its own notice, `LICENSE.pcre2`, in the same directory.
The plugin is under the MIT licence of this repository, the packages of pcre2.st under the MIT licence.

## Findings in PCRE2 10.49

Found while testing the plugin, to report upstream:

- **`_pcre2_was_newline_8` reads outside a UTF-8 subject** (found by the fuzz lane; reproduced with PCRE2's own API on exact-size heap blocks under AddressSanitizer). With the newline ANY or ANYCRLF and a multiline `^` (or `MATCH_LINE`), it reads the character before a position whole: `BACKCHAR` has no lower bound, and `GETCHAR` reads up to 5 bytes after a lead byte. PCRE2 checks the UTF only from the start offset minus the lookbehind, which does not count that character, and `MATCH_INVALID_UTF` does not check at all; so a subject that starts with a continuation byte is read before its first byte, and one whose last character is cut past its end. The engine matches such subjects (valid UTF-8 does neither) in a tracked copy with 8 zero bytes on each side (`pcEngine.c`, `needsGuard`), for the codes that can reach the function only: mode 1, the newline ANY or ANYCRLF, and a `^` in the pattern, `MATCH_LINE` or a start-of-line code (`PCRE2_INFO_FIRSTCODETYPE` 2: every branch starts with a multiline `^` or a `.*`); `tests/fixtures/fuzz8` keeps three inputs that fail without it.
- **The JIT finds an empty line start between CR and LF** when the offset limit is the LF: `(?m)^` with ANYCRLF on `"a\r\nb"`, from 1 with the limit 2, matches at 2; the interpreter and an unlimited search do not. The windows never end there.
- **With `MATCH_INVALID_UTF`, the JIT and the interpreter differ on empty matches inside a truncated UTF-8 sequence**: the empty pattern on `"a\xE2\x82b"` matches at [2,2) with the JIT, not with the interpreter; `"a\xC3"` at [2,2) at the end. The C tests keep these cases out of the digests that compare the lanes.

## Limitations

- 64-bit VMs only.
- **Not yet** (version 1): partial matching (`PCRE2_PARTIAL_*`, the planned next feature), DFA matching, callouts, the names of `(*MARK)` in results (`$*MARK` expands to nothing), user offset limits, serialized patterns, pattern conversion (globs, POSIX), locale tables, the 16-bit library, inspector and browser extensions.
- Without JIT code (WebAssembly, `PHARO_PCRE2_NO_JIT`) a search is cut only between matches (see Blocking and time slices): use `PCRE2MatchContext strict` for untrusted input.
- `invalidUtf: #skip` (`MATCH_INVALID_UTF`) makes the interpreter check the subject again at every match: a find-all costs O(n x matches) without the JIT (3.9 s for 32,768 matches in 256 KiB).
- In modes 0 and 2 (ByteStrings, and WideStrings by default) group names must be ASCII and `\N{U+hhhh}` is refused: use `\x{hhhh}`, or a WideString pattern with `utf32: true` (a ByteString pattern is compiled in mode 0 at once, whatever `utf32:` says).
- A subject whose units change during a search (between its calls) is outside the contract, but for a ByteString made a WideString, which goes on in mode 2 (`PCRE2ScanOperation`); a UTF subject cannot change in this way, since the image matches a private copy of it (above: the validated flag).
- macOS, Windows and Linux aarch64 are not run here (below).

## What only CI or the user can verify

- macOS x86_64 and arm64: the compile with `-std=c99` (sljit's `MAP_ANON` and `MAP_JIT`), the link, the load, the JIT and its write protection next to the Cogit's code zone, the probe of `ci-load.st`, the licences in `Contents/Resources`, the exported names (`nm -gU`).
- Windows x86_64 and arm64: the link, the load, the JIT, the name of the DLL (`PCRE2Plugin.dll` or `libPCRE2Plugin.dll`), its exports and imports (`objdump -p`), the licences in the zip; compiling is checked here (`cross-win`).
- Linux aarch64: the JIT and the probe.
- Lane 87's timings on GitHub's runners.
- The batteries job and the checkout of the submodule by the WebAssembly job: both need pcre2.st on GitHub first.
- The browsers' stacks for deep patterns (the 144 KiB guard was measured in node).
