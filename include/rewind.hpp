#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

// History of machine snapshots for rewinding. Only the newest snapshot is kept whole; each older one
// is stored as its difference (XOR, with runs of zeros packed) from the one after it.
class RewindBuffer {
public:
    void set_limits(size_t max_steps, size_t max_bytes) { max_steps_ = max_steps; max_bytes_ = max_bytes; trim(); }
    void clear() { newest_.clear(); older_.clear(); bytes_ = 0; }

    void push(std::vector<uint8_t> snap) {
        if (snap.size() == newest_.size() && !newest_.empty()) {
            older_.push_back(pack(newest_, snap));
            bytes_ += older_.back().size();
        } else {                                  // a different machine layout: start again
            older_.clear();
            bytes_ = 0;
        }
        newest_ = std::move(snap);
        trim();
    }

    // Makes the previous snapshot the newest one. False when there is nothing older.
    bool step_back() {
        if (older_.empty()) return false;
        apply(older_.back(), newest_);
        bytes_ -= older_.back().size();
        older_.pop_back();
        return true;
    }

    const std::vector<uint8_t>& newest() const { return newest_; }
    size_t steps() const { return older_.size(); }
    size_t bytes() const { return bytes_ + newest_.size(); }

private:
    std::vector<uint8_t> newest_;
    std::deque<std::vector<uint8_t>> older_;
    size_t bytes_{0}, max_steps_{0}, max_bytes_{0};

    void trim() {
        while (!older_.empty() && (older_.size() > max_steps_ || bytes_ > max_bytes_)) {
            bytes_ -= older_.front().size();
            older_.pop_front();
        }
    }

    static void put(std::vector<uint8_t>& out, size_t v) {
        for (; v >= 0x80; v >>= 7) out.push_back(static_cast<uint8_t>(v | 0x80));
        out.push_back(static_cast<uint8_t>(v));
    }
    static size_t get(const std::vector<uint8_t>& in, size_t& pos) {
        size_t v = 0;
        for (int shift = 0;; shift += 7) {
            const uint8_t b = in[pos++];
            v |= static_cast<size_t>(b & 0x7F) << shift;
            if (!(b & 0x80)) return v;
        }
    }

    // Records of: number of equal bytes, number of different bytes, then their XOR
    static std::vector<uint8_t> pack(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        std::vector<uint8_t> out;
        const size_t n = a.size();
        for (size_t i = 0; i < n;) {
            const size_t start = i;
            while (i < n && a[i] == b[i]) ++i;
            if (i == n) break;
            const size_t from = i;
            while (i < n && a[i] != b[i]) ++i;
            put(out, from - start);
            put(out, i - from);
            for (size_t k = from; k < i; ++k) out.push_back(a[k] ^ b[k]);
        }
        out.shrink_to_fit();
        return out;
    }
    static void apply(const std::vector<uint8_t>& diff, std::vector<uint8_t>& data) {
        size_t pos = 0, i = 0;
        while (pos < diff.size()) {
            i += get(diff, pos);
            for (size_t len = get(diff, pos); len > 0; --len) data[i++] ^= diff[pos++];
        }
    }
};
