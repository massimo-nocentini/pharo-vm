Extension { #name : 'GtHomeNotifications' }

{ #category : '*PharoGToolkit-Web' }
GtHomeNotifications >> availableNotifications [
	"Only show the 'Get started' tour notification when the on-disk Glamorous Toolkit Book database is loaded."

	| hasGtBook |
	hasGtBook := LeDatabasesRegistry uniqueInstance defaultLogicalDatabase databases
		anySatisfy: [ :each | each databaseName = LeDatabase gtBookName ].
	hasGtBook ifFalse: [ ^ #() ].
	^ { self takeATourNotification }
]
