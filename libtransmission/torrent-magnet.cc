// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <cerrno> // EINVAL
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility> // std::move

#include <fmt/format.h>

#include "libtransmission/transmission.h"

#include "libtransmission/crypto-utils.h" // for tr_sha1()
#include "libtransmission/error.h"
#include "libtransmission/file-utils.h"
#include "libtransmission/file.h"
#include "libtransmission/quark.h"
#include "libtransmission/torrent-magnet.h"
#include "libtransmission/torrent-metainfo.h"
#include "libtransmission/torrent.h"
#include "libtransmission/tr-assert.h"
#include "libtransmission/variant.h"

#define tr_logAddDebugMagnet(magnet, msg) tr_logAddDebug(msg, (magnet)->log_name())

namespace
{
// don't ask for the same metadata piece more than this often
auto constexpr MinRepeatIntervalSecs = time_t{ 3 };

template<typename T>
[[nodiscard]] constexpr T n_metadata_pieces(T const& numerator) noexcept
{
    auto const quot = numerator / MetadataPieceSize;
    auto const rem = numerator % MetadataPieceSize;
    return quot + (rem == 0 ? 0 : 1);
}
} // namespace

void tr_metadata_download::create_all_needed(int64_t n_pieces) noexcept
{
    pieces_needed_.clear();
    pieces_needed_.resize(n_pieces);

    for (int64_t i = 0; i < n_pieces; ++i)
    {
        pieces_needed_[i].piece = i;
    }
}

tr_metadata_download::tr_metadata_download(std::string_view log_name, int64_t const size)
    : log_name_{ std::string{ log_name } }
{
    TR_ASSERT(is_valid_metadata_size(size));

    auto const n = n_metadata_pieces(size);
    tr_logAddDebugMagnet(this, fmt::format("metadata is {} bytes in {} pieces", size, n));

    piece_count_ = n;
    metadata_.resize(size);
    create_all_needed(n);
}

void tr_torrent::maybe_start_metadata_transfer(int64_t const size) noexcept
{
    if (has_metainfo() || metadata_download_ || pending_v2_metainfo_)
    {
        return;
    }

    if (!tr_metadata_download::is_valid_metadata_size(size))
    {
        TR_ASSERT(false);
        return;
    }

    metadata_download_ = std::make_unique<tr_metadata_download>(name(), size);
}

[[nodiscard]] std::optional<tr_metadata_piece> tr_torrent::get_metadata_piece(int64_t const piece) const
{
    TR_ASSERT(piece >= 0);

    if (!has_metainfo())
    {
        return {};
    }

    auto const info_dict_size = this->info_dict_size();
    using size_type = std::remove_cv_t<decltype(info_dict_size)>;
    TR_ASSERT(info_dict_size > 0);
    if (auto const n_pieces = std::max(size_type{ 1 }, n_metadata_pieces(info_dict_size));
        piece < 0 || std::cmp_greater_equal(piece, n_pieces))
    {
        return {};
    }

    auto in = std::ifstream{ torrent_file(), std::ios_base::in | std::ios_base::binary };
    if (!in.is_open())
    {
        return {};
    }
    auto const offset_in_info_dict = piece * MetadataPieceSize;
    if (auto const offset_in_file = info_dict_offset() + offset_in_info_dict;
        !in.seekg(static_cast<std::streamoff>(offset_in_file)))
    {
        return {};
    }

    auto const piece_len = static_cast<size_type>(offset_in_info_dict) + MetadataPieceSize <= info_dict_size ?
        MetadataPieceSize :
        info_dict_size - offset_in_info_dict;
    if (auto ret = tr_metadata_piece(piece_len);
        in.read(reinterpret_cast<char*>(std::data(ret)), static_cast<std::streamsize>(std::size(ret))))
    {
        return ret;
    }

    return {};
}

bool tr_torrent::use_metainfo_from_file(tr_torrent_metainfo const* metainfo, char const* filename_in, tr_error* error)
{
    // add .torrent file
    if (!tr_sys_path_copy(filename_in, metainfo->torrent_file(session->torrentDir()), error))
    {
        return false;
    }

    // remove .magnet file
    tr_sys_path_remove(magnet_file());

    // tor should keep this metainfo
    metadata_download_.reset();
    pending_v2_metainfo_.reset();
    set_metainfo(*metainfo);

    return true;
}

// ---

namespace
{
namespace set_metadata_piece_helpers
{
[[nodiscard]] tr_variant::Map build_metainfo_except_info_dict(tr_torrent_metainfo const& tm)
{
    auto top = tr_variant::Map{ 8U };

    if (auto const& val = tm.comment(); !std::empty(val))
    {
        top.try_emplace(TR_KEY_comment, val);
    }

    if (auto const& val = tm.source(); !std::empty(val))
    {
        top.try_emplace(TR_KEY_source, val);
    }

    if (auto const& val = tm.creator(); !std::empty(val))
    {
        top.try_emplace(TR_KEY_created_by, val);
    }

    if (auto const val = tm.date_created(); val != 0)
    {
        top.try_emplace(TR_KEY_creation_date, val);
    }

    if (auto const& announce_list = tm.announce_list(); !std::empty(announce_list))
    {
        announce_list.add_to_map(top);
    }

    if (auto const n_webseeds = tm.webseed_count(); n_webseeds > 0U)
    {
        auto webseed_vec = tr_variant::Vector{};
        webseed_vec.reserve(n_webseeds);
        for (size_t i = 0U; i < n_webseeds; ++i)
        {
            webseed_vec.emplace_back(tm.webseed(i));
        }
        top.try_emplace(TR_KEY_url_list, std::move(webseed_vec));
    }

    return top;
}

// Returns a torrent file and the offset of `info_dict` in it.
// `info_dict` is copied as it is.
// Re-encoding a dict that isn't canonical changes its hash.
[[nodiscard]] std::pair<std::string, size_t> build_metainfo(tr_torrent_metainfo const& tm, std::string_view const info_dict)
{
    static auto constexpr BencodedInfoKey = std::string_view{ "4:info" };

    // entries are written in key order, so the info dict goes between these two
    auto before = tr_variant::Map{};
    auto after = tr_variant::Map{};
    for (auto& [key, val] : build_metainfo_except_info_dict(tm))
    {
        auto& map = tr_quark_get_string_view(key) < tr_quark_get_string_view(TR_KEY_info) ? before : after;
        map.try_emplace(key, std::move(val));
    }

    auto const serde = tr_variant_serde::benc();
    auto const head = serde.to_string(tr_variant{ std::move(before) });
    auto const tail = serde.to_string(tr_variant{ std::move(after) });

    auto benc = std::string{};
    benc.reserve(std::size(head) + std::size(BencodedInfoKey) + std::size(info_dict) + std::size(tail));
    benc.append(head, 0U, std::size(head) - 1U); // all but the closing 'e'
    benc.append(BencodedInfoKey);
    auto const offset = std::size(benc);
    benc.append(info_dict);
    benc.append(tail, 1U); // all but the opening 'd'
    return { std::move(benc), offset };
}
} // namespace set_metadata_piece_helpers
} // namespace

bool tr_torrent_metainfo::save_magnet_metainfo(std::string_view filename, std::string benc, size_t info_offset, tr_error* error)
{
    TR_ASSERT(info_offset + info_dict_size() <= benc.size());
    if (has_v2_metadata() && !needs_v2_hashes())
    {
        auto layers = std::string{};
        append_bencoded_piece_layers(layers);
        benc.insert(info_offset + info_dict_size(), layers);
    }
    if (!tr_file_save(filename, benc, error))
    {
        return false;
    }
    info_dict_offset_ = info_offset;
    return true;
}

[[nodiscard]] bool tr_torrent::use_new_metainfo(tr_error* error)
{
    using namespace set_metadata_piece_helpers;

    auto const& m = metadata_download_;
    TR_ASSERT(m);

    // test the info_dict checksum
    auto const& metadata = m->get_metadata();
    auto const use_v2 = metainfo().uses_v2_hash();
    auto const also_v2 = use_v2 || metainfo().alternate_swarm_hash().has_value();
    if ((!use_v2 && tr_sha1::digest(metadata) != info_hash()) ||
        (also_v2 && tr_sha256::digest(metadata) != metainfo().info_hash2()))
    {
        return false;
    }

    // checksum passed; now make a torrent file around `metadata`
    auto [benc, offset] = build_metainfo(metainfo(), { std::data(metadata), std::size(metadata) });

    // does this synthetic torrent file parse?
    auto metainfo = tr_torrent_metainfo{};
    if (!metainfo.parse_benc(benc, error, tr_torrent_metainfo::Source::MagnetInfo) ||
        (also_v2 && !metainfo.block_info().is_file_aligned()) || (!use_v2 && !metainfo.has_v1_metadata()))
    {
        return false;
    }
    if (auto const* other = session->torrents().get(metainfo.info_hash()); other != nullptr && other != this)
    {
        if (error != nullptr)
        {
            error->set(EEXIST, "torrent already exists under its v1 hash");
        }
        return false;
    }

    // was `metadata`, and nothing else, parsed as the info dict?
    // Its offset and size answer that exactly, and the matching hash follows from them.
    if (metainfo.info_dict_offset() != offset || metainfo.info_dict_size() != std::size(metadata))
    {
        if (error != nullptr)
        {
            error->set(EINVAL, "metadata isn't a single bencoded dict");
        }

        return false;
    }

    auto const info = std::string_view{ std::data(metadata), std::size(metadata) };
    if (metainfo.needs_v2_hashes() && !metainfo.has_v1_metadata())
    {
        pending_v2_metainfo_ = std::make_unique<PendingV2Metainfo>(std::move(metainfo), std::string{ info });
        return true;
    }

    // save it
    auto const path = metainfo.torrent_file(session->torrentDir());
    if (!metainfo.save_magnet_metainfo(path, std::move(benc), offset, error))
    {
        return false;
    }

    // remove .magnet file
    tr_sys_path_remove(magnet_file());

    // tor should keep this metainfo
    set_metainfo(std::move(metainfo));

    return true;
}

std::optional<tr::bep52::HashRequest> tr_torrent::next_v2_hash_request() const
{
    return pending_v2_metainfo_ ? pending_v2_metainfo_->metainfo.next_v2_hash_request() : std::nullopt;
}

bool tr_torrent::accept_v2_hashes(tr::bep52::HashRequest const& request, std::span<tr_sha256_digest_t const> hashes)
{
    if (!pending_v2_metainfo_ || !pending_v2_metainfo_->metainfo.accept_v2_hashes(request, hashes))
    {
        return false;
    }
    schedule_v2_hash_download_completion();
    return true;
}

void tr_torrent::schedule_v2_hash_download_completion()
{
    if (pending_v2_metainfo_ && !pending_v2_metainfo_->metainfo.needs_v2_hashes())
    {
        session->queue_session_thread(
            [s = session, id = id()]
            {
                auto* tor = s->torrents().get(id);
                if (tor != nullptr && !tor->is_deleting_)
                {
                    tor->finish_v2_hash_download();
                }
            });
    }
}

void tr_torrent::finish_v2_hash_download(bool const data_is_verified)
{
    if (!pending_v2_metainfo_ || pending_v2_metainfo_->metainfo.needs_v2_hashes())
    {
        return;
    }

    auto error = tr_error{};
    auto& verified = pending_v2_metainfo_->metainfo;
    if (has_metainfo())
    {
        // Stop advertising while pieces previously checked with v1 alone are
        // verified against both formats. Preserve file settings and the torrent ID.
        auto const must_verify = !data_is_verified && (!is_running() || !has_none());
        if (!data_is_verified)
        {
            session->verify_remove(this);
        }
        set_dirty();
        if (must_verify && is_running())
        {
            stop_now();
        }
        else
        {
            save_resume_file();
        }
        if (!metainfo_.save_v2_piece_layers(torrent_file(), std::move(verified), &error))
        {
            tr_logAddWarnTor(this, std::string{ error.message() });
            if (!data_is_verified && start_when_stable_)
            {
                start(false, {});
            }
            return;
        }
        pending_v2_metainfo_.reset();
        set_dirty(); // the resume file still says that the v2 hashes are pending
        if (must_verify)
        {
            checked_pieces_.set_has_none();
            completion_.set_blocks(tr_bitfield{ block_count() });
            tr_torrentVerify(this);
        }
        return;
    }

    auto const path = verified.torrent_file(session->torrentDir());
    if (auto const* other = session->torrents().get(verified.info_hash()); other != nullptr && other != this)
    {
        pending_v2_metainfo_.reset();
        return;
    }
    auto [benc, offset] = set_metadata_piece_helpers::build_metainfo(metainfo(), pending_v2_metainfo_->info_dict);
    if (!verified.save_magnet_metainfo(path, std::move(benc), offset, &error))
    {
        tr_logAddWarnTor(this, std::string{ error.message() });
        pending_v2_metainfo_.reset();
        return;
    }
    tr_sys_path_remove(magnet_file());
    verified.announce_list() = metainfo().announce_list();
    auto pending = std::move(pending_v2_metainfo_);
    set_metainfo(std::move(pending->metainfo));
}

void tr_torrent::on_have_all_metainfo()
{
    auto& m = metadata_download_;
    if (!m)
    {
        return;
    }

    if (auto error = tr_error{}; !use_new_metainfo(&error)) /* drat. */
    {
        auto msg = std::string_view{ error && !std::empty(error.message()) ? error.message() : "unknown error" };
        tr_logAddWarnTor(
            this,
            fmt::format("Couldn't parse magnet metainfo: '{error}'. Redownloading metadata", fmt::arg("error", msg)));
    }

    m.reset();
}

bool tr_metadata_download::set_metadata_piece(int64_t const piece, void const* const data, size_t const len)
{
    TR_ASSERT(data != nullptr);

    // sanity test: is `piece` in range?
    if (piece < 0 || piece >= piece_count_)
    {
        return false;
    }

    // sanity test: is `len` the right size?
    if (get_piece_length(piece) != len)
    {
        return false;
    }

    // do we need this piece?
    auto& needed = pieces_needed_;
    auto const iter = std::ranges::find_if(needed, [piece](auto const& item) { return item.piece == piece; });
    if (iter == std::ranges::end(needed))
    {
        return false;
    }

    auto const offset = piece * MetadataPieceSize;
    std::copy_n(static_cast<char const*>(data), len, std::begin(metadata_) + offset);

    needed.erase(iter);
    tr_logAddDebugMagnet(this, fmt::format("saving metainfo piece {}... {} remain", piece, std::size(needed)));

    return std::empty(needed);
}

void tr_torrent::set_metadata_piece(int64_t const piece, void const* const data, size_t const len)
{
    TR_ASSERT(data != nullptr);

    tr_logAddDebugTor(this, fmt::format("got metadata piece {} of {} bytes", piece, len));

    if (auto& m = metadata_download_; m && m->set_metadata_piece(piece, data, len))
    {
        tr_logAddDebugTor(this, fmt::format("we now have all the metainfo!"));

        // Why queue this invocation in session thread:
        // https://github.com/transmission/transmission/pull/6383#discussion_r1429202253
        session->queue_session_thread(
            [s = session, id = id()]
            {
                if (auto* tor = s->torrents().get(id); tor != nullptr)
                {
                    tor->on_have_all_metainfo();
                }
            });
    }
}

// ---

[[nodiscard]] std::optional<int64_t> tr_metadata_download::get_next_metadata_request(time_t const now) noexcept
{
    auto& needed = pieces_needed_;
    if (std::empty(needed) || needed.front().requested_at + MinRepeatIntervalSecs >= now)
    {
        return {};
    }

    auto req = needed.front();
    needed.pop_front();
    req.requested_at = now;
    needed.push_back(req);
    tr_logAddDebugMagnet(this, fmt::format("next piece to request: {}", req.piece));
    return req.piece;
}

[[nodiscard]] std::optional<int64_t> tr_torrent::get_next_metadata_request(time_t const now) noexcept
{
    if (auto& m = metadata_download_; m)
    {
        return m->get_next_metadata_request(now);
    }

    return {};
}

[[nodiscard]] double tr_metadata_download::get_metadata_percent() const noexcept
{
    if (auto const n = piece_count_; n != 0)
    {
        return static_cast<double>(n - std::size(pieces_needed_)) / static_cast<double>(n);
    }

    return 0.0;
}

[[nodiscard]] double tr_torrent::get_metadata_percent() const noexcept
{
    if (has_metainfo())
    {
        return 1.0;
    }

    if (auto const& m = metadata_download_; m)
    {
        return m->get_metadata_percent();
    }

    return 0.0;
}

// ---

std::string tr_torrentGetMagnetLink(tr_torrent const* tor)
{
    return tor->magnet();
}
