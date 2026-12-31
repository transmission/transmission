// This file Copyright (C) 2022 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <chrono>
#include <cstddef> // size_t
#include <cstdint> // int64_t
#include <future>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include <gtest/gtest.h>

#include <libtransmission/crypto-utils.h> // tr_sha1
#include <libtransmission/error.h>
#include <libtransmission/file-utils.h> // tr_file_read()
#include <libtransmission/file.h> // tr_sys_path_exists()
#include <libtransmission/session.h>
#include <libtransmission/torrent-ctor.h>
#include <libtransmission/torrent-magnet.h>
#include <libtransmission/torrent-metainfo.h>
#include <libtransmission/torrent.h>
#include <libtransmission/transmission.h>

#include "test-fixtures.h"

namespace tr::test
{

using TorrentMagnetTest = SessionTest;

TEST_F(TorrentMagnetTest, getMetadataPiece)
{
    auto* tor = zeroTorrentInit(ZeroTorrentState::Complete);
    EXPECT_NE(nullptr, tor);

    auto benc = std::string{
        "d8:announce31:http://www.example.com/announce10:created by25:Transmission/2.61 (13407)13:creation datei1358704075e8:encoding5:UTF-84:info"
    };
    auto piece = 0;
    auto info_dict_size = size_t{ 0U };
    for (;;)
    {
        auto data = tor->get_metadata_piece(piece++);
        if (!data)
        {
            break;
        }

        benc.append(reinterpret_cast<char const*>(std::data(*data)), std::size(*data));
        info_dict_size += std::size(*data);
    }
    benc.append("e");
    EXPECT_EQ(tor->info_dict_size(), info_dict_size);

    auto torrent_metainfo = tr_torrent_metainfo{};
    auto error = tr_error{};
    EXPECT_TRUE(torrent_metainfo.parse_benc(benc, &error));
    EXPECT_FALSE(error) << error.message();

    EXPECT_EQ(tor->piece_hash(0), torrent_metainfo.piece_hash(0));
}

TEST_F(TorrentMagnetTest, setMetadataPiece)
{
    static auto constexpr InfoDictBase64 =
        "ZDU6ZmlsZXNsZDY6bGVuZ3RoaTEwNDg1NzZlNDpwYXRobDc6MTA0ODU3NmVlZDY6bGVuZ3RoaTQw"
        "OTZlNDpwYXRobDQ6NDA5NmVlZDY6bGVuZ3RoaTUxMmU0OnBhdGhsMzo1MTJlZWU0Om5hbWUyNDpm"
        "aWxlcy1maWxsZWQtd2l0aC16ZXJvZXMxMjpwaWVjZSBsZW5ndGhpMzI3NjhlNjpwaWVjZXM2NjA6"
        "UYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GIQxhJtGExUv1726aj/wpP"
        "1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GIQxhJtGExUv1726aj"
        "/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GIQxhJtGExUv17"
        "26aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GIQxhJtGEx"
        "Uv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GIQxhJ"
        "tGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZCS1GI"
        "QxhJtGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8KT9ZC"
        "S1GIQxhJtGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9umo/8K"
        "T9ZCS1GIQxhJtGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9e9um"
        "o/8KT9ZCS1GIQxhJtGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRhMVL9"
        "e9umo/8KT9ZCS1GIQxhJtGExUv1726aj/wpP1kJLUYhDGEm0YTFS/XvbpqP/Ck/WQktRiEMYSbRh"
        "MVL9e9umo/8KT9ZCSzpX+QPk899JzAVbjTNoaVd8IP9dNzpwcml2YXRlaTBlZQ==";

    auto* const tor = zeroTorrentMagnetInit();
    EXPECT_NE(nullptr, tor);
    EXPECT_FALSE(tor->has_metainfo());

    auto const metainfo_benc = tr_base64_decode(InfoDictBase64);
    auto const metainfo_size = std::size(metainfo_benc);
    EXPECT_LE(metainfo_size, MetadataPieceSize);
    session_->run_in_session_thread(
        [&]()
        {
            tor->maybe_start_metadata_transfer(metainfo_size);
            tor->set_metadata_piece(0, std::data(metainfo_benc), metainfo_size);
        });

    EXPECT_TRUE(waitFor([tor] { return tor->has_metainfo(); }, 5s));
    EXPECT_EQ(tor->info_dict_size(), metainfo_size);
    EXPECT_EQ(tor->get_metadata_percent(), 1.0);
}

namespace
{
[[nodiscard]] std::string readFile(std::string_view const filename)
{
    auto contents = std::vector<char>{};
    EXPECT_TRUE(tr_file_read(filename, contents));
    return std::string{ std::data(contents), std::size(contents) };
}

[[nodiscard]] tr_torrent* addPausedTorrent(tr_ctor* const ctor)
{
    tr_ctorSetPaused(ctor, TR_FORCE, true);
    auto* const tor = tr_torrentNew(ctor, nullptr);
    tr_ctorFree(ctor);
    return tor;
}

// Hands `metadata` to `tor` in wire-sized pieces and waits for the session thread to process them.
void deliverMetadata(tr_session* const session, tr_torrent* const tor, std::string_view const metadata)
{
    auto done = std::promise<void>{};
    session->run_in_session_thread(
        [&]()
        {
            tor->maybe_start_metadata_transfer(static_cast<int64_t>(std::size(metadata)));
            auto piece = int64_t{};
            for (auto rest = metadata; !rest.empty();)
            {
                auto const length = std::min<size_t>(rest.size(), MetadataPieceSize);
                tor->set_metadata_piece(piece++, rest.data(), length);
                rest.remove_prefix(length);
            }

            // runs after the work that set_metadata_piece() queued
            session->queue_session_thread([&done]() { done.set_value(); });
        });
    done.get_future().wait();
}
} // namespace

TEST_F(TorrentMagnetTest, infoDictThatIsNotCanonicalKeepsItsHash)
{
    // "name" is out of order, so re-encoding this dict would change its hash
    static auto constexpr InfoDict = "d4:name1:a6:lengthi1e12:piece lengthi16384e6:pieces20:xxxxxxxxxxxxxxxxxxxxe"sv;
    auto const info_hash = tr_sha1::digest(InfoDict);

    // the tracker is saved in the torrent file too, ahead of the info dict
    auto const magnet_link = fmt::format(
        "magnet:?xt=urn:btih:{}&tr=https%3A%2F%2Fexample.com%2Fannounce",
        tr_sha1_to_string(info_hash).sv());
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(magnet_link));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);

    deliverMetadata(session_, tor, InfoDict);

    EXPECT_TRUE(tor->has_metainfo());
    EXPECT_EQ(info_hash, tor->info_hash());
    EXPECT_EQ(fmt::format("d8:announce28:https://example.com/announce4:info{}e", InfoDict), readFile(tor->torrent_file()));
}

TEST_F(TorrentMagnetTest, btihHybridJoinsV2AfterMetadata)
{
    auto contents = std::vector<char>{};
    auto full = tr_torrent_metainfo{};
    auto error = tr_error{};
    ASSERT_TRUE(full.parse_torrent_file(
        LIBTRANSMISSION_TEST_ASSETS_DIR "/../../utils/assets/bittorrent-v2-hybrid-test.torrent"sv,
        &contents,
        &error))
        << error;
    auto* const ctor = tr_ctorNew(session_);
    auto const url = fmt::format("magnet:?xt=urn:btih:{}", full.info_hash_string().sv());
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(url));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);
    EXPECT_FALSE(tor->metainfo().alternate_swarm_hash());

    auto const raw = std::string_view{ contents.data(), contents.size() };
    deliverMetadata(session_, tor, raw.substr(full.info_dict_offset(), full.info_dict_size()));

    ASSERT_TRUE(tor->has_metainfo());
    EXPECT_EQ(full.info_hash(), tor->info_hash());
    EXPECT_EQ(full.info_hash2(), tor->metainfo().info_hash2());
    EXPECT_EQ(tor, session_->torrents().get_by_swarm(full.v2_swarm_hash()));
    EXPECT_TRUE(tor->metainfo().needs_v2_hashes());
    EXPECT_TRUE(tor->next_v2_hash_request());

    auto stored = tr_torrent_metainfo{};
    ASSERT_TRUE(stored.parse_torrent_file(tor->torrent_file(), nullptr, &error)) << error;
    EXPECT_EQ(full.alternate_swarm_hash(), stored.alternate_swarm_hash());
    EXPECT_TRUE(stored.needs_v2_hashes());
}

TEST_F(TorrentMagnetTest, dualHashMagnetCanUseV1WhileFetchingLayers)
{
    auto contents = std::vector<char>{};
    auto full = tr_torrent_metainfo{};
    ASSERT_TRUE(full.parse_torrent_file(
        LIBTRANSMISSION_TEST_ASSETS_DIR "/../../utils/assets/bittorrent-v2-hybrid-test.torrent"sv,
        &contents));
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(full.magnet()));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);

    auto const bytes = std::string_view{ contents.data(), contents.size() };
    deliverMetadata(session_, tor, bytes.substr(full.info_dict_offset(), full.info_dict_size()));
    ASSERT_TRUE(tor->has_metainfo());
    EXPECT_TRUE(tor->metainfo().is_hybrid());
    EXPECT_TRUE(tor->next_v2_hash_request());
}

TEST_F(TorrentMagnetTest, hybridLearnsV2LayersInOneVerification)
{
    static auto constexpr PieceSize = size_t{ 16384U };
    auto const to_sv = [](auto const& digest)
    {
        return std::string_view{ reinterpret_cast<char const*>(std::data(digest)), std::size(digest) };
    };

    // a hybrid torrent for one two-piece file, without the optional piece layers
    auto const payload = std::string(PieceSize, 'a') + std::string(PieceSize, 'b');
    auto const piece0 = std::string_view{ payload }.substr(0U, PieceSize);
    auto const piece1 = std::string_view{ payload }.substr(PieceSize);
    auto const root = tr_sha256::digest(tr_sha256::digest(piece0), tr_sha256::digest(piece1));
    auto const benc = fmt::format(
        "d4:infod9:file treed4:filed0:d6:lengthi{0}e11:pieces root32:{1}eee"
        "6:lengthi{0}e12:meta versioni2e4:name4:file12:piece lengthi{2}e6:pieces40:{3}{4}ee",
        std::size(payload),
        to_sv(root),
        PieceSize,
        to_sv(tr_sha1::digest(piece0)),
        to_sv(tr_sha1::digest(piece1)));
    createFileWithContents(tr_pathbuf{ tr_sessionGetDownloadDir(session_), "/file"sv }, payload);

    auto* const ctor = tr_ctorNew(session_);
    auto error = tr_error{};
    ASSERT_TRUE(ctor->set_metainfo(benc, &error)) << error;
    ctor->set_paused(TR_FORCE, true);
    auto verified = std::promise<void>{};
    ctor->set_verify_done_callback(
        [this, &verified, n_verified = 0](tr_torrent* /*tor*/) mutable
        {
            if (++n_verified > 1)
            {
                return;
            }

            // Wait for work that was queued before this callback, such as another verification.
            session_->queue_session_thread([&verified]() { verified.set_value(); });
        });
    auto* const tor = tr_torrentNew(ctor, nullptr);
    ASSERT_NE(nullptr, tor);
    ASSERT_EQ(std::future_status::ready, verified.get_future().wait_for(20s));

    // a second verification would have cleared the progress and changed the activity
    EXPECT_FALSE(tor->metainfo().needs_v2_hashes());
    EXPECT_TRUE(tor->has_all());
    EXPECT_EQ(TR_STATUS_STOPPED, tr_torrentStat(tor).activity);

    auto stored = tr_torrent_metainfo{};
    ASSERT_TRUE(stored.parse_torrent_file(tor->torrent_file(), nullptr, &error)) << error;
    EXPECT_FALSE(stored.needs_v2_hashes());
}

TEST_F(TorrentMagnetTest, servesOriginalV2InfoBeforeAndAfterTrackerEdit)
{
    auto constexpr Info =
        "d13:creation datei1e9:file treed1:ad0:d6:lengthi1e11:pieces root32:"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaeee12:meta versioni2e4:name1:a12:piece lengthi16384ee"sv;
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(tr_sha256_to_string(tr_sha256::digest(Info)).sv()));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);
    deliverMetadata(session_, tor, Info);

    auto const expect_info = [&]()
    {
        auto const data = tor->get_metadata_piece(0);
        ASSERT_TRUE(data);
        EXPECT_EQ(Info, (std::string_view{ reinterpret_cast<char const*>(data->data()), data->size() }));
    };
    ASSERT_TRUE(tor->has_metainfo());
    expect_info();
    ASSERT_TRUE(tor->set_announce_list("https://example.invalid/announce"sv));
    expect_info();
}

TEST_F(TorrentMagnetTest, sourceIsSavedAfterTheInfoDict)
{
    static auto constexpr InfoDict = "d6:lengthi1e4:name1:a12:piece lengthi16384e6:pieces20:xxxxxxxxxxxxxxxxxxxxe"sv;

    // "source" sorts after "info".
    // A magnet link has no field for it.
    // The parser reads one from a Transmission 3.00-style magnet file.
    auto const info_hash = tr_sha1::digest(InfoDict);
    auto const magnet_file = fmt::format(
        "d11:magnet-infod9:info_hash20:{}e6:source3:fooe",
        std::string_view{ reinterpret_cast<char const*>(std::data(info_hash)), std::size(info_hash) });
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo(magnet_file));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);

    deliverMetadata(session_, tor, InfoDict);

    EXPECT_TRUE(tor->has_metainfo());
    EXPECT_EQ(fmt::format("d4:info{}6:source3:fooe", InfoDict), readFile(tor->torrent_file()));
}

TEST_F(TorrentMagnetTest, bytesAfterTheInfoDictAreRefused)
{
    // a whole info dict, then what would parse as the torrent file's next entry
    static auto constexpr Metadata = "d6:lengthi1e4:name1:a12:piece lengthi16384e6:pieces20:xxxxxxxxxxxxxxxxxxxxe3:foo3:bar"sv;
    auto const info_hash = tr_sha1::digest(Metadata);

    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(tr_sha1_to_string(info_hash).sv()));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);

    deliverMetadata(session_, tor, Metadata);

    // the download is dropped and the torrent keeps the hash it was added with
    EXPECT_FALSE(tor->has_metainfo());
    EXPECT_EQ(info_hash, tor->info_hash());
    EXPECT_FALSE(tr_sys_path_exists(tor->torrent_file()));
}

TEST_F(TorrentMagnetTest, infoDictElsewhereInTheFileIsRefused)
{
    // the torrent file's "info" entry gets the string "abc".
    // A second "info" starts a dict that the metadata doesn't finish.
    static auto constexpr Metadata = "3:abc4:infod6:lengthi1e4:name1:a12:piece lengthi16384e6:pieces20:xxxxxxxxxx"sv;

    // `6:source1:` supplies the last 10 bytes of "pieces", and the source, "e", ends the dict.
    // That dict is as long as the metadata but starts 11 bytes into it.
    auto const info_hash = tr_sha1::digest(Metadata);
    auto const magnet_file = fmt::format(
        "d11:magnet-infod9:info_hash20:{}e6:source1:ee",
        std::string_view{ reinterpret_cast<char const*>(std::data(info_hash)), std::size(info_hash) });
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo(magnet_file));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);

    deliverMetadata(session_, tor, Metadata);

    EXPECT_FALSE(tor->has_metainfo());
    EXPECT_FALSE(tr_sys_path_exists(tor->torrent_file()));
}

} // namespace tr::test
