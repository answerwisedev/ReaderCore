# DictionaryCore

`dictionary-core` is the portable C++ MDX/MDD parser used by every platform.
It owns container parsing, encrypted key-info decoding, Zlib/LZO block
decompression, lookup and record/resource extraction. It has no dependency on
Android, BookCore layout, application storage or UI.

It bundles the small MIT-licensed LZO1X decoder and links the platform Zlib
implementation. It does not reach into `book-core` or any platform adapter.

Platform adapters are intentionally thin. Android is implemented now; the
same public C++ API is the intended boundary for future platforms:

- Android: JNI plus Kotlin charset conversion.
- iOS: Objective-C++/Swift binding.
- HarmonyOS: N-API/C binding.

Dictionary HTML is returned as record bytes. The application chooses a
renderer: BookCore by default and a sandboxed browser compatibility mode only
for entries which require browser-only dynamic features.

The LZO1X decoder is the MIT-licensed `lzokay` implementation retained under
`third_party/lzokay` with its upstream license.
