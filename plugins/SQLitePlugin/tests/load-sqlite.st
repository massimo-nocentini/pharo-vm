"load-sqlite.st - load SQLite with Metacello from the submodule plugins/SQLitePlugin/sqlite.st
(github.com/massimo-nocentini/sqlite.st), whose BaselineOfSQLite has the groups Core (SQLite: the
facade, connections, statements, cursors and rows, limits, values, the primitives and the errors),
Tests (SQLite-Tests), Benchmarks (SQLite-Benchmarks) and default (Core Tests).  The submodule's
commit is the version of the Smalltalk code that goes with this plugin (docs/SQLite.md).

	SQLITE_PLUGIN_DIR=<repository>/plugins/SQLitePlugin SQLITE_GROUPS='Core Tests' \
	pharo --headless X.image --no-default-preferences st --save --quit load-sqlite.st

SQLITE_PLUGIN_DIR     the directory of the plugin (the st command of Pharo 15 takes nothing but
                      its file, so the directories come in the environment); by default the
                      directory above the one of this file, when the command line names it
SQLITE_ST_DIR         the repository of the Smalltalk code, by default sqlite.st in that directory
SQLITE_GROUPS         the groups to load, separated by spaces ('Core Tests' by default)
SQLITE_EXPECT_PLUGIN  yes, no or any (the default): whether the image must find the plugin

It prints

	SQLite: loaded, protocol 1, plugin SQLitePlugin 1.0 sqlite 3.54.1 <platform> <host>

(or 'SQLite: loaded, no plugin'), then the groups and packages loaded, and the test packages
loaded ('SQLite: test packages <name>...', which tests/run-st-tests.sh runs).  It exits with
status 1, before the image is saved, when the submodule is missing, a load fails,
SQLitePrimitives protocol is not 1, the plugin is expected and the image does not find it, the
plugin is not expected and the image finds it, a known statement does not run as it must
(through the primitives and through SQLite), a method of a SQLite package uses an undeclared
variable, or an extension method of a SQLite package (on a class that no SQLite package defines)
has a selector that does not begin with sqlite: nothing of Pharo is overridden.  Metacello's
warnings are printed and resumed.  Metacello makes UUIDs for the packages it loads: the VM needs
its UUIDPlugin.  No exclamation mark in this file: the chunk reader of st would split there."

| environment out fail lineEnd plugin script repository groups expect packages tests methods ownClasses undeclared extensions primitives info db stmt infoWords values header limits answer facade |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
fail := [ :message |
	Stdio stderr nextPutAll: 'load-sqlite: '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
plugin := (environment at: 'SQLITE_PLUGIN_DIR' ifAbsent: [ nil ])
	ifNil: [
		"the directory above this file's, when the command line names it"
		script := CommandLineArguments new arguments
			detect: [ :each | each endsWith: 'load-sqlite.st' ]
			ifNone: [ fail value: 'SQLITE_PLUGIN_DIR is not set' ].
		script asFileReference asAbsolute parent parent ]
	ifNotNil: [ :path | path asFileReference ].
repository := ((environment at: 'SQLITE_ST_DIR' ifAbsent: [ nil ])
	ifNil: [ plugin / 'sqlite.st' ]
	ifNotNil: [ :path | path asFileReference ]) / 'src'.
(repository / 'BaselineOfSQLite') isDirectory ifFalse: [
	fail value: 'no ' , (repository / 'BaselineOfSQLite') fullName
		, ': git submodule update --init plugins/SQLitePlugin/sqlite.st' ].
groups := ((environment at: 'SQLITE_GROUPS' ifAbsent: [ 'Core Tests' ]) substrings: ' ') asArray.
groups ifEmpty: [ fail value: 'SQLITE_GROUPS names no group' ].
expect := environment at: 'SQLITE_EXPECT_PLUGIN' ifAbsent: [ 'any' ].
expect ifEmpty: [ expect := 'any' ].
(#( 'yes' 'no' 'any' ) includes: expect) ifFalse: [
	fail value: 'SQLITE_EXPECT_PLUGIN is yes, no or any, not ' , expect printString ].

[ [ Metacello new
	baseline: 'SQLite';
	repository: 'tonel://' , repository fullName;
	load: groups ]
	on: Warning
	do: [ :warning |
		out nextPutAll: 'SQLite: '; nextPutAll: warning class name; nextPutAll: ' ';
			nextPutAll: (warning messageText ifNil: [ '' ]) asString; nextPutAll: lineEnd; flush.
		warning resume ] ]
	on: Error
	do: [ :error | fail value: 'loading ' , groups printString , ': ' , error description ].

primitives := Smalltalk globals at: #SQLitePrimitives ifAbsent: [ fail value: 'no SQLitePrimitives after the load' ].
primitives protocol = 1 ifFalse: [ fail value: 'SQLitePrimitives protocol is ' , primitives protocol printString , ', not 1' ].
info := primitives pluginInfo.
(expect = 'yes' and: [ info isNil ]) ifTrue: [ fail value: 'the image finds no SQLitePlugin (SQLITE_EXPECT_PLUGIN=yes)' ].
(expect = 'no' and: [ info notNil ]) ifTrue: [ fail value: 'the image finds a SQLitePlugin (SQLITE_EXPECT_PLUGIN=no): ' , info printString ].
info ifNotNil: [
	"a known statement, through the primitives: SELECT 41 + 1, 'a' in an in-memory database"
	db := primitives primOpen: ':memory:' flags: 2 vfs: nil.
	(primitives isHandle: db) ifFalse: [ fail value: 'the open of :memory: answered ' , db printString ].
	infoWords := WordArray new: 8.
	stmt := primitives primPrepare: db sql: 'SELECT 41 + 1, ''a''' from: 0 flags: 0 timeout: 10000 info: infoWords.
	(primitives isHandle: stmt) ifFalse: [ fail value: 'the prepare answered ' , stmt printString ].
	values := Array new: 2.
	limits := WordArray new: 8.
	limits at: 2 put: 16rFFFFFFFF; at: 3 put: 10000.
	header := WordArray new: 10.
	answer := primitives primStep: stmt into: values max: 1 limits: limits header: header wide: WideString new.
	(answer = 100 and: [ values = #( 42 'a' ) ])
		ifFalse: [ fail value: 'the step answered ' , answer printString , ' ' , values printString ].
	primitives primRelease: db.
	"and through SQLite"
	facade := Smalltalk globals at: #SQLite.
	answer := [ (facade respondsTo: #memory)
		ifTrue: [ | connection | connection := facade memory. [ connection valueOf: 'SELECT sqlite_version()' ] ensure: [ connection close ] ]
		ifFalse: [ facade version ] ]
		on: Error
		do: [ :error | error description ].
	answer = '3.54.1' ifFalse: [ fail value: 'SQLite answered the version ' , answer printString ] ].

packages := (PackageOrganizer default packageNames select: [ :each | each beginsWith: 'SQLite' ]) asSortedCollection asArray.
tests := packages select: [ :each | each endsWith: 'Tests' ].
methods := packages flatCollect: [ :each | each asPackage methods ].
undeclared := methods select: [ :method | method usesUndeclareds ].
undeclared ifNotEmpty: [
	fail value: 'undeclared variables in ' , (undeclared collect: [ :method | method printString ]) asArray printString ].
"every extension selector on a class of no SQLite package begins with sqlite"
ownClasses := (packages flatCollect: [ :each | each asPackage definedClasses ]) asIdentitySet.
extensions := (packages flatCollect: [ :each | each asPackage extensionMethods ]) reject: [ :method |
	(ownClasses includes: method methodClass instanceSide) or: [ method selector beginsWith: 'sqlite' ] ].
extensions ifNotEmpty: [
	fail value: 'extension selectors without sqlite: ' , (extensions collect: [ :method | method printString ]) asArray printString ].

info
	ifNil: [ out nextPutAll: 'SQLite: loaded, no plugin' ]
	ifNotNil: [
		out
			nextPutAll: 'SQLite: loaded, protocol '; nextPutAll: primitives protocol printString;
			nextPutAll: ', plugin '; nextPutAll: (info at: 2);
			nextPutAll: ' sqlite '; nextPutAll: (info at: 3);
			nextPutAll: ' '; nextPutAll: (info at: 5);
			nextPutAll: ' '; nextPutAll: (info at: 6) ].
out
	nextPutAll: lineEnd;
	nextPutAll: 'SQLite: groups '; nextPutAll: groups printString;
	nextPutAll: ', packages '; nextPutAll: packages printString; nextPutAll: lineEnd;
	nextPutAll: 'SQLite: test packages'.
tests do: [ :each | out nextPutAll: ' '; nextPutAll: each ].
out nextPutAll: lineEnd; flush.
