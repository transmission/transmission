// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#include <algorithm>
#include <cstdint> // uint32_t, uint64_t
#include <iterator>
#include <span>
#include <vector>

#include "libtransmission/constants.h"
#include "libtransmission/types.h"

struct tr_block_info
{
public:
    static auto constexpr BlockSize = TrBlockSize;

    tr_block_info() noexcept = default;

    tr_block_info(uint64_t const total_size_in, uint32_t const piece_size_in) noexcept
    {
        init_sizes(total_size_in, piece_size_in);
    }

    // BEP 52 aligns each non-empty file on a piece boundary. Internal byte
    // offsets still count only actual data, and block indices have no gaps.
    [[nodiscard]] bool init_file_aligned(std::span<uint64_t const> file_sizes, uint32_t piece_size);

    [[nodiscard]] constexpr bool is_file_aligned() const noexcept
    {
        return !file_boundaries_.empty();
    }

    [[nodiscard]] constexpr auto block_count() const noexcept
    {
        return n_blocks_;
    }

    [[nodiscard]] constexpr auto block_size(tr_block_index_t const block) const noexcept
    {
        if (is_file_aligned())
        {
            if (block >= block_count())
            {
                return uint32_t{};
            }
            auto const file = find_file(block, &FileBoundary::block);
            auto const start = file->byte + uint64_t{ block - file->block } * BlockSize;
            return static_cast<uint32_t>(std::min<uint64_t>(BlockSize, std::next(file)->byte - start));
        }
        return block + 1U == n_blocks_ ? final_block_size_ : BlockSize;
    }

    [[nodiscard]] constexpr auto piece_count() const noexcept
    {
        return n_pieces_;
    }

    [[nodiscard]] constexpr auto piece_size() const noexcept
    {
        return piece_size_;
    }

    [[nodiscard]] constexpr auto piece_size(tr_piece_index_t const piece) const noexcept
    {
        if (is_file_aligned())
        {
            if (piece >= piece_count())
            {
                return uint32_t{};
            }
            auto const file = find_file(piece, &FileBoundary::piece);
            auto const start = file->byte + uint64_t{ piece - file->piece } * piece_size();
            return static_cast<uint32_t>(std::min<uint64_t>(piece_size(), std::next(file)->byte - start));
        }
        return piece + 1U == n_pieces_ ? final_piece_size_ : piece_size();
    }

    [[nodiscard]] constexpr auto total_size() const noexcept
    {
        return total_size_;
    }

    struct Location
    {
        [[nodiscard]] constexpr bool operator==(Location const& that) const noexcept
        {
            return this->byte == that.byte;
        }

        [[nodiscard]] constexpr bool operator<(Location const& that) const noexcept
        {
            return this->byte < that.byte;
        }

        uint64_t byte = {};

        tr_piece_index_t piece = {};
        uint32_t piece_offset = {};

        tr_block_index_t block = {};
        uint32_t block_offset = {};
    };

    // Location of the torrent's nth byte
    [[nodiscard]] constexpr auto byte_loc(uint64_t const byte_idx) const noexcept
    {
        if (is_file_aligned())
        {
            if (byte_idx >= total_size())
            {
                return Location{ .byte = byte_idx, .piece = piece_count(), .block = block_count() };
            }
            auto const file = find_file(byte_idx, &FileBoundary::byte);
            auto const offset = byte_idx - file->byte;
            return Location{
                .byte = byte_idx,
                .piece = static_cast<tr_piece_index_t>(file->piece + offset / piece_size()),
                .piece_offset = static_cast<uint32_t>(offset % piece_size()),
                .block = static_cast<tr_block_index_t>(file->block + offset / BlockSize),
                .block_offset = static_cast<uint32_t>(offset % BlockSize),
            };
        }

        auto loc = Location{};

        if (is_initialized())
        {
            loc.byte = byte_idx;

            loc.block = static_cast<tr_block_index_t>(byte_idx / BlockSize);
            loc.piece = static_cast<tr_piece_index_t>(byte_idx / piece_size());

            loc.block_offset = static_cast<uint32_t>(loc.byte - (uint64_t{ loc.block } * BlockSize));
            loc.piece_offset = static_cast<uint32_t>(loc.byte - (uint64_t{ loc.piece } * piece_size()));
        }

        return loc;
    }

    // Location of the first byte in `block`.
    [[nodiscard]] constexpr auto block_loc(tr_block_index_t const block) const noexcept
    {
        if (is_file_aligned())
        {
            if (block >= block_count())
            {
                return byte_loc(total_size());
            }
            auto const file = find_file(block, &FileBoundary::block);
            return byte_loc(file->byte + uint64_t{ block - file->block } * BlockSize);
        }
        return byte_loc(uint64_t{ block } * BlockSize);
    }

    [[nodiscard]] constexpr tr_byte_span_t byte_span_for_block(tr_block_index_t const block) const noexcept
    {
        auto const begin = block_loc(block).byte;
        return { .begin = begin, .end = begin + block_size(block) };
    }

    // Location of the last byte in `block`.
    [[nodiscard]] constexpr auto block_last_loc(tr_block_index_t const block) const noexcept
    {
        return byte_loc(block_loc(block).byte + block_size(block) - 1U);
    }

    // Location of the first byte (+ optional offset and length) in `piece`
    [[nodiscard]] constexpr auto piece_loc(tr_piece_index_t piece, uint32_t offset = {}, uint32_t length = {}) const noexcept
    {
        if (is_file_aligned())
        {
            if (piece >= piece_count())
            {
                return byte_loc(total_size());
            }
            auto const file = find_file(piece, &FileBoundary::piece);
            return byte_loc(file->byte + uint64_t{ piece - file->piece } * piece_size() + offset + length);
        }
        return byte_loc((uint64_t{ piece } * piece_size()) + offset + length);
    }

    [[nodiscard]] constexpr tr_byte_span_t byte_span_for_req(tr_piece_index_t piece, uint32_t offset, uint32_t length)
        const noexcept
    {
        auto const begin = piece_loc(piece, offset).byte;
        return { .begin = begin, .end = begin + length };
    }

    [[nodiscard]] constexpr tr_block_span_t block_span_for_piece(tr_piece_index_t const piece) const noexcept
    {
        if (!is_initialized())
        {
            return { .begin = 0U, .end = 0U };
        }

        return { .begin = piece_loc(piece).block, .end = piece_last_loc(piece).block + 1U };
    }

    [[nodiscard]] constexpr tr_byte_span_t byte_span_for_piece(tr_piece_index_t const piece) const noexcept
    {
        if (!is_initialized())
        {
            return { .begin = 0U, .end = 0U };
        }

        auto const offset = piece_loc(piece).byte;
        return { .begin = offset, .end = offset + piece_size(piece) };
    }

private:
    void init_sizes(uint64_t total_size_in, uint32_t piece_size_in) noexcept;

    // Location of the last byte in `piece`.
    [[nodiscard]] constexpr Location piece_last_loc(tr_piece_index_t const piece) const noexcept
    {
        return byte_loc(piece_loc(piece).byte + piece_size(piece) - 1U);
    }

    [[nodiscard]] constexpr bool is_initialized() const noexcept
    {
        return piece_size_ != 0U;
    }

    uint64_t total_size_ = {};

    tr_block_index_t n_blocks_ = {};
    tr_piece_index_t n_pieces_ = {};

    uint32_t final_block_size_ = {};

    uint32_t piece_size_ = {};
    uint32_t final_piece_size_ = {};

    struct FileBoundary
    {
        uint64_t byte;
        tr_piece_index_t piece;
        tr_block_index_t block;
    };

    // There is one entry per non-empty file, plus the end of the torrent.
    std::vector<FileBoundary> file_boundaries_;

    template<typename T>
    [[nodiscard]] constexpr std::vector<FileBoundary>::const_iterator find_file(T index, T FileBoundary::* projection)
        const noexcept
    {
        return std::prev(std::ranges::upper_bound(file_boundaries_, index, {}, projection));
    }
};
