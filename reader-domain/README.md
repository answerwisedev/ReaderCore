# ReaderDomain

UI-free reader logic shared by every client. Depends only on the C++20 standard
library: no platform APIs, no networking or storage, and no dependency on `book-core`.

## Record merge

`reader/domain/record_merge.h` is the reference three-way merge for one reading-sync
record (acknowledged base, local, remote). The rules follow the reference sync protocol
and are listed in the header.

- Verified against `conformance/sync` (all reference results) and a 5,000-case
  randomized differential run against the HarmonyOS implementation (byte-identical).
- Values taken unchanged are returned byte-for-byte; rebuilt values are canonical
  JSON (sorted keys, original number text, U+2028/U+2029 escaped like Gson).
- Platform bridges call the C ABI `reader_domain_merge_record` / `reader_domain_free`.

All platforms follow these rules (no divergences in `conformance/sync`). iOS calls this
implementation through its ObjC++ bridge; Android, HarmonyOS and Web currently keep
equivalent in-language implementations that the conformance cases hold identical.

```sh
cmake -S . -B build -DREADER_DOMAIN_BUILD_TESTS=ON && cmake --build build && ctest --test-dir build
```
