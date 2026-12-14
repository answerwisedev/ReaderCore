#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace reader::domain {

// Three-way merge of one reading-sync record payload (a JSON object).
//
//   base   - the last acknowledged remote payload (sync shadow), if any
//   local  - the local payload, if the record exists locally
//   remote - the current remote payload
//
// Rules (reference: Android SyncRecordJson, protocol "internal-sync"):
//   1. No local value: take remote.
//   2. Local unchanged since base (structural equality): take remote. This lets an
//      acknowledged tombstone accept an explicit restore from another device.
//   3. Remote is a deletion the base had not seen: take remote.
//   4. Local is a deletion: take local.
//   5. No base (one-time legacy reconciliation): the newer operate.time wins,
//      ties go to local.
//   6. Otherwise start from remote (keeping its unknown fields) and apply every
//      local field that differs from base. Result is canonical (sorted keys).
// Finally, a remote cloudDeleted flag (and cloudDeletion detail) always survives.
//
// Values passed through unchanged are returned byte-for-byte. Throws
// std::invalid_argument when a payload is not a JSON object.
[[nodiscard]] std::string merge_record(std::optional<std::string_view> base,
                                       std::optional<std::string_view> local,
                                       std::string_view remote);

}  // namespace reader::domain

extern "C" {
// C ABI for platform bridges (JNI, N-API, Swift, Embind). base/local may be NULL.
// Returns 0 and sets *result on success; returns non-zero and sets *error otherwise.
// Free either string with reader_domain_free.
int reader_domain_merge_record(const char* base, const char* local, const char* remote,
                               char** result, char** error);
void reader_domain_free(char* text);
}
