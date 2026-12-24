#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <unordered_map>
#include <vector>

// Lossless copy/literal patches for successive SFC checkpoints. Matching tolerates
// inserted/removed objects, which otherwise shift every later byte of a diff.
namespace RecordingCompression {
using Bytes = std::vector<uint8_t>;

inline void put_number(Bytes& out, uint64_t n) {
	do {
		auto b = static_cast<uint8_t>(n & 127);
		n >>= 7;
		out.push_back(static_cast<uint8_t>(b | (n ? 128 : 0)));
	} while (n);
}

inline uint64_t get_number(const Bytes& in, size_t& p) {
	uint64_t value = 0;
	for (int i = 0; i < 10; ++i) {
		if (p == in.size()) throw std::runtime_error("Truncated checkpoint patch");
		const auto b = in[p++];
		if (i == 9 && (b & 254)) break;
		value |= uint64_t(b & 127) << (i * 7);
		if (!(b & 128)) return value;
	}
	throw std::runtime_error("Invalid checkpoint number");
}

inline uint64_t hash(const uint8_t* p) {
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < 32; ++i) h = (h ^ p[i]) * 1099511628211ull;
	return h;
}

inline Bytes delta(const Bytes& before, const Bytes& after) {
	std::unordered_map<uint64_t, size_t> blocks;
	// Bound the matching index to roughly a million entries even for large worlds.
	const size_t stride = std::max<size_t>(16, ((before.size() / 1048576 + 15) / 16) * 16);
	for (size_t p = 0; p + 32 <= before.size(); p += stride) blocks.emplace(hash(before.data() + p), p);
	Bytes out;
	put_number(out, after.size());
	size_t p = 0, literal = 0;
	auto flush = [&] {
		if (p > literal) {
			put_number(out, (p - literal) * 2);
			out.insert(out.end(), after.begin() + static_cast<ptrdiff_t>(literal), after.begin() + static_cast<ptrdiff_t>(p));
		}
	};
	while (p + 32 <= after.size()) {
		const auto it = blocks.find(hash(after.data() + p));
		size_t length = 0;
		if (it != blocks.end()) {
			while (p + length < after.size() && it->second + length < before.size() && after[p + length] == before[it->second + length]) ++length;
		}
		if (length >= 32) {
			flush();
			put_number(out, length * 2 + 1);
			put_number(out, it->second);
			p += length;
			literal = p;
		} else {
			++p;
		}
	}
	p = after.size();
	flush();
	return out;
}

inline Bytes apply(const Bytes& before, const Bytes& patch) {
	size_t p = 0;
	const auto size = get_number(patch, p);
	if (size > 512u * 1024u * 1024u) throw std::runtime_error("Checkpoint exceeds capacity");
	Bytes out;
	out.reserve(static_cast<size_t>(size));
	while (p < patch.size()) {
		const auto token = get_number(patch, p), length = token / 2;
		if (!length || length > size - out.size()) throw std::runtime_error("Invalid checkpoint run");
		if (token & 1) {
			const auto start = get_number(patch, p);
			if (start > before.size() || length > before.size() - start) throw std::runtime_error("Invalid checkpoint copy");
			out.insert(out.end(), before.begin() + static_cast<ptrdiff_t>(start), before.begin() + static_cast<ptrdiff_t>(start + length));
		} else {
			if (length > patch.size() - p) throw std::runtime_error("Truncated checkpoint literal");
			out.insert(out.end(), patch.begin() + static_cast<ptrdiff_t>(p), patch.begin() + static_cast<ptrdiff_t>(p + length));
			p += static_cast<size_t>(length);
		}
	}
	if (out.size() != size) throw std::runtime_error("Incomplete checkpoint patch");
	return out;
}
} // namespace RecordingCompression
