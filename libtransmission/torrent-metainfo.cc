// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno> // for EINVAL
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "libtransmission/benc.h"
#include "libtransmission/bep52-piece-layers.h"
#include "libtransmission/bep52.h"
#include "libtransmission/crypto-utils.h"
#include "libtransmission/error.h"
#include "libtransmission/file-utils.h"
#include "libtransmission/file.h"
#include "libtransmission/log.h"
#include "libtransmission/string-utils.h"
#include "libtransmission/torrent-files.h"
#include "libtransmission/torrent-metainfo.h"
#include "libtransmission/tr-assert.h"
#include "libtransmission/tr-strbuf.h"
#include "libtransmission/types.h"
#include "libtransmission/utils.h"
#include "libtransmission/variant.h"

using namespace std::literals;

/**
 * @brief Ensure that the URLs for multfile torrents end in a slash.
 *
 * See https://www.bittorrent.org/beps/bep_0019.html#metadata-extension
 * for background on how the trailing slash is used for "url-list"
 * fields.
 *
 * This function is to workaround some .torrent generators, such as
 * mktorrent and very old versions of utorrent, that don't add the
 * trailing slash for multifile torrents if omitted by the end user.
 */
std::string tr_torrent_metainfo::fix_webseed_url(tr_torrent_metainfo const& tm, std::string_view url)
{
    url = tr_strv_strip(url);

    if (tm.file_count() > 1U && !std::empty(url) && url.back() != '/')
    {
        return std::string{ url } + '/';
    }

    return std::string{ url };
}

namespace
{
auto constexpr MaxBencDepth = 32;
} // namespace

struct MetainfoHandler final : public tr::benc::BasicHandler<MaxBencDepth>
{
    using BasicHandler = tr::benc::BasicHandler<MaxBencDepth>;

    tr_torrent_metainfo& tm_;
    tr_torrent_metainfo::Source source_;
    uint32_t piece_size_ = {};
    int64_t length_ = 0;
    std::string encoding_ = "UTF-8";
    std::string_view info_dict_begin_;
    tr_tracker_tier_t tier_ = 0;
    tr_pathbuf file_subpath_;
    int64_t file_length_ = 0;
    bool file_is_padding_ = false;
    std::vector<bool> v1_padding_files_;
    int64_t meta_version_ = 0;
    bool has_file_tree_ = false;
    bool has_piece_layers_ = false;
    size_t file_properties_depth_ = 0;
    std::optional<uint64_t> v2_file_size_;
    std::optional<tr_sha256_digest_t> v2_file_root_;
    std::array<std::optional<std::string_view>, MaxBencDepth + 1U> v2_previous_keys_;
    struct V2File
    {
        std::string path;
        uint64_t size;
        std::optional<tr_sha256_digest_t> root;
    };
    std::vector<V2File> v2_files_;
    std::map<tr_sha256_digest_t, std::string_view> v2_layers_;

    enum class State : uint8_t
    {
        UsePath,
        FileTree,
        Files,
        FilesIgnored,
        PieceLayers,
    };
    State state_ = State::UsePath;

    explicit MetainfoHandler(tr_torrent_metainfo& tm, tr_torrent_metainfo::Source source)
        : tm_{ tm }
        , source_{ source }
    {
    }

    bool Key(std::string_view key, Context const& context) override
    {
        if (depth() == 1U && key > PieceLayersKey && tm_.piece_layers_offset_ == 0U)
        {
            tm_.piece_layers_offset_ = context.tokenSpan().first;
        }
        if (state_ == State::FileTree && (file_properties_depth_ == 0U || depth() == file_properties_depth_))
        {
            auto& previous = v2_previous_keys_[depth()];
            if (previous && (key <= *previous || (file_properties_depth_ == 0U && previous->empty())))
            {
                return invalid(context, "invalid file tree keys");
            }
            previous = key;
        }
        return BasicHandler::Key(key, context);
    }

    bool StartDict(Context const& context) override
    {
        if (state_ == State::FileTree)
        {
            if (file_properties_depth_ == 0U)
            {
                if (currentKey() == ""sv)
                {
                    if (depth() <= 3U)
                    {
                        return invalid(context, "file tree root cannot contain file properties");
                    }
                    file_properties_depth_ = depth() + 1U;
                    v2_file_size_.reset();
                    v2_file_root_.reset();
                }
                v2_previous_keys_[depth() + 1U].reset();
            }
        }
        else if (state_ == State::PieceLayers)
        {
            return invalid(context, "piece layer must be a string");
        }
        else if (pathIs(InfoKey))
        {
            info_dict_begin_ = context.raw();
            tm_.info_dict_offset_ = context.tokenSpan().first;
        }
        else if (pathIs(InfoKey, FileTreeKey))
        {
            if (has_file_tree_)
            {
                return invalid(context, "duplicate file tree");
            }
            has_file_tree_ = true;
            state_ = State::FileTree;
            v2_previous_keys_[depth() + 1U].reset();
        }
        else if (pathIs(PieceLayersKey))
        {
            if (has_piece_layers_)
            {
                return invalid(context, "duplicate piece layers");
            }
            has_piece_layers_ = true;
            state_ = State::PieceLayers;
        }

        return BasicHandler::StartDict(context);
    }

    bool EndDict(Context const& context) override
    {
        BasicHandler::EndDict(context);

        if (pathIs(InfoKey))
        {
            return finishInfoDict(context);
        }

        if (depth() == 0) // top
        {
            return finish(context);
        }

        if (state_ == State::FileTree) // bittorrent v2 format
        {
            if (pathIs(InfoKey, FileTreeKey))
            {
                state_ = State::UsePath;
            }
            else if (file_properties_depth_ == depth() + 1U)
            {
                file_properties_depth_ = 0U;
                if (!add_v2_file(context))
                {
                    return false;
                }
            }
        }
        else if (state_ == State::Files) // bittorrent v1 format
        {
            if (!addFile(context))
            {
                return false;
            }

            file_subpath_.clear();
        }
        else if (state_ == State::PieceLayers)
        {
            state_ = State::UsePath;
        }

        return depth() > 0;
    }

    bool StartArray(Context const& context) override
    {
        if (state_ == State::PieceLayers || (state_ == State::FileTree && file_properties_depth_ == 0U))
        {
            return invalid(context, "expected a dictionary in BitTorrent v2 metainfo");
        }
        if (pathIs(InfoKey, FilesKey))
        {
            state_ = std::empty(tm_.files_) ? State::Files : State::FilesIgnored;
            file_subpath_.clear();
            file_length_ = 0;
        }
        else if (pathStartsWith(InfoKey, FilesKey, ArrayKey, PathUtf8Key))
        {
            // torrent has a utf8 path, drop the other one due to probable non-utf8 encoding
            file_subpath_.clear();
        }

        return BasicHandler::StartArray(context);
    }

    bool EndArray(Context const& context) override
    {
        BasicHandler::EndArray(context);

        if ((state_ == State::Files || state_ == State::FilesIgnored) && currentKey() == FilesKey) // bittorrent v1 format
        {
            state_ = State::UsePath;
            return true;
        }

        if (depth() == 2 && key(1) == AnnounceListKey)
        {
            ++tier_;
        }

        return true;
    }

    bool Int64(int64_t value, Context const& context) override
    {
        auto unhandled = false;

        if (state_ == State::FilesIgnored)
        {
            // no-op
        }
        else if (state_ == State::FileTree)
        {
            if (file_properties_depth_ == 0U)
            {
                return invalid(context, "expected a file tree entry");
            }
            if (depth() == file_properties_depth_ && currentKey() == LengthKey)
            {
                if (value < 0 || v2_file_size_)
                {
                    return invalid(context, "invalid file tree length");
                }
                v2_file_size_ = static_cast<uint64_t>(value);
            }
        }
        else if (state_ == State::PieceLayers)
        {
            return invalid(context, "piece layer must be a string");
        }
        else if (state_ == State::Files)
        {
            if (currentKey() == LengthKey)
            {
                file_length_ = value;
            }
            else if (pathIs(InfoKey, FilesKey, ArrayKey, MtimeKey))
            {
                // unused by Transmission
            }
            else
            {
                unhandled = true;
            }
        }
        else if (pathIs(CreationDateKey) || pathIs(InfoKey, CreationDateKey))
        {
            tm_.date_created_ = value;
        }
        else if (pathIs(InfoKey, PrivateKey))
        {
            tm_.is_private_ = value != 0;
        }
        else if (pathIs(PieceLengthKey) || pathIs(InfoKey, PieceLengthKey))
        {
            if (value <= 0 || value > std::numeric_limits<uint32_t>::max())
            {
                return invalid(context, "invalid piece length");
            }
            piece_size_ = static_cast<uint32_t>(value);
        }
        else if (pathIs(InfoKey, LengthKey))
        {
            length_ = value;
        }
        else if (pathIs(InfoKey, MetaVersionKey))
        {
            if (meta_version_ != 0 || value != 2)
            {
                return invalid(context, "unsupported or duplicate metainfo version");
            }
            meta_version_ = value;
        }
        else if (
            pathIs(CodepageKey) || //
            pathIs(DurationKey) || //
            pathIs(EncodedRateKey) || //
            pathIs(HeightKey) || //
            pathIs(InfoKey, EntropyKey) || //
            pathIs(InfoKey, UniqueKey) || //
            pathIs(ProfilesKey, HeightKey) || //
            pathIs(ProfilesKey, WidthKey) || //
            pathIs(UidKey) || //
            pathIs(WidthKey) || //
            pathStartsWith(AzureusPropertiesKey) || //
            pathStartsWith(InfoKey, FileDurationKey) || //
            pathStartsWith(InfoKey, FileMediaKey) || //
            pathStartsWith(InfoKey, ProfilesKey) || //
            pathStartsWith(LibtorrentResumeKey) || //
            pathStartsWith(NodesKey))
        {
            // unused by Transmission
        }
        else
        {
            unhandled = true;
        }

        if (unhandled)
        {
            tr_logAddWarn(fmt::format("unexpected: path '{}', int '{}'", path(), value));
        }

        return true;
    }

    bool String(std::string_view value, Context const& context) override
    {
        auto const curdepth = depth();
        auto const current_key = currentKey();
        auto unhandled = false;

        if (state_ == State::FilesIgnored)
        {
            // no-op
        }
        else if (state_ == State::FileTree)
        {
            if (file_properties_depth_ == 0U)
            {
                return invalid(context, "expected a file tree entry");
            }
            if (depth() == file_properties_depth_ && current_key == PiecesRootKey)
            {
                auto const digest = parse_digest(value);
                if (!digest || v2_file_root_)
                {
                    return invalid(context, "invalid pieces root");
                }
                v2_file_root_ = digest;
            }
            if (depth() == file_properties_depth_ && current_key == AttrKey && value.find('l') != value.npos)
            {
                return invalid(context, "BitTorrent v2 symbolic links are unsupported");
            }
        }
        else if (state_ == State::PieceLayers)
        {
            auto const digest = parse_digest(current_key.value_or(std::string_view{}));
            if (!digest || !v2_layers_.try_emplace(*digest, value).second)
            {
                return invalid(context, "invalid or duplicate piece layer key");
            }
        }
        else if (state_ == State::Files)
        {
            if (curdepth > 1 && (key(curdepth - 1) == PathKey || key(curdepth - 1) == PathUtf8Key))
            {
                if (!std::empty(file_subpath_))
                {
                    file_subpath_ += '/';
                }
                // BEP-3 says strings are UTF-8, so mask non-conformant path strings
                tr_torrent_files::sanitize_subpath(tr_strv_to_utf8_string(value), file_subpath_);
            }
            else if (current_key == AttrKey)
            {
                file_is_padding_ = value.find('p') != value.npos;
            }
            else if (
                pathIs(InfoKey, FilesKey, ArrayKey, Crc32Key) || //
                pathIs(InfoKey, FilesKey, ArrayKey, Ed2kKey) || //
                pathIs(InfoKey, FilesKey, ArrayKey, FilehashKey) || //
                pathIs(InfoKey, FilesKey, ArrayKey, Md5Key) || //
                pathIs(InfoKey, FilesKey, ArrayKey, Md5sumKey) || //
                pathIs(InfoKey, FilesKey, ArrayKey, MtimeKey) || // (why a string?)
                pathIs(InfoKey, FilesKey, ArrayKey, Sha1Key))
            {
                // unused by Transmission
            }
            else
            {
                unhandled = true;
            }
        }
        else if (pathIs(CommentKey) || pathIs(CommentUtf8Key))
        {
            tm_.comment_ = tr_strv_to_utf8_string(value);
        }
        else if (pathIs(CreatedByKey) || pathIs(CreatedByUtf8Key))
        {
            tm_.creator_ = tr_strv_to_utf8_string(value);
        }
        else if (
            pathIs(SourceKey) || pathIs(InfoKey, SourceKey) || //
            pathIs(PublisherKey) || pathIs(InfoKey, PublisherKey) || //
            pathIs(PublisherUtf8Key) || pathIs(InfoKey, PublisherUtf8Key))
        {
            // “publisher” is rare, but used by BitComet and appears
            // to have the same use as the 'source' key
            // http://wiki.bitcomet.com/inside_bitcomet

            tm_.source_ = tr_strv_to_utf8_string(value);
        }
        else if (pathIs(AnnounceKey))
        {
            tm_.announce_list().add(value, tier_);
        }
        else if (pathIs(EncodingKey))
        {
            encoding_ = tr_strv_strip(value);
        }
        else if (pathIs(UrlListKey))
        {
            tm_.add_webseed(value);
        }
        else if (pathIs(InfoKey, NameKey) || pathIs(InfoKey, NameUtf8Key))
        {
            tm_.set_name(value);
        }
        else if (pathIs(InfoKey, PiecesKey))
        {
            if (tm_.has_v1_metadata())
            {
                context.error.set(EINVAL, "invalid duplicate 'pieces'");
                return false;
            }

            static auto constexpr Sha1Len = std::tuple_size_v<tr_sha1_digest_t>;
            auto const len = std::size(value);
            if (len % Sha1Len != 0U)
            {
                context.error.set(EINVAL, fmt::format("invalid 'pieces' size: {}", len));
                return false;
            }

            tm_.pieces_.resize(len / Sha1Len);
            std::copy_n(std::data(value), len, reinterpret_cast<char*>(std::data(tm_.pieces_)));
        }
        else if (pathStartsWith(AnnounceListKey))
        {
            tm_.announce_list().add(value, tier_);
        }
        else if (curdepth == 2 && (pathStartsWith(HttpSeedsKey) || pathStartsWith(UrlListKey)))
        {
            tm_.add_webseed(value);
        }
        else if (pathIs(MagnetInfoKey, DisplayNameKey) && std::empty(tm_.name()))
        {
            // compatibility with Transmission <= 3.0
            tm_.set_name(value);
        }
        else if (pathIs(MagnetInfoKey, InfoHashKey))
        {
            // compatibility with Transmission <= 3.0
            if (value.length() == sizeof(tr_sha1_digest_t))
            {
                std::copy_n(std::data(value), sizeof(tr_sha1_digest_t), reinterpret_cast<char*>(std::data(tm_.info_hash_)));
                tm_.info_hash_str_ = tr_sha1_to_string(tm_.info_hash_);
                tm_.has_magnet_info_hash_ = true;
            }
        }
        else if (
            pathIs(ChecksumKey) || //
            pathIs(ErrCallbackKey) || //
            pathIs(InfoKey, AttrKey) || //
            pathIs(InfoKey, CrossSeedEntryKey) || //
            pathIs(InfoKey, Ed2kKey) || //
            pathIs(InfoKey, EntropyKey) || //
            pathIs(InfoKey, Md5sumKey) || //
            pathIs(InfoKey, PublisherUrlKey) || //
            pathIs(InfoKey, PublisherUrlUtf8Key) || //
            pathIs(InfoKey, Sha1Key) || //
            pathIs(InfoKey, UniqueKey) || //
            pathIs(InfoKey, XCrossSeedKey) || //
            pathIs(LocaleKey) || //
            pathIs(LogCallbackKey) || //
            pathIs(PublisherUrlKey) || //
            pathIs(PublisherUrlUtf8Key) || //
            pathIs(TitleKey) || //
            pathIs(UidKey) || //
            pathStartsWith(AzureusPrivatePropertiesKey) || //
            pathStartsWith(AzureusPropertiesKey) || //
            pathStartsWith(InfoKey, CollectionsKey) || //
            pathStartsWith(InfoKey, FileDurationKey) || //
            pathStartsWith(InfoKey, ProfilesKey) || //
            pathStartsWith(LibtorrentResumeKey) || //
            pathStartsWith(MagnetInfoKey) || //
            pathStartsWith(NodesKey))
        {
            // unused by Transmission
        }
        else
        {
            unhandled = true;
        }

        if (unhandled)
        {
            tr_logAddWarn(fmt::format("unexpected: path '{}', str '{}'", path(), value));
        }

        return true;
    }

private:
    static bool invalid(Context const& context, std::string_view message)
    {
        context.error.set(EINVAL, message);
        return false;
    }

    [[nodiscard]] static std::optional<tr_sha256_digest_t> parse_digest(std::string_view bytes)
    {
        auto digest = tr_sha256_digest_t{};
        if (bytes.size() != digest.size())
        {
            return {};
        }
        std::memcpy(digest.data(), bytes.data(), bytes.size());
        return digest;
    }

    bool add_v2_file(Context const& context)
    {
        if (!v2_file_size_ || (*v2_file_size_ != 0U) != v2_file_root_.has_value())
        {
            return invalid(context, "file tree entry has an invalid length or pieces root");
        }

        auto file_path = tr_pathbuf{};
        for (size_t i = 3U; i < depth(); ++i)
        {
            auto component = tr_strv_to_utf8_string(key(i).value_or(std::string_view{}));
            std::ranges::replace(component, '/', '_');
            std::ranges::replace(component, '\\', '_');
            auto sanitized = tr_torrent_files::sanitize_subpath(component);
            if (sanitized.empty())
            {
                return invalid(context, "invalid BitTorrent v2 file path");
            }
            if (!file_path.empty())
            {
                file_path += '/';
            }
            file_path += sanitized;
        }
        v2_files_.push_back({ std::string{ file_path.sv() }, *v2_file_size_, v2_file_root_ });
        return true;
    }

    bool finish_v2(Context const& context)
    {
        auto constexpr BlockSize = tr_block_info::BlockSize;
        auto const hybrid = tm_.has_v1_metadata();
        // BEP 9 transfers only the info dictionary. A hybrid can use the v1
        // hashes while retrieving or reconstructing its v2 piece layers.
        auto const fetch_hashes = !has_piece_layers_ && (hybrid || source_ == tr_torrent_metainfo::Source::MagnetInfo);
        if (v2_files_.empty() || (!has_piece_layers_ && !fetch_hashes) || piece_size_ < BlockSize ||
            !std::has_single_bit(piece_size_))
        {
            return invalid(context, "invalid BitTorrent v2 file tree, piece length, or piece layers");
        }

        auto file_paths = std::set<std::string_view>{};
        auto used_layers = std::set<tr_sha256_digest_t>{};
        auto root_sizes = std::map<tr_sha256_digest_t, uint64_t>{};
        auto file_sizes = std::vector<uint64_t>{};
        std::ranges::transform(v2_files_, std::back_inserter(file_sizes), &V2File::size);
        if ((!hybrid && (tm_.file_count() != 0U || length_ != 0)) ||
            !tm_.block_info_.init_file_aligned(file_sizes, piece_size_) || (hybrid && tm_.piece_count() != tm_.pieces_.size()))
        {
            return invalid(context, "invalid BitTorrent v2 file layout");
        }
        if (fetch_hashes)
        {
            // In a hybrid, the SHA-1 piece list bounds the number of hashes.
            if (!hybrid && tm_.piece_count() > (8U * 1024U * 1024U) / sizeof(tr_sha256_digest_t))
            {
                return invalid(context, "BitTorrent v2 magnet piece layers are too large");
            }
            tm_.missing_pieces_v2_.resize(tm_.piece_count());
        }

        auto const leaves_per_piece = piece_size_ / BlockSize;
        auto const layer_padding = tr::bep52::padding_hash(leaves_per_piece);
        for (auto const& file : v2_files_)
        {
            if (!file_paths.insert(file.path).second)
            {
                return invalid(context, "duplicate BitTorrent v2 file path");
            }
            if (file.size == 0U)
            {
                continue;
            }

            auto const [root_size, inserted] = root_sizes.try_emplace(*file.root, file.size);
            if (!inserted && root_size->second != file.size)
            {
                return invalid(context, "BitTorrent v2 files with the same root differ in size");
            }
            auto const count = 1U + (file.size - 1U) / piece_size_;
            tm_.files_v2_.push_back(
                { *file.root,
                  static_cast<tr_piece_index_t>(tm_.pieces_v2_.size()),
                  static_cast<tr_piece_index_t>(count),
                  file.size });

            if (file.size <= piece_size_)
            {
                auto const blocks = 1U + static_cast<uint32_t>((file.size - 1U) / BlockSize);
                tm_.pieces_v2_.push_back(*file.root);
                tm_.piece_widths_v2_.push_back(std::bit_ceil(blocks));
                continue;
            }

            if (fetch_hashes)
            {
                auto const first = tm_.pieces_v2_.size();
                std::fill_n(tm_.missing_pieces_v2_.begin() + first, count, true);
                tm_.pieces_v2_.resize(first + count);
                tm_.piece_widths_v2_.insert(tm_.piece_widths_v2_.end(), count, leaves_per_piece);
                continue;
            }
            auto const layer = v2_layers_.find(*file.root);
            if (layer == v2_layers_.end() || layer->second.size() % sizeof(tr_sha256_digest_t) != 0U ||
                layer->second.size() / sizeof(tr_sha256_digest_t) != count)
            {
                return invalid(context, "missing or invalid BitTorrent v2 piece layer");
            }

            auto hashes = std::vector<tr_sha256_digest_t>(static_cast<size_t>(count));
            std::memcpy(hashes.data(), layer->second.data(), layer->second.size());
            if (tr::bep52::root(hashes, std::bit_ceil(hashes.size()), layer_padding) != *file.root)
            {
                return invalid(context, "BitTorrent v2 piece layer does not match its pieces root");
            }
            used_layers.insert(*file.root);
            tm_.pieces_v2_.insert(tm_.pieces_v2_.end(), hashes.begin(), hashes.end());
            tm_.piece_widths_v2_.insert(tm_.piece_widths_v2_.end(), hashes.size(), leaves_per_piece);
        }
        for (auto const path : file_paths)
        {
            auto const prefix = std::string{ path } + '/';
            auto const next = file_paths.lower_bound(prefix);
            if (next != file_paths.end() && next->starts_with(prefix))
            {
                return invalid(context, "BitTorrent v2 file path conflicts with a directory");
            }
        }
        if (used_layers.size() != v2_layers_.size())
        {
            return invalid(context, "BitTorrent v2 piece layer has no matching file");
        }
        if (std::ranges::none_of(tm_.missing_pieces_v2_, std::identity{}))
        {
            tm_.missing_pieces_v2_.clear();
        }

        if (tm_.piece_count() != tm_.pieces_v2_.size())
        {
            return invalid(context, "invalid BitTorrent v2 file layout");
        }
        if (hybrid)
        {
            return finish_hybrid(context);
        }
        for (auto const& file : v2_files_)
        {
            tm_.files_.add(file.path, file.size);
        }
        if (auto const name = tr_torrent_files::sanitize_subpath(tm_.name_);
            !name.empty() && (v2_files_.size() != 1U || v2_files_.front().path.find('/') != std::string::npos))
        {
            tm_.files_.insert_subpath_prefix(name);
        }
        return true;
    }

    bool finish_hybrid(Context const& context)
    {
        auto const inconsistent = [&]
        {
            return invalid(context, "BitTorrent hybrid file layouts differ");
        };
        auto const root = tr_torrent_files::sanitize_subpath(tm_.name_);
        auto payload = tr_torrent_files{};
        auto real_file = v2_files_.begin();
        auto v1_offset = uint64_t{};
        auto aligned_offset = uint64_t{};
        for (tr_file_index_t index = 0; index < tm_.file_count(); ++index)
        {
            auto const size = tm_.file_size(index);
            if (size > std::numeric_limits<uint64_t>::max() - v1_offset)
            {
                return inconsistent();
            }
            if (index < v1_padding_files_.size() && v1_padding_files_[index])
            {
                if (v1_offset == 0U || v1_offset + size > aligned_offset)
                {
                    return inconsistent();
                }
                v1_offset += size;
                continue;
            }

            if (real_file == v2_files_.end() || real_file->size != size)
            {
                return inconsistent();
            }
            auto const path = length_ > 0 || root.empty() ? real_file->path : fmt::format("{}/{}", root, real_file->path);
            if (tm_.file_subpath(index) != path || (size != 0U && v1_offset != aligned_offset))
            {
                return inconsistent();
            }
            payload.add(path, size);
            tm_.v1_file_indices_.push_back(index);
            ++real_file;
            v1_offset += size;
            if (size != 0U)
            {
                aligned_offset = v1_offset + (piece_size_ - v1_offset % piece_size_) % piece_size_;
            }
        }
        if (real_file != v2_files_.end() || v1_offset == 0U || tm_.piece_count() != tm_.pieces_.size() ||
            1U + (v1_offset - 1U) / piece_size_ != tm_.piece_count())
        {
            return inconsistent();
        }
        tm_.last_v1_piece_size_ = 1U + static_cast<uint32_t>((v1_offset - 1U) % piece_size_);
        tm_.files_ = std::move(payload);
        return true;
    }

    [[nodiscard]] bool addFile(Context const& context)
    {
        bool ok = true;

        if (std::empty(file_subpath_))
        {
            context.error.set(EINVAL, fmt::format("invalid path [{:s}]", file_subpath_));
            ok = false;
        }
        else
        {
            tm_.files_.add(file_subpath_, file_length_);
            v1_padding_files_.push_back(file_is_padding_);
        }

        file_length_ = 0;
        file_is_padding_ = false;
        // NB: let caller decide how to clear file_tree_.
        // if we're in "files" mode we clear it; if in "file tree" we pop it
        return ok;
    }

    bool finishInfoDict(Context const& context)
    {
        if (std::empty(info_dict_begin_))
        {
            context.error.set(EINVAL, "no info_dict found");
            return false;
        }

        tm_.is_v2_ = meta_version_ == 2;
        if (!tm_.has_v1_metadata() && !tm_.is_v2_)
        {
            context.error.set(EINVAL, "missing v1 metadata");
            return false;
        }

        auto sorted_paths = std::vector<std::pair<std::string_view, uint64_t>>{};
        sorted_paths.reserve(tm_.file_count());
        for (tr_file_index_t index = 0; index < tm_.file_count(); ++index)
        {
            if (!tm_.is_v2_ || index >= v1_padding_files_.size() || !v1_padding_files_[index])
            {
                sorted_paths.emplace_back(tm_.file_subpath(index), tm_.file_size(index));
            }
        }
        std::ranges::sort(sorted_paths);
        if (auto dupe = std::ranges::adjacent_find(
                sorted_paths,
                [](auto const& p1, auto const& p2) { return p1.first == p2.first; });
            dupe != sorted_paths.end())
        {
            context.error.set(EINVAL, fmt::format("duplicate path [{:s}]", dupe->first));
            return false;
        }

        auto root = tr_pathbuf{};
        tr_torrent_files::sanitize_subpath(tm_.name_, root);
        if (!std::empty(root))
        {
            tm_.files_.insert_subpath_prefix(root);
        }

        TR_ASSERT(info_dict_begin_[0] == 'd');
        TR_ASSERT(context.raw().back() == 'e');
        char const* const begin = &info_dict_begin_.front();
        char const* const end = &context.raw().back() + 1;
        auto const info_dict_benc = std::string_view{ begin, size_t(end - begin) };
        auto const hash2 = tr_sha256::digest(info_dict_benc);

        if (tm_.has_v1_metadata())
        {
            tm_.info_hash_ = tr_sha1::digest(info_dict_benc);
        }
        else
        {
            tm_.uses_v2_hash_ = true;
            std::copy_n(hash2.begin(), tm_.info_hash_.size(), tm_.info_hash_.begin());
        }
        tm_.info_hash_str_ = tr_sha1_to_string(tm_.info_hash_);
        tm_.info_hash2_ = hash2;
        tm_.info_hash2_str_ = tr_sha256_to_string(tm_.info_hash2_);
        tm_.info_dict_size_ = std::size(info_dict_benc);
        return true;
    }

    bool finish(Context const& context)
    {
        // bittorrent 1.0 spec
        // https://www.bittorrent.org/beps/bep_0003.html
        //
        // "There is also a key 'length' or a key 'files', but not both or neither.
        // If 'length' is present then the download represents a single file,
        // otherwise it represents a set of files which go in a directory structure.
        // In the single file case, 'length' maps to the length of the file in bytes."
        if (tm_.file_count() == 0 && length_ != 0 && !std::empty(tm_.name_) && (!tm_.is_v2_ || tm_.has_v1_metadata()))
        {
            tm_.files_.add(tr_torrent_files::sanitize_subpath(tm_.name_), length_);
        }

        if (tm_.is_v2_)
        {
            return finish_v2(context);
        }

        if (auto const has_metainfo = tm_.info_dict_size() != 0U; has_metainfo)
        {
            // do some sanity checks to make sure the torrent looks sane
            if (tm_.file_count() == 0)
            {
                if (!context.error)
                {
                    context.error.set(EINVAL, "no files found");
                }
                return false;
            }

            if (piece_size_ == 0U)
            {
                if (!context.error)
                {
                    context.error.set(EINVAL, fmt::format("invalid 'piece length': {}", piece_size_));
                }
                return false;
            }

            tm_.block_info_ = tr_block_info{ tm_.files_.total_size(), piece_size_ };
            if (tm_.block_info_.piece_count() != std::size(tm_.pieces_))
            {
                if (!context.error)
                {
                    context.error.set(
                        EINVAL,
                        fmt::format(
                            "'pieces' and torrent size mismatch: {}, {}",
                            tm_.block_info_.piece_count(),
                            std::size(tm_.pieces_)));
                }
                return false;
            }

            return true;
        }

        // no metainfo; might be a Transmission 3.00-style magnet file
        auto const ok = tm_.has_magnet_info_hash_;
        return ok;
    }

    static constexpr std::string_view AcodecKey = "acodec"sv;
    static constexpr std::string_view AnnounceKey = "announce"sv;
    static constexpr std::string_view AnnounceListKey = "announce-list"sv;
    static constexpr std::string_view AttrKey = "attr"sv;
    static constexpr std::string_view AzureusPrivatePropertiesKey = "azureus_private_properties"sv;
    static constexpr std::string_view AzureusPropertiesKey = "azureus_properties"sv;
    static constexpr std::string_view ChecksumKey = "checksum"sv;
    static constexpr std::string_view CodepageKey = "codepage"sv;
    static constexpr std::string_view CollectionsKey = "collections"sv;
    static constexpr std::string_view CommentKey = "comment"sv;
    static constexpr std::string_view CommentUtf8Key = "comment.utf-8"sv;
    static constexpr std::string_view Crc32Key = "crc32"sv;
    static constexpr std::string_view CreatedByKey = "created by"sv;
    static constexpr std::string_view CreatedByUtf8Key = "created by.utf-8"sv;
    static constexpr std::string_view CreationDateKey = "creation date"sv;
    static constexpr std::string_view CrossSeedEntryKey = "cross_seed_entry"sv;
    static constexpr std::string_view DisplayNameKey = "display-name"sv;
    static constexpr std::string_view DurationKey = "duration"sv;
    static constexpr std::string_view Ed2kKey = "ed2k"sv;
    static constexpr std::string_view EncodedRateKey = "encoded rate"sv;
    static constexpr std::string_view EncodingKey = "encoding"sv;
    static constexpr std::string_view EntropyKey = "entropy"sv;
    static constexpr std::string_view ErrCallbackKey = "err_callback"sv;
    static constexpr std::string_view FileDurationKey = "file-duration"sv;
    static constexpr std::string_view FileMediaKey = "file-media"sv;
    static constexpr std::string_view FileTreeKey = "file tree"sv;
    static constexpr std::string_view FilehashKey = "filehash"sv;
    static constexpr std::string_view FilesKey = "files"sv;
    static constexpr std::string_view HeightKey = "height"sv;
    static constexpr std::string_view HttpSeedsKey = "httpseeds"sv;
    static constexpr std::string_view InfoKey = "info"sv;
    static constexpr std::string_view InfoHashKey = "info_hash"sv;
    static constexpr std::string_view LengthKey = "length"sv;
    static constexpr std::string_view LibtorrentResumeKey = "libtorrent_resume"sv;
    static constexpr std::string_view LocaleKey = "locale"sv;
    static constexpr std::string_view LogCallbackKey = "log_callback"sv;
    static constexpr std::string_view MagnetInfoKey = "magnet-info"sv;
    static constexpr std::string_view Md5Key = "md5"sv;
    static constexpr std::string_view Md5sumKey = "md5sum"sv;
    static constexpr std::string_view MetaVersionKey = "meta version"sv;
    static constexpr std::string_view MtimeKey = "mtime"sv;
    static constexpr std::string_view NameKey = "name"sv;
    static constexpr std::string_view NameUtf8Key = "name.utf-8"sv;
    static constexpr std::string_view NodesKey = "nodes"sv;
    static constexpr std::string_view PathKey = "path"sv;
    static constexpr std::string_view PathUtf8Key = "path.utf-8"sv;
    static constexpr std::string_view PieceLayersKey = "piece layers"sv;
    static constexpr std::string_view PieceLengthKey = "piece length"sv;
    static constexpr std::string_view PiecesKey = "pieces"sv;
    static constexpr std::string_view PiecesRootKey = "pieces root"sv;
    static constexpr std::string_view PrivateKey = "private"sv;
    static constexpr std::string_view ProfilesKey = "profiles"sv;
    static constexpr std::string_view PublisherKey = "publisher"sv;
    static constexpr std::string_view PublisherUtf8Key = "publisher.utf-8"sv;
    static constexpr std::string_view PublisherUrlKey = "publisher-url"sv;
    static constexpr std::string_view PublisherUrlUtf8Key = "publisher-url.utf-8"sv;
    static constexpr std::string_view Sha1Key = "sha1"sv;
    static constexpr std::string_view SourceKey = "source"sv;
    static constexpr std::string_view TitleKey = "title"sv;
    static constexpr std::string_view UidKey = "uid"sv;
    static constexpr std::string_view UniqueKey = "unique"sv;
    static constexpr std::string_view UrlListKey = "url-list"sv;
    static constexpr std::string_view VcodecKey = "vcodec"sv;
    static constexpr std::string_view WidthKey = "width"sv;
    static constexpr std::string_view XCrossSeedKey = "x_cross_seed"sv;
};

bool tr_torrent_metainfo::parse_benc(std::string_view benc, tr_error* error, Source source)
{
    // Reset the object to avoid accidentally failing checks
    // because of the old data
    *this = tr_torrent_metainfo{};

    auto stack = tr::benc::ParserStack<MaxBencDepth>{};
    auto handler = MetainfoHandler{ *this, source };

    auto local_error = tr_error{};
    if (error == nullptr)
    {
        error = &local_error;
    }

    auto const ok = tr::benc::parse(benc, stack, handler, nullptr, error);

    if (*error)
    {
        tr_logAddError(fmt::format("{} ({})", error->message(), error->code()));
    }

    if (!ok)
    {
        return false;
    }

    if (std::empty(name_))
    {
        // TODO from first file
    }

    return true;
}

std::optional<tr_torrent_metainfo::V2File> tr_torrent_metainfo::v2_file(tr_sha256_digest_t const& root) const
{
    auto const file = std::ranges::find(files_v2_, root, &V2File::root);
    return file != files_v2_.end() ? std::optional{ *file } : std::nullopt;
}

std::span<tr_sha256_digest_t const> tr_torrent_metainfo::v2_piece_layer(V2File const& file) const
{
    return std::span{ pieces_v2_ }.subspan(file.first_piece, file.piece_count);
}

std::optional<tr::bep52::HashRequest> tr_torrent_metainfo::next_v2_hash_request() const
{
    if (missing_pieces_v2_.empty())
    {
        return {};
    }

    auto const missing = std::ranges::find(missing_pieces_v2_, true);
    if (missing == missing_pieces_v2_.end())
    {
        return {};
    }
    auto const piece = static_cast<tr_piece_index_t>(missing - missing_pieces_v2_.begin());
    auto const file = std::prev(std::ranges::upper_bound(files_v2_, piece, {}, &V2File::first_piece));
    auto const window = tr::bep52::MaxHashesPerRequest;
    auto const index = (piece - file->first_piece) / window * window;
    auto const length = std::clamp(std::bit_ceil(file->piece_count - index), 2U, window);
    return tr::bep52::HashRequest{
        file->root,
        static_cast<uint32_t>(std::countr_zero(piece_size() / tr_block_info::BlockSize)),
        index,
        length,
        static_cast<uint32_t>(std::bit_width(file->piece_count - 1U) - 1U),
    };
}

bool tr_torrent_metainfo::accept_v2_hashes(tr::bep52::HashRequest const& request, std::span<tr_sha256_digest_t const> hashes)
{
    auto const file = v2_file(request.root);
    if (missing_pieces_v2_.empty() || !file || file->piece_count < 2U ||
        request.base != static_cast<uint32_t>(std::countr_zero(piece_size() / tr_block_info::BlockSize)) ||
        request.length < 2U || !std::has_single_bit(request.length) || request.length > tr::bep52::MaxHashesPerRequest ||
        request.index >= file->piece_count || request.index % request.length != 0U ||
        uint64_t{ request.index } + request.length > std::bit_ceil(file->piece_count))
    {
        return false;
    }

    auto const levels = std::bit_width(file->piece_count - 1U);
    auto const group_levels = static_cast<uint32_t>(std::countr_zero(request.length));
    if (request.proof_layers != levels - 1U || hashes.size() != request.length + levels - group_levels)
    {
        return false;
    }
    auto current = tr::bep52::root(hashes.first(request.length), request.length);
    auto index = request.index / request.length;
    for (auto const& uncle : hashes.subspan(request.length))
    {
        current = (index & 1U) != 0U ? tr_sha256::digest(uncle, current) : tr_sha256::digest(current, uncle);
        index /= 2U;
    }
    if (current != file->root)
    {
        return false;
    }

    auto const count = std::min(file->piece_count - request.index, request.length);
    store_v2_hashes(request.root, request.index, hashes.first(count));
    return true;
}

bool tr_torrent_metainfo::v2_piece_layer_matches(tr_piece_index_t first, std::span<tr_sha256_digest_t const> hashes) const
{
    auto const file = std::ranges::lower_bound(files_v2_, first, {}, &V2File::first_piece);
    auto const pad = tr::bep52::padding_hash(piece_size() / tr_block_info::BlockSize);
    return file != files_v2_.end() && file->first_piece == first && file->piece_count > 1U &&
        file->piece_count == hashes.size() && tr::bep52::root(hashes, std::bit_ceil(hashes.size()), pad) == file->root;
}

void tr_torrent_metainfo::add_verified_v2_piece_layer(tr_piece_index_t first, std::span<tr_sha256_digest_t const> hashes)
{
    if (needs_v2_hashes())
    {
        auto const file = std::ranges::lower_bound(files_v2_, first, {}, &V2File::first_piece);
        TR_ASSERT(file != files_v2_.end() && file->first_piece == first && file->piece_count == hashes.size());
        store_v2_hashes(file->root, 0U, hashes);
    }
}

void tr_torrent_metainfo::store_v2_hashes(
    tr_sha256_digest_t const& root,
    uint32_t index,
    std::span<tr_sha256_digest_t const> hashes)
{
    for (auto const& match : files_v2_)
    {
        if (match.root == root)
        {
            auto const first = match.first_piece + index;
            std::ranges::copy(hashes, pieces_v2_.begin() + first);
            std::fill_n(missing_pieces_v2_.begin() + first, hashes.size(), false);
        }
    }
    if (std::ranges::none_of(missing_pieces_v2_, std::identity{}))
    {
        missing_pieces_v2_.clear();
    }
}

void tr_torrent_metainfo::append_bencoded_piece_layers(std::string& benc) const
{
    TR_ASSERT(!needs_v2_hashes());
    auto layers = tr::bep52::PieceLayers{};
    for (auto const& file : files_v2_)
    {
        if (file.piece_count > 1U)
        {
            layers.try_emplace(file.root, v2_piece_layer(file));
        }
    }
    tr::bep52::append_piece_layers(benc, layers);
}

bool tr_torrent_metainfo::save_v2_piece_layers(std::string_view filename, tr_torrent_metainfo&& verified, tr_error* error)
{
    TR_ASSERT(is_hybrid() && needs_v2_hashes() && !verified.needs_v2_hashes());
    auto original = std::vector<char>{};
    auto stored = tr_torrent_metainfo{};
    if (!stored.parse_torrent_file(filename, &original, error))
    {
        return false;
    }
    if (!stored.is_hybrid() || stored.info_hash2() != info_hash2())
    {
        if (error != nullptr)
        {
            error->set(EINVAL, "Torrent file no longer matches the loaded hybrid metainfo");
        }
        return false;
    }
    if (stored.needs_v2_hashes())
    {
        auto layers = std::string{};
        verified.append_bencoded_piece_layers(layers);
        auto benc = std::string{ original.data(), original.size() };
        auto const offset = stored.piece_layers_offset_ != 0U ? stored.piece_layers_offset_ : benc.size() - 1U;
        benc.insert(offset, layers);
        if (!tr_file_save(filename, benc, error))
        {
            return false;
        }
        if (offset < stored.info_dict_offset_)
        {
            stored.info_dict_offset_ += layers.size();
        }
    }
    info_dict_offset_ = stored.info_dict_offset_;
    pieces_v2_ = std::move(verified.pieces_v2_);
    missing_pieces_v2_.clear();
    return true;
}

namespace
{
// Keep top-level values byte-for-byte so editing trackers preserves both the
// info hash and the binary dictionary keys used by v2 piece layers.
struct MetainfoEditHandler : tr::benc::BasicHandler<MaxBencDepth>
{
    bool StartDict(Context const& context) override
    {
        if (depth() == 1U)
        {
            value_begin = context.raw().data();
        }
        return BasicHandler::StartDict(context);
    }
    bool StartArray(Context const& context) override
    {
        return StartDict(context);
    }
    bool EndDict(Context const& context) override
    {
        BasicHandler::EndDict(context);
        return depth() != 1U || add(std::string_view{ value_begin, context.raw().data() + 1 });
    }
    bool EndArray(Context const& context) override
    {
        return EndDict(context);
    }
    bool String(std::string_view /*value*/, Context const& context) override
    {
        return depth() != 1U || add(context.raw());
    }
    bool Int64(int64_t /*value*/, Context const& context) override
    {
        return depth() != 1U || add(context.raw());
    }
    bool add(std::string_view encoded)
    {
        return fields.try_emplace(currentKey().value_or(std::string_view{}), encoded).second;
    }

    char const* value_begin = nullptr;
    std::map<std::string_view, std::string_view> fields;
};
} // namespace

std::optional<bool> tr_torrent_metainfo::edit_file(
    std::string_view torrent_file,
    std::span<tr_quark const> keys,
    std::function<bool(tr_variant::Map&)> const& edit,
    tr_error* error,
    uint64_t* info_dict_offset)
{
    auto original = std::vector<char>{};
    if (!tr_file_read(torrent_file, original, error))
    {
        return {};
    }
    auto handler = MetainfoEditHandler{};
    auto stack = tr::benc::ParserStack<MaxBencDepth>{};
    auto const source = std::string_view{ original.data(), original.size() };
    if (!source.starts_with('d') || !tr::benc::parse(source, stack, handler, nullptr, error))
    {
        if (error != nullptr && !*error)
        {
            error->set(EINVAL, "Invalid torrent dictionary"sv);
        }
        return {};
    }

    auto& fields = handler.fields;
    auto values = tr_variant::Map{};
    auto serde = tr_variant_serde::benc();
    for (auto const key : keys)
    {
        if (auto const it = fields.find(tr_quark_get_string_view(key)); it != fields.end())
        {
            auto value = serde.parse(it->second);
            if (!value)
            {
                if (error != nullptr)
                {
                    *error = std::move(serde.error_);
                }
                return {};
            }
            values.try_emplace(key, std::move(*value));
            fields.erase(it);
        }
    }
    if (!edit(values))
    {
        return false;
    }

    auto encoded = std::vector<std::string>{};
    encoded.reserve(values.size());
    for (auto const& [key, value] : values)
    {
        encoded.emplace_back(serde.to_string(value));
        fields.emplace(tr_quark_get_string_view(key), encoded.back());
    }

    auto contents = std::string{ "d" };
    contents.reserve(original.size());
    auto offset = size_t{};
    for (auto const& [key, value] : fields)
    {
        fmt::format_to(std::back_inserter(contents), "{}:{}", key.size(), key);
        if (key == "info"sv)
        {
            offset = contents.size();
        }
        contents += value;
    }
    contents += 'e';
    if (!tr_file_save(torrent_file, contents, error))
    {
        return {};
    }
    if (info_dict_offset != nullptr)
    {
        *info_dict_offset = offset;
    }
    return true;
}

bool tr_torrent_metainfo::parse_torrent_file(std::string_view filename, std::vector<char>* contents, tr_error* error)
{
    auto local_contents = std::vector<char>{};

    if (contents == nullptr)
    {
        contents = &local_contents;
    }

    return tr_file_read(filename, *contents, error) && parse_benc({ std::data(*contents), std::size(*contents) }, error);
}

std::string tr_torrent_metainfo::make_filename(
    std::string_view dirname,
    std::string_view name,
    std::string_view info_hash_string,
    BasenameFormat format,
    std::string_view suffix)
{
    // `[${dirname}/]${name}.${info_hash}${suffix}`
    // `[${dirname}/]${info_hash}${suffix}`
    auto filename = std::empty(dirname) ? tr_pathbuf{} : tr_pathbuf{ dirname, '/' };
    if (format == BasenameFormat::Hash)
    {
        filename.append(info_hash_string);
    }
    else
    {
        // 3.00 named these with the name's path separators replaced by '_'
        auto basename = std::string{ name };
        std::ranges::replace(basename, '/', '_');
#ifdef _WIN32
        std::ranges::replace(basename, '\\', '_');
#endif
        filename.append(basename, '.', info_hash_string.substr(0, 16));
    }
    filename.append(suffix);
    return std::string{ filename.sv() };
}

bool tr_torrent_metainfo::migrate_file(
    std::string_view dirname,
    std::string_view name,
    std::string_view info_hash_string,
    std::string_view suffix)
{
    auto const old_filename = make_filename(dirname, name, info_hash_string, BasenameFormat::NameAndPartialHash, suffix);
    if (!tr_sys_path_exists(old_filename))
    {
        return false;
    }

    auto const new_filename = make_filename(dirname, name, info_hash_string, BasenameFormat::Hash, suffix);
    if (tr_sys_path_exists(new_filename))
    {
        tr_sys_path_remove(old_filename);
        return false;
    }

    auto const renamed = tr_sys_path_rename(old_filename, new_filename);
    if (!renamed)
    {
        tr_logAddError(
            fmt::format(
                fmt::runtime(_("Migrated torrent file from '{old_path}' to '{path}'")),
                fmt::arg("old_path", old_filename),
                fmt::arg("path", new_filename)),
            name);
        return true;
    }

    return renamed;
}

void tr_torrent_metainfo::remove_file(
    std::string_view dirname,
    std::string_view name,
    std::string_view info_hash_string,
    std::string_view suffix)
{
    auto filename = make_filename(dirname, name, info_hash_string, BasenameFormat::NameAndPartialHash, suffix);
    tr_sys_path_remove(filename, nullptr);

    filename = make_filename(dirname, name, info_hash_string, BasenameFormat::Hash, suffix);
    tr_sys_path_remove(filename, nullptr);
}
