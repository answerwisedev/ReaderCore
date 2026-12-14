#include "book/core/bidi_engine.h"

#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include <SheenBidi/SheenBidi.h>

namespace bookcore::text {
namespace {

template <typename Ref, void (*Release)(Ref)>
class NativeRef {
public:
    NativeRef() = default;
    explicit NativeRef(Ref value) : value_(value) {}
    ~NativeRef() { if (value_) Release(value_); }
    NativeRef(const NativeRef&) = delete;
    NativeRef& operator=(const NativeRef&) = delete;
    NativeRef(NativeRef&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    NativeRef& operator=(NativeRef&& other) noexcept {
        if (this != &other) {
            if (value_) Release(value_);
            value_ = std::exchange(other.value_, nullptr);
        }
        return *this;
    }
    [[nodiscard]] Ref get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept { return value_ != nullptr; }
private:
    Ref value_ = nullptr;
};

using AlgorithmHandle = NativeRef<SBAlgorithmRef, SBAlgorithmRelease>;
using ParagraphHandle = NativeRef<SBParagraphRef, SBParagraphRelease>;
using LineHandle = NativeRef<SBLineRef, SBLineRelease>;
using ScriptLocatorHandle = NativeRef<SBScriptLocatorRef, SBScriptLocatorRelease>;
using MirrorLocatorHandle = NativeRef<SBMirrorLocatorRef, SBMirrorLocatorRelease>;

SBLevel base_level(BaseDirection direction) {
    switch (direction) {
    case BaseDirection::AutoLeftToRight: return SBLevelDefaultLTR;
    case BaseDirection::AutoRightToLeft: return SBLevelDefaultRTL;
    case BaseDirection::LeftToRight: return 0;
    case BaseDirection::RightToLeft: return 1;
    }
    return SBLevelDefaultLTR;
}

std::uint32_t checked_u32(SBUInteger value) {
    if (value > std::numeric_limits<std::uint32_t>::max())
        throw std::length_error("Bidi source range exceeds BookCore limit");
    return static_cast<std::uint32_t>(value);
}

} // namespace

struct BidiAnalysis::Impl {
    std::string text;
    SBCodepointSequence sequence{};
    AlgorithmHandle algorithm;
    std::vector<ParagraphHandle> native_paragraphs;
    std::vector<BidiParagraphInfo> paragraph_info;
    std::vector<ScriptRun> script_runs;

    Impl(std::string source, BaseDirection direction) : text(std::move(source)) {
        if (text.size() > std::numeric_limits<std::uint32_t>::max())
            throw std::length_error("Bidi source exceeds BookCore limit");
        sequence = {SBStringEncodingUTF8, text.data(), text.size()};
        algorithm = AlgorithmHandle(SBAlgorithmCreate(&sequence));
        if (!algorithm) throw std::invalid_argument("Invalid UTF-8 bidi source");

        SBUInteger offset = 0;
        while (offset < sequence.stringLength) {
            SBUInteger length = 0, separator = 0;
            SBAlgorithmGetParagraphBoundary(algorithm.get(), offset,
                sequence.stringLength - offset, &length, &separator);
            if (length == 0 || length > sequence.stringLength - offset) {
                throw std::runtime_error("SheenBidi returned an invalid paragraph range");
            }
            const auto paragraph = SBAlgorithmCreateParagraph(
                algorithm.get(), offset, length, base_level(direction));
            if (!paragraph) throw std::runtime_error("Bidi paragraph analysis failed");
            native_paragraphs.emplace_back(paragraph);
            const auto begin = checked_u32(offset);
            const auto end = checked_u32(offset + length);
            paragraph_info.push_back({begin, end, checked_u32(offset + length - separator),
                                      SBParagraphGetBaseLevel(paragraph)});
            offset += length;
        }

        ScriptLocatorHandle locator(SBScriptLocatorCreate());
        if (!locator) throw std::bad_alloc();
        SBScriptLocatorLoadCodepoints(locator.get(), &sequence);
        const auto agent = SBScriptLocatorGetAgent(locator.get());
        while (SBScriptLocatorMoveNext(locator.get())) {
            script_runs.push_back({checked_u32(agent->offset),
                checked_u32(agent->offset + agent->length),
                static_cast<std::uint32_t>(SBScriptGetUnicodeTag(agent->script))});
        }
    }
};

BidiAnalysis::BidiAnalysis(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}

BidiAnalysis BidiAnalysis::analyze(std::string_view utf8, BaseDirection base) {
    return BidiAnalysis(std::make_shared<Impl>(std::string(utf8), base));
}

std::uint32_t BidiAnalysis::source_size() const noexcept {
    return impl_ ? static_cast<std::uint32_t>(impl_->text.size()) : 0;
}

const std::vector<BidiParagraphInfo>& BidiAnalysis::paragraphs() const noexcept {
    static const std::vector<BidiParagraphInfo> empty;
    return impl_ ? impl_->paragraph_info : empty;
}

const std::vector<ScriptRun>& BidiAnalysis::scripts() const noexcept {
    static const std::vector<ScriptRun> empty;
    return impl_ ? impl_->script_runs : empty;
}

BidiLine BidiAnalysis::line(std::size_t paragraph_index,
                            std::uint32_t source_begin,
                            std::uint32_t source_end) const {
    if (!impl_ || paragraph_index >= impl_->native_paragraphs.size())
        throw std::out_of_range("Bidi paragraph index is outside the source");
    const auto& info = impl_->paragraph_info[paragraph_index];
    if (source_begin < info.source_begin || source_end < source_begin ||
        source_end > info.source_end)
        throw std::out_of_range("Bidi line range is outside its paragraph");

    BidiLine output;
    output.source_begin = source_begin;
    output.source_end = source_end;
    output.base_level = info.base_level;
    if (source_begin == source_end) return output;

    LineHandle native_line(SBParagraphCreateLine(impl_->native_paragraphs[paragraph_index].get(),
                                                  source_begin, source_end - source_begin));
    if (!native_line) throw std::invalid_argument("Bidi line does not follow UTF-8 boundaries");
    const auto count = SBLineGetRunCount(native_line.get());
    const auto runs = SBLineGetRunsPtr(native_line.get());
    output.visual_runs.reserve(count);
    for (SBUInteger index = 0; index < count; ++index) {
        output.visual_runs.push_back({checked_u32(runs[index].offset),
            checked_u32(runs[index].offset + runs[index].length), runs[index].level});
    }

    MirrorLocatorHandle mirror_locator(SBMirrorLocatorCreate());
    if (!mirror_locator) {
        throw std::bad_alloc();
    }
    SBMirrorLocatorLoadLine(mirror_locator.get(), native_line.get(), impl_->text.data());
    const auto mirror = SBMirrorLocatorGetAgent(mirror_locator.get());
    while (SBMirrorLocatorMoveNext(mirror_locator.get())) {
        output.mirrors.push_back({checked_u32(mirror->index),
            static_cast<char32_t>(mirror->codepoint), static_cast<char32_t>(mirror->mirror)});
    }
    return output;
}

} // namespace bookcore::text
