Class {
	#name : 'ReSlangRedundantTypeDeclarationRule',
	#superclass : 'ReAbstractRule',
	#category : 'VMMaker-Slang',
	#package : 'VMMaker',
	#tag : 'Slang'
}

{ #category : 'accessing' }
ReSlangRedundantTypeDeclarationRule class >> ruleName [
	"ReAbstractRule class>>#ruleName is a subclass responsibility: rebuilding the settings tree
	(SystemSettingsPersistence, when the image starts under another computerUUID) asks every rule for it"

	^ 'Type declaration for missing local'
]

{ #category : 'testing - interest' }
ReSlangRedundantTypeDeclarationRule class >> checksNode [

	^ true
]

{ #category : 'running' }
ReSlangRedundantTypeDeclarationRule >> basicCheck: aNode [

	^ aNode isPragma and: [
		  aNode isTypeDefinition and: [
			  (aNode methodNode allDefinedVariables includes:
				  (aNode argumentAt: #var:) value) not ] ]
]

{ #category : 'accessing' }
ReSlangRedundantTypeDeclarationRule >> name [

	^ self class ruleName
]
