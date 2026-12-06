"load-zstd.st - load Zstd with Metacello from the submodule plugins/ZstdPlugin/zstd.st
(github.com/massimo-nocentini/zstd.st), whose BaselineOfZstd has the groups Core (Zstd: the facade,
ZstdWriteStream, ZstdReadStream, the primitives and the errors), Tests (Zstd-Tests), Benchmarks
(Zstd-Benchmarks) and default (Core Tests), and needs the group Async of vm-plugins-primitives.st
(the image's half of the asynchronous jobs): that group is loaded from the submodule
plugins/UtilsPlugin/vm-plugins-primitives.st first, and its baseline locked there, so that nothing
is fetched from the network.
The submodules' commits are the versions of the Smalltalk code that go with this plugin.

	ZSTD_PLUGIN_DIR=<repository>/plugins/ZstdPlugin ZSTD_GROUPS='Core Tests' \
	pharo --headless X.image --no-default-preferences st --save --quit load-zstd.st

ZSTD_PLUGIN_DIR     the directory of the plugin (the st command of Pharo 15 takes nothing but its
                    file, so the directories come in the environment); by default the directory
                    above the one of this file, when the command line names it
ZSTD_ST_DIR         the repository of the Smalltalk code, by default zstd.st in that directory
ZSTD_VPP_DIR        the repository of vm-plugins-primitives.st, by default
                    ../UtilsPlugin/vm-plugins-primitives.st from that directory
ZSTD_GROUPS         the groups to load, separated by spaces ('Core Tests' by default)
ZSTD_EXPECT_PLUGIN  yes, no or any (the default): whether the image must find the plugin

It prints

	Zstd: loaded, protocol 1, plugin ZstdPlugin 1.0 zstd 1.6.0 workers <N> threads <T>

(or 'Zstd: loaded, no plugin'), then the groups and packages loaded, and the test packages
loaded ('Zstd: test packages <name>...', which tests/run-st-tests.sh runs).  It exits with status
1, before the image is saved, when a submodule is missing, a load fails, the plugin is expected and
the image does not find it (or finds no AsyncJobsPlugin), the plugin is not expected and the image
finds it, a known round trip does not answer its input (synchronous and by the jobs), a method of a
Zstd package uses an undeclared variable, or an extension method of a Zstd package (on a class that
no Zstd package defines) has a selector that does not begin with zstd.  Metacello's warnings are
printed and resumed.  Metacello makes UUIDs for the packages it loads: the VM needs its UUIDPlugin.
No exclamation mark in this file: the chunk reader of st would split there."

| environment out fail lineEnd plugin script repository vpp groups expect packages tests methods ownClasses undeclared extensions info zstd data back available |
environment := OSEnvironment current.
out := Stdio stdout.
lineEnd := OSPlatform current lineEnding.
fail := [ :message |
	Stdio stderr nextPutAll: 'load-zstd: '; nextPutAll: message; nextPutAll: lineEnd; flush.
	Smalltalk exitFailure ].
plugin := (environment at: 'ZSTD_PLUGIN_DIR' ifAbsent: [ nil ])
	ifNil: [
		script := CommandLineArguments new arguments
			detect: [ :each | each endsWith: 'load-zstd.st' ]
			ifNone: [ fail value: 'ZSTD_PLUGIN_DIR is not set' ].
		script asFileReference asAbsolute parent parent ]
	ifNotNil: [ :path | path asFileReference ].
repository := ((environment at: 'ZSTD_ST_DIR' ifAbsent: [ nil ])
	ifNil: [ plugin / 'zstd.st' ]
	ifNotNil: [ :path | path asFileReference ]) / 'src'.
(repository / 'BaselineOfZstd') isDirectory ifFalse: [
	fail value: 'no ' , (repository / 'BaselineOfZstd') fullName
		, ': git submodule update --init plugins/ZstdPlugin/zstd.st' ].
vpp := ((environment at: 'ZSTD_VPP_DIR' ifAbsent: [ nil ])
	ifNil: [ plugin parent / 'UtilsPlugin' / 'vm-plugins-primitives.st' ]
	ifNotNil: [ :path | path asFileReference ]) / 'src'.
(vpp / 'BaselineOfVMPluginsPrimitives') isDirectory ifFalse: [
	fail value: 'no ' , (vpp / 'BaselineOfVMPluginsPrimitives') fullName
		, ': git submodule update --init plugins/UtilsPlugin/vm-plugins-primitives.st' ].
groups := ((environment at: 'ZSTD_GROUPS' ifAbsent: [ 'Core Tests' ]) substrings: ' ') asArray.
groups ifEmpty: [ fail value: 'ZSTD_GROUPS names no group' ].
expect := environment at: 'ZSTD_EXPECT_PLUGIN' ifAbsent: [ 'any' ].
expect ifEmpty: [ expect := 'any' ].
(#( 'yes' 'no' 'any' ) includes: expect) ifFalse: [
	fail value: 'ZSTD_EXPECT_PLUGIN is yes, no or any, not ' , expect printString ].

[ [
	"the dependency of BaselineOfZstd, loaded from the local clone, then locked so that the load of
	 BaselineOfZstd keeps it (Metacello skips a locked project that is not loaded)"
	Metacello new
		baseline: 'VMPluginsPrimitives';
		repository: 'tonel://' , vpp fullName;
		load: #( 'Async' ).
	Metacello new
		baseline: 'VMPluginsPrimitives';
		repository: 'tonel://' , vpp fullName;
		lock.
	Metacello new
		baseline: 'Zstd';
		repository: 'tonel://' , repository fullName;
		load: groups ]
	on: Warning
	do: [ :warning |
		out nextPutAll: 'Zstd: '; nextPutAll: warning class name; nextPutAll: ' ';
			nextPutAll: (warning messageText ifNil: [ '' ]) asString; nextPutAll: lineEnd; flush.
		warning resume ] ]
	on: Error
	do: [ :error | fail value: 'loading ' , groups printString , ': ' , error description ].

zstd := Smalltalk globals at: #Zstd ifAbsent: [ fail value: 'no Zstd after the load' ].
(Smalltalk globals includesKey: #AsyncJobs) ifFalse: [ fail value: 'no AsyncJobs after the load' ].
info := (Smalltalk globals at: #ZstdPrimitives) primInfo.
available := zstd isAvailable.
(expect = 'yes' and: [ available not ]) ifTrue: [
	fail value: 'the image finds no ZstdPlugin (or no AsyncJobsPlugin) (ZSTD_EXPECT_PLUGIN=yes): ' , info printString ].
(expect = 'no' and: [ info notNil ]) ifTrue: [ fail value: 'the image finds a ZstdPlugin (ZSTD_EXPECT_PLUGIN=no): ' , info printString ].
available ifTrue: [
	"a known round trip: synchronous, then by the jobs (2 MiB + 3)"
	data := (ByteArray new: 2 * 1048576 + 3) collectWithIndex: [ :each :i | (i * i \\ 7919) \\ 8 + 97 ].
	back := zstd decompress: (zstd compress: (data first: 1000)) maxSize: 1000.
	back = (data first: 1000) ifFalse: [ fail value: 'the synchronous round trip answered ' , back size printString , ' bytes' ].
	back := zstd decompress: (zstd compress: data level: 3) maxSize: data size.
	back = data ifFalse: [ fail value: 'the round trip by the jobs answered ' , back size printString , ' bytes' ] ].

packages := (PackageOrganizer default packageNames select: [ :each | each beginsWith: 'Zstd' ]) asSortedCollection asArray.
tests := packages select: [ :each | each endsWith: 'Tests' ].
methods := packages flatCollect: [ :each | each asPackage methods ].
undeclared := methods select: [ :method | method usesUndeclareds ].
undeclared ifNotEmpty: [
	fail value: 'undeclared variables in ' , (undeclared collect: [ :method | method printString ]) asArray printString ].
"every extension selector on a class of no Zstd package begins with zstd"
ownClasses := (packages flatCollect: [ :each | each asPackage definedClasses ]) asIdentitySet.
extensions := (packages flatCollect: [ :each | each asPackage extensionMethods ]) reject: [ :method |
	(ownClasses includes: method methodClass instanceSide) or: [ method selector beginsWith: 'zstd' ] ].
extensions ifNotEmpty: [
	fail value: 'extension selectors without zstd: ' , (extensions collect: [ :method | method printString ]) asArray printString ].

available
	ifFalse: [ out nextPutAll: 'Zstd: loaded, no plugin' ]
	ifTrue: [
		out
			nextPutAll: 'Zstd: loaded, protocol '; nextPutAll: (info at: 1) printString;
			nextPutAll: ', plugin '; nextPutAll: (info at: 2);
			nextPutAll: ' zstd '; nextPutAll: zstd version;
			nextPutAll: ' workers '; nextPutAll: zstd maxWorkers printString;
			nextPutAll: ' threads '; nextPutAll: (Smalltalk globals at: #AsyncJobs) threads printString ].
out
	nextPutAll: lineEnd;
	nextPutAll: 'Zstd: groups '; nextPutAll: groups printString;
	nextPutAll: ', packages '; nextPutAll: packages printString; nextPutAll: lineEnd;
	nextPutAll: 'Zstd: test packages'.
tests do: [ :each | out nextPutAll: ' '; nextPutAll: each ].
out nextPutAll: lineEnd; flush.
