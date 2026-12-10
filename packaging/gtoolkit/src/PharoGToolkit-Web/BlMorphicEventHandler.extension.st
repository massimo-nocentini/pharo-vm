Extension { #name : 'BlMorphicEventHandler' }

{ #category : '*PharoGToolkit-Web' }
BlMorphicEventHandler >> convertKeyFromEvent: aMorphicEvent [
	"Resolve BlKeyboardKey from aMorphicEvent, falling back to Pharo 13's OSWindow KeyboardKey
	(aMorphicEvent key) when keyValue is 0 or unmapped (modifiers Shift/Ctrl/Alt/Meta,
	PageUp/PageDown, CapsLock, F1..F12, KP_ENTER)."

	<return: #BlKeyboardKey>
	| aKeyValue aKey morphicKey keyName |
	aKeyValue := aMorphicEvent keyValue.
	aKey := BlMorphicKeyboardKeyTable default keyFromVirtualCode: aKeyValue.
	aKey isUnkownKey ifFalse: [ ^ aKey ].

	morphicKey := aMorphicEvent key.
	morphicKey ifNil: [ ^ aKey ].
	keyName := morphicKey name.
	keyName == #SHIFT_L ifTrue: [ ^ BlKeyboardKey shiftLeft ].
	keyName == #SHIFT_R ifTrue: [ ^ BlKeyboardKey shiftRight ].
	keyName == #CONTROL_L ifTrue: [ ^ BlKeyboardKey controlLeft ].
	keyName == #CONTROL_R ifTrue: [ ^ BlKeyboardKey controlRight ].
	keyName == #ALT_L ifTrue: [ ^ BlKeyboardKey altLeft ].
	keyName == #ALT_R ifTrue: [ ^ BlKeyboardKey altRight ].
	(keyName == #SUPER_L or: [ keyName == #META_L ]) ifTrue: [ ^ BlKeyboardKey metaLeft ].
	(keyName == #SUPER_R or: [ keyName == #META_R ]) ifTrue: [ ^ BlKeyboardKey metaRight ].
	keyName == #CAPS_LOCK ifTrue: [ ^ BlKeyboardKey capsLock ].
	(keyName == #PAGE_UP or: [ keyName == #PRIOR ]) ifTrue: [ ^ BlKeyboardKey pageUp ].
	keyName == #PAGE_DOWN ifTrue: [ ^ BlKeyboardKey pageDown ].
	keyName == #HOME ifTrue: [ ^ BlKeyboardKey home ].
	keyName == #END ifTrue: [ ^ BlKeyboardKey end ].
	keyName == #KP_ENTER ifTrue: [ ^ BlKeyboardKey numpadEnter ].
	keyName == #BACKSPACE ifTrue: [ ^ BlKeyboardKey backspace ].
	keyName == #DELETE ifTrue: [ ^ BlKeyboardKey delete ].
	keyName == #RETURN ifTrue: [ ^ BlKeyboardKey return ].
	keyName == #TAB ifTrue: [ ^ BlKeyboardKey tab ].
	keyName == #ESCAPE ifTrue: [ ^ BlKeyboardKey escape ].
	keyName == #SPACE ifTrue: [ ^ BlKeyboardKey space ].
	keyName == #LEFT ifTrue: [ ^ BlKeyboardKey arrowLeft ].
	keyName == #RIGHT ifTrue: [ ^ BlKeyboardKey arrowRight ].
	keyName == #UP ifTrue: [ ^ BlKeyboardKey arrowUp ].
	keyName == #DOWN ifTrue: [ ^ BlKeyboardKey arrowDown ].
	keyName == #F1 ifTrue: [ ^ BlKeyboardKey F1 ].
	keyName == #F2 ifTrue: [ ^ BlKeyboardKey F2 ].
	keyName == #F3 ifTrue: [ ^ BlKeyboardKey F3 ].
	keyName == #F4 ifTrue: [ ^ BlKeyboardKey F4 ].
	keyName == #F5 ifTrue: [ ^ BlKeyboardKey F5 ].
	keyName == #F6 ifTrue: [ ^ BlKeyboardKey F6 ].
	keyName == #F7 ifTrue: [ ^ BlKeyboardKey F7 ].
	keyName == #F8 ifTrue: [ ^ BlKeyboardKey F8 ].
	keyName == #F9 ifTrue: [ ^ BlKeyboardKey F9 ].
	keyName == #F10 ifTrue: [ ^ BlKeyboardKey F10 ].
	keyName == #F11 ifTrue: [ ^ BlKeyboardKey F11 ].
	keyName == #F12 ifTrue: [ ^ BlKeyboardKey F12 ].
	^ aKey
]

{ #category : '*PharoGToolkit-Web' }
BlMorphicEventHandler >> handleKeyDown: aMorphicEvent [
	"Handle keyDown including Backspace and Delete (Pharo 13's OSWindowMorphicEventHandler
	distinguishes them via keyValue/key and does not emit keystroke events for them;
	handleDeleteOrBackspaceDown: still guards hasPressedKey: so legacy VMs never double-fire)."

	| aBlEvent aKey theModifiers |
	(self isScrollEvent: aMorphicEvent)
		ifTrue: [ ^ self ].

	aKey := self convertKeyFromEvent: aMorphicEvent.
	"Ugly mouse hack: F12 (106) toggles a global variable to tell the mouse handler
	to scroll horizontally."
	aKey value = 106 ifTrue: [
		self toggleHorizontalScrolling.
		^ self ].

	"we ignore already pressed keys (BlKeyboardProcessor drives key repeat)"
	(self hasPressedKey: aKey)
		ifTrue: [ ^ self ].

	theModifiers := self convertKeyModifiersFromEvent: aMorphicEvent.

	aBlEvent := BlKeyDownEvent new
		key: aKey;
		scanCode: aMorphicEvent scanCode;
		modifiers: theModifiers;
		timestamp: self time now.

	self registerPressedKey: aKey.

	self enqueue: aBlEvent
]

{ #category : '*PharoGToolkit-Web' }
BlMorphicEventHandler >> handleTextInputEvent: aMorphicTextInputEvent [
	"Forward Pharo 13's TextInputEvent (used for non-ASCII / Unicode characters >= 128)
	as a BlTextInputEvent. OSWindowMorphicEventHandler leaves buttons as nil on TextInputEvent."

	| text modifiers aBlEvent |
	text := aMorphicTextInputEvent text.
	(text isNil or: [ text isEmpty ]) ifTrue: [ ^ self ].

	modifiers := aMorphicTextInputEvent buttons
		ifNil: [ BlKeyModifiers new ]
		ifNotNil: [ self convertKeyModifiersFromEvent: aMorphicTextInputEvent ].

	aBlEvent := BlTextInputEvent new
		text: text;
		modifiers: modifiers;
		timestamp: DateAndTime now.

	self enqueue: aBlEvent
]
