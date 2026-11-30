// This file Copyright (C) 2022 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <cstddef> // size_t
#include <future>
#include <string>

#include <gtest/gtest.h>

#include <libtransmission/error.h>
#include <libtransmission/peer-mgr.h>
#include <libtransmission/torrent-magnet.h>
#include <libtransmission/torrent-metainfo.h>

#include "test-fixtures.h"

namespace tr::test
{

using TorrentMagnetTest = SessionTest;

namespace
{
std::string make_two_file_info(std::string_view second_file)
{
    return "d5:filesld6:lengthi1e4:pathl9:video.mkveed6:lengthi1e4:pathl" + std::to_string(second_file.size()) + ":" +
        std::string{ second_file } + "eee4:name4:Show12:piece lengthi16384e6:pieces20:" + std::string(20, '\0') + "e";
}
} // namespace

TEST_F(TorrentMagnetTest, blockedSuffixRejectsMixedTorrent)
{
    session_->set_blocked_file_suffixes(" .zip, .exe ");
    auto ctor = tr_ctor{ session_ };
    ASSERT_TRUE(ctor.set_metainfo("d4:info" + make_two_file_info("setup.EXE") + "e"));
    tr_ctorSetPaused(&ctor, TR_FORCE, false);

    auto* const tor = tr_torrentNew(&ctor, nullptr);
    ASSERT_NE(tor, nullptr);
    EXPECT_EQ(tor->activity(), TR_STATUS_STOPPED);
    EXPECT_TRUE(tor->error().is_local_error());
    EXPECT_NE(tor->error().errmsg().find("setup.EXE"), std::string::npos);
    tor->start(true, {});
    EXPECT_EQ(tor->activity(), TR_STATUS_STOPPED);
}

TEST_F(TorrentMagnetTest, blockedSuffixAllowsUnmatchedFiles)
{
    session_->set_blocked_file_suffixes(".exe,.zip");
    auto ctor = tr_ctor{ session_ };
    ASSERT_TRUE(ctor.set_metainfo("d4:info" + make_two_file_info("notes.exe.txt") + "e"));
    tr_ctorSetPaused(&ctor, TR_FORCE, true);

    auto* const tor = createTorrentAndWaitForVerifyDone(&ctor);
    ASSERT_NE(tor, nullptr);
    EXPECT_FALSE(tor->error().is_local_error());
}

TEST_F(TorrentMagnetTest, blockedMagnetStopsBeforePayloadRequests)
{
    session_->set_blocked_file_suffixes(".exe,.zip");
    auto const info = make_two_file_info("payload.zip");
    auto metainfo = tr_torrent_metainfo{};
    ASSERT_TRUE(metainfo.parse_benc("d4:info" + info + "e"));
    auto ctor = tr_ctor{ session_ };
    ASSERT_TRUE(ctor.set_metainfo_from_magnet_link(metainfo.info_hash_string()));
    tr_ctorSetPaused(&ctor, TR_FORCE, false);

    auto* const tor = tr_torrentNew(&ctor, nullptr);
    ASSERT_NE(tor, nullptr);
    auto const id = tor->id();
    EXPECT_FALSE(tor->has_metainfo());
    ASSERT_TRUE(waitFor([tor] { return tor->is_running(); }, 5s));

    auto metadata_processed = std::promise<bool>{};
    auto result = metadata_processed.get_future();
    auto const subscription = tor->got_metainfo_.connect_scoped(
        [&metadata_processed](tr_torrent* changed)
        {
            metadata_processed.set_value(
                changed->has_metainfo() && changed->is_stopping() && tr_peerMgrGetNextRequests(changed, nullptr, 1).empty() &&
                changed->error().is_local_error() && changed->error().errmsg().find("payload.zip") != std::string::npos);
        });
    session_->run_in_session_thread(
        [tor, info]()
        {
            tor->maybe_start_metadata_transfer(info.size());
            tor->set_metadata_piece(0, info.data(), info.size());
        });

    ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
    ASSERT_TRUE(result.get());
    EXPECT_TRUE(waitFor(
        [this, id]
        {
            auto const lock = session_->unique_lock();
            return session_->torrents().get(id) == nullptr;
        },
        5s));
}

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

} // namespace tr::test
