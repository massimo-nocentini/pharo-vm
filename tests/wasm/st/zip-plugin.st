"zip-plugin.st - lane 86: the ZipPlugin against the Smalltalk code of the image that runs
 without it: FastInflateStream>>#decompressBlock:with:, CRC class and Adler32 class
 >>#update:from:to:in:, ZipWriteStream>>#deflateBlock:chainLength:goodMatch:,
 DeflateStream>>#updateHashTable:delta: and ZipEncoder>>#privateSendBlock:with:with:with:.
 Pharo 12 to 14 call the plugin from these methods. Pharo 15 took the primitives out: when
 they are missing, the file named by ZIP_OVERRIDES (zip-overrides.st, the methods of
 VM-Plugins-Primitives-Overrides) is filed in first.
 ZIP_LANE_PART is compare (the default) or suites. Every line it prints is a check:
 '<name> ok ...' or '<name> FAIL ...'.
 The fallback mode installs, under the same selectors, the code of these methods without
 the primitive: the code that runs on a VM without the plugin. The 'pr' copies call the
 primitive alone and answer {#zipLaneFailed. errorCode} when it fails."
| out env part check outcome specs hasPragma stock filedIn pluginMethods fallbackMethods restore withFallback both pr refused structured text runs rnd random vectors expected datasets levels writeGzip odd reader data |
out := [:s | Stdio stdout nextPutAll: s; lf; flush].
env := OSEnvironment current.
part := env at: 'ZIP_LANE_PART' ifAbsent: ['compare'].
check := [:name :failures :info |
	out value: name, (failures isEmpty
		ifTrue: [' ok ']
		ifFalse: [' FAIL ', (([failures first printString] on: Error do: [:e | 'unprintable']) in: [:t | t first: (t size min: 300)]), ' (', failures size printString, ' in all) ']), info].
outcome := [:block | [[block value] valueWithin: 30 seconds onTimeout: [#timeout]]
	on: Error do: [:e | e class name, ': ', (e messageText ifNil: [''])]].

specs := {
	{FastInflateStream. #decompressBlock:with:. 'primitiveInflateDecompressBlock'}.
	{CRC class. #update:from:to:in:. 'primitiveUpdateGZipCrc32'}.
	{Adler32 class. #update:from:to:in:. 'primitiveUpdateAdler32'}.
	{ZipWriteStream. #deflateBlock:chainLength:goodMatch:. 'primitiveDeflateBlock'}.
	{DeflateStream. #updateHashTable:delta:. 'primitiveDeflateUpdateHashTable'}.
	{ZipEncoder. #privateSendBlock:with:with:with:. 'primitiveZipSendBlock'}}.
hasPragma := [:s | (s first includesSelector: s second)
	and: [((s first >> s second) pragmas collect: [:p | p arguments first]) includes: s third]].
stock := specs allSatisfy: hasPragma.
filedIn := false.
stock ifFalse: [(env at: 'ZIP_OVERRIDES' ifAbsent: [nil]) ifNotNil: [:f |
	CodeImporter evaluateFileNamed: f. filedIn := true]].
part = 'compare' ifTrue: [
	out value: 'builtin-ZipPlugin', ((Smalltalk vm listBuiltinModules includes: 'ZipPlugin (i)') ifTrue: [' ok'] ifFalse: [' FAIL']).
	out value: 'zip-methods', ((specs allSatisfy: hasPragma) ifTrue: [' ok '] ifFalse: [' FAIL ']),
		(stock ifTrue: ['in the stock image'] ifFalse: [filedIn ifTrue: ['filed in'] ifFalse: ['missing']])].

pluginMethods := specs collect: [:s | s first >> s second].
fallbackMethods := specs collect: [:s | | m src header |
	m := s first >> s second.
	src := m sourceCode.
	(m ast pragmas detect: [:p | p selector beginsWith: 'primitive:']) sourceInterval in: [:i |
		src := src copyReplaceFrom: i first to: i last with: ''].
	header := String streamContents: [:w | s second keywords with: m argumentNames do: [:k :a | w nextPutAll: k; space; nextPutAll: a; space]].
	s first compile: 'pr', header, '<primitive: ''', s third, ''' module: ''ZipPlugin'' error: ec> ^{#zipLaneFailed. ec', (s second = #privateSendBlock:with:with:with: ifTrue: ['. MatchLengthCodes'] ifFalse: ['']), '}' classified: 'lane-86'.
	s first compile: 'fb', src classified: 'lane-86'.
	s first >> ('fb', s second) asSymbol].
restore := [specs with: pluginMethods do: [:s :m | s first addSelectorSilently: s second withMethod: m]].
withFallback := [:block |
	[specs with: fallbackMethods do: [:s :m | s first addSelectorSilently: s second withMethod: m].
	 block value] ensure: restore].
"the outcomes of block with the plugin and without it"
both := [:block | {outcome value: block. withFallback value: [outcome value: block]}].
pr := [:rcvr :sel :args | rcvr perform: ('pr', sel) asSymbol withArguments: args].
refused := [:answer | answer isArray and: [answer size >= 2 and: [answer first == #zipLaneFailed]]].

"the data of the vectors of zlib below, as Python made them"
structured := [:k | (ByteArray new: k) collectWithIndex: [:b :i | ((i - 1) * (i - 1) + ((i - 1) bitShift: -7)) \\ 251]].
text := [:k | | words w i |
	words := #('the' 'quick' 'brown' 'fox' 'jumps' 'over' 'a' 'lazy' 'dog' 'while' 'pharo' 'inflates' 'deflate' 'streams').
	w := WriteStream on: (String new: k + 20). i := 0.
	[w position < k] whileTrue: [w nextPutAll: (words at: (i * 7 + (i // 5)) \\ words size + 1); space. i := i + 1].
	(w contents first: k) asByteArray].
runs := (ByteArray new: 20000), ((ByteArray new: 6000) collectWithIndex: [:b :i | i odd ifTrue: [97] ifFalse: [98]]).
rnd := Random seed: 86.
random := [:k | (ByteArray new: k) collect: [:b | (rnd nextInteger: 256) - 1]].
"kind, data, size, the bytes of Python 3's zlib: raw deflate at level 1 and 9, with fixed codes,
 stored, long runs (code 285), Z_RLE; a zlib stream; a gzip file"
vectors := #(
	#(#raw #structured 1500 '01dc0523fa00010409101924314051647990a9c4e10526496e95bee91b4a7baee31f5893d0145598dd2972bd0f5eaf075cb3116cc92d8ef15bc2309b0d7ced65da56cf4fcc50d159de6af38315a43acd67039c3cd97d23c6701cc57527d68c44f9b57333f0b47a420cd3a1714317e8c09a76543416f5dbc3ad998777695d534b45413f3f41464c545e6a78889aaec4dcf6173555779bc1e9184472a2d40d437bb5f13474b6fa458dd72876c61d71c7247eda3d9d0468ce3ba51684f46bdf5ad251cd50d057db66ee7d0e9c31c35cf28f2eca6d12b45d08b05f10be732ade995615d1945920e4af7c4b1ceabf966f4a2706e2c5aa917a65524132251a110a05020102050a111b26334253667b92abc6e307284b7097c0eb1d4c7db0e5215a95d216579adf2b74bf1160b1095eb5136ecb2f90f35dc4329d0f7eef67dc58d151ce52d35be06cf58517a63ccf69059e3edb7f25c8721ec77729d88e4600b77535f2b67c440ed5a3734519eac29c78563618f7ddc5af9b89796b5f554d4743414143474d555f6b7a8a9cb0c6def8193757799dc3eb1a4674a4d60f457db7f33676b801478fd92a78c81f73c92680dc3f9f066ad03da71886f66de15cd453cf52d259dd68f07f109e33c55ef49130cc6f14b65f0ab26112c0752ce09b5817d3965b22e6b17e4d1eecc198714c2908e4c7ac937c67544334271c130c07040304070c131c27344354687d94adc8e5092a4d7299c2ed1f4e7fb2e7235c97d418599ce12d76c11362b30b60b71570cd3192f55fc6349f1180f169de5ad353d054d55de26ef78719a83ed16b07a040dd8127ca7420c9792bda904802b97737f4b87e4610d7a575471becc49e7a58381af9dfc7b19d8b7b6d61574f4945434345494f57616d7b8b9db1c7e0fa1b39597b9fc5ed1c4876a6d811477fb9f53878ba034991db2c7aca2175cb2882de41a1086cd23fa91a88f86fe35ed655d154d45bdf6af28112a035c760f69332ce7116b8610cb46314c2772ee29d5a19d5985d24e8b3804f20eec39a734e2b0ae6c9ae957e69564536291e150e09060506090e151e29364556697e95aec9e70b2c4f749bc4ef215081b4e9255e99d61a5b9ee32f78c31564b50d62b91772cf3394f761c836a11382f36be05cd555d256d75fe470f9891baa40d36d09a242df8329cc7622cb7b2ddc924a04bb7939f6ba804812d9a777491deec6a07c5a3a1c00e1c9b39f8d7d6f6359514b474545474b5159636f7d8d9fb3c9e1001c3a5a7da1c7ef1e4a78a8da134981bbf73a7abc054b93dd2e7ccc2377cd2a84e043a30a6ed441ab1c8afa71e560d857d356d65de16cf48314a237c962f89534d07318ba630eb66516c47930e49f5c1bd79a5f26eab5825122f0c59c75502d0ce8cbb097806b5847382b2017100b0807080b1017202b3847586b8097b0cbe80c2d50759dc6f1235283b6eb27609bd81c5da0e5317ac51766b70f64bb1974d13596f963ca38a31584f56de25ed757d458d961e672008b1dac42d56f0ba444e1852bce7824cd7d2fde944c06bd7b3bf8bc824a14dba9794b1ff0c8a27e5c3c1e02e3cbb5a18f7f71655b534d494747494d535b65717f8fa1b5cbe3021e3c5c7ea2c8f01f4c7aaadc154b83bdf93c7cbe074d95df307ece2579cf2c86e245a50c70d643ad1e8c0173e762da59d558d85fe36ef68516a439cb64fa9736d2751abc6510b86718c67b32e6a15e1dd99c6128ecb7845324f2c79e77522f0eeacdb299826d5a493a2d2219120d0a090a0d1219222d3a495a6d8299b2cdea0e2f52779ec7f2245385b8ed29629dda1e5fa2e7337cc71968b91166bd1b76d337980065cc3aa51786f76fe460d959d65adb63e874028d1fae44d7710da646e3872dd07a26cf7f31e0964e08bf7d3dfabe844c16ddab7b4d21f2caa4805e3e2004e5cdb7a3918173675d554f4b49494b4f555d67738191a3b7cde504203e5e80a4caf2214d7babdd164d85bf003e7ec0094f97e13280d0277bd12e88e447a70e72d845af208e0375e964dc5bd75ada61e570f88718a63bcd66019938d4771cbe6712ba691ac87d34e8a3601fdb9e632aeeb9865526f4c9a079543110eccfb49b846f5c4b3c')
	#(#raw #text 8000 'edcf3112c2300c00c1afe86b8228d8e044c15608f07a66a880b8a3bdeeaedc4826459f0f89cf18fc24d7351f2f3f75a8becdb2a55cacd34bd2ea32fa7d57e7755a9ae4792c1ad6fa3bd87bc56f56fba3d2a29a4eedab02010204081020408000010204081020408000010204081020408000010204081020f85bf002')
	#(#raw #text 3000 '2bc94855c849acaa54284166a4e4a72b1496662667a3b1928af2cbf314ca33327352b1b00b32128bf215d2f22b305859a5b905c50a997969398925a9c5d8b929a960ae427e596a11764ea2427149516a626e310aab64d407a33e18f5c1a80f467d30ea83511f8cfa60d407a33e18f63e0000')
	#(#raw #structured 700 '01bc0243fd00010409101924314051647990a9c4e10526496e95bee91b4a7baee31f5893d0145598dd2972bd0f5eaf075cb3116cc92d8ef15bc2309b0d7ced65da56cf4fcc50d159de6af38315a43acd67039c3cd97d23c6701cc57527d68c44f9b57333f0b47a420cd3a1714317e8c09a76543416f5dbc3ad998777695d534b45413f3f41464c545e6a78889aaec4dcf6173555779bc1e9184472a2d40d437bb5f13474b6fa458dd72876c61d71c7247eda3d9d0468ce3ba51684f46bdf5ad251cd50d057db66ee7d0e9c31c35cf28f2eca6d12b45d08b05f10be732ade995615d1945920e4af7c4b1ceabf966f4a2706e2c5aa917a65524132251a110a05020102050a111b26334253667b92abc6e307284b7097c0eb1d4c7db0e5215a95d216579adf2b74bf1160b1095eb5136ecb2f90f35dc4329d0f7eef67dc58d151ce52d35be06cf58517a63ccf69059e3edb7f25c8721ec77729d88e4600b77535f2b67c440ed5a3734519eac29c78563618f7ddc5af9b89796b5f554d4743414143474d555f6b7a8a9cb0c6def8193757799dc3eb1a4674a4d60f457db7f33676b801478fd92a78c81f73c92680dc3f9f066ad03da71886f66de15cd453cf52d259dd68f07f109e33c55ef49130cc6f14b65f0ab26112c0752ce09b5817d3965b22e6b17e4d1eecc198714c2908e4c7ac937c67544334271c130c07040304070c131c27344354687d94adc8e5092a4d7299c2ed1f4e7fb2e7235c97d418599ce12d76c11362b30b60b71570cd3192f55fc6349f1180f169de5ad353d054d55de26ef78719a83ed16b07a040dd8127ca7420c9792bda904802b97737f4b87e4610d7a575471becc49e7a58381af9dfc7b19d8b7b6d61574f4945434345494f57616d7b8b9db1c7e0fa1b39597b9fc5ed1c4876a6d811477fb9f53878ba034991db2c7aca2175cb2882de41a1086cd23fa91a88f86fe35ed655d154d45bdf6af28112a0')
	#(#raw #runs 26000 'edc1310100000803a055d5fe2116c2c7034800000000000000000000000000000000000000f860565555555555bd2e')
	#(#raw #text 5000 '05c1010284200804c0afecd728312d14033cabd7df4c1486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb12171160a86fed890380b0583e0614ccd41f030a6e6204461087d2fa23084be175118490fdcb3ee17921eb867dd2f243db099ae8e55aa3036d3d5b14a15c666ba3a462153647d300a9922eb8351c814e76cc3517b160a769cb30d47ed5928d871ce361c89b35030f4c786c4592818fa6343e22c140c8287313507c1c3989a83108521f4bd88c210fa5e4461243d70cfba5f487ae09e75bf90f4c066ba3a56a9c2d84c57c72a55189be9ea18854c91f5c128648aac0f4621539cb30d47ed5928d871ce361cb567a160c739db7024ce42c1d01f1b1267a160e88f0d89b35030081ec6d41c040f636a0e421486d0f7220a43e87b118591f4c03deb7e21e9817bd6fd42d2039be9ea58a50a63335d1dab54616ca6ab63143245d607a39029b23e18854c71ce361cb567a160c739db70d49e85821de76cc391380b05437f6c489c8582a13f3624ce42c12078185373103c8ca93908511842df8b280ca1ef451446d203f7acfb85a407ee59f70b490f6ca6ab63952a8ccd7475ac5285b199ae8e51c814591f8c42a6c8fa601432c539db70d49e85821de76cc3517b160a769cb30d47e22c140cfdb1fd01')
	#(#zlib #text 4000 '789cedcfc90d80300c05d156dc9a014302014362d6ea9138b1a401a47f9b393e7342818f9dec1e953634cdbeec5e55445d075a9d0f92e9d17154aa75fb543bf763223fd4814d527e2bb9967491981fa66451b84f8f320820800002082080000208208000020820f8bde004050ac132')
	#(#gzip #structured 1200 '1f8b080000000000020301b0044ffb00010409101924314051647990a9c4e10526496e95bee91b4a7baee31f5893d0145598dd2972bd0f5eaf075cb3116cc92d8ef15bc2309b0d7ced65da56cf4fcc50d159de6af38315a43acd67039c3cd97d23c6701cc57527d68c44f9b57333f0b47a420cd3a1714317e8c09a76543416f5dbc3ad998777695d534b45413f3f41464c545e6a78889aaec4dcf6173555779bc1e9184472a2d40d437bb5f13474b6fa458dd72876c61d71c7247eda3d9d0468ce3ba51684f46bdf5ad251cd50d057db66ee7d0e9c31c35cf28f2eca6d12b45d08b05f10be732ade995615d1945920e4af7c4b1ceabf966f4a2706e2c5aa917a65524132251a110a05020102050a111b26334253667b92abc6e307284b7097c0eb1d4c7db0e5215a95d216579adf2b74bf1160b1095eb5136ecb2f90f35dc4329d0f7eef67dc58d151ce52d35be06cf58517a63ccf69059e3edb7f25c8721ec77729d88e4600b77535f2b67c440ed5a3734519eac29c78563618f7ddc5af9b89796b5f554d4743414143474d555f6b7a8a9cb0c6def8193757799dc3eb1a4674a4d60f457db7f33676b801478fd92a78c81f73c92680dc3f9f066ad03da71886f66de15cd453cf52d259dd68f07f109e33c55ef49130cc6f14b65f0ab26112c0752ce09b5817d3965b22e6b17e4d1eecc198714c2908e4c7ac937c67544334271c130c07040304070c131c27344354687d94adc8e5092a4d7299c2ed1f4e7fb2e7235c97d418599ce12d76c11362b30b60b71570cd3192f55fc6349f1180f169de5ad353d054d55de26ef78719a83ed16b07a040dd8127ca7420c9792bda904802b97737f4b87e4610d7a575471becc49e7a58381af9dfc7b19d8b7b6d61574f4945434345494f57616d7b8b9db1c7e0fa1b39597b9fc5ed1c4876a6d811477fb9f53878ba034991db2c7aca2175cb2882de41a1086cd23fa91a88f86fe35ed655d154d45bdf6af28112a035c760f69332ce7116b8610cb46314c2772ee29d5a19d5985d24e8b3804f20eec39a734e2b0ae6c9ae957e69564536291e150e09060506090e151e29364556697e95aec9e70b2c4f749bc4ef215081b4e9255e99d61a5b9ee32f78c31564b50d62b91772cf3394f761c836a11382f36be05cd555d256d75fe470f9891baa40d36d09a242df8329cc7622cb7b2ddc924a04bb7939f6ba804812d9a777491deec6a07c5a3a1c00e1c9b39f8d7d6f6359514b474545474b5159636f7d8d9fb3c9e1001c3a5a7da1c7ef1e4a78a8da134981bbf73a7abc054b93dd2e7ccc2377cd2a84e043a30a6ed441ab1c8afa71e560d857d356d65de16cf48314a237c962f89534d07318ba630eb66516c47930e49f5c1bd79a5f26eab5825122f0c59c75502d0ce8cbb097806b5847382b2017100b0807080b1017202b3847586b8097b0cbe80c2d50759dc6f1235283b6eb27609bd81c5da0e5317ac51766b70f64bb1974d13596f963ca38a31584f56de25ed757d458d961e672008b1dac42d56f0ba444e1852bce7824cd7d2fde944c06bd7b3bf8bc824a14dba9794b1ff0c8a27e5c3c1e02e3cbb5a18f7f71655b534d494747494d535b65717f8fa1b5cbe3021e3c5c7ea2c8f01f4c7aaadc154b83bdf93c7cbe074d95df307ece2579cf2c86e245a50c70d643ad1e8c0173e762da59d558d85fe36ef6853ba2840fb0040000')
).
expected := vectors collect: [:v | v second = #structured
	ifTrue: [structured value: v third]
	ifFalse: [v second = #text ifTrue: [text value: v third] ifFalse: [runs]]].
reader := [:kind :bytes | kind = #raw
	ifTrue: [FastInflateStream on: bytes]
	ifFalse: [kind = #zlib ifTrue: [ZLibReadStream on: bytes] ifFalse: [GZipReadStream on: bytes]]].
levels := (DeflateStream class canUnderstand: #on:level:) ifTrue: [#(nil 0 1 2 3 4 5 6 7 8 9)] ifFalse: [#(nil)].
datasets := {
	#text -> (text value: 40000). #structured -> (structured value: 20000). #runs -> runs.
	#random -> (random value: 20000).
	#mixed -> ((text value: 10000), (random value: 5000), (ByteArray new: 10000), (text value: 5000)).
	#empty -> #[]. #one -> #[7]. #small -> 'hello hello hello hello' asByteArray}.
writeGzip := [:cls :bytes :level :seed | ByteArray streamContents: [:w | | z rg i |
	z := level ifNil: [cls on: w] ifNotNil: [cls on: w level: level].
	rg := Random seed: seed. i := 1.
	[i <= bytes size] whileTrue: [ | k |
		k := (rg nextInteger: 7000) min: bytes size - i + 1.
		z next: k putAll: bytes startingAt: i. i := i + k].
	z close]].
Smalltalk at: #ZipLane put: (Dictionary new
	at: #buf put: (random value: 100100);
	at: #out put: out;
	at: #env put: env;
	at: #part put: part;
	at: #check put: check;
	at: #outcome put: outcome;
	at: #specs put: specs;
	at: #pluginMethods put: pluginMethods;
	at: #fallbackMethods put: fallbackMethods;
	at: #restore put: restore;
	at: #withFallback put: withFallback;
	at: #both put: both;
	at: #pr put: pr;
	at: #refused put: refused;
	at: #structured put: structured;
	at: #text put: text;
	at: #runs put: runs;
	at: #rnd put: rnd;
	at: #random put: random;
	at: #vectors put: vectors;
	at: #expected put: expected;
	at: #reader put: reader;
	at: #levels put: levels;
	at: #datasets put: datasets;
	at: #writeGzip put: writeGzip;
	at: #stock put: stock;
	at: #filedIn put: filedIn;
	at: #hasPragma put: hasPragma;
	yourself)!

| L check specs pluginMethods restore pr structured text uses falls form data gzb r |
L := Smalltalk at: #ZipLane.
check := L at: #check.
specs := L at: #specs.
pluginMethods := L at: #pluginMethods.
restore := L at: #restore.
pr := L at: #pr.
structured := L at: #structured.
text := L at: #text.
(L at: #part) = 'compare' ifTrue: [
"zip-primitives: each method counts how often the primitive answered and failed during a gzip,
 a zlib and a PNG round trip"
uses := Bag new. falls := Bag new.
Smalltalk at: #ZipLaneUses put: uses; at: #ZipLaneFalls put: falls.
specs with: pluginMethods do: [:s :m | | call |
	call := String streamContents: [:w | s second keywords with: m argumentNames do: [:k :a | w nextPutAll: k; space; nextPutAll: a; space]].
	s first compile: call, '| r | r := self pr', call, '.
	(r isArray and: [r size >= 2 and: [r first == #zipLaneFailed]]) ifTrue: [(Smalltalk at: #ZipLaneFalls) add: ''', s first name, '>>', s second, '''. ^self fb', call, '].
	(Smalltalk at: #ZipLaneUses) add: ''', s first name, '>>', s second, '''. ^r' classified: 'lane-86'].
[data := (text value: 100000), (structured value: 30000), (ByteArray new: 5000).
 gzb := ByteArray streamContents: [:w | (GZipWriteStream on: w) nextPutAll: data; close].
 (GZipReadStream on: gzb) upToEnd = data ifFalse: [falls add: #gzipRoundTrip].
 gzb := ByteArray streamContents: [:w | (ZLibWriteStream on: w) nextPutAll: data; close].
 (ZLibReadStream on: gzb) upToEnd = data ifFalse: [falls add: #zlibRoundTrip].
 form := Form extent: 64 @ 48 depth: 32.
 1 to: form bits size do: [:i | form bits at: i put: (16rFF000000 bitOr: (i * 2654435761 \\ 16r1000000))].
 (PNGReadWriter on: (ByteArray streamContents: [:w | (PNGReadWriter on: w) nextPutImage: form]) readStream) nextImage bits = form bits
	ifFalse: [falls add: #pngRoundTrip]] ensure: restore.
check value: 'zip-primitives'
	value: ((specs reject: [:s | (uses occurrencesOf: s first name, '>>', s second) > 0]) collect: [:s | s second -> #unused]), (falls asSet asArray collect: [:k | k -> (falls occurrencesOf: k)])
	value: 'answered ', (', ' join: (specs collect: [:s | s first name, '>>', s second, ' ', (uses occurrencesOf: s first name, '>>', s second) printString]))]!

| L check both random results lengths buf inits |
L := Smalltalk at: #ZipLane.
buf := L at: #buf.
check := L at: #check.
both := L at: #both.
random := L at: #random.
(L at: #part) = 'compare' ifTrue: [
"checksums-equal: CRC-32 and Adler-32 of 308 lengths from 8 values, at 13 offsets, and the check values of '123456789'"
lengths := (0 to: 300) asArray, #(1000 4095 4096 4097 65535 65536 100000).
inits := #(0 1 16rFFFFFFFF 16r12345678 16rFFF0FFF0 65520 65521 16rFFFF0000).
results := both value: [ | acc |
	acc := OrderedCollection new.
	lengths doWithIndex: [:k :j | | start |
		start := j \\ 13 + 1.
		inits do: [:c |
			acc add: (CRC update: c from: start to: start + k - 1 in: buf);
			  add: (Adler32 update: c from: start to: start + k - 1 in: buf)]].
	acc asArray].
check value: 'checksums-equal'
	value: (results first = results last ifTrue: [#()] ifFalse: [#(#differ)]),
		((((CRC update: 16rFFFFFFFF from: 1 to: 9 in: '123456789' asByteArray) bitXor: 16rFFFFFFFF) = 16rCBF43926
			and: [(Adler32 update: 1 from: 1 to: 9 in: '123456789' asByteArray) = 16r091E01DE])
				ifTrue: [#()] ifFalse: [#(#checkValues)])
	value: (results first isArray ifTrue: [results first size printString] ifFalse: [results first printString]), ' values']!

| L out check outcome both results buf odd |
L := Smalltalk at: #ZipLane.
buf := L at: #buf.
out := L at: #out.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
(L at: #part) = 'compare' ifTrue: [
"checksums-args: indices out of range, empty ranges, values of more than 32 bits, negative ones,
 collections of other kinds: the same answers or errors as the code of the image"
odd := OrderedCollection new.
{CRC. Adler32} do: [:c |
	odd add: [c update: 0 from: 0 to: 5 in: buf]; add: [c update: 0 from: 5 to: buf size + 1 in: buf];
		add: [c update: 7 from: 5 to: 4 in: buf]; add: [c update: (2 raisedTo: 40) from: 1 to: 10 in: buf];
		add: [c update: -1 from: 1 to: 10 in: buf]; add: [c update: 0 from: 1 to: 3 in: #(1 2 3)];
		add: [c update: 0 from: 1 to: 3 in: 'abc']; add: [c update: 0 from: 1 to: 3 in: #abc];
		add: [c update: 0 from: 1 to: 8 in: (WordArray new: 3)]; add: [c update: 0 from: 1 to: 3 in: nil]].
results := both value: [odd asArray collect: [:b | outcome value: b]].
check value: 'checksums-args'
	value: ((1 to: odd size) reject: [:i | (results first at: i) = (results last at: i)])
	value: odd size printString, ' calls']!

| L check outcome both text random levels datasets writeGzip bad n results data |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
text := L at: #text.
random := L at: #random.
levels := L at: #levels.
datasets := L at: #datasets.
writeGzip := L at: #writeGzip.
(L at: #part) = 'compare' ifTrue: [
"deflate-equal: the bytes of GZipWriteStream and ZLibWriteStream, written in chunks of random
 sizes, at every level the image has (Pharo 15: 0 to 9), with the preset dictionary of Pharo 15;
 then read back"
bad := OrderedCollection new. n := 0.
datasets do: [:d | levels do: [:level | {GZipWriteStream. ZLibWriteStream} do: [:cls | | rr |
	n := n + 1.
	rr := both value: [writeGzip value: cls value: d value value: level value: n].
	rr first = rr last ifFalse: [bad add: {d key. level. cls name. #differ}].
	(rr first isKindOf: ByteArray)
		ifFalse: [bad add: {d key. level. cls name. rr first}]
		ifTrue: [(outcome value: [((cls == GZipWriteStream ifTrue: [GZipReadStream] ifFalse: [ZLibReadStream]) on: rr first) upToEnd]) = d value
			ifFalse: [bad add: {d key. level. cls name. #roundTrip}]]]]].
"byte after byte"
results := both value: [ByteArray streamContents: [:w | | z | z := GZipWriteStream on: w. (text value: 3000) do: [:b | z nextPut: b]. z close]].
n := n + 1. results first = results last ifFalse: [bad add: #nextPut].
(ZLibWriteStream class canUnderstand: #on:dictionary:) ifTrue: [ | dict |
	dict := text value: 3000.
	data := (text value: 20000), (random value: 3000).
	results := both value: [ByteArray streamContents: [:w | (ZLibWriteStream on: w dictionary: dict) nextPutAll: data; close]].
	n := n + 1. results first = results last ifFalse: [bad add: #dictionary]].
check value: 'deflate-equal' value: bad value: n printString, ' streams, levels ', levels printString]!

| L check outcome both vectors expected reader results |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
vectors := L at: #vectors.
expected := L at: #expected.
reader := L at: #reader.
(L at: #part) = 'compare' ifTrue: [
"inflate-vectors: the vectors of zlib, with the plugin and without"
results := both value: [vectors collect: [:v | outcome value: [(reader value: v first value: (ByteArray readHexFrom: v fourth)) upToEnd]]].
check value: 'inflate-vectors'
	value: ((1 to: vectors size) reject: [:i | (results first at: i) = (expected at: i) and: [(results last at: i) = (expected at: i)]])
	value: vectors size printString, ' streams']!

| L check outcome both random vectors reader datasets writeGzip results corrupt bases okCount r |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
random := L at: #random.
vectors := L at: #vectors.
reader := L at: #reader.
datasets := L at: #datasets.
writeGzip := L at: #writeGzip.
(L at: #part) = 'compare' ifTrue: [
"inflate-corrupt: truncated streams, bytes replaced, bits flipped and random bytes: the same
 bytes or the same error as the code of the image"
r := Random seed: 1986.
corrupt := OrderedCollection new.
bases := {#raw -> (ByteArray readHexFrom: (vectors at: 6) fourth). #raw -> (ByteArray readHexFrom: (vectors at: 2) fourth).
	#raw -> (ByteArray readHexFrom: (vectors at: 3) fourth). #raw -> (ByteArray readHexFrom: (vectors at: 4) fourth).
	#gzip -> (writeGzip value: GZipWriteStream value: (datasets at: 5) value value: nil value: 5)}.
bases do: [:b | | v size |
	v := b value. size := v size.
	(size <= 300 ifTrue: [0 to: size - 1] ifFalse: [(0 to: 199) collect: [:i | i * size // 200]]) do: [:k | corrupt add: b key -> (v first: k)].
	150 timesRepeat: [ | c | c := v copy. c at: (r nextInteger: size) put: (r nextInteger: 256) - 1. corrupt add: b key -> c].
	150 timesRepeat: [ | c i | c := v copy. i := r nextInteger: size.
		c at: i put: ((c at: i) bitXor: (1 bitShift: (r nextInteger: 8) - 1)). corrupt add: b key -> c]].
100 timesRepeat: [corrupt add: #raw -> ((ByteArray new: (r nextInteger: 300)) collect: [:x | (r nextInteger: 256) - 1])].
results := both value: [corrupt asArray collect: [:c | outcome value: [(reader value: c key value: c value) upToEnd]]].
okCount := results first count: [:x | x isKindOf: ByteArray].
check value: 'inflate-corrupt'
	value: ((1 to: corrupt size) reject: [:i | (results first at: i) = (results last at: i)]) asArray
	value: corrupt size printString, ' streams: ', okCount printString, ' decoded, ', (corrupt size - okCount) printString, ' errors']!

| L check outcome both pr refused bad mk lit1 dist1 chain cases tables snapshot |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
pr := L at: #pr.
refused := L at: #refused.
(L at: #part) = 'compare' ifTrue: [
"inflate-refused: receivers and tables that the primitive must refuse, before it changes the
 receiver; then the same outcome as the code of the image"
mk := [:block | | s |
	s := FastInflateStream basicNew.
	s instVarNamed: 'collection' put: (ByteArray new: 64); instVarNamed: 'position' put: 0;
		instVarNamed: 'readLimit' put: 0; instVarNamed: 'state' put: 0; instVarNamed: 'bitBuf' put: 0;
		instVarNamed: 'bitPos' put: 0; instVarNamed: 'source' put: (ByteArray new: 8);
		instVarNamed: 'sourcePos' put: 0; instVarNamed: 'sourceLimit' put: 8.
	block value: s.
	s].
lit1 := [:entry | WordArray with: (1 bitShift: 24) + 2 with: entry with: 256].
dist1 := [:entry | WordArray with: (1 bitShift: 24) + 2 with: entry with: entry].
"17 sub tables of 1 bit each before a literal: InflateStream's tables chain at most 15"
chain := WordArray new: 20.
chain at: 1 put: (1 bitShift: 24) + 2.
1 to: 17 do: [:k | chain at: k + 1 put: (1 bitShift: 24) + k + 2].
chain at: 19 put: 65; at: 20 put: 65.
snapshot := [:s | ((1 to: s class instSize) reject: [:i | i = 1]) collect: [:i | s instVarAt: i]].
cases := {
	'valid' -> {[:s | ]. lit1 value: 65. dist1 value: 1. nil}.
	'readLimit -1' -> {[:s | s instVarNamed: 'readLimit' put: -1]. lit1 value: 65. dist1 value: 1. nil}.
	'sourcePos -1' -> {[:s | s instVarNamed: 'sourcePos' put: -1]. lit1 value: 65. dist1 value: 1. nil}.
	'bitPos -1' -> {[:s | s instVarNamed: 'bitPos' put: -1]. lit1 value: 65. dist1 value: 1. nil}.
	'bitPos 33' -> {[:s | s instVarNamed: 'bitPos' put: 33]. lit1 value: 65. dist1 value: 1. nil}.
	'bitBuf -1' -> {[:s | s instVarNamed: 'bitBuf' put: -1]. lit1 value: 65. dist1 value: 1. nil}.
	'bitBuf 2^33' -> {[:s | s instVarNamed: 'bitBuf' put: (1 bitShift: 33)]. lit1 value: 65. dist1 value: 1. nil}.
	'past the source' -> {[:s | s instVarNamed: 'source' put: (ByteArray new: 2); instVarNamed: 'sourceLimit' put: 100]. lit1 value: 65. dist1 value: 1. nil}.
	'past the table' -> {[:s | ]. WordArray with: (4 bitShift: 24) + 2 with: 65 with: 256. dist1 value: 1. nil}.
	'17 bits' -> {[:s | ]. WordArray with: (17 bitShift: 24) + 2 with: 65 with: 256. dist1 value: 1. nil}.
	'index -1' -> {[:s | ]. WordArray with: (1 bitShift: 24) + 2 with: (1 bitShift: 24) with: 256. dist1 value: 1. nil}.
	'17 sub tables' -> {[:s | ]. chain. dist1 value: 1. nil}.
	'distance before the start' -> {[:s | ]. lit1 value: 16r10003. dist1 value: 100. nil}.
	'length 0' -> {[:s | ]. lit1 value: 16r10000. dist1 value: 1. nil}.
	'17 extra bits' -> {[:s | ]. lit1 value: (18 bitShift: 16) + 3. dist1 value: 1. nil}.
	'bits 30 and 31' -> {[:s | ]. lit1 value: 16rC0000003. dist1 value: 1. nil}.
	'empty table' -> {[:s | ]. WordArray new. dist1 value: 1. nil}.
	'source of words' -> {[:s | s instVarNamed: 'source' put: (WordArray new: 2)]. lit1 value: 65. dist1 value: 1. nil}.
	'collection of words' -> {[:s | s instVarNamed: 'collection' put: (WordArray new: 16)]. lit1 value: 65. dist1 value: 1. nil}.
	'read-only collection' -> {[:s | (s instVarNamed: 'collection') beReadOnlyObject]. lit1 value: 65. dist1 value: 1. #'no modification'}.
	'read-only stream' -> {[:s | s beReadOnlyObject]. lit1 value: 65. dist1 value: 1. #'no modification'}}.
bad := OrderedCollection new.
cases do: [:c | | s before answer res |
	s := mk value: c value first.
	before := snapshot value: s.
	answer := pr value: s value: #decompressBlock:with: value: {c value second. c value third}.
	c key = 'valid'
		ifTrue: [answer == s ifFalse: [bad add: c key -> answer]]
		ifFalse: [(refused value: answer) ifFalse: [bad add: c key -> #answered].
			(snapshot value: s) = before ifFalse: [bad add: c key -> #changed].
			(c value fourth notNil and: [(refused value: answer) and: [answer second ~= c value fourth]]) ifTrue: [bad add: c key -> answer second]].
	res := both value: [ | s2 | s2 := mk value: c value first. s2 decompressBlock: c value second with: c value third.
		(snapshot value: s2), {(s2 instVarNamed: 'collection') first: ((s2 instVarNamed: 'readLimit') max: 0)}].
	res first = res last ifFalse: [bad add: c key -> {res first. res last}]].
check value: 'inflate-refused' value: bad value: cases size printString, ' cases']!

| L check both pr refused text bad chain cases mkz tables snapshot |
L := Smalltalk at: #ZipLane.
check := L at: #check.
both := L at: #both.
pr := L at: #pr.
refused := L at: #refused.
text := L at: #text.
(L at: #part) = 'compare' ifTrue: [
"deflate-refused: the same for the deflate of ZipWriteStream, which also writes into its hash
 tables, literals, distances and frequencies"
mkz := [:block | | z | z := ZipWriteStream on: (ByteArray new: 10). z nextPutAll: (text value: 3000). block value: z. z].
"the variables of the stream but its encoder, a ZipEncoder that deflateBlock:chainLength:goodMatch: does not use"
snapshot := [:z | ((1 to: z class instSize) reject: [:i | (z instVarAt: i) isStream]) collect: [:i | (z instVarAt: i) copy]].
cases := {
	'valid' -> {[:z | ]. [:z | z position - 1]. 4096. nil}.
	'blockPosition -1' -> {[:z | z instVarNamed: 'blockPosition' put: -1]. [:z | z position - 1]. 4096. nil}.
	'lastIndex at position' -> {[:z | ]. [:z | z position]. 4096. nil}.
	'lastIndex near the end' -> {[:z | z instVarNamed: 'position' put: 65536]. [:z | 65300]. 4096. nil}.
	'litCount at the end' -> {[:z | z instVarNamed: 'litCount' put: 32768]. [:z | z position - 1]. 4096. nil}.
	'matchCount above litCount' -> {[:z | z instVarNamed: 'matchCount' put: 5]. [:z | z position - 1]. 4096. nil}.
	'hashValue' -> {[:z | z instVarNamed: 'hashValue' put: 40000]. [:z | z position - 1]. 4096. nil}.
	'hash entry ahead' -> {[:z | (z instVarNamed: 'hashHead') at: 7 put: 50]. [:z | z position - 1]. 4096. nil}.
	'hash tail entry ahead' -> {[:z | (z instVarNamed: 'hashTail') at: 9 put: 50]. [:z | z position - 1]. 4096. nil}.
	'hash entry of 32 bits' -> {[:z | (z instVarNamed: 'hashHead') at: 3 put: 16rFFFFFFFF]. [:z | z position - 1]. 4096. nil}.
	'hash entry at blockPosition' -> {[:z | z instVarNamed: 'blockPosition' put: 1000. (z instVarNamed: 'hashTail') at: 7 put: 1000]. [:z | z position - 1]. 4096. nil}.
	'valid entries below blockPosition' -> {[:z | z instVarNamed: 'blockPosition' put: 1000. (z instVarNamed: 'hashHead') at: 7 put: 520. (z instVarNamed: 'hashTail') at: 9 put: 500]. [:z | z position - 1]. 4096. nil}.
	'distances are the hash tail' -> {[:z | z instVarNamed: 'distances' put: (z instVarNamed: 'hashTail')]. [:z | z position - 1]. 4096. nil}.
	'chain of 40000' -> {[:z | ]. [:z | z position - 1]. 40000. nil}.
	'literals of words' -> {[:z | z instVarNamed: 'literals' put: (WordArray new: 32768)]. [:z | z position - 1]. 4096. nil}.
	'100 frequencies' -> {[:z | z instVarNamed: 'literalFreq' put: (WordArray new: 100)]. [:z | z position - 1]. 4096. nil}.
	'read-only hash tail' -> {[:z | (z instVarNamed: 'hashTail') beReadOnlyObject]. [:z | z position - 1]. 4096. #'no modification'}.
	'read-only literals' -> {[:z | (z instVarNamed: 'literals') beReadOnlyObject]. [:z | z position - 1]. 4096. #'no modification'}.
	'read-only frequencies' -> {[:z | (z instVarNamed: 'literalFreq') beReadOnlyObject]. [:z | z position - 1]. 4096. #'no modification'}.
	'read-only stream' -> {[:z | z beReadOnlyObject]. [:z | z position - 1]. 4096. #'no modification'}}.
bad := OrderedCollection new.
cases do: [:c | | z before answer res |
	z := mkz value: c value first.
	before := snapshot value: z.
	answer := pr value: z value: #deflateBlock:chainLength:goodMatch: value: {c value second value: z. c value third. 258}.
	(c key beginsWith: 'valid')
		ifTrue: [(answer == true or: [answer == false]) ifFalse: [bad add: c key -> answer]]
		ifFalse: [(refused value: answer) ifFalse: [bad add: c key -> #answered].
			(snapshot value: z) = before ifFalse: [bad add: c key -> #changed].
			(c value fourth notNil and: [(refused value: answer) and: [answer second ~= c value fourth]]) ifTrue: [bad add: c key -> answer second]].
	res := both value: [ | z2 | z2 := mkz value: c value first.
		{z2 deflateBlock: (c value second value: z2) chainLength: c value third goodMatch: 258}, (snapshot value: z2)].
	res first = res last ifFalse: [bad add: c key -> #differ]].
check value: 'deflate-refused' value: bad value: cases size printString, ' cases']!

| L check both pr refused bad cases mke fixedLit fixedDist badTree snapshot |
L := Smalltalk at: #ZipLane.
check := L at: #check.
both := L at: #both.
pr := L at: #pr.
refused := L at: #refused.
(L at: #part) = 'compare' ifTrue: [
"encoder-refused: the same for the block encoder of ZipEncoder; a code of 20 bits fails after the
 first literal, when the primitive has written only past the position of the encoder"
fixedLit := ZipConstants classPool at: #FixedLiteralTree.
fixedDist := ZipConstants classPool at: #FixedDistanceTree.
badTree := fixedLit copy.
badTree instVarNamed: 'bitLengths' put: (fixedLit bitLengths copy at: 67 put: 20; yourself).
mke := [:block | | e lits dists |
	e := ZipEncoder on: (ByteArray new: 10).
	lits := ReadStream on: #[65 66 67] copy from: 1 to: 3.
	dists := ReadStream on: (WordArray new: 3) from: 1 to: 3.
	block value: e value: lits value: dists.
	{e. lits. dists}].
snapshot := [:a | {a first position. a first instVarNamed: 'bitBuffer'. a first instVarNamed: 'bitPosition'. a second position. a third position}].
cases := {
	'valid' -> {[:e :l :d | ]. fixedLit. nil}.
	'bitPosition 57' -> {[:e :l :d | e instVarNamed: 'bitPosition' put: 57]. fixedLit. nil}.
	'bits above bitPosition' -> {[:e :l :d | e instVarNamed: 'bitBuffer' put: 256; instVarNamed: 'bitPosition' put: 8]. fixedLit. nil}.
	'position -1' -> {[:e :l :d | e instVarNamed: 'position' put: -1]. fixedLit. nil}.
	'literal position -1' -> {[:e :l :d | l instVarNamed: 'position' put: -1]. fixedLit. nil}.
	'distance position' -> {[:e :l :d | d next]. fixedLit. nil}.
	'code of 20 bits' -> {[:e :l :d | ]. badTree. nil}.
	'read-only collection' -> {[:e :l :d | (e instVarNamed: 'collection') beReadOnlyObject]. fixedLit. #'no modification'}.
	'read-only encoder' -> {[:e :l :d | e beReadOnlyObject]. fixedLit. #'no modification'}.
	'read-only literal stream' -> {[:e :l :d | l beReadOnlyObject]. fixedLit. #'no modification'}}.
bad := OrderedCollection new.
cases do: [:c | | a before answer res |
	a := mke value: c value first.
	before := snapshot value: a.
	answer := pr value: a first value: #privateSendBlock:with:with:with: value: {a second. a third. c value second. fixedDist}.
	c key = 'valid'
		ifTrue: [answer = 3 ifFalse: [bad add: c key -> answer]]
		ifFalse: [(refused value: answer) ifFalse: [bad add: c key -> #answered].
			(snapshot value: a) = before ifFalse: [bad add: c key -> #changed].
			(c value third notNil and: [(refused value: answer) and: [answer second ~= c value third]]) ifTrue: [bad add: c key -> answer second]].
	res := both value: [ | a2 | a2 := mke value: c value first.
		{a2 first privateSendBlock: a2 second with: a2 third with: c value second with: fixedDist}, (snapshot value: a2), {(a2 first instVarNamed: 'collection') first: (a2 first position max: 0)}].
	res first = res last ifFalse: [bad add: c key -> {res first. res last}]].
check value: 'encoder-refused' value: bad value: cases size printString, ' cases']!

| L check outcome both pr refused bad results tables deltas |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
both := L at: #both.
pr := L at: #pr.
refused := L at: #refused.
(L at: #part) = 'compare' ifTrue: [
"hash-tables: updateHashTable:delta: on entries of up to 32 bits, and its refusals"
tables := {WordArray new: 100. (WordArray new: 300) collectWithIndex: [:x :i | i * 997]. WordArray with: 16rFFFFFFFF with: 16r80000000 with: 5 with: 0}.
deltas := #(0 1 5 32768 16r7FFFFFFF -5).
results := both value: [tables collect: [:t | deltas collect: [:d | outcome value: [ | c | c := t copy. DeflateStream basicNew updateHashTable: c delta: d. c]]]].
bad := OrderedCollection new.
results first = results last ifFalse: [bad add: #differ].
(refused value: (pr value: DeflateStream basicNew value: #updateHashTable:delta: value: {tables second copy. -5})) ifFalse: [bad add: #negativeDelta].
((pr value: DeflateStream basicNew value: #updateHashTable:delta: value: {tables second copy beReadOnlyObject; yourself. 5}) in: [:a | (refused value: a) and: [a second = #'no modification']]) ifFalse: [bad add: #readOnly].
check value: 'hash-tables' value: bad value: (tables size * deltas size) printString, ' updates']!

| L check outcome withFallback datasets writeGzip bad |
L := Smalltalk at: #ZipLane.
check := L at: #check.
outcome := L at: #outcome.
withFallback := L at: #withFallback.
datasets := L at: #datasets.
writeGzip := L at: #writeGzip.
(L at: #part) = 'compare' ifTrue: [
"gzip-read: what the plugin wrote, read back without it"
bad := OrderedCollection new.
datasets do: [:d | | g |
	g := writeGzip value: GZipWriteStream value: d value value: nil value: 7.
	(withFallback value: [outcome value: [(GZipReadStream on: g) upToEnd]]) = d value ifFalse: [bad add: d key]].
check value: 'gzip-read' value: bad value: datasets size printString, ' streams']!

| L check both bad results forms odd r |
L := Smalltalk at: #ZipLane.
check := L at: #check.
both := L at: #both.
(L at: #part) = 'compare' ifTrue: [
"png-equal: PNGs of Forms of 32, 16, 8 and 1 bits written and read with and without the plugin"
r := Random seed: 2026.
forms := OrderedCollection new.
{64 @ 48. 256 @ 256. 1 @ 1. 300 @ 7} doWithIndex: [:ext :k | | f |
	f := Form extent: ext depth: 32.
	1 to: f bits size do: [:i | f bits at: i put: (16rFF000000 bitOr: (k odd ifTrue: [r nextInteger: 16rFFFFFF] ifFalse: [i * 37 \\ 16r1000000]))].
	forms add: f].
#(16 8 1) do: [:depth | | f |
	f := Form extent: 37 @ 21 depth: depth.
	1 to: f bits size do: [:i | f bits at: i put: (r nextInteger: 16rFFFFFFFF)].
	forms add: f].
results := both value: [forms asArray collect: [:f | | bytes back |
	bytes := ByteArray streamContents: [:w | (PNGReadWriter on: w) nextPutImage: f].
	back := (PNGReadWriter on: bytes readStream) nextImage.
	{bytes. back depth. back bits}]].
bad := OrderedCollection new.
results first = results last ifFalse: [bad add: #differ].
(results first isArray and: [(results first first: 4) allSatisfy: [:x | x isArray]]) ifTrue: [
	(1 to: 4) do: [:i | ((results first at: i) third = (forms at: i) bits) ifFalse: [bad add: (forms at: i) extent]]].
check value: 'png-equal' value: bad value: forms size printString, ' forms']!

| L check withFallback bad results classes run |
L := Smalltalk at: #ZipLane.
check := L at: #check.
withFallback := L at: #withFallback.
(L at: #part) = 'suites' ifTrue: [
"suites: the tests of Compression and PNGReadWriterTest, with and without the plugin: the same failures"
classes := (TestCase allSubclasses select: [:c | c package name = 'Compression-Tests' and: [c isAbstract not]]) asArray,
	{PNGReadWriterTest}.
run := [classes collect: [:c | | r2 | r2 := c suite run.
	{c name. r2 runCount. ((r2 failures asArray, r2 errors asArray) collect: [:t | t selector]) asSortedCollection asArray}]].
results := {run value. withFallback value: run}.
bad := (1 to: classes size) reject: [:i | (results first at: i) = (results last at: i)].
check value: 'suites'
	value: (bad collect: [:i | {results first at: i. results last at: i}])
	value: (results first inject: 0 into: [:a :x | a + x second]) printString, ' tests of ', classes size printString, ' classes, failing with the plugin: ',
		(results first inject: 0 into: [:a :x | a + x third size]) printString,
		((results first select: [:x | x third notEmpty]) in: [:f | f isEmpty ifTrue: [''] ifFalse: [' ', (f collect: [:x | x first -> x third]) asArray printString]])]!
