#pragma once
// std::from_chars for float and double. The Android NDK's libc++ only has the integer overloads;
// there this reads with strtof/strtod and keeps from_chars' rules: no leading space, no '+', no
// hexadecimal, and an out-of-range value is an error that leaves `out` alone.
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <string>
#include <type_traits>

namespace anno::formats {

template <class T> std::from_chars_result from_chars_strtod(const char* first, const char* last, T& out) {
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>);
    const std::string text(first, last);
    const std::size_t digits = !text.empty() && text[0] == '-' ? 1 : 0;
    const char lead = digits < text.size() ? text[digits] : '\0';
    const bool starts_number = (lead >= '0' && lead <= '9') || lead == '.' || lead == 'i' ||
                               lead == 'I' || lead == 'n' || lead == 'N';
    if (!starts_number) {
        return {first, std::errc::invalid_argument};
    }
    if (lead == '0' && digits + 1 < text.size() && (text[digits + 1] | 0x20) == 'x') {
        out = digits != 0 ? T{-0.0} : T{0}; // from_chars reads the "0" and stops at the x
        return {first + digits + 1, std::errc{}};
    }
    char* end = nullptr;
    const int saved = errno;
    errno = 0;
    T value{};
    if constexpr (std::is_same_v<T, float>) {
        value = std::strtof(text.c_str(), &end);
    } else {
        value = std::strtod(text.c_str(), &end);
    }
    const bool range = errno == ERANGE && (std::isinf(value) || value == T{0});
    errno = saved;
    if (end == text.c_str()) {
        return {first, std::errc::invalid_argument};
    }
    const char* stop = first + (end - text.c_str());
    if (range) {
        return {stop, std::errc::result_out_of_range};
    }
    out = value;
    return {stop, std::errc{}};
}

template <class T> std::from_chars_result parse_float(const char* first, const char* last, T& out) {
#ifdef __ANDROID__
    return from_chars_strtod(first, last, out);
#else
    return std::from_chars(first, last, out);
#endif
}

} // namespace anno::formats
