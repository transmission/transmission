// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <ctime>
#include <string_view>
#include <vector>

#include "libtransmission/magnet-metainfo.h"
#include "libtransmission/torrent.h"
#include "libtransmission/torrents.h"
#include "libtransmission/tr-assert.h"
#include "libtransmission/types.h"

namespace
{

constexpr struct
{
    bool operator()(tr_sha1_digest_t const& a, tr_sha1_digest_t const& b) const
    {
        return a < b;
    }

    bool operator()(tr_torrent const* a, tr_torrent const* b) const
    {
        return (*this)(a->info_hash(), b->info_hash());
    }

    bool operator()(tr_torrent const* a, tr_sha1_digest_t const& b) const
    {
        return (*this)(a->info_hash(), b);
    }

    bool operator()(tr_sha1_digest_t const& a, tr_torrent const* b) const
    {
        return (*this)(a, b->info_hash());
    }
} CompareTorrentByHash{};

} // namespace

tr_torrent* tr_torrents::get(std::string_view magnet_link) const
{
    auto magnet = tr_magnet_metainfo{};
    if (!magnet.parseMagnet(magnet_link))
    {
        return nullptr;
    }
    if (!magnet.uses_v2_hash())
    {
        return get_by_swarm(magnet.info_hash());
    }

    auto const matches = [&magnet](tr_torrent const* torrent)
    {
        auto const& metainfo = torrent->metainfo();
        return (metainfo.has_v2_metadata() || metainfo.uses_v2_hash() || metainfo.alternate_swarm_hash()) &&
            metainfo.info_hash2() == magnet.info_hash2();
    };
    if (auto* const native = get_by_swarm(magnet.info_hash()); native != nullptr && matches(native))
    {
        return native;
    }
    auto const hybrid = std::ranges::find_if(by_hash_, matches);
    return hybrid != by_hash_.end() ? *hybrid : nullptr;
}

tr_torrent* tr_torrents::get(tr_sha1_digest_t const& hash) const
{
    auto const range = std::ranges::equal_range(by_hash_, hash, CompareTorrentByHash);
    return range.empty() ? nullptr : range.front();
}

tr_torrent* tr_torrents::get_by_swarm(tr_sha1_digest_t const& hash) const
{
    if (auto* const primary = get(hash); primary != nullptr)
    {
        return primary;
    }
    auto const alternate = by_alternate_hash_.find(hash);
    return alternate != by_alternate_hash_.end() ? alternate->second : nullptr;
}

tr_torrent* tr_torrents::get(tr_torrent_metainfo const& metainfo) const
{
    if (auto* const primary = get_by_swarm(metainfo.info_hash()); primary != nullptr)
    {
        return primary;
    }
    auto const alternate = metainfo.alternate_swarm_hash();
    return alternate ? get_by_swarm(*alternate) : nullptr;
}

std::optional<tr_sha1_digest_t> tr_torrents::find_from_obfuscated_hash(tr_sha1_digest_t const& obfuscated_hash) const
{
    for (auto* const tor : *this)
    {
        if (auto const hash = tor->swarm_hash_from_obfuscated(obfuscated_hash))
        {
            return hash;
        }
    }

    return {};
}

void tr_torrents::add_swarm_hashes(tr_torrent* tor)
{
    by_hash_.insert(std::ranges::lower_bound(by_hash_, tor, CompareTorrentByHash), tor);
    if (auto const hash = tor->metainfo().alternate_swarm_hash())
    {
        by_alternate_hash_.try_emplace(*hash, tor);
    }
}

void tr_torrents::remove_swarm_hashes(tr_torrent const* tor)
{
    auto const range = std::ranges::equal_range(by_hash_, tor, CompareTorrentByHash);
    if (auto const it = std::ranges::find(range, tor); it != range.end())
    {
        by_hash_.erase(it);
    }
    if (auto const hash = tor->metainfo().alternate_swarm_hash())
    {
        if (auto const it = by_alternate_hash_.find(*hash); it != by_alternate_hash_.end() && it->second == tor)
        {
            by_alternate_hash_.erase(it);
        }
    }
}

tr_torrent_id_t tr_torrents::add(tr_torrent* tor)
{
    auto const id = static_cast<tr_torrent_id_t>(std::size(by_id_));
    by_id_.push_back(tor);
    add_swarm_hashes(tor);
    return id;
}

void tr_torrents::remove(tr_torrent const* tor, time_t current_time)
{
    TR_ASSERT(tor != nullptr);
    TR_ASSERT(get(tor->id()) == tor);

    by_id_[tor->id()] = nullptr;
    remove_swarm_hashes(tor);
    removed_.emplace_back(tor->id(), current_time);
}

std::vector<tr_torrent_id_t> tr_torrents::removedSince(time_t timestamp) const
{
    auto ids = std::vector<tr_torrent_id_t>{};
    ids.reserve(std::size(removed_));

    for (auto const& [id, removed_at] : removed_)
    {
        if (removed_at >= timestamp)
        {
            ids.emplace_back(id);
        }
    }

    std::ranges::sort(ids);
    auto const [first, last] = std::ranges::unique(ids);
    ids.erase(first, last);
    return ids;
}
