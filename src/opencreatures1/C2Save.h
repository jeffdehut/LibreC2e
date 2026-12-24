#pragma once

#include "common/Exception.h"

#include <cstring>
#include <stdint.h>
#include <string>
#include <type_traits>
#include <vector>

// The bytes of what our companion file keeps of a Creatures 2 creature. It's written and read
// by this engine only, so plain values go as they are in memory, behind the file's version.
namespace C2Save {

struct Writer {
	std::vector<uint8_t> bytes;

	template <typename T>
	void pod(const T& value) {
		static_assert(std::is_trivially_copyable_v<T>);
		const auto* p = reinterpret_cast<const uint8_t*>(&value);
		bytes.insert(bytes.end(), p, p + sizeof(T));
	}
	template <typename T>
	void list(const std::vector<T>& values) {
		static_assert(std::is_trivially_copyable_v<T>);
		pod(static_cast<uint32_t>(values.size()));
		if (!values.empty()) {
			const auto* p = reinterpret_cast<const uint8_t*>(values.data());
			bytes.insert(bytes.end(), p, p + values.size() * sizeof(T));
		}
	}
	void text(const std::string& value) {
		pod(static_cast<uint32_t>(value.size()));
		bytes.insert(bytes.end(), value.begin(), value.end());
	}
};

// Throws at the end of the bytes, so a damaged record is only that record lost
struct Reader {
	const uint8_t* at;
	const uint8_t* end;

	Reader(const uint8_t* data, size_t size)
		: at(data), end(data + size) {}

	void take(void* into, size_t size) {
		if (size > static_cast<size_t>(end - at)) {
			throw Exception("The saved creature is cut short");
		}
		if (size) {
			std::memcpy(into, at, size);
		}
		at += size;
	}
	template <typename T>
	void pod(T& value) {
		static_assert(std::is_trivially_copyable_v<T>);
		take(&value, sizeof(T));
	}
	uint32_t count(size_t item_size) {
		uint32_t n = 0;
		pod(n);
		if (static_cast<size_t>(n) * item_size > static_cast<size_t>(end - at)) {
			throw Exception("The saved creature is cut short");
		}
		return n;
	}
	template <typename T>
	void list(std::vector<T>& values) {
		values.resize(count(sizeof(T)));
		take(values.data(), values.size() * sizeof(T));
	}
	void text(std::string& value) {
		value.resize(count(1));
		take(value.data(), value.size());
	}
};

} // namespace C2Save
