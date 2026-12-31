// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "libtransmission/constants.h"
#include "libtransmission/crypto-utils.h"
#include "libtransmission/tr-assert.h"

namespace tr::bep52
{
inline constexpr uint32_t MaxHashesPerRequest = 512;
inline constexpr uint32_t HashRequestSize = 48;

struct HashRequest
{
    tr_sha256_digest_t root;
    uint32_t base;
    uint32_t index;
    uint32_t length;
    uint32_t proof_layers;

    bool operator==(HashRequest const&) const = default;
};

inline void add_v1_padding(tr_sha1& sha, uint32_t size)
{
    static constexpr auto Zeros = std::array<std::byte, TrBlockSize>{};
    while (size != 0U)
    {
        auto const n = std::min<size_t>(size, Zeros.size());
        sha.add(Zeros.data(), n);
        size -= static_cast<uint32_t>(n);
    }
}

// Hash for a subtree that is entirely outside the end of a file. The
// missing leaves contain all-zero digests, as specified by BEP 52.
[[nodiscard]] inline auto padding_hash(size_t leaf_count, tr_sha256_digest_t pad = {})
{
    while (leaf_count > 1U)
    {
        pad = tr_sha256::digest(pad, pad);
        leaf_count /= 2U;
    }
    return pad;
}

[[nodiscard]] inline tr_sha256_digest_t root(
    std::span<tr_sha256_digest_t const> leaves,
    size_t width,
    tr_sha256_digest_t const& pad = {})
{
    TR_ASSERT(width >= leaves.size());
    if (leaves.empty())
    {
        return padding_hash(width, pad);
    }
    if (width == 1U)
    {
        return leaves.front();
    }

    auto const half = width / 2U;
    auto const split = std::min(leaves.size(), half);
    return tr_sha256::digest(root(leaves.first(split), half, pad), root(leaves.subspan(split), half, pad));
}

class PieceHasher
{
public:
    void add(std::span<std::byte const> bytes)
    {
        while (!bytes.empty())
        {
            auto const size = std::min(bytes.size(), TrBlockSize - used_);
            hash_.add(bytes.data(), size);
            used_ += size;
            bytes = bytes.subspan(size);
            if (used_ == TrBlockSize)
            {
                finish_leaf();
            }
        }
    }

    [[nodiscard]] bool matches(size_t width, tr_sha256_digest_t const& expected)
    {
        return finish(width) == expected;
    }

    [[nodiscard]] std::optional<tr_sha256_digest_t> finish(size_t width)
    {
        if (used_ != 0U)
        {
            finish_leaf();
        }
        auto const result = !leaves_.empty() && leaves_.size() <= width ? std::optional{ root(leaves_, width) } : std::nullopt;
        leaves_.clear();
        return result;
    }

private:
    void finish_leaf()
    {
        leaves_.push_back(hash_.finish());
        hash_.clear();
        used_ = 0U;
    }

    tr_sha256 hash_;
    size_t used_ = 0U;
    std::vector<tr_sha256_digest_t> leaves_;
};
} // namespace tr::bep52
