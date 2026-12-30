"What the Pharo world shows, for the tests of the world page: tests/wasm/world-harness.mjs
 and tests/wasm/world.spec.mjs boot the world image with it,

	--headless /pharo/Pharo.image --no-default-preferences --interactive st /pharo/st/world-probe.st

 and read the JSON file it writes every 100 ms, probe.json next to the image:

	seq            how many times it was written
	major          the major version of Pharo
	home           the HOME of the VM, from its environment, or null
	renderer, driver   the classes of the world renderer and of its driver
	world          the extent of the World, [width, height]
	display        the extent of the renderer's Form, or null
	hand           the position of the hand (the mouse)
	menubar        the items of the menubar, [{label, bounds}], bounds [left, top, right, bottom],
	               in the coordinates of the World, as all bounds
	menus          the open menus, [{class, items: [{label, bounds}]}]
	windows        the system windows, [{label, bounds, model}]
	playground     the text of the Playground window and the bounds of its text, or null
	               (in the World's coordinates too, unlike the bounds of the text morph,
	               which are its owner's: in the smaller Playground of Pharo 15, the centre
	               of those falls on the popover of print it)
	printed        the texts of the popovers of print it (Ctrl+P)
	debugger       whether a debugger window is open
	fonts          the fonts that draw: the class of the font that draws (its realFont)
	               for the standard fonts default, code, menu and windowTitle, and for
	               the first item of the menubar (menubar, or null), the family of
	               the default font (family) and of the code font (codeFamily), the active
	               set of fonts.st (inUse: 'NotoSansFonts' in the batteries image, or null),
	               and the sets of families of fonts.st that the image has (sets: the names
	               of the classes, FontsFamilySet allSets; [] without fonts.st)
	glyphs         whether the font that draws the default font has glyphs for a lambda
	               and a horizontal ellipsis (U+03BB and U+2026), which the embedded TrueType
	               fonts of the image have and its bitmap fonts do not: FreeType answers
	               its glyph indices (FT_Get_Char_Index), a StrikeFont its table
	codeGlyphs     whether the font that draws the code font has glyphs for a lambda
	               and a right arrow (U+03BB and U+2192)
	latinGlyphs    whether the fonts that draw the default font and the code font have glyphs
	               for e with an acute and a horizontal ellipsis (U+00E9 and U+2026): Luxi Sans
	               (when Bluecurve is active) has them, though no lambda
	scene          what the last scene asked for opened, or null: {name, request, done, error,
	               absent, windows}, with request the number of the request, done whether
	               it ran, error what it raised, absent whether the class it opens is not
	               in this image, and windows the system windows that were opened since
	               the first scene of the run (since the last close), [{label, bounds,
	               model, failing, inspectorError, athens}]: failing the classes of their
	               morphs that failed to draw (errorOnDraw), inspectorError whether an
	               Inspector shows 'Error while creating the inspector' instead of a
	               view, athens the morphs that draw with Athens, [{class, surface}],
	               surface whether it has a cairo surface, which it makes when it draws
	error          what went wrong, when something did

 A scene is asked for by writing its name into probe-scene.txt next to the image, which
 the probe reads and deletes, then opens it in the UI process:

	roassal        an Inspector on an RSCanvas of a green box of 60 and a label, whose
	               first view is the Canvas of Roassal, drawn with Athens and cairo
	epicea         Code Changes, Epicea's browser, whose graph Hiedra draws with Athens
	colorPicker    the color picker (SpColorPickerWindow) of the Settings browser,
	               drawn with Roassal; Pharo 15 does not have it (absent)
	close          deletes the windows of the scenes

 It runs at userBackgroundPriority, below the UI process: a user interrupt stops the
 busy UI process, never this one, which a busy UI starves.  Loaded again, as after a
 snapshot of an image it ran in, it stops the probe of the earlier load."

| file request text |
file := FileLocator imageDirectory asFileReference / 'probe.json'.
request := FileLocator imageDirectory asFileReference / 'probe-scene.txt'.
text := [ :morph | morph contents asString ].
(Smalltalk globals at: #WorldProbe ifAbsent: [ nil ]) ifNotNil: [ :old | old terminate ].
Smalltalk globals
	at: #WorldProbe
	put: ([
		| seq rect point labelled drawing uiGlyphs codeGlyphChars latinChars hasGlyphs scene requests baseline open sceneWindow |
		seq := 0.
		requests := 0.
		rect := [ :r | { r left. r top. r right. r bottom } collect: [ :n | n rounded ] ].
		point := [ :p | { p x rounded. p y rounded } ].
		labelled := [ :items |
			(items collect: [ :item |
				Dictionary new
					at: 'label' put: (text value: item);
					at: 'bounds' put: (rect value: item boundsInWorld);
					yourself ]) asArray ].
		drawing := [ :font |
			font ifNotNil: [
				((font respondsTo: #realFont)
					 ifTrue: [ font realFont ]
					 ifFalse: [ font ]) ] ].
		uiGlyphs := String with: (Character value: 16r3BB) with: (Character value: 16r2026).
		codeGlyphChars := String with: (Character value: 16r3BB) with: (Character value: 16r2192).
		latinChars := String with: (Character value: 16rE9) with: (Character value: 16r2026).
		hasGlyphs := [ :font :chars |
			(font isKindOf: FreeTypeFont)
				ifTrue: [
					font face isValid and: [
						chars allSatisfy: [ :character | (font face ffiGetCharIndex: character asInteger) ~= 0 ] ] ]
				ifFalse: [
					(font respondsTo: #hasGlyphOf:) and: [
						chars allSatisfy: [ :character | font hasGlyphOf: character ] ] ] ].
		"(a scene, in the UI process: name, and the Dictionary that says how it went)"
		open := [ :name :result |
			[
			name = 'roassal' ifTrue: [
				| canvas |
				canvas := RSCanvas new.
				canvas add: (RSBox new size: 60; color: Color green; yourself).
				canvas add: (RSLabel text: 'Roassal').
				RSHorizontalLineLayout on: canvas nodes.
				canvas inspect ].
			name = 'epicea' ifTrue: [ (Smalltalk globals at: #EpUnifiedBrowserPresenter) open ].
			name = 'colorPicker' ifTrue: [
				(Smalltalk globals at: #SpColorPickerWindow ifAbsent: [ nil ])
					ifNil: [ result at: 'absent' put: true ]
					ifNotNil: [ :class | class new open ] ].
			name = 'close' ifTrue: [
				(World systemWindows reject: [ :window | baseline includes: window ]) do: [ :window | window delete ].
				baseline := nil ].
			(#( 'roassal' 'epicea' 'colorPicker' 'close' ) includes: name) ifFalse: [
				result at: 'error' put: 'no scene ' , name printString ] ]
				on: Error
				do: [ :error | result at: 'error' put: error description ].
			result at: 'done' put: true ].
		sceneWindow := [ :window |
			| morphs |
			morphs := window allMorphs.
			Dictionary new
				at: 'label' put: window label asString;
				at: 'bounds' put: (rect value: window boundsInWorld);
				at: 'model' put: window model class name;
				at: 'failing' put: ((morphs select: [ :morph | morph hasProperty: #errorOnDraw ]) asArray collect: [ :morph | morph class name ]);
				at: 'inspectorError' put: (morphs anySatisfy: [ :morph |
						 (morph isKindOf: RubScrolledTextMorph) and: [
							 morph text asString includesSubstring: 'Error while creating the inspector' ] ]);
				at: 'athens' put: ((morphs select: [ :morph | morph class name includesSubstring: 'Athens' ]) asArray collect: [ :morph |
						 Dictionary new
							 at: 'class' put: morph class name;
							 at: 'surface' put: ((morph class allInstVarNames includes: 'surface') and: [ (morph instVarNamed: 'surface') notNil ]);
							 yourself ]);
				yourself ].
		[
		| state |
		seq := seq + 1.
		[
		request exists ifTrue: [
			| name result |
			name := request contents trimBoth.
			request ensureDelete.
			requests := requests + 1.
			baseline ifNil: [ baseline := World systemWindows asArray ].
			result := Dictionary new
				          at: 'name' put: name;
				          at: 'request' put: requests;
				          at: 'done' put: false;
				          at: 'absent' put: false;
				          yourself.
			scene := result.
			World defer: [ open value: name value: result ] ] ]
			on: Error
			do: [ :error | "the next one, then" ].
		state := Dictionary new.
		state at: 'seq' put: seq.
		state at: 'major' put: SystemVersion current major.
		state at: 'home' put: (OSEnvironment current at: 'HOME' ifAbsent: [ nil ]).
		[
		| renderer menubar playground area |
		renderer := World worldState worldRenderer.
		state
			at: 'renderer' put: renderer class name;
			at: 'driver' put: ((renderer respondsTo: #driver)
					 ifTrue: [ renderer driver class name ]
					 ifFalse: [ nil ]);
			at: 'world' put: (point value: World extent);
			at: 'display' put: (((renderer respondsTo: #display) and: [ renderer display notNil ])
					 ifTrue: [ point value: renderer display extent ]
					 ifFalse: [ nil ]);
			at: 'hand' put: (point value: World activeHand position).
		menubar := World submorphs
			           detect: [ :morph | morph isKindOf: MenubarMorph ]
			           ifNone: [ nil ].
		state at: 'menubar' put: (menubar
				 ifNil: [ #(  ) ]
				 ifNotNil: [ labelled value: (menubar allMorphs select: [ :morph | morph isKindOf: MenuItemMorph ]) ]).
		state at: 'menus' put: ((World submorphs select: [ :morph | morph isKindOf: MenuMorph ]) asArray collect: [ :menu |
				 Dictionary new
					 at: 'class' put: menu class name;
					 at: 'items' put: (labelled value: (menu allMorphs select: [ :morph | morph isKindOf: MenuItemMorph ]));
					 yourself ]).
		state at: 'windows' put: (World systemWindows asArray collect: [ :window |
				 Dictionary new
					 at: 'label' put: window label asString;
					 at: 'bounds' put: (rect value: window boundsInWorld);
					 at: 'model' put: window model class name;
					 yourself ]).
		playground := World systemWindows
			              detect: [ :window | window label asString = 'Playground' ]
			              ifNone: [ nil ].
		area := playground ifNotNil: [
			        playground allMorphs
				        detect: [ :morph | morph isKindOf: RubScrolledTextMorph ]
				        ifNone: [ nil ] ].
		state at: 'playground' put: (area ifNotNil: [
				 Dictionary new
					 at: 'text' put: area text asString;
					 at: 'bounds' put: (rect value: area boundsInWorld);
					 yourself ]).
		state at: 'printed' put: ((World allMorphs select: [ :morph |
				  (morph isKindOf: RubEditingArea) and: [
					  morph allOwners anySatisfy: [ :owner | owner isKindOf: SpPopoverMorph ] ] ]) asArray
				 collect: [ :morph | morph text asString ]).
		state at: 'debugger' put: (World systemWindows anySatisfy: [ :window |
				 (window model respondsTo: #presenter) and: [
					 window model presenter isKindOf: StDebugger ] ]).
		state at: 'fonts' put: (Dictionary new
				 at: 'default' put: (drawing value: StandardFonts defaultFont) class name;
				 at: 'code' put: (drawing value: StandardFonts codeFont) class name;
				 at: 'menu' put: (drawing value: StandardFonts menuFont) class name;
				 at: 'windowTitle' put: (drawing value: StandardFonts windowTitleFont) class name;
				 at: 'menubar' put: (menubar ifNotNil: [
						  (menubar allMorphs
							   detect: [ :morph | morph isKindOf: MenuItemMorph ]
							   ifNone: [ nil ]) ifNotNil: [ :item | (drawing value: item font) class name ] ]);
				 at: 'family' put: StandardFonts defaultFont familyName;
				 at: 'codeFamily' put: StandardFonts codeFont familyName;
				 at: 'inUse' put: ((Smalltalk globals at: #FontsFamilySet ifAbsent: [ nil ])
						  ifNotNil: [ :sets | sets inUse ifNotNil: [ :set | set name ] ]);
				 at: 'sets' put: ((Smalltalk globals at: #FontsFamilySet ifAbsent: [ nil ])
						  ifNil: [ #(  ) ]
						  ifNotNil: [ :sets | (sets allSets collect: [ :each | each name ]) asArray ]);
				 yourself).
		state at: 'theme' put: UITheme current class name.
		state at: 'modernMorphic' put: ((Smalltalk globals at: #ModernMorphic ifAbsent: [ nil ])
				 ifNotNil: [ :mm |
					 Dictionary new
						 at: 'installed' put: mm isInstalled;
						 at: 'cairoAvailable' put: ((Smalltalk globals at: #ModernCairoStamps ifAbsent: [ nil ])
								  ifNil: [ false ]
								  ifNotNil: [ :stamps | stamps isCairoAvailable ]);
						 at: 'problems' put: mm verify;
						 yourself ]).
		state at: 'glyphs' put: (hasGlyphs value: (drawing value: StandardFonts defaultFont) value: uiGlyphs).
		state at: 'codeGlyphs' put: (hasGlyphs value: (drawing value: StandardFonts codeFont) value: codeGlyphChars).
		state at: 'latinGlyphs' put: ({ StandardFonts defaultFont. StandardFonts codeFont } allSatisfy: [ :each |
				 hasGlyphs value: (drawing value: each) value: latinChars ]).
		state at: 'scene' put: (scene ifNotNil: [
				 scene copy
					 at: 'windows' put: ((World systemWindows reject: [ :window | baseline isNil or: [ baseline includes: window ] ]) asArray
							  collect: [ :window |
								  [ sceneWindow value: window ]
									  on: Error
									  do: [ :error |
										  Dictionary new
											  at: 'label' put: window label asString;
											  at: 'error' put: error description;
											  yourself ] ]);
					 yourself ]) ]
			on: Error
			do: [ :error | state at: 'error' put: error description ].
		[
		file ensureDelete.
		file writeStreamDo: [ :stream | stream nextPutAll: (STONJSON toString: state) ] ]
			on: Error
			do: [ :error | "the next one, then" ].
		(Delay forMilliseconds: 100) wait ] repeat ]
			 forkAt: Processor userBackgroundPriority
			 named: 'World probe')
