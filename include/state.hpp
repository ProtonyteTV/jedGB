#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
#include <vector>
#include <array>
#include <type_traits>

// Minimal two-way serializer: the same serialize() code both saves and loads.
class StateStream {
public:
    StateStream() : saving_(true) {}                                              // writer
    StateStream(const uint8_t* data, size_t size) : saving_(false), buf_(data, data + size) {} // reader

    // Save-state format version (1 = original, 2 = adds serial port, boot ROM and Super Game Boy state)
    int version() const { return version_; }
    void set_version(int v) { version_ = v; }

    // Compact states are only kept in memory (rewind): they leave out the picture, which is redrawn
    bool compact() const { return compact_; }
    void set_compact(bool c) { compact_ = c; }

    bool saving() const { return saving_; }
    bool ok() const { return ok_; }
    void fail() { ok_ = false; }
    const std::vector<uint8_t>& data() const { return buf_; }
    size_t remaining() const { return buf_.size() - pos_; }

    void bytes(void* p, size_t n) {
        if (!ok_ || n == 0) return;
        if (saving_) {
            const uint8_t* b = static_cast<const uint8_t*>(p);
            buf_.insert(buf_.end(), b, b + n);
        } else {
            if (pos_ + n > buf_.size()) { ok_ = false; return; }
            std::memcpy(p, buf_.data() + pos_, n);
            pos_ += n;
        }
    }

    template <class T> void pod(T& v) {
        static_assert(std::is_trivially_copyable<T>::value, "pod() needs a trivially copyable type");
        bytes(&v, sizeof(T));
    }

    void boolean(bool& v) {
        uint8_t t = v ? 1 : 0;
        bytes(&t, 1);
        if (!saving_) v = (t != 0);
    }

    template <class T, size_t N> void array(std::array<T, N>& a) { bytes(a.data(), N * sizeof(T)); }

private:
    bool saving_;
    int version_{0};
    bool compact_{false};
    bool ok_{true};
    size_t pos_{0};
    std::vector<uint8_t> buf_;
};

inline uint32_t fnv1a(const uint8_t* p, size_t n, uint32_t h = 2166136261u) {
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}