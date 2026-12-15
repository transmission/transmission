// This file Copyright (C) 2022 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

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

// Hands `metadata` to `tor` as its one piece, then waits for the session thread to deal with it.
void deliverMetadata(tr_session* const session, tr_torrent* const tor, std::string_view const metadata)
{
    auto done = std::promise<void>{};
    session->run_in_session_thread(
        [&]()
        {
            tor->maybe_start_metadata_transfer(static_cast<int64_t>(std::size(metadata)));
            tor->set_metadata_piece(0, std::data(metadata), std::size(metadata));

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

TEST_F(TorrentMagnetTest, webseedsArePreservedAfterMetadataCompletes)
{
    static auto constexpr InfoDict = "d6:lengthi1e4:name1:a12:piece lengthi16384e6:pieces20:xxxxxxxxxxxxxxxxxxxxe"sv;
    auto const info_hash = tr_sha1::digest(InfoDict);

    auto const magnet_link = fmt::format(
        "magnet:?xt=urn:btih:{}&ws=https%3A%2F%2Fexample.com%2Fa&ws=https%3A%2F%2Fexample.org%2Fb",
        tr_sha1_to_string(info_hash).sv());
    auto* const ctor = tr_ctorNew(session_);
    EXPECT_TRUE(ctor->set_metainfo_from_magnet_link(magnet_link));
    auto* const tor = addPausedTorrent(ctor);
    ASSERT_NE(nullptr, tor);
    ASSERT_EQ(2U, tor->webseed_count());

    deliverMetadata(session_, tor, InfoDict);

    EXPECT_TRUE(tor->has_metainfo());
    ASSERT_EQ(2U, tor->webseed_count());
    EXPECT_EQ("https://example.com/a"sv, tor->webseed(0U));
    EXPECT_EQ("https://example.org/b"sv, tor->webseed(1U));
    EXPECT_EQ(
        fmt::format("d4:info{}8:url-listl21:https://example.com/a21:https://example.org/bee", InfoDict),
        readFile(tor->torrent_file()));
}

} // namespace tr::test
