#pragma once

#include "book/core/html_document.h"

#include <bit>
#include <span>
#include <stdexcept>
#include <string_view>

namespace bookcore::html::detail {
// Incremental FNV-1a over explicitly encoded scalars. No native struct
// padding, process-local font handles or layout-only paint fields participate.
struct Fingerprint {
	std::uint64_t value = 14695981039346656037ULL;

	void byte(std::uint8_t v) { value = (value ^ v) * 1099511628211ULL; }
	void integer(std::uint64_t v) {
		for (unsigned i = 0; i < 8; ++i) byte(static_cast<std::uint8_t>(v >> (8 * i)));
	}
	void number(float v) { integer(std::bit_cast<std::uint32_t>(v)); }
	void text(std::string_view v) {
		integer(v.size());
		for (unsigned char c : v) byte(c);
	}
	void box(const Box& b) {
		number(b.x); number(b.y); number(b.width); number(b.height);
	}
	void boundaries(const std::vector<FragmentationBoundary>& points) {
		integer(points.size());
		for (const auto& point : points) {
			number(point.y);
			byte(static_cast<std::uint8_t>(point.rule));
			byte(static_cast<std::uint8_t>(point.page_side));
		}
	}
};

inline std::uint64_t checksum(std::span<const std::uint8_t> bytes) {
	Fingerprint hash;
	for (auto byte : bytes) hash.byte(byte);
	return hash.value;
}

struct CheckpointWriter {
	std::vector<std::uint8_t> data;
	void word(std::uint32_t n) {
		for (unsigned i = 0; i < 4; ++i) data.push_back(static_cast<std::uint8_t>(n >> (8 * i)));
	}
	void wide(std::uint64_t n) {
		word(static_cast<std::uint32_t>(n)); word(static_cast<std::uint32_t>(n >> 32));
	}
	void number(float n) { word(std::bit_cast<std::uint32_t>(n)); }
};

struct CheckpointReader {
	std::span<const std::uint8_t> data;
	std::uint32_t word() {
		if (data.size() < 4) throw std::invalid_argument("Truncated layout checkpoint");
		std::uint32_t n = 0;
		for (unsigned i = 0; i < 4; ++i) n |= std::uint32_t(data[i]) << (8 * i);
		data = data.subspan(4);
		return n;
	}
	std::uint64_t wide() {
		const auto low = word();
		return low | (std::uint64_t(word()) << 32);
	}
	float number() { return std::bit_cast<float>(word()); }
};

} // namespace bookcore::html::detail
