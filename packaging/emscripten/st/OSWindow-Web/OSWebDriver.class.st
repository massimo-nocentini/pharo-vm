"
I am the OSWindow driver of the Pharo world in a web page. The WebAssembly VM runs in a Web Worker, and the page owns the canvas. My only contact with the page is the WebDisplayPlugin, a builtin plugin of that VM, plus the interrupt semaphore of its WebHostPlugin.

I am suitable only when the page provides a display (primitiveWebDisplayIsAvailable), so the node VM, the Console page and native VMs never pick me. Natively every primitive fails and its fallback code runs instead, which keeps me testable on a desktop VM: #pushEvent: then stands in for the page.

My class-side #startUp: is registered with the SessionManager. The stock image saves OSSDL2Driver as the driver class, so I install myself before the world opens whenever the page provides a display.

My class side also sets an image up for the web VMs (#setUpImage), when this package is loaded at build time and when the page files it in, and numbers this package (#packageVersion): the page sets up again, once, an image saved with an older version. The set up of Iceberg (#setUpGit) gives it https:// remotes, and OSWebCredentialsProvider for the credentials of a push.

The page queues its input as records of 8 integers:
	type, timestamp, x, y, button | keySym | width, modifiers | (buttons << 8), scanCode | codePoint | dx | height, repeat | dy
Types: 1 mouse move, 2 button press, 3 button release, 4 wheel, 5 key down, 6 key up, 7 text input (one code point), 8 resize, 9 focus (button field 1 in, 0 out), 10 close, 11 save request, 12 file-in request.
Modifiers: 1 shift, 2 ctrl, 4 alt, 8 cmd; text input ignores them, as with SDL. Press and release number the button as SDL does (1 left, 2 middle, 3 right), and the held buttons are SDL masks (1 left, 2 middle, 4 right). A resize to less than one pixel keeps one.

My event loop runs at lowIOPriority and waits on the input semaphore, which webdisplay_push_event() signals. Alt, Ctrl or Cmd with the period key, and the page's Stop button (vm_interrupt(), which signals my interrupt semaphore), interrupt the busy process as the user interrupt key does on desktop VMs. A save request snapshots the image; the worker then stores it.

The page has one canvas. It shows the newest of my windows that handles events, as the world and the Emergency Debugger do (a window opened without an event handler stays behind it), and that window gets the input. When it is destroyed, the one shown before comes back.
"
Class {
	#name : 'OSWebDriver',
	#superclass : 'OSWindowDriver',
	#instVars : [
		'window',
		'windows',
		'inputSemaphore',
		'interruptSemaphore',
		'eventBuffer',
		'eventProcess',
		'interruptProcess',
		'pendingEvents'
	],
	#category : 'OSWindow-Web',
	#package : 'OSWindow-Web'
}

{ #category : 'image setup' }
OSWebDriver class >> hasFreeType [
	"Whether the VM finds FreeType, by the name the image gives it on Linux (FT2FFILibrary>>#unixLibraryName), which the web VMs register their own FreeType under. A web VM built without FreeType or without the FFI, or with FreeType hidden (PHARO_WASM_FFI_HIDE=freetype), fails the lookup"

	^ [
	  (ExternalAddress
		   loadSymbol: 'FT_Init_FreeType'
		   module: 'libfreetype.so.6')
		  ifNil: [ false ]
		  ifNotNil: [ :address | address isNull not ] ]
		  on: Error
		  do: [ :error | error return: false ]
]

{ #category : 'class initialization' }
OSWebDriver class >> initialize [
	"Take part in the session startup (see #startUp:), before the world opens: Pharo 12 opens it at the end of the startup list (ErrorHandlerSessionHandler), but Pharo 15 at the default priority of the System category (UIManager class>>#startUp:), so take a priority before it, that of FileLocator. Loading the package again does not register me twice: a registration replaces the one of the same name. (Pharo 15 refuses to unregister a class that is not registered)"

	SessionManager default registerSystemClassNamed: self name atPriority: 90
]

{ #category : 'testing' }
OSWebDriver class >> isSuitable [

	^ self primIsAvailable
]

{ #category : 'testing' }
OSWebDriver class >> isSupported [

	^ self primIsAvailable
]

{ #category : 'versions' }
OSWebDriver class >> packageMarker [
	"A symbol of its own for each #packageVersion, which the image keeps as a literal of this method: the worker of the page finds the version of an image in its bytes without booting it. It is the name of the package and the version"

	^ #OSWindowWebPackage11
]

{ #category : 'versions' }
OSWebDriver class >> packageVersion [
	"The version of this package: web-bootstrap.st files the package in again over an older one, and the page sets an image of an older version up again (see #setUpImage). Version 1 had neither this method nor #setUpImage, and bitmap fonts; 2 keeps the FreeType fonts of the stock image when the VM has FreeType; 3 draws Athens with cairo without the SurfacePlugin, which the web VMs lack (the AthensCairoSurface extension of this package); 4 gives Iceberg https:// remotes (#setUpGit); 5 draws the world in device pixels on high-density displays (OSWebFormRenderer>>#outputExtent); 6 gives LGitConfig the free function of Pharo 12 (#setUpLibGit); 7 gives Iceberg the credentials of a push without a dialog inside libgit2's callback, which would hang the page (OSWebCredentialsProvider, #setUpGit); 8 gives LGitConfig>>#config_find_global_path: the git_buf (an LGitBuf) that git_config_find_global fills, where LibGit-Core gives it a String, and #globalConfigurationPath the path or nil, and gives Iceberg its own dialog of the merge back in a world whose IceMergeResolutionRequest>>#webWorldDefaultAction the web-libgit.st of before made call itself (#setUpLibGit); 9 adds the file-in request, event type 12, which files in the .st files that the page lists (#fileInPending); 10 gives Iceberg's clone from github.com no error where the web VM cannot resolve api.github.com, whose API it asks whether the repository is a fork (IceTipGitHubRepositoryPanel>>#getGitHubRepository, #setUpLibGit); 11 leaves the command channel alone at Stop: neither its dispatcher nor the processes of its calls are interrupted (#processToInterrupt). Change #packageMarker with it. packaging/emscripten/tools/stage.mjs reads both from this file, for the manifest of the page"

	^ 11
]

{ #category : 'primitives' }
OSWebDriver class >> primIsAvailable [
	"Answer whether the page provides a display. Only the world page does"

	<primitive: #primitiveWebDisplayIsAvailable module: #WebDisplayPlugin>
	^ false
]

{ #category : 'image setup' }
OSWebDriver class >> setUpBitmapFonts [
	"The bitmap fonts of the image, for a VM without FreeType"

	FreeTypeSystemSettings loadFt2Library: false.
	StandardFonts setSmallBitmapFonts
]

{ #category : 'image setup' }
OSWebDriver class >> setUpFonts [
	"FreeType fonts when the VM that runs the image has FreeType, else bitmap fonts. prepare-web-image.st runs me at build time on a native VM, whose FreeType does not matter: the build tells in PHARO_WEB_FONTS, freetype or bitmap, which fonts its web VM can draw (cmake/emscripten/webimage.cmake). Without that variable, as in the page, ask the VM (#hasFreeType)"

	| fonts |
	fonts := OSEnvironment current at: 'PHARO_WEB_FONTS' ifAbsent: [ '' ].
	fonts ifEmpty: [
		fonts := self hasFreeType
			         ifTrue: [ 'freetype' ]
			         ifFalse: [ 'bitmap' ] ].
	fonts = 'freetype' ifTrue: [ ^ self setUpFreeTypeFonts ].
	fonts = 'bitmap' ifTrue: [ ^ self setUpBitmapFonts ].
	self error: 'PHARO_WEB_FONTS is ' , fonts printString , ', neither freetype nor bitmap'
]

{ #category : 'image setup' }
OSWebDriver class >> setUpFreeTypeFonts [
	"The fonts of the stock Pharo 12 and Pharo 15 images, which they embed, drawn by FreeType. An image of version 1 of this package has bitmap fonts instead, which turning FreeType on again does not change: so set each standard font, as the stock images have it.

	An image whose standard fonts are a set of families of fonts.st (FontsFamilySet inUse: Google Sans Flex and Google Sans Code in the batteries image), which the image embeds as it does Source Sans Pro, keeps them: set them again (FontsFamilySet class>>#useAsDefault), at the same sizes as the stock fonts. This needs no new version of the package: the build prepares the batteries image with it, and the page prepares again only an image of an older version, which keeps the fonts of fonts.st that its user chose, if any"

	| sans code |
	FreeTypeSystemSettings loadFt2Library: true.
	((Smalltalk globals at: #FontsFamilySet ifAbsent: [ nil ]) ifNotNil: [ :sets | sets inUse ])
		ifNotNil: [ :set | ^ set useAsDefault ].
	sans := 'Source Sans Pro'.
	code := 'Source Code Pro'.
	StandardFonts
		defaultFont: (LogicalFont familyName: sans pointSize: 10);
		codeFont: (LogicalFont familyName: code pointSize: 10);
		listFont: (LogicalFont familyName: sans pointSize: 10);
		menuFont: (LogicalFont familyName: sans pointSize: 10);
		buttonFont: (LogicalFont familyName: sans pointSize: 10);
		windowTitleFont: (LogicalFont familyName: sans pointSize: 11);
		balloonFont: (LogicalFont familyName: sans pointSize: 9);
		haloFont: (LogicalFont familyName: sans pointSize: 9)
]

{ #category : 'image setup' }
OSWebDriver class >> setUpGit [
	"Iceberg makes the remote of a github:// repository an SSH one (#scpUrl) by default, which no web VM can reach: they have no libssh2, and a browser opens no socket. An https:// remote goes through the smart-HTTP transport of a web VM built with libgit2 (WASM_LIBGIT2), behind the CORS proxy of the Console's Settings. Set it whatever the VM, also at build time on a native VM, whose libgit2 does not tell what the web VM has: nothing else works in a browser.

	The credentials that a push asks for (or a private repository) come from OSWebCredentialsProvider, which never opens Iceberg's dialog inside libgit2's callback, where it would hang the page, but once the callout has returned (since version 7 of this package). An image without Iceberg is left alone"

	(Smalltalk hasClassNamed: #Iceberg) ifFalse: [ ^ self ].
	(Smalltalk at: #Iceberg) remoteTypeSelector: #httpsUrl.
	(Smalltalk at: #IceCredentialsProvider) providerType: OSWebCredentialsProvider
]

{ #category : 'image setup' }
OSWebDriver class >> setUpLibGit [
	"Give LGitConfig the free function of Pharo 12, git_config_free, where it still frees with #object_free:, as in Pharo 13 and later, whose finalization of a configuration then breaks the configuration of its repository (and the next commit of Iceberg after its dialog of the missing properties). web-libgit.st says why, and does it: it is the one copy of that patch, which the Console and the notebook kernel evaluate at every boot too (web-repl.st, web-notebook.st), in any image, with this package or without. In an image that has this package, it makes the two methods extensions of it, which prepare-web-image.st does not file out.

	The page boots an image that it prepares as the Console boots it, so the boot has evaluated the file already, before web-bootstrap.st filed this package in, and put the two methods in LibGit-Core, as in an image without this package: evaluated again here, once the package is in, the file finds them there and makes them extensions of it.

	Evaluate it here for the set up of an image for the world, whose page boots an image as it is: at build time (prepare-web-image.st), where it is in the st directory of the build, which PHARO_WEB_ST_DIR names (as PHARO_WEB_FONTS names the fonts, see #setUpFonts), and in the page (web-bootstrap.st), where it is in the st directory of the image, /pharo/st, as the page stages it. The package does so since its version 6, so the world page prepares an image of an older version again. A missing file is an error: the set up must not leave an image unpatched.

	The file also gives LGitConfig>>#config_find_global_path: the git_buf that git_config_find_global fills, an LGitBuf, where LibGit-Core declares a String* (and #globalConfigurationPath answers the path, or nil, instead of the bytes of that git_buf), as extensions of this package too, since version 8 of the package. Since then too, its default action of IceMergeResolutionRequest is compiled once, and an image where an earlier one made #webWorldDefaultAction call itself, at its second evaluation (a stock image prepared by the page say: the boot as the Console, then this set up), gets Iceberg's own back: the page prepares an image of version 7 again, booting it as the Console. Since version 10, it gives Iceberg's clone from github.com (IceTipGitHubRepositoryPanel>>#getGitHubRepository) nil where api.github.com cannot be resolved, instead of an error: the page prepares an image of an older version again, so it gets that too"

	| directory file |
	directory := OSEnvironment current at: 'PHARO_WEB_ST_DIR' ifAbsent: [ '' ].
	file := directory
		        ifEmpty: [ FileLocator imageDirectory / 'st' / 'web-libgit.st' ]
		        ifNotEmpty: [ directory asFileReference / 'web-libgit.st' ].
	file exists ifFalse: [
		^ self error: 'OSWebDriver class>>#setUpLibGit: no ' , file fullName ].
	Smalltalk compiler evaluate: file contents
]

{ #category : 'image setup' }
OSWebDriver class >> setUpImage [
	"Set the image up for the web VMs: prepare-web-image.st calls me at build time, and web-bootstrap.st in the page. Both call nothing else of the kind, so that a new version of this package changes only me"

	self
		setUpFonts;
		setUpGit;
		setUpLibGit
]

{ #category : 'system startup' }
OSWebDriver class >> shutDown: quitting [
	"OSWindowDriver is registered too, and shuts the current driver down. Forget the git credentials given for this session only, before the image is saved (OSWebCredentialsProvider class>>#forgetUnstored)"

	OSWebCredentialsProvider forgetUnstored
]

{ #category : 'system startup' }
OSWebDriver class >> startUp: isImageStarting [
	"I run in the System startup list, before the world opens (see #initialize). The image may have saved another driver class (the stock image saves OSSDL2Driver), so take over whenever the page provides a display. An image saved in the page keeps me as its driver class, so give the choice back when it starts elsewhere"

	isImageStarting ifFalse: [ ^ self ].
	self isSuitable ifFalse: [
		DriverClass == self ifTrue: [ DriverClass := nil ].
		^ self ].
	DriverClass := self.
	Current := nil
]

{ #category : 'events' }
OSWebDriver >> afterMainPharoWindowCreated: anOSWindow [
	"OSWorldRenderer>>#doActivate opens the world at the extent it was saved with, but the page reported the size of its canvas before the image started: take that size now, before the world paints its first frame, which then fills the canvas"

	| renderer |
	renderer := self currentWorld worldState worldRenderer.
	((renderer respondsTo: #window) and: [ renderer window == anOSWindow ])
		ifTrue: [ renderer checkForNewScreenSize ]
]

{ #category : 'window creation' }
OSWebDriver >> createWindowWithAttributes: attributes osWindow: osWindow [

	| backend |
	backend := OSWebBackendWindow fromAttributes: attributes for: osWindow.
	backend
		osWindow: osWindow;
		driver: self.
	windows addLast: backend.
	self showWindow.
	^ backend
]

{ #category : 'events' }
OSWebDriver >> eventLoop [
	"Drain the queue before waiting: the page may have pushed events while the image was not listening, for instance during a snapshot"

	[
	self processEvents.
	inputSemaphore
		wait;
		consumeAllSignals ] repeat
]

{ #category : 'events' }
OSWebDriver >> fileInPending [
	"The page wrote a list of the paths of .st files to file in, one path a line, in a file of its own for every request (.web-file-in-<n>, which sort in the order of the requests). Take every list now, on the event loop, so that no later request can come in between, then file the paths in on a user process, so that the event loop goes on"

	| paths |
	paths := OrderedCollection new.
	[	((FileLocator imageDirectory asFileReference children select: [ :each | each basename beginsWith: '.web-file-in-' ])
			asSortedCollection: [ :a :b | a basename <= b basename ]) do: [ :list |
				paths addAll: (list contents lines reject: [ :each | each isEmpty ]).
				list ensureDelete ] ]
		on: Error
		do: [ :error | error return ].
	paths isEmpty ifTrue: [ ^ self ].
	[ paths do: [ :path | CodeImporter evaluateFileNamed: path ] ]
		forkAt: Processor userSchedulingPriority
		named: 'Web file-in'
]

{ #category : 'events' }
OSWebDriver >> handleEvent: anEvent [
	"anEvent is a record of 8 integers, see my class comment"

	(anEvent at: 1) = 11 ifTrue: [ ^ self saveImage ].
	(anEvent at: 1) = 12 ifTrue: [ ^ self fileInPending ].
	(self isInterruptKey: anEvent) ifTrue: [ ^ self interruptUser ].
	window ifNotNil: [ window handleWebEvent: anEvent ]
]

{ #category : 'initialization' }
OSWebDriver >> initialize [

	super initialize.
	windows := OrderedCollection new.
	inputSemaphore := Semaphore new.
	interruptSemaphore := Semaphore new.
	eventBuffer := IntegerArray new: 8.
	pendingEvents := SharedQueue new
]

{ #category : 'events' }
OSWebDriver >> interruptLoop [
	"The page's Stop button calls vm_interrupt(), which signals interruptSemaphore through the WebHostPlugin"

	[
	interruptSemaphore wait.
	self interruptUser ] repeat
]

{ #category : 'events' }
OSWebDriver >> interruptUser [
	"Interrupt the busy process, as the user interrupt key does on desktop VMs. UserInterruptHandler>>#processToInterrupt takes the first process ready to run below my priority, which can be another process of the priority of the UI, while the UI process runs a loop: no debugger can open then, since the UI process draws it. So interrupt the UI process when it is ready to run, that is, waits on no semaphore, and else the busy process as UserInterruptHandler>>#handleUserInterrupt does, but never one of the command channel (#processToInterrupt)"

	| ui |
	UserInterruptHandler cmdDotEnabled ifFalse: [ ^ self ].
	ui := MorphicUIManager uiProcess.
	(ui isNil or: [ (self isReadyToRun: ui) not ]) ifTrue: [ ui := self processToInterrupt ].
	ui ifNil: [ ^ self ].
	[ ui debugWithTitle: 'User Interrupt' ]
		on: Error
		fork: [ :ex | ex pass ]
]

{ #category : 'events' }
OSWebDriver >> processToInterrupt [
	"UserInterruptHandler>>#processToInterrupt (the first process ready to run below my priority that has run, but the idle and the finalization processes, else the UI process), but never the dispatcher of the command channel nor the process of one of its calls (WebChannel>>#ownsProcess:, when the image has the channel): Stop leaves the calls alone, their callers cancel them"

	| fallback channel |
	channel := Smalltalk at: #WebChannel ifAbsent: [ nil ].
	fallback := MorphicUIManager uiProcess.
	Processor
		scanSchedule: [ :process |
			(process ~~ Processor backgroundProcess
				and: [ process suspendedContext notNil
				and: [ process suspendedContext sender notNil
				and: [ channel isNil or: [ (channel ownsProcess: process) not ] ] ] ]) ifTrue: [
					process ~~ FinalizationProcess runningFinalizationProcess
						ifTrue: [ ^ process ]
						ifFalse: [ fallback := process ] ] ]
		startingAt: Processor activePriority.
	^ fallback
]

{ #category : 'testing' }
OSWebDriver >> isReadyToRun: aProcess [
	"Whether aProcess is in a run queue of the Processor, rather than waiting on a semaphore (a Delay, say), suspended or terminated"

	| list |
	list := aProcess suspendingList.
	^ list notNil and: [ (list isKindOf: Semaphore) not ]
]

{ #category : 'testing' }
OSWebDriver >> isInterruptKey: anEvent [
	"Alt, Ctrl or Cmd with the period key, as SDL_KeyDownEvent>>#isUserInterrupt checks for OSSDL2Driver"

	^ (anEvent at: 1) = 5 and: [
		  (anEvent at: 5) = $. asInteger and: [
			  (anEvent at: 6) anyMask: 2r1110 ] ]
]

{ #category : 'primitives' }
OSWebDriver >> primNextEventInto: anIntegerArray [
	"Copy the next page event into anIntegerArray (8 integers). Answer false when none is queued"

	<primitive: #primitiveWebNextEvent module: #WebDisplayPlugin>
	| event |
	event := pendingEvents nextOrNil ifNil: [ ^ false ].
	1 to: anIntegerArray size do: [ :index |
		anIntegerArray at: index put: (event at: index ifAbsent: [ 0 ]) ].
	^ true
]

{ #category : 'primitives' }
OSWebDriver >> primSetInputSemaphore: semaphoreIndex [

	<primitive: #primitiveWebSetInputSemaphore module: #WebDisplayPlugin>
	^ nil
]

{ #category : 'primitives' }
OSWebDriver >> primSetInterruptSemaphore: semaphoreIndex [

	<primitive: #primitiveSetInterruptSemaphore module: #WebHostPlugin>
	^ nil
]

{ #category : 'events' }
OSWebDriver >> processEvents [
	"Deliver the queued page events. An error must not stop the event loop, so debug it in a process of its own, as OSSDL2Driver does"

	[ self primNextEventInto: eventBuffer ] whileTrue: [
		[ self handleEvent: eventBuffer ]
			on: UnhandledException
			do: [ :error |
				error freeze.
				[ error debug ] fork ] ]
]

{ #category : 'native fallback' }
OSWebDriver >> pushEvent: anArray [
	"Queue a page event and signal the input semaphore, as webdisplay_push_event() does in the VM. Only the fallback code of #primNextEventInto: reads this queue, so native tests drive me through here"

	pendingEvents nextPut: anArray.
	inputSemaphore signal
]

{ #category : 'window creation' }
OSWebDriver >> registerWindow: aBackendWindow [
	"Pharo 15 takes the current driver for an OSSDL2Driver when it restarts the world renderer on another driver (OSWorldRenderer class>>#restart), which hands it the windows of OSSDL2Driver: they are not mine to show"
]

{ #category : 'events' }
OSWebDriver >> saveImage [
	"The page asked for a snapshot; the worker stores the image once the VM has written it. Fork, because the snapshot shuts this event loop down and starts a new one"

	[ Smalltalk snapshot: true andQuit: false ]
		forkAt: Processor userSchedulingPriority
		named: 'Web save'
]

{ #category : 'window creation' }
OSWebDriver >> showWindow [
	"Show the window that the page should show (see my class comment), unless it is shown"

	| shown |
	shown := windows reverse
		         detect: [ :each | each handlesEvents ]
		         ifNone: [ windows ifEmpty: [ nil ] ifNotEmpty: [ windows last ] ].
	shown == window ifTrue: [ ^ self ].
	window := shown.
	window ifNotNil: [ window open ]
]

{ #category : 'system startup' }
OSWebDriver >> shutDown: quitting [

	self stopEventLoop
]

{ #category : 'events' }
OSWebDriver >> startEventLoop [

	self stopEventLoop.
	interruptSemaphore consumeAllSignals.
	self primSetInputSemaphore:
		(Smalltalk registerExternalObject: inputSemaphore).
	self primSetInterruptSemaphore:
		(Smalltalk registerExternalObject: interruptSemaphore).
	eventProcess := [ self eventLoop ]
		                forkAt: Processor lowIOPriority
		                named: 'Web event loop'.
	interruptProcess := [ self interruptLoop ]
		                    forkAt: Processor userInterruptPriority
		                    named: 'Web interrupt watcher'
]

{ #category : 'system startup' }
OSWebDriver >> startUp: resuming [

	self startEventLoop
]

{ #category : 'events' }
OSWebDriver >> stopEventLoop [
	"Never terminate the active process: an event may have started the shutdown"

	{
		eventProcess.
		interruptProcess } do: [ :process |
		(process isNil or: [ process == Processor activeProcess ]) ifFalse: [
			process terminate ] ].
	eventProcess := interruptProcess := nil.
	self
		primSetInputSemaphore: 0;
		primSetInterruptSemaphore: 0.
	Smalltalk
		unregisterExternalObject: inputSemaphore;
		unregisterExternalObject: interruptSemaphore
]

{ #category : 'window creation' }
OSWebDriver >> unregisterWindowWithId: aWindowId [
	"Pharo 15 takes the current driver for an OSSDL2Driver when it finalizes a window of SDL (SDL_Window class>>#finalizeResourceData:), as after a restart of the world renderer on another driver (see #registerWindow:): it is not mine"
]

{ #category : 'accessing' }
OSWebDriver >> window [
	"The window that the page shows, and that gets its input"

	^ window
]

{ #category : 'window creation' }
OSWebDriver >> windowDestroyed: aBackendWindow [

	windows remove: aBackendWindow ifAbsent: [ ^ self ].
	self showWindow
]

{ #category : 'accessing' }
OSWebDriver >> windows [
	"My windows, the oldest first"

	^ windows
]
