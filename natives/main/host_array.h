/* host_array.h -- a growable array for natives/main: the game module has no C++ library (engine/runtime/game_module/shim),
 * so no <vector>. Elements are moved with realloc and start as zero bytes: plain structs, or structs of Arrays. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

namespace game {

template <class T> class Array {
    T* p_ = nullptr;
    uint32_t n_ = 0, cap_ = 0;
    void room(uint32_t n)
    {
        if (n <= cap_) return;
        uint32_t c = cap_ ? cap_ * 2u : 16u;
        if (c < n) c = n;
        void* q = realloc((void*)p_, (size_t)c * sizeof(T));
        if (!q) abort();
        p_ = (T*)q; cap_ = c;
    }
public:
    Array() = default;
    explicit Array(uint32_t n) { resize(n); }
    Array(const Array&) = delete;
    Array& operator=(const Array&) = delete;
    ~Array() { release(); }
    void release() { for (uint32_t i = 0; i < n_; i++) p_[i].~T(); free((void*)p_); p_ = nullptr; n_ = cap_ = 0; }
    void clear() { for (uint32_t i = 0; i < n_; i++) p_[i].~T(); n_ = 0; }            /* the memory stays */
    void resize(uint32_t n)
    {
        for (uint32_t i = n; i < n_; i++) p_[i].~T();
        room(n);
        if (n > n_) memset((void*)(p_ + n_), 0, (size_t)(n - n_) * sizeof(T));
        n_ = n;
    }
    void push_back(const T& v) { const T copy = v; room(n_ + 1); p_[n_++] = copy; }   /* plain elements only */
    T& add() { resize(n_ + 1); return p_[n_ - 1]; }                                   /* a zero element at the end */
    uint32_t size() const { return n_; }
    T* data() { return p_; }
    const T* data() const { return p_; }
    T& operator[](uint32_t i) { return p_[i]; }
    const T& operator[](uint32_t i) const { return p_[i]; }
    T* begin() { return p_; }
    T* end() { return p_ + n_; }
    const T* begin() const { return p_; }
    const T* end() const { return p_ + n_; }
    bool sameBytes(const Array& o) const { return n_ == o.n_ && (!n_ || memcmp(p_, o.p_, (size_t)n_ * sizeof(T)) == 0); }
};

}   /* namespace game */
