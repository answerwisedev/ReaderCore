# Security Policy

Because `ReaderCore` parses untrusted binary and markup inputs (EPUB packages, Kindle MOBI/AZW3 containers, HTML/CSS, inline SVG, WOFF/WOFF2 fonts, and MDX/MDD dictionaries), we take memory safety, bounds checking, and parser robustness seriously.

## Supported Versions

Security fixes are applied to the latest `main` branch and the current minor release line (see [`VERSION`](./VERSION)).

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub issues or pull requests.**

Instead, send a confidential report to:

- **Email**: [feedback@answer.ac.cn](mailto:feedback@answer.ac.cn)
- **Subject**: `[ReaderCore Security] <Brief Description>`

Please include as much of the following as possible:

- Affected module (`book-core`, `dictionary-core`, `reader-domain`, or bundled third-party library) and commit/tag version;
- Minimal proof-of-concept input or reproduction steps (e.g., sanitizer stack trace from ASan/UBSan);
- Potential impact (out-of-bounds read/write, integer overflow, unbounded allocation / DoS, path traversal, etc.).

## Response Process

- We aim to acknowledge receipt within **3 business days**.
- Once confirmed, we will work on a fix, coordinate a release tag, and credit reporters in the release notes unless anonymity is requested.
