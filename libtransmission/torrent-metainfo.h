// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#include <algorithm>
#include <cstddef> // size_t
#include <cstdint> // uint32_t, uint64_t
#include <ctime>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "libtransmission/block-info.h"
#include "libtransmission/bep52.h"
#include "libtransmission/magnet-metainfo.h"
#include "libtransmission/torrent-files.h"
#include "libtransmission/tr-macros.h"
#include "libtransmission/types.h"
#include "libtransmission/variant.h"

struct tr_error;

struct tr_torrent_metainfo : public tr_magnet_metainfo
{
public:
    [[nodiscard]] constexpr auto empty() const noexcept
    {
        return std::empty(files_);
    }

    enum class Source : uint8_t
    {
        File,
        MagnetInfo
    };

    bool parse_benc(std::string_view benc, tr_error* error = nullptr, Source source = Source::File);

    // Helper function wrapper around parseBenc().
    // If you're looping through several files, passing in a non-nullptr
    // `contents` can reduce the number of memory allocations needed to
    // load multiple files.
    bool parse_torrent_file(std::string_view benc_filename, std::vector<char>* contents = nullptr, tr_error* error = nullptr);

    // FILES

    [[nodiscard]] constexpr auto const& files() const noexcept
    {
        return files_;
    }
    [[nodiscard]] constexpr auto file_count() const noexcept
    {
        return files().file_count();
    }
    [[nodiscard]] TR_CONSTEXPR_VEC auto file_size(tr_file_index_t i) const
    {
        return files().file_size(i);
    }
    [[nodiscard]] TR_CONSTEXPR_VEC auto const& file_subpath(tr_file_index_t i) const
    {
        return files().path(i);
    }

    void set_file_subpath(tr_file_index_t i, std::string_view subpath)
    {
        files_.set_path(i, subpath);
    }

    /// BLOCK INFO

    [[nodiscard]] constexpr auto const& block_info() const noexcept
    {
        return block_info_;
    }

    [[nodiscard]] constexpr auto block_count() const noexcept
    {
        return block_info().block_count();
    }
    [[nodiscard]] constexpr auto byte_loc(uint64_t nth_byte) const noexcept
    {
        return block_info().byte_loc(nth_byte);
    }
    [[nodiscard]] constexpr auto block_loc(tr_block_index_t block) const noexcept
    {
        return block_info().block_loc(block);
    }
    [[nodiscard]] constexpr auto block_last_loc(tr_block_index_t block) const noexcept
    {
        return block_info().block_last_loc(block);
    }
    [[nodiscard]] constexpr auto piece_loc(tr_piece_index_t piece, uint32_t offset = 0, uint32_t length = 0) const noexcept
    {
        return block_info().piece_loc(piece, offset, length);
    }
    [[nodiscard]] constexpr auto block_size(tr_block_index_t block) const noexcept
    {
        return block_info().block_size(block);
    }
    [[nodiscard]] constexpr auto block_span_for_piece(tr_piece_index_t piece) const noexcept
    {
        return block_info().block_span_for_piece(piece);
    }
    [[nodiscard]] constexpr auto piece_count() const noexcept
    {
        return block_info().piece_count();
    }
    [[nodiscard]] constexpr auto piece_size() const noexcept
    {
        return block_info().piece_size();
    }
    [[nodiscard]] constexpr auto piece_size(tr_piece_index_t piece) const noexcept
    {
        return block_info().piece_size(piece);
    }
    [[nodiscard]] constexpr auto total_size() const noexcept
    {
        return block_info().total_size();
    }

    // OTHER PROPERTIES

    [[nodiscard]] constexpr auto const& comment() const noexcept
    {
        return comment_;
    }
    [[nodiscard]] constexpr auto const& creator() const noexcept
    {
        return creator_;
    }
    [[nodiscard]] constexpr auto const& source() const noexcept
    {
        return source_;
    }

    [[nodiscard]] constexpr auto is_private() const noexcept
    {
        return is_private_;
    }

    [[nodiscard]] TR_CONSTEXPR_VEC tr_sha1_digest_t const& piece_hash(tr_piece_index_t piece) const
    {
        return pieces_[piece];
    }

    [[nodiscard]] auto const& piece_hash_v2(tr_piece_index_t piece) const
    {
        return pieces_v2_[piece];
    }

    [[nodiscard]] uint32_t piece_hash_width_v2(tr_piece_index_t piece) const
    {
        return piece_widths_v2_[piece];
    }

    struct V2File
    {
        tr_sha256_digest_t root;
        tr_piece_index_t first_piece;
        tr_piece_index_t piece_count;
        uint64_t size;
    };

    [[nodiscard]] std::optional<V2File> v2_file(tr_sha256_digest_t const& root) const;
    [[nodiscard]] std::span<tr_sha256_digest_t const> v2_piece_layer(V2File const& file) const;
    [[nodiscard]] bool needs_v2_hashes() const noexcept
    {
        return !missing_pieces_v2_.empty();
    }
    [[nodiscard]] size_t missing_v2_hash_count() const noexcept
    {
        return static_cast<size_t>(std::ranges::count(missing_pieces_v2_, true));
    }
    [[nodiscard]] bool has_v2_piece_hash(tr_piece_index_t piece) const noexcept
    {
        return block_info_.is_file_aligned() && (!needs_v2_hashes() || !missing_pieces_v2_[piece]);
    }
    [[nodiscard]] std::optional<tr::bep52::HashRequest> next_v2_hash_request() const;
    bool accept_v2_hashes(tr::bep52::HashRequest const& request, std::span<tr_sha256_digest_t const> hashes);
    [[nodiscard]] bool v2_piece_layer_matches(tr_piece_index_t first, std::span<tr_sha256_digest_t const> hashes) const;
    void add_verified_v2_piece_layer(tr_piece_index_t first, std::span<tr_sha256_digest_t const> hashes);
    void append_bencoded_piece_layers(std::string& benc) const;
    bool save_v2_piece_layers(std::string_view filename, tr_torrent_metainfo&& verified, tr_error* error);

    [[nodiscard]] constexpr bool has_v1_metadata() const noexcept
    {
        // need 'pieces' field and 'files' or 'length'
        // TODO check for 'files' or 'length'
        return !std::empty(pieces_);
    }

    [[nodiscard]] constexpr bool has_v2_metadata() const noexcept
    {
        return is_v2_;
    }

    [[nodiscard]] constexpr bool is_hybrid() const noexcept
    {
        return block_info_.is_file_aligned() && has_v1_metadata();
    }

    [[nodiscard]] constexpr std::optional<tr_sha1_digest_t> alternate_swarm_hash() const noexcept
    {
        if (is_hybrid() || (info_dict_size_ == 0U && !uses_v2_hash() && !info_hash2_string().empty()))
        {
            return v2_swarm_hash();
        }
        return {};
    }

    [[nodiscard]] constexpr bool is_v2_swarm(tr_sha1_digest_t const& hash) const noexcept
    {
        return uses_v2_hash() || alternate_swarm_hash() == hash;
    }

    [[nodiscard]] std::string magnet() const
    {
        return tr_magnet_metainfo::magnet(!has_v1_metadata() || is_hybrid());
    }

    [[nodiscard]] constexpr uint32_t v1_padding(tr_piece_index_t piece) const noexcept
    {
        if (!is_hybrid())
        {
            return 0U;
        }
        return (piece + 1U == piece_count() ? last_v1_piece_size_ : piece_size()) - piece_size(piece);
    }

    [[nodiscard]] auto const& v1_file_indices() const noexcept
    {
        return v1_file_indices_;
    }

    [[nodiscard]] constexpr auto const& date_created() const noexcept
    {
        return date_created_;
    }

    [[nodiscard]] constexpr auto info_dict_size() const noexcept
    {
        return info_dict_size_;
    }

    [[nodiscard]] constexpr auto info_dict_offset() const noexcept
    {
        return info_dict_offset_;
    }

    // Edit selected top-level fields and preserve all other bencoded values byte-for-byte.
    // Returns whether the file changed, or nullopt on error.
    static std::optional<bool> edit_file(
        std::string_view torrent_file,
        std::span<tr_quark const> keys,
        std::function<bool(tr_variant::Map&)> const& edit,
        tr_error* error,
        uint64_t* info_dict_offset = nullptr);

    bool save_announce_list(std::string_view filename, tr_error* error)
    {
        return announce_list().save(filename, error, &info_dict_offset_);
    }

    bool save_magnet_metainfo(std::string_view filename, std::string benc, size_t info_offset, tr_error* error);

    // UTILS

    [[nodiscard]] auto torrent_file(std::string_view torrent_dir = {}) const
    {
        return make_filename(torrent_dir, name(), info_hash_string(), BasenameFormat::Hash, ".torrent");
    }

    [[nodiscard]] auto magnet_file(std::string_view torrent_dir = {}) const
    {
        return make_filename(torrent_dir, name(), info_hash_string(), BasenameFormat::Hash, ".magnet");
    }

    [[nodiscard]] auto resume_file(std::string_view resume_dir = {}) const
    {
        return make_filename(resume_dir, name(), info_hash_string(), BasenameFormat::Hash, ".resume");
    }

    static bool migrate_file(
        std::string_view dirname,
        std::string_view name,
        std::string_view info_hash_string,
        std::string_view suffix);

    static void remove_file(
        std::string_view dirname,
        std::string_view name,
        std::string_view info_hash_string,
        std::string_view suffix);

private:
    friend struct MetainfoHandler;
    static bool parse_impl(tr_torrent_metainfo& setme, std::string_view benc, tr_error* error);
    static std::string fix_webseed_url(tr_torrent_metainfo const& tm, std::string_view url);

    enum class BasenameFormat : uint8_t
    {
        Hash,
        NameAndPartialHash
    };

    [[nodiscard]] static std::string make_filename(
        std::string_view dirname,
        std::string_view name,
        std::string_view info_hash_string,
        BasenameFormat format,
        std::string_view suffix);

    [[nodiscard]] auto make_filename(std::string_view dirname, BasenameFormat format, std::string_view suffix) const
    {
        return make_filename(dirname, name(), info_hash_string(), format, suffix);
    }

    tr_block_info block_info_ = tr_block_info{ 0, 0 };

    tr_torrent_files files_;

    std::vector<tr_sha1_digest_t> pieces_;
    std::vector<tr_sha256_digest_t> pieces_v2_;
    std::vector<uint32_t> piece_widths_v2_;
    std::vector<V2File> files_v2_;
    std::vector<bool> missing_pieces_v2_;
    std::vector<tr_file_index_t> v1_file_indices_;
    uint32_t last_v1_piece_size_ = 0;

    std::string comment_;
    std::string creator_;
    std::string source_;

    time_t date_created_ = 0;

    // Offset + size of the bencoded info dict subset of the bencoded data.
    // Used when loading pieces of it to sent to magnet peers.
    // See https://www.bittorrent.org/beps/bep_0009.html
    uint64_t info_dict_size_ = 0;
    uint64_t info_dict_offset_ = 0;
    size_t piece_layers_offset_ = 0;

    void store_v2_hashes(tr_sha256_digest_t const& root, uint32_t index, std::span<tr_sha256_digest_t const> hashes);

    bool has_magnet_info_hash_ = false;
    bool is_private_ = false;
    bool is_v2_ = false;
};
