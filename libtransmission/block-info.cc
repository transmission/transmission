// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <bit>
#include <cstdint>
#include <limits>
#include <utility>

#include "libtransmission/block-info.h"
#include "libtransmission/tr-assert.h" // TR_ASSERT

bool tr_block_info::init_file_aligned(std::span<uint64_t const> file_sizes, uint32_t piece_size)
{
    if (piece_size < BlockSize || !std::has_single_bit(piece_size))
    {
        return false;
    }

    auto layout = tr_block_info{};
    layout.piece_size_ = piece_size;
    for (auto const size : file_sizes)
    {
        if (size == 0U)
        {
            continue;
        }

        auto const pieces = 1U + (size - 1U) / piece_size;
        auto const blocks = 1U + (size - 1U) / BlockSize;
        if (size > std::numeric_limits<uint64_t>::max() - layout.total_size_ ||
            pieces >= std::numeric_limits<tr_piece_index_t>::max() - layout.n_pieces_ ||
            blocks >= std::numeric_limits<tr_block_index_t>::max() - layout.n_blocks_)
        {
            return false;
        }

        layout.file_boundaries_.push_back({ layout.total_size_, layout.n_pieces_, layout.n_blocks_ });
        layout.total_size_ += size;
        layout.n_pieces_ += static_cast<tr_piece_index_t>(pieces);
        layout.n_blocks_ += static_cast<tr_block_index_t>(blocks);
    }

    if (layout.file_boundaries_.empty())
    {
        return false;
    }
    layout.file_boundaries_.push_back({ layout.total_size_, layout.n_pieces_, layout.n_blocks_ });
    *this = std::move(layout);
    return true;
}

void tr_block_info::init_sizes(uint64_t const total_size_in, uint32_t const piece_size_in) noexcept
{
    TR_ASSERT(piece_size_in == 0 || piece_size_in >= BlockSize);
    if (piece_size_in == 0)
    {
        *this = {};
        return;
    }

    total_size_ = total_size_in;
    piece_size_ = piece_size_in;
    n_pieces_ = static_cast<tr_piece_index_t>((total_size_ + piece_size_ - 1) / piece_size_);
    n_blocks_ = static_cast<tr_block_index_t>((total_size_ + BlockSize - 1) / BlockSize);

    uint32_t remainder = total_size_ % piece_size_;
    final_piece_size_ = remainder != 0U ? remainder : piece_size_;

    remainder = total_size_ % BlockSize;
    final_block_size_ = remainder != 0U ? remainder : BlockSize;
}
