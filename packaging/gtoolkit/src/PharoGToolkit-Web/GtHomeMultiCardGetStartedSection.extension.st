Extension { #name : 'GtHomeMultiCardGetStartedSection' }

{ #category : '*PharoGToolkit-Web' }
GtHomeMultiCardGetStartedSection >> gtBookCard [
	<gtSectionCard>
	<gtExample>
	<noTest>
	(self databaseIsPresent: self gtBookName)
		ifFalse: [ ^ GtHomeCard empty ].
	^ GtHomeCard lepiterBaseWithTableOfContents
		title: 'Glamorous Toolkit Book';
		description: 'Read the extensive book';
		priority: 10;
		pageName: 'Glamorous Toolkit';
		databaseName: self gtBookName;
		readMoreToolbar;
		details: [ :db |
			| snippets somePages |
			somePages := db pages select: #shouldAppearInIndexOrDailyNotes.
			snippets := somePages flatCollect: #allChildrenDepthFirst.
			somePages size asString , ' pages | '
				, snippets size asString , ' snippets' ];
		yourself
]
