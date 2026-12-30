// This file Copyright © Mike Gelfand
// It may be used under the 3-clause BSD (SPDX: BSD-3-Clause).
// License text can be found in the licenses/ folder.

#pragma once

#include <array>
#include <cstddef> // size_t
#include <cstdint> // uint8_t

/**
 * This is a tiny and reusable implementation of alleged RC4 cipher.
 * https://en.wikipedia.org/wiki/RC4
 *
 * The use of RC4 is declining due to security concerns.
 * Popular cryptographic libraries have deprecated or removed it:
 *
 *  - OpenSSL: disabled by default in 1.1, moved to "legacy" in 3.0
 *  - WolfSSL (CyaSSL): disabled by default in 3.4.6
 *  - MbedTLS (PolarSSL): removed in 3.0
 *
 * Nonetheless it's still used in BitTorrent Protocol Encryption
 * https://en.wikipedia.org/wiki/BitTorrent_protocol_encryption,
 * so this header file provides an implementation.
 */
class tr_arc4
{
public:
    constexpr tr_arc4() = default;

    constexpr tr_arc4(void const* key, size_t key_length)
    {
        init(key, key_length);
    }

    constexpr void init(void const* key, size_t key_length)
    {
        for (size_t i = 0; i < 256; ++i)
        {
            s_[i] = static_cast<uint8_t>(i);
        }

        for (size_t i = 0, j = 0; i < 256; ++i)
        {
            j = static_cast<uint8_t>(j + s_[i] + static_cast<uint8_t const*>(key)[i % key_length]);
            arc4_swap(i, j);
        }
    }

    constexpr void process(uint8_t const* const src, size_t n_bytes, uint8_t* const tgt)
    {
        // Keep the indices local so that possible aliasing through `tgt`
        // doesn't force the compiler to reload them on each iteration.
        auto i = i_;
        auto j = j_;

        for (size_t n = 0; n != n_bytes; ++n)
        {
            tgt[n] = src[n] ^ arc4_next(i, j);
        }

        i_ = i;
        j_ = j;
    }

    constexpr void discard(size_t length)
    {
        while (length-- > 0)
        {
            arc4_next(i_, j_);
        }
    }

private:
    constexpr void arc4_swap(size_t i, size_t j)
    {
        auto const tmp = s_[i];
        s_[i] = s_[j];
        s_[j] = tmp;
    }

    constexpr uint8_t arc4_next(uint8_t& i, uint8_t& j)
    {
        i += 1;
        auto const a = s_[i];
        j += a;
        auto const b = s_[j];

        s_[i] = b;
        s_[j] = a;

        return s_[static_cast<uint8_t>(a + b)];
    }

    std::array<uint8_t, 256> s_ = {};
    uint8_t i_ = 0;
    uint8_t j_ = 0;
};
