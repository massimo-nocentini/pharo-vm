"Load the third-party libraries that the VM's cairo stack bundles besides cairo (docs/CairoStack.md,
features git, sdl2, sdl3, archive and ffi), as the CI jobs do with the VMMaker image (Pharo 14).  The
file is self-contained: it uses the image's own bindings (LGitLibrary and Iceberg, SDL2 and OSWindow,
uFFI callbacks) and compiles the few callouts the images lack (ffiCall:module:) into the class side of
a probe class PCSCiDeps.

Each library is resolved by the image's finder, by the names the images use (LGitLibrary,
SDL2Library) or by the bundle's own names (SDL3, libarchive, libssh2 on Windows), and must lie inside
the VM bundle: the directory of the VM on Linux and Windows, Contents/MacOS/Plugins on macOS.

1. LibGit2: LGitLibrary uniqueInstance (its version), git_libgit2_feature_backend for HTTPS and SSH,
   libssh2_version through the libgit2 module (on Windows through libssh2-1.dll: GetProcAddress does
   not search a module's imports).  Then the layouts of the LGit structures are computed again for
   the libgit2 that is loaded (FFIStructure compileFields:withAccessors: #never, twice, so that nested
   structures come first), and the ones that changed are printed on a line 'LibGit2 relayout ...':
   an image keeps the layouts of the libgit2 it ran when its LibGit classes were initialized, and the
   VMMaker image, which cmake/vmmaker.cmake makes with a VM whose libgit2 is 1.4, has a 408-byte
   LGitCloneOptions for the 416 bytes that git_clone_options_init of 1.9 writes: the 8 bytes past it
   corrupt the C heap (an https clone then aborts in free()).  Then, through Iceberg's
   IceLibgitRepository, in a temporary
   directory: a new repository with a first commit, a clone of it by a file:// URL (the HEAD of the
   clone must be that commit) and a second commit in the clone, whose parent must be the first.  The
   user name and e-mail are written into each repository's own .git/config, so that the user's
   ~/.gitconfig does not matter.
2. SDL2: SDL2Library uniqueInstance, SDL2 version, then an OSWindow (64x32, hidden) through an
   OSSDL2Driver (the image's current driver when it is one; headless, Pharo 15 chooses
   OSNullWindowDriver, and then a new OSSDL2Driver), whose backend window must be SDL2's, on the
   video driver SDL_VIDEODRIVER selects (offscreen in CI; x11 under Xvfb), and
   SDL_GetCurrentVideoDriver.
3. SDL3: SDL_GetVersion of the bundled SDL3 (nothing of the images binds SDL3).
4. LibArchive: archive_version_number and archive_version_details of the bundled libarchive (none on
   Windows: 'LibArchive not bundled').
5. LibFFI: qsort of the C library over 1000 random 32-bit integers with an FFICallback (ThreadedFFI's
   callbacks on the libffi the VM links) as the comparator; the result must be sorted.
6. Child (not on Windows): a child process started from the image (LibC system:) writes its
   LD_LIBRARY_PATH and DYLD_LIBRARY_PATH; neither may name the VM's library directory.

With CI_DEPS_HTTPS_URL set, part 1 also clones that https URL through Iceberg and prints
'LibGit2 https ok <head>' or 'LibGit2 https error <class>: <message>' (the CI job runs it in a
container without libssl, where libgit2 must load, clone by file://, and report that the SSL
libraries could not be loaded).

Prints one line per part:

	LibGit2 relayout none | LibGit2 relayout <class> <old size>-><new size> ...
	LibGit2 ok libgit2 <x.y.z> https <backend> ssh libssh2 <x.y.z> clone file ok commit ok
	SDL2 ok <x.y.z> driver <driver> window ok
	SDL3 present <x.y.z>
	LibArchive present <x.y.z> details <archive_version_details>
	LibFFI ok callbacks 1000 calls <n>
	Child ok LD_LIBRARY_PATH '<value>' DYLD_LIBRARY_PATH '<value>'

or '<Part> FAILED <reason>', or '<Part> not bundled' when the VM bundle has no such library (the
CI jobs decide which parts are required), and exits 0: the CI jobs grep the lines.  It exits 1 only
on an internal error of this script."

| lineEnd say internal oneLine isWindows isMac platform vmDir libDir sep finder normalize dirOf inside
  locate quote probe compile libgit2Part sdl2Part sdl3Part archivePart ffiPart childPart tmpRoot
  writeUser fileUrl relayout |
lineEnd := OSPlatform current lineEnding.
say := [ :message | Stdio stdout nextPutAll: message; nextPutAll: lineEnd; flush ].
oneLine := [ :message | (message asString copyReplaceAll: String cr with: ' ') copyReplaceAll: String lf with: ' ' ].
internal := [ :message |
	say value: 'ci-deps internal error: ' , (oneLine value: message).
	Smalltalk exitFailure ].

[
isWindows := OSPlatform current isWindows.
isMac := OSPlatform current isMacOS.
platform := isWindows ifTrue: [ #win ] ifFalse: [ isMac ifTrue: [ #mac ] ifFalse: [ #unix ] ].
vmDir := Smalltalk vm directory.
"on macOS Smalltalk vm directory is the directory of Pharo.app; the libraries are in
Contents/MacOS/Plugins, as in FFIMacLibraryFinder>>basePaths"
libDir := isMac
	ifTrue: [ (Smalltalk vm binary parent / 'Plugins') fullName ]
	ifFalse: [ vmDir asFileReference fullName ].
sep := isWindows ifTrue: [ '\' ] ifFalse: [ '/' ].
finder := isWindows
	ifTrue: [ FFIWindowsLibraryFinder new ]
	ifFalse: [ isMac ifTrue: [ FFIMacLibraryFinder new ] ifFalse: [ FFIUnix64LibraryFinder new ] ].

"a directory or file name to compare (Windows: no \\?\ prefix, any case)"
normalize := [ :path | | p |
	p := path asString.
	(p beginsWith: '\\?\') ifTrue: [ p := p allButFirst: 4 ].
	p := p asFileReference fullName.
	isWindows ifTrue: [ p := (p copyReplaceAll: '/' with: '\') asLowercase ].
	p ].
dirOf := [ :path | | p i |
	p := path asString.
	i := (p lastIndexOf: $/) max: (isWindows ifTrue: [ p lastIndexOf: $\ ] ifFalse: [ 0 ]).
	i = 0 ifTrue: [ '' ] ifFalse: [ p first: i - 1 ] ].
"an error when the library at path is not inside the bundle"
inside := [ :path :name |
	(normalize value: (dirOf value: path)) = (normalize value: libDir)
		ifFalse: [ self error: name , ' resolves to ' , path asString , ', not inside the VM bundle (' , libDir , ')' ] ].
"the path of the first of names that is a file of the bundle, resolved by the finder; nil when the
bundle has none of them"
locate := [ :names | | present |
	present := names select: [ :each | (libDir , sep , each) asFileReference exists ].
	present
		ifEmpty: [ nil ]
		ifNotEmpty: [ | path |
			path := finder findAnyLibrary: present.
			inside value: path value: present first.
			path ] ].

quote := [ :aString | aString asString copyReplaceAll: '''' with: '''''' ].
"the probe class; compile: the callouts of { header. signature } into the module at aPath"
probe := (Object << #PCSCiDeps) package: 'CairoStack-CI'; install.
compile := [ :pairs :aPath |
	pairs do: [ :pair |
		probe class
			compile: pair first , '
	^ self ffiCall: #(' , pair second , ') module: ''' , (quote value: aPath) , ''''
			classified: 'ci-deps' ] ].

tmpRoot := FileLocator temp asFileReference
	/ ('ci-deps-' , Time millisecondClockValue printString , '-' , (SharedRandom globalGenerator nextInteger: 1000000) printString).
"Iceberg's commits take the signature of the repository's configuration"
writeUser := [ :repoDir | | config |
	config := repoDir / '.git' / 'config'.
	config exists ifFalse: [ self error: 'no ' , config fullName ].
	config writeStreamDo: [ :out |
		out setToEnd.
		out nextPutAll: '[user]'; lf; tab; nextPutAll: 'name = ci-deps'; lf; tab; nextPutAll: 'email = ci-deps@example.invalid'; lf ] ].
fileUrl := [ :dir |
	isWindows
		ifTrue: [ 'file:///' , (dir fullName copyReplaceAll: '\' with: '/') ]
		ifFalse: [ 'file://' , dir fullName ] ].

"the LGit structures whose layout changes when computed for the loaded libgit2 (each as
'<class> <old>-><new>'); their accessors read the OFFSET_ class variables, which this updates"
relayout := [ | classes before changed |
	classes := (FFIStructure allSubclasses select: [ :each | each name beginsWith: 'LGit' ]) asArray.
	before := classes collect: [ :each | [ each byteSize ] on: Error do: [ :e | e return: nil ] ].
	2 timesRepeat: [
		classes do: [ :each |
			[ each compileFields: each fields withAccessors: #never ] on: Error do: [ :e | e return: nil ] ] ].
	changed := OrderedCollection new.
	classes with: before do: [ :each :old | | new |
		new := [ each byteSize ] on: Error do: [ :e | e return: nil ].
		new = old ifFalse: [ changed add: each name , ' ' , old printString , '->' , new printString ] ].
	changed asArray sort ].

libgit2Part := [
	[ | lib path version https ssh ssh2 src srcRepo first dst dstRepo second url |
		lib := LGitLibrary uniqueInstance.
		path := lib libraryName.
		(path isNil or: [ path isEmpty ]) ifTrue: [ self error: 'LGitLibrary found no libgit2' ].
		inside value: path value: 'libgit2'.
		version := '.' join: (lib version collect: [ :each | each printString ]).
		compile value: #( #( 'featureBackend: feature' 'String git_libgit2_feature_backend (int feature)' ) ) value: path.
		https := probe featureBackend: 2.
		ssh := probe featureBackend: 4.
		https ifNil: [ self error: 'libgit2 ' , version , ' has no HTTPS backend' ].
		ssh ifNil: [ self error: 'libgit2 ' , version , ' has no SSH backend' ].
		"(the image's own LGitLibrary>>libssh2_version has an untyped literal in Pharo 13)"
		compile
			value: #( #( 'libssh2Version: required' 'String libssh2_version (int required)' ) )
			value: (isWindows
				ifTrue: [
					(locate value: #( 'libssh2-1.dll' ))
						ifNil: [ self error: 'no libssh2-1.dll in the VM bundle' ] ]
				ifFalse: [ path ]).
		ssh2 := probe libssh2Version: 0.
		ssh2 ifNil: [ self error: 'libssh2_version answered NULL' ].
		"the layouts of the LGit structures for this libgit2"
		say value: 'LibGit2 relayout ' , (relayout value ifEmpty: [ 'none' ] ifNotEmpty: [ :changed | ' ' join: changed ]).
		"a repository and its first commit"
		src := tmpRoot / 'src'.
		srcRepo := IceRepositoryCreator new
			location: src;
			subdirectory: '';
			createNewRepositoryNamed: 'ci-deps-src'.
		writeUser value: src.
		(src / 'first.txt') writeStreamDo: [ :out | out nextPutAll: 'first'; lf ].
		srcRepo addFileToIndex: 'first.txt'.
		first := srcRepo commitIndexWithMessage: 'ci-deps: first' andParents: #().
		srcRepo headCommit id = first id ifFalse: [ self error: 'the HEAD of the new repository is not its first commit' ].
		"its clone by file://"
		dst := tmpRoot / 'dst'.
		dstRepo := IceRepositoryCreator new
			remote: (IceGitRemote url: (fileUrl value: src));
			location: dst;
			createRepository.
		dstRepo headCommit id = first id
			ifFalse: [ self error: 'the clone''s HEAD is ' , dstRepo headCommit id asString , ', not ' , first id asString ].
		"a second commit in the clone"
		writeUser value: dst.
		(dst / 'second.txt') writeStreamDo: [ :out | out nextPutAll: 'second'; lf ].
		dstRepo addFileToIndex: 'second.txt'.
		second := dstRepo commitIndexWithMessage: 'ci-deps: second' andParents: { dstRepo headCommit }.
		second id = first id ifTrue: [ self error: 'the second commit has the id of the first' ].
		dstRepo headCommit id = second id ifFalse: [ self error: 'the clone''s HEAD is not the second commit' ].
		(second ancestorIds asArray = { first id })
			ifFalse: [ self error: 'the parents of the second commit are ' , second ancestorIds asArray printString ].
		say value: 'LibGit2 ok libgit2 ' , version , ' https ' , https , ' ssh ' , ssh , ' ' , ssh2 , ' clone file ok commit ok'.
		"the optional https clone"
		url := OSEnvironment current at: 'CI_DEPS_HTTPS_URL' ifAbsent: [ '' ].
		url ifNotEmpty: [
			say value: ([ | repo |
				repo := IceRepositoryCreator new
					remote: (IceGitRemote url: url);
					location: tmpRoot / 'https';
					createRepository.
				'LibGit2 https ok ' , repo headCommit id asString ]
					on: Error
					do: [ :error | 'LibGit2 https error ' , error class name , ': ' , (oneLine value: error messageText) ]) ] ]
		on: Error
		do: [ :error | say value: 'LibGit2 FAILED ' , (oneLine value: error description) ] ].

sdl2Part := [
	[ | path version window driver sdlDriver |
		path := locate value: ({ #unix -> #( 'libSDL2-2.0.so.0' ). #mac -> #( 'libSDL2.dylib' 'libSDL2-2.0.0.dylib' ). #win -> #( 'SDL2.dll' ) } asDictionary at: platform).
		path
			ifNil: [ say value: 'SDL2 not bundled' ]
			ifNotNil: [ | v |
				inside value: SDL2Library uniqueInstance libraryName value: 'SDL2 (SDL2Library)'.
				v := SDL2 version.
				version := v major printString , '.' , v minor printString , '.' , v patch printString.
				compile value: #( #( 'sdl2CurrentVideoDriver' 'String SDL_GetCurrentVideoDriver ()' ) ) value: path.
				"the driver the image chose, if it is SDL2's (headless, Pharo 15 chooses OSNullWindowDriver)"
				sdlDriver := OSWindowDriver current.
				(sdlDriver isKindOf: OSSDL2Driver) ifFalse: [ sdlDriver := OSSDL2Driver new ].
				window := OSWindow createWithAttributes: (OSWindowAttributes new
					title: 'ci-deps';
					extent: 64 @ 32;
					visible: false;
					preferableDriver: sdlDriver;
					yourself).
				[ window isValid ifFalse: [ self error: 'SDL2 ' , version , ': the OSWindow is not valid' ].
				  (window backendWindow isKindOf: OSSDL2BackendWindow)
					ifFalse: [ self error: 'SDL2 ' , version , ': the OSWindow is a ' , window backendWindow class name ].
				  driver := probe sdl2CurrentVideoDriver.
				  (driver isNil or: [ driver isEmpty ]) ifTrue: [ self error: 'SDL2 ' , version , ': no current video driver' ] ]
					ensure: [ [ window destroy ] on: Error do: [ :e | e return: nil ] ].
				say value: 'SDL2 ok ' , version , ' driver ' , driver , ' window ok' ] ]
		on: Error
		do: [ :error | say value: 'SDL2 FAILED ' , (oneLine value: error description) ] ].

sdl3Part := [
	[ | path v |
		path := locate value: ({ #unix -> #( 'libSDL3.so.0' ). #mac -> #( 'libSDL3.0.dylib' ). #win -> #( 'SDL3.dll' ) } asDictionary at: platform).
		path
			ifNil: [ say value: 'SDL3 not bundled' ]
			ifNotNil: [
				compile value: #( #( 'sdl3Version' 'int SDL_GetVersion ()' ) ) value: path.
				v := probe sdl3Version.
				v >= 3000000 ifFalse: [ self error: 'SDL_GetVersion of ' , path , ' answers ' , v printString ].
				say value: 'SDL3 present ' , (v // 1000000) printString , '.' , (v // 1000 \\ 1000) printString , '.' , (v \\ 1000) printString ] ]
		on: Error
		do: [ :error | say value: 'SDL3 FAILED ' , (oneLine value: error description) ] ].

archivePart := [
	[ | path v details |
		path := locate value: ({ #unix -> #( 'libarchive.so.13' ). #mac -> #( 'libarchive.13.dylib' ). #win -> #( 'libarchive-13.dll' 'archive.dll' ) } asDictionary at: platform).
		path
			ifNil: [ say value: 'LibArchive not bundled' ]
			ifNotNil: [
				compile
					value: #(
						#( 'archiveVersionNumber' 'int archive_version_number ()' )
						#( 'archiveVersionDetails' 'String archive_version_details ()' ) )
					value: path.
				v := probe archiveVersionNumber.
				details := probe archiveVersionDetails.
				v >= 3000000 ifFalse: [ self error: 'archive_version_number of ' , path , ' answers ' , v printString ].
				say value: 'LibArchive present ' , (v // 1000000) printString , '.' , (v // 1000 \\ 1000) printString , '.' , (v \\ 1000) printString ,
					' details ' , (oneLine value: details) ] ]
		on: Error
		do: [ :error | say value: 'LibArchive FAILED ' , (oneLine value: error description) ] ].

ffiPart := [
	[ | size values random calls callback sorted |
		size := 1000.
		random := Random seed: 42.
		values := FFIExternalArray externalNewType: 'int32' size: size.
		calls := 0.
		[
			1 to: size do: [ :i | values at: i put: (random nextInteger: 2000000) - 1000000 ].
			callback := FFICallback
				signature: #(int (const void *a, const void *b))
				block: [ :a :b | | x y |
					calls := calls + 1.
					x := a signedLongAt: 1.
					y := b signedLongAt: 1.
					x < y ifTrue: [ -1 ] ifFalse: [ x > y ifTrue: [ 1 ] ifFalse: [ 0 ] ] ].
			FFICallback primQsort: values with: size with: 4 with: callback.
			sorted := (1 to: size) collect: [ :i | values at: i ] ]
			ensure: [ values free ].
		(sorted isSorted and: [ calls >= (size - 1) ])
			ifFalse: [ self error: 'qsort with ' , calls printString , ' callbacks did not sort' ].
		say value: 'LibFFI ok callbacks ' , size printString , ' calls ' , calls printString ]
		on: Error
		do: [ :error | say value: 'LibFFI FAILED ' , (oneLine value: error description) ] ].

childPart := [
	isWindows ifFalse: [
		[ | file status text lines forbidden |
			file := tmpRoot / 'child-env.txt'.
			status := LibC uniqueInstance system:
				'printf ''%s\n%s\n'' "$LD_LIBRARY_PATH" "$DYLD_LIBRARY_PATH" > ''' , (file fullName copyReplaceAll: '''' with: '''\''''') , ''''.
			status = 0 ifFalse: [ self error: 'system() answered ' , status printString ].
			text := file contents.
			lines := text lines , #( '' '' ).
			"every directory of the two paths, without its . and .. (the launcher makes its
			directory from $0)"
			forbidden := { libDir. vmDir asFileReference fullName } collect: [ :each | each asFileReference canonicalize fullName ].
			(lines first: 2) do: [ :path |
				(path substrings: ':') do: [ :entry |
					(forbidden includes: entry asFileReference canonicalize fullName)
						ifTrue: [ self error: 'the child''s environment names ' , entry , ': ' , (oneLine value: text) ] ] ].
			say value: 'Child ok LD_LIBRARY_PATH ''' , lines first , ''' DYLD_LIBRARY_PATH ''' , lines second , '''' ]
			on: Error
			do: [ :error | say value: 'Child FAILED ' , (oneLine value: error description) ] ] ].

tmpRoot ensureCreateDirectory.
[
	libgit2Part value.
	sdl2Part value.
	sdl3Part value.
	archivePart value.
	ffiPart value.
	childPart value ]
	ensure: [ [ tmpRoot ensureDeleteAll ] on: Error do: [ :e | e return: nil ] ]
] on: Error do: [ :error | internal value: error description ].

Smalltalk snapshot: false andQuit: true.
