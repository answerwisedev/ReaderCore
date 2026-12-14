# Contributing to ReaderCore

Thank you for your interest in contributing to `ReaderCore` (`book-core`, `dictionary-core`, `reader-domain`, and `conformance`)!

## Architectural Guardrails

Before making changes, please keep `ReaderCore`'s core boundaries in mind:

1. **No UI, platform APIs, networking, storage, or account logic** belong in `ReaderCore`.
2. **`book-core` and `dictionary-core` remain decoupled**: `dictionary-core` must not depend on `book-core`, and `reader-domain` must depend only on the C++20 standard library.
3. **Deterministic & bounded parsing**: Untrusted book, font, SVG, and dictionary inputs must enforce explicit size/depth/allocation bounds before memory allocation.
4. **Cross-platform consistency**: Changes to `reader-domain` sync merge rules must update `conformance/sync/` test vectors alongside the implementation.

## Development Workflow

1. Fork the repository and create a topic branch from `main`.
2. Configure and run the full CMake test suite in Release mode (tests keep assertions enabled via `-UNDEBUG`):

   ```bash
   cmake -S . -B build -DREADER_CORE_BUILD_TESTS=ON -DCMAKE_BUILD_TYPE=Release
   cmake --build build -j
   ctest --test-dir build --output-on-failure
   ```

3. Keep compiler warnings clean (`-Wall -Wextra -Wpedantic` on GCC/Clang, `/W4 /permissive-` on MSVC).
4. Add unit tests covering any bug fix or new capability.
5. Open a Pull Request describing the motivation, behavior changes, and test coverage.

## Contributor License Grant (Dual-Licensing Policy)

`ReaderCore` is dual-licensed under the **GNU Affero General Public License v3.0 (AGPL-3.0)** and a **Commercial License** offered by **Hefei Answer Zhiqi Network Technology Co., Ltd. (AnswerWise)** (see [`COMMERCIAL_LICENSE.md`](./COMMERCIAL_LICENSE.md)).

To preserve our ability to offer both AGPL-3.0 and commercial licenses without legal ambiguity, by submitting a contribution (including pull requests, patches, or code snippets) to this repository, you agree that:

1. Your contribution is your original work, or you have full legal authority to submit it under these terms; and
2. You grant **Hefei Answer Zhiqi Network Technology Co., Ltd.** a perpetual, worldwide, non-exclusive, no-charge, royalty-free, irrevocable copyright and patent license to reproduce, prepare derivative works of, publicly display, publicly perform, sublicense, and distribute your contribution under **both** the **AGPL-3.0** license and **AnswerWise's Commercial License** terms.

You retain copyright ownership of your contributions. If you are unable to grant these rights, please do not submit a pull request—you are always welcome to fork `ReaderCore` under AGPL-3.0.
