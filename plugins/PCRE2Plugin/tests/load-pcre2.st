"load-pcre2.st - load PCRE2 with Metacello from the submodule plugins/PCRE2Plugin/pcre2.st
(github.com/massimo-nocentini/pcre2.st), whose BaselineOfPCRE2 has the groups Core (PCRE2: the
facade, the compiled regexes, their matches, substitution, splitting, UTF-8 subjects, the
conveniences on String and Text, the primitives and the errors), Tests (PCRE2-Tests), Benchmarks
(PCRE2-Benchmarks) and default (Core Tests).  The submodule's commit is the version of the
Smalltalk code that goes with this plugin (docs/PCRE2.md).

	PCRE2_PLUGIN_DIR=<repository>/plugins/PCRE2Plugin PCRE2_GROUPS='Core Tests' \
	pharo --headless X.image --no-default-preferences st --save --quit load-pcre2.st

PCRE2_PLUGIN_DIR     the directory of the plugin (the st command of Pharo 15 takes nothing but
                     its file, so the directories come in the environment); by default the
                     directory above the one of this file, when the command line names it
PCRE2_ST_DIR         the repository of the Smalltalk code, by default pcre2.st in that directory
PCRE2_GROUPS         the groups to load, separated by spaces ('Core Tests' by default)
PCRE2_EXPECT_PLUGIN  yes, no or any (the default): whether the image must find the plugin

It prints

	PCRE2: loaded, protocol 1, plugin PCRE2Plugin 1.0 pcre2 10.49 <platform> <jit or interp>

(or 'PCRE2: loaded, no plugin'), then the groups and packages loaded, and the test packages
loaded ('PCRE2: test packages <name>...', which tests/run-st-tests.sh runs).  It exits with
status 1, before the image is saved, when the submodule is missing, a load fails,
PCRE2Primitives protocol is not 1, the plugin is expected and the image does not find it, the
plugin is not expected and the image finds it, a known pattern does not compile and scan as it
must (through the primitives and through PCRE2), a method of a PCRE2 package uses an undeclared
variable, or an extension method of a PCRE2 package (on a class that no PCRE2 package defines)
has a selector that does not begin with pcre2: nothing of Pharo is overridden.  Metacello's
warnings are printed and resumed.  Metacello makes UUIDs for the packages it loads: the VM needs
its UUIDPlugin.  No exclamation mark in this file: the chunk reader of st would split there."

| environment out fail lineEnd plugin script repository groups expect packages tests methods ownClasses undeclared extensions primitives info context infoWords handle buffer answer facade |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
fail := [ :message |
	Stdio stderr nextPutAll: 'load-pcre2: '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
plugin := (environment at: 'PCRE2_PLUGIN_DIR' ifAbsent: [ nil ])
	ifNil: [
		"the directory above this file's, when the command line names it"
		script := CommandLineArguments new arguments
			detect: [ :each | each endsWith: 'load-pcre2.st' ]
			ifNone: [ fail value: 'PCRE2_PLUGIN_DIR is not set' ].
		script asFileReference asAbsolute parent parent ]
	ifNotNil: [ :path | path asFileReference ].
repository := ((environment at: 'PCRE2_ST_DIR' ifAbsent: [ nil ])
	ifNil: [ plugin / 'pcre2.st' ]
	ifNotNil: [ :path | path asFileReference ]) / 'src'.
(repository / 'BaselineOfPCRE2') isDirectory ifFalse: [
	fail value: 'no ' , (repository / 'BaselineOfPCRE2') fullName
		, ': git submodule update --init plugins/PCRE2Plugin/pcre2.st' ].
groups := ((environment at: 'PCRE2_GROUPS' ifAbsent: [ 'Core Tests' ]) substrings: ' ') asArray.
groups ifEmpty: [ fail value: 'PCRE2_GROUPS names no group' ].
expect := environment at: 'PCRE2_EXPECT_PLUGIN' ifAbsent: [ 'any' ].
expect ifEmpty: [ expect := 'any' ].
(#( 'yes' 'no' 'any' ) includes: expect) ifFalse: [
	fail value: 'PCRE2_EXPECT_PLUGIN is yes, no or any, not ' , expect printString ].

[ [ Metacello new
	baseline: 'PCRE2';
	repository: 'tonel://' , repository fullName;
	load: groups ]
	on: Warning
	do: [ :warning |
		out nextPutAll: 'PCRE2: '; nextPutAll: warning class name; nextPutAll: ' ';
			nextPutAll: (warning messageText ifNil: [ '' ]) asString; nextPutAll: lineEnd; flush.
		warning resume ] ]
	on: Error
	do: [ :error | fail value: 'loading ' , groups printString , ': ' , error description ].

primitives := Smalltalk globals at: #PCRE2Primitives ifAbsent: [ fail value: 'no PCRE2Primitives after the load' ].
primitives protocol = 1 ifFalse: [ fail value: 'PCRE2Primitives protocol is ' , primitives protocol printString , ', not 1' ].
info := primitives pluginInfo.
(expect = 'yes' and: [ info isNil ]) ifTrue: [ fail value: 'the image finds no PCRE2Plugin (PCRE2_EXPECT_PLUGIN=yes)' ].
(expect = 'no' and: [ info notNil ]) ifTrue: [ fail value: 'the image finds a PCRE2Plugin (PCRE2_EXPECT_PLUGIN=no): ' , info printString ].
info ifNotNil: [
	"a known pattern, through the primitives: \d+ in mode 0 (newline ANYCRLF, JIT) on 'a12b345'"
	context := WordArray new: 8.
	context at: 1 put: 5; at: 6 put: 1.
	infoWords := WordArray new: 16.
	handle := primitives primCompile: '\d+' mode: 0 options: 0 context: context info: infoWords.
	(handle isInteger and: [ handle >= (1 bitShift: 56) ]) ifFalse: [ fail value: 'the compile of \d+ answered ' , handle printString ].
	buffer := WordArray new: 44.
	answer := primitives primScan: handle subject: 'a12b345' from: 0 options: 0 limits: (WordArray new: 8) max: 16 into: buffer.
	(answer = 0 and: [ (buffer at: 1) = 2 and: [ (buffer copyFrom: 13 to: 16) asArray = #( 1 3 4 7 ) ] ])
		ifFalse: [ fail value: 'the scan of a12b345 answered ' , answer printString , ' ' , buffer asArray printString ].
	primitives primFree: handle.
	"and through PCRE2"
	facade := Smalltalk globals at: #PCRE2.
	answer := [ ((facade compile: '(\d+)') matchingRangesIn: 'a12b345') ]
		on: Error
		do: [ :error | error description ].
	answer = { 2 to: 3. 5 to: 7 } ifFalse: [ fail value: 'the ranges of (\d+) in a12b345 are ' , answer printString ] ].

packages := (PackageOrganizer default packageNames select: [ :each | each beginsWith: 'PCRE2' ]) asSortedCollection asArray.
tests := packages select: [ :each | each endsWith: 'Tests' ].
methods := packages flatCollect: [ :each | each asPackage methods ].
undeclared := methods select: [ :method | method usesUndeclareds ].
undeclared ifNotEmpty: [
	fail value: 'undeclared variables in ' , (undeclared collect: [ :method | method printString ]) asArray printString ].
"every extension selector on a class of no PCRE2 package begins with pcre2"
ownClasses := (packages flatCollect: [ :each | each asPackage definedClasses ]) asIdentitySet.
extensions := (packages flatCollect: [ :each | each asPackage extensionMethods ]) reject: [ :method |
	(ownClasses includes: method methodClass instanceSide) or: [ method selector beginsWith: 'pcre2' ] ].
extensions ifNotEmpty: [
	fail value: 'extension selectors without pcre2: ' , (extensions collect: [ :method | method printString ]) asArray printString ].

info
	ifNil: [ out nextPutAll: 'PCRE2: loaded, no plugin' ]
	ifNotNil: [
		out
			nextPutAll: 'PCRE2: loaded, protocol '; nextPutAll: primitives protocol printString;
			nextPutAll: ', plugin '; nextPutAll: (info at: 2);
			nextPutAll: ' pcre2 '; nextPutAll: (info at: 3);
			nextPutAll: ' '; nextPutAll: (info at: 4);
			nextPutAll: ((info at: 5) = 0 ifTrue: [ ' jit' ] ifFalse: [ ' interp' ]) ].
out
	nextPutAll: lineEnd;
	nextPutAll: 'PCRE2: groups '; nextPutAll: groups printString;
	nextPutAll: ', packages '; nextPutAll: packages printString; nextPutAll: lineEnd;
	nextPutAll: 'PCRE2: test packages'.
tests do: [ :each | out nextPutAll: ' '; nextPutAll: each ].
out nextPutAll: lineEnd; flush.
