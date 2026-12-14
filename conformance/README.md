# Conformance cases

Shared, platform-independent test data for logic that every Reader client implements.
Each platform runs the same cases against its own implementation, so behavior drift
between Android, iOS, HarmonyOS and Web fails a test instead of reaching users.

## sync/record-merge

Three-way merge of one reading-sync record (acknowledged base, local value, remote value).

| File | Purpose |
|---|---|
| `record-merge.cases.json` | Inputs. Edit this to add cases. |
| `record-merge.expected.json` | Generated. Reference results (Android) plus every known, per-platform divergence. |
| `check.cjs`, `check.py` | Shared checkers (JavaScript platforms, iOS host script). |
| `update-expected.py` | Regenerates the expected file from each platform's actual outputs. |

Platform runners:

| Platform | Command |
|---|---|
| Android | `./gradlew :app:testDebugUnitTest --tests '*SyncRecordConformanceTest'` |
| iOS | `Scripts/test-sync-conformance.sh <simulator UDID>` (after a Debug simulator build) |
| HarmonyOS | `node tools/test-sync-conformance.cjs` |
| Web | `node --test tests/sync-conformance.test.mjs` |

Each runner can write its raw outputs instead of checking (`READER_CONFORMANCE_ACTUAL=<file>`
for Android/Web, `--actual <file>` for iOS/HarmonyOS). After a deliberate behavior change,
collect all four and run:

```sh
python3 update-expected.py --reference android android=a.json ios=i.json harmony=h.json web=w.json
```

A divergence entry is a recorded fact about current behavior, not an endorsement. Resolve it
by aligning the platform (or, after agreement, the reference) and regenerating.
