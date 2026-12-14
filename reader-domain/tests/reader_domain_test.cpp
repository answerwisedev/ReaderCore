#include "reader/domain/json.h"
#include "reader/domain/record_merge.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

using reader::domain::Json;

namespace {
int failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) { ++failures; std::fprintf(stderr, "FAIL %s\n", message.c_str()); }
}

std::string read(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + path);
    std::ostringstream out;
    out << file.rdbuf();
    return out.str();
}

void json_edge_cases() {
    check(Json::parse(R"({"b":1.0,"a":[true,null,"x"]})").canonical() == R"({"a":[true,null,"x"],"b":1.0})",
          "canonical sorts keys and keeps number text");
    check(Json::parse("1") == Json::parse("1.0"), "numbers compare by value");
    check(Json::parse(R"({"a":1,"b":2})") == Json::parse(R"({"b":2,"a":1})"), "object equality ignores order");
    check(!(Json::parse(R"({"a":null})") == Json::parse("{}")), "explicit null differs from absent");
    check(Json::parse(R"("\ud83d\ude00 \u4e2d\n")").canonical() == "\"\xF0\x9F\x98\x80 \xE4\xB8\xAD\\n\"",
          "surrogate pairs decode to UTF-8; output keeps non-ASCII raw");
    check(Json::parse("\"\xE2\x80\xA8\"").canonical() == "\"\\u2028\"", "U+2028 escaped like Gson");
    for (const char* bad : {"", "{", "{\"a\":}", "[1,]", "01", "1 2", "\"\x01\""}) {
        bool threw = false;
        try { (void)Json::parse(bad); } catch (const std::invalid_argument&) { threw = true; }
        check(threw, std::string("rejects malformed JSON: ") + bad);
    }
}

void conformance() {
    const std::string dir = READER_CONFORMANCE_DIR "/sync/";
    const Json cases = Json::parse(read(dir + "record-merge.cases.json"));
    const Json expected = Json::parse(read(dir + "record-merge.expected.json"));
    const Json* results = expected.find("cases");
    int count = 0;
    for (const Json& item : cases.find("cases")->items()) {
        const std::string id = item.find("id")->text();
        auto text = [&](const char* name) -> std::optional<std::string> {
            const Json* value = item.find(name);
            return value == nullptr || value->is_null() ? std::nullopt : std::optional<std::string>(value->canonical());
        };
        const std::optional<std::string> base = text("base"), local = text("local");
        const std::string remote = item.find("remote")->canonical();
        const Json* want = results != nullptr ? results->find(id) : nullptr;
        check(want != nullptr && want->find("result") != nullptr, id + ": reference result present");
        if (want == nullptr || want->find("result") == nullptr) continue;
        const std::string merged = reader::domain::merge_record(base, local, remote);
        check(Json::parse(merged) == *want->find("result"), id + ": matches reference\n  got " + merged);
        // A value taken unchanged must be returned byte-for-byte.
        if (Json::parse(merged) == Json::parse(remote) && merged != remote && !(local && merged == *local))
            check(Json::parse(merged).canonical() == merged, id + ": rebuilt output is canonical");
        ++count;
    }
    check(count >= 30, "ran all conformance cases");
    std::printf("record-merge conformance: %d cases\n", count);
}

void passthrough_and_c_abi() {
    const std::string remote = R"({ "id":"n1", "note":"b", "n":1.50 })";
    check(reader::domain::merge_record(std::nullopt, std::nullopt, remote) == remote, "missing local returns remote bytes");
    char* result = nullptr;
    char* error = nullptr;
    check(reader_domain_merge_record(nullptr, nullptr, remote.c_str(), &result, &error) == 0 && result != nullptr && remote == result,
          "C ABI success path");
    reader_domain_free(result);
    check(reader_domain_merge_record(nullptr, "[]", remote.c_str(), &result, &error) != 0 && error != nullptr && result == nullptr,
          "C ABI reports non-object payloads");
    reader_domain_free(error);
}
}  // namespace

int main() {
    try {
        json_edge_cases();
        conformance();
        passthrough_and_c_abi();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "FAIL exception: %s\n", failure.what());
        return 1;
    }
    if (failures == 0) std::printf("reader_domain_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
