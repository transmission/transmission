// This file Copyright (C) 2022 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef> // std::byte
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#define LIBTRANSMISSION_ANNOUNCER_MODULE

#include <libtransmission/announcer-common.h>
#include <libtransmission/announcer.h>
#include <libtransmission/net.h>
#include <libtransmission/peer-mgr.h>
#include <libtransmission/session.h>
#include <libtransmission/torrent.h>
#include <libtransmission/transmission.h>

#include "test-fixtures.h"

using AnnouncerTest = ::tr::test::TransmissionTest;

using namespace std::literals;

static char const* const LogName = "LogName";

TEST_F(AnnouncerTest, parseHttpAnnounceResponseNoPeers)
{
    // clang-format off
    auto constexpr NoPeers =
        "d"
            "8:complete" "i3e"
            "10:downloaded" "i2e"
            "10:incomplete" "i0e"
            "8:interval" "i1803e"
            "12:min interval" "i1800e"
            "5:peers" "0:"
            "11:external ip" "4:\x01\x02\x03\x04"
        "e"sv;
    // clang-format on

    auto response = tr_announce_response{};
    tr_announcerParseHttpAnnounceResponse(response, NoPeers, LogName);
    EXPECT_EQ(1803, response.interval);
    EXPECT_EQ(1800, response.min_interval);
    EXPECT_EQ(3, response.seeders);
    EXPECT_EQ(0, response.leechers);
    EXPECT_EQ(2, response.downloads);
    auto addr = tr_address::from_string("1.2.3.4");
    EXPECT_TRUE(addr.has_value());
    assert(addr.has_value());
    EXPECT_EQ(*addr, response.external_ip);
    EXPECT_EQ(0U, std::size(response.pex));
    EXPECT_EQ(0U, std::size(response.pex6));
    EXPECT_EQ(""sv, response.errmsg);
    EXPECT_EQ(""sv, response.warning);
}

TEST_F(AnnouncerTest, parseHttpAnnounceResponsePexCompact)
{
    // clang-format off
    auto constexpr IPv4Peers =
        "d"
            "8:complete" "i3e"
            "10:downloaded" "i2e"
            "10:incomplete" "i0e"
            "8:interval" "i1803e"
            "12:min interval" "i1800e"
            "5:peers"
            "6:\x7F\x00\x00\x01\xfc\x27"
        "e"sv;
    // clang-format on

    auto response = tr_announce_response{};
    tr_announcerParseHttpAnnounceResponse(response, IPv4Peers, LogName);
    EXPECT_EQ(1803, response.interval);
    EXPECT_EQ(1800, response.min_interval);
    EXPECT_EQ(3, response.seeders);
    EXPECT_EQ(0, response.leechers);
    EXPECT_EQ(2, response.downloads);
    EXPECT_EQ(""sv, response.errmsg);
    EXPECT_EQ(""sv, response.warning);
    EXPECT_EQ(1U, std::size(response.pex));
    EXPECT_EQ(0U, std::size(response.pex6));

    if (std::size(response.pex) == 1)
    {
        EXPECT_EQ("127.0.0.1:64551"sv, response.pex[0].display_name());
    }
}

TEST_F(AnnouncerTest, parseHttpAnnounceResponsePexList)
{
    // clang-format off
    auto constexpr IPv4Peers =
        "d"
            "8:complete" "i3e"
            "10:downloaded" "i2e"
            "10:incomplete" "i0e"
            "8:interval" "i1803e"
            "12:min interval" "i1800e"
            "5:peers"
            "l"
                "d"
                    "7:peer id" "20:-TR300Z-0123456789AB"
                    "2:ip" "7:8.8.4.4"
                    "4:port" "i53e"
                "e"
            "e"
        "e"sv;
    // clang-format on

    auto response = tr_announce_response{};
    tr_announcerParseHttpAnnounceResponse(response, IPv4Peers, LogName);
    EXPECT_EQ(1803, response.interval);
    EXPECT_EQ(1800, response.min_interval);
    EXPECT_EQ(3, response.seeders);
    EXPECT_EQ(0, response.leechers);
    EXPECT_EQ(2, response.downloads);
    EXPECT_EQ(""sv, response.errmsg);
    EXPECT_EQ(""sv, response.warning);
    EXPECT_EQ(1U, std::size(response.pex));
    EXPECT_EQ(0U, std::size(response.pex6));

    if (std::size(response.pex) == 1)
    {
        EXPECT_EQ("8.8.4.4:53"sv, response.pex[0].display_name());
    }
}

TEST_F(AnnouncerTest, parseHttpAnnounceResponseFailureReason)
{
    // clang-format off
    auto constexpr NoPeers =
        "d"
            "8:complete" "i3e"
            "14:failure reason" "6:foobar"
            "10:downloaded" "i2e"
            "10:incomplete" "i0e"
            "8:interval" "i1803e"
            "12:min interval" "i1800e"
            "5:peers" "0:"
        "e"sv;
    // clang-format on

    auto response = tr_announce_response{};
    tr_announcerParseHttpAnnounceResponse(response, NoPeers, LogName);
    EXPECT_EQ(1803, response.interval);
    EXPECT_EQ(1800, response.min_interval);
    EXPECT_EQ(3, response.seeders);
    EXPECT_EQ(0, response.leechers);
    EXPECT_EQ(2, response.downloads);
    EXPECT_EQ(0U, std::size(response.pex));
    EXPECT_EQ(0U, std::size(response.pex6));
    EXPECT_EQ("foobar"sv, response.errmsg);
    EXPECT_EQ(""sv, response.warning);
}

TEST_F(AnnouncerTest, parseHttpScrapeResponseMulti)
{
    // clang-format off
    auto constexpr ResponseBenc =
        "d"
            "5:files"
            "d"
                "20:aaaaaaaaaaaaaaaaaaaa"
                "d"
                    "8:complete" "i1e"
                    "10:incomplete" "i2e"
                    "10:downloaded" "i3e"
                "e"

                "20:bbbbbbbbbbbbbbbbbbbb"
                "d"
                    "8:complete" "i4e"
                    "10:incomplete" "i5e"
                    "10:downloaded" "i6e"
                "e"

                "20:cccccccccccccccccccc"
                "d"
                    "8:complete" "i7e"
                    "10:incomplete" "i8e"
                    "10:downloaded" "i9e"
                "e"
            "e"
        "e"sv;
    // clang-format on

    auto response = tr_scrape_response{};
    std::fill_n(std::data(response.rows[0].info_hash), std::size(response.rows[0].info_hash), std::byte{ 'a' });
    std::fill_n(std::data(response.rows[1].info_hash), std::size(response.rows[1].info_hash), std::byte{ 'b' });
    std::fill_n(std::data(response.rows[2].info_hash), std::size(response.rows[2].info_hash), std::byte{ 'c' });
    response.row_count = 3U;
    tr_announcerParseHttpScrapeResponse(response, ResponseBenc, LogName);

    EXPECT_EQ(1, response.rows[0].seeders);
    EXPECT_EQ(2, response.rows[0].leechers);
    EXPECT_EQ(3, response.rows[0].downloads);

    EXPECT_EQ(4, response.rows[1].seeders);
    EXPECT_EQ(5, response.rows[1].leechers);
    EXPECT_EQ(6, response.rows[1].downloads);

    EXPECT_EQ(7, response.rows[2].seeders);
    EXPECT_EQ(8, response.rows[2].leechers);
    EXPECT_EQ(9, response.rows[2].downloads);
}

TEST_F(AnnouncerTest, parseHttpScrapeResponseMultiWithUnexpected)
{
    // clang-format off
    auto constexpr ResponseBenc =
        "d"
            "5:files"
            "d"
                "20:aaaaaaaaaaaaaaaaaaaa"
                "d"
                    "8:complete" "i1e"
                    "10:incomplete" "i2e"
                    "10:downloaded" "i3e"
                "e"

                "20:bbbbbbbbbbbbbbbbbbbb"
                "d"
                    "8:complete" "i4e"
                    "10:incomplete" "i5e"
                    "10:downloaded" "i6e"
                "e"

                "20:cccccccccccccccccccc"
                "d"
                    "8:complete" "i7e"
                    "10:incomplete" "i8e"
                    "10:downloaded" "i9e"
                "e"

                "20:dddddddddddddddddddd"
                "d"
                    "8:complete" "i7e"
                    "10:incomplete" "i8e"
                    "10:downloaded" "i9e"
                "e"
            "e"
        "e"sv;
    // clang-format on

    auto response = tr_scrape_response{};
    std::fill_n(std::data(response.rows[0].info_hash), std::size(response.rows[0].info_hash), std::byte{ 'a' });
    std::fill_n(std::data(response.rows[1].info_hash), std::size(response.rows[1].info_hash), std::byte{ 'b' });
    std::fill_n(std::data(response.rows[2].info_hash), std::size(response.rows[2].info_hash), std::byte{ 'c' });
    response.row_count = 3U;
    tr_announcerParseHttpScrapeResponse(response, ResponseBenc, LogName);

    EXPECT_EQ(1, response.rows[0].seeders);
    EXPECT_EQ(2, response.rows[0].leechers);
    EXPECT_EQ(3, response.rows[0].downloads);

    EXPECT_EQ(4, response.rows[1].seeders);
    EXPECT_EQ(5, response.rows[1].leechers);
    EXPECT_EQ(6, response.rows[1].downloads);

    EXPECT_EQ(7, response.rows[2].seeders);
    EXPECT_EQ(8, response.rows[2].leechers);
    EXPECT_EQ(9, response.rows[2].downloads);
}

TEST_F(AnnouncerTest, parseHttpScrapeResponseMultiWithMissing)
{
    // clang-format off
    auto constexpr ResponseBenc =
        "d"
            "5:files"
            "d"
                "20:aaaaaaaaaaaaaaaaaaaa"
                "d"
                    "8:complete" "i1e"
                    "10:incomplete" "i2e"
                    "10:downloaded" "i3e"
                "e"

                "20:cccccccccccccccccccc"
                "d"
                    "8:complete" "i7e"
                    "10:incomplete" "i8e"
                    "10:downloaded" "i9e"
                "e"
            "e"
        "e"sv;
    // clang-format on

    auto response = tr_scrape_response{};
    std::fill_n(std::data(response.rows[0].info_hash), std::size(response.rows[0].info_hash), std::byte{ 'a' });
    std::fill_n(std::data(response.rows[1].info_hash), std::size(response.rows[1].info_hash), std::byte{ 'b' });
    std::fill_n(std::data(response.rows[2].info_hash), std::size(response.rows[2].info_hash), std::byte{ 'c' });
    response.row_count = 3U;
    tr_announcerParseHttpScrapeResponse(response, ResponseBenc, LogName);

    EXPECT_EQ(1, response.rows[0].seeders);
    EXPECT_EQ(2, response.rows[0].leechers);
    EXPECT_EQ(3, response.rows[0].downloads);

    EXPECT_EQ(std::nullopt, response.rows[1].seeders);
    EXPECT_EQ(std::nullopt, response.rows[1].leechers);
    EXPECT_EQ(std::nullopt, response.rows[1].downloads);

    EXPECT_EQ(7, response.rows[2].seeders);
    EXPECT_EQ(8, response.rows[2].leechers);
    EXPECT_EQ(9, response.rows[2].downloads);
}

namespace
{
class TrackerResetMockUdp final : public tr_announcer_udp
{
public:
    struct Pending
    {
        tr_announce_request request;
        tr_announce_response_func complete;
    };

    void announce(tr_announce_request const& request, tr_announce_response_func complete) override
    {
        pending.push_back({ request, std::move(complete) });
    }

    void scrape(tr_scrape_request const& request, tr_scrape_response_func complete) override
    {
        auto response = tr_scrape_response{};
        response.did_connect = true;
        response.scrape_url = request.scrape_url;
        response.row_count = request.info_hash_count;
        for (size_t i = 0; i < response.row_count; ++i)
        {
            response.rows[i].info_hash = request.info_hash[i];
        }
        complete(response);
    }

    void upkeep() override
    {
    }
    bool handle_message(uint8_t const*, size_t, struct sockaddr const*, socklen_t) override
    {
        return false;
    }
    [[nodiscard]] bool is_idle() const noexcept override
    {
        return true;
    }

    std::vector<Pending> pending;
};
} // namespace

class TrackerResetCallbackTest : public ::tr::test::SessionTest
{
protected:
    void checkReplacementTracker(bool is_private)
    {
        // The torrent is paused; only in-memory UDP tracker replies are used.
        auto* const session = session_;
        auto task = std::make_shared<std::packaged_task<void()>>(
            [session, is_private]()
            {
                session->announcer_.reset();
                auto mock = std::make_unique<TrackerResetMockUdp>();
                auto* udp = mock.get();
                session->announcer_udp_ = std::move(mock);
                session->announcer_ = tr_announcer::create(session, *udp);

                auto benc = std::string{
                    "d8:announce31:udp://first.invalid:80/announce4:infod6:lengthi1e4:name1:a"
                    "12:piece lengthi16384e6:pieces20:aaaaaaaaaaaaaaaaaaaa7:privatei"
                };
                benc += is_private ? "1eee" : "0eee";
                auto* ctor = tr_ctorNew(session);
                auto const parsed = tr_ctorSetMetainfo(ctor, benc.data(), benc.size(), nullptr);
                tr_ctorSetPaused(ctor, TR_FORCE, true);
                auto* tor = parsed ? tr_torrentNew(ctor, nullptr) : nullptr;
                tr_ctorFree(ctor);
                ASSERT_NE(nullptr, tor);
                ASSERT_EQ(is_private, tor->is_private());

                auto first = tr_socket_address::from_string("192.0.2.41:49152"sv);
                auto second = tr_socket_address::from_string("192.0.2.42:49152"sv);
                ASSERT_TRUE(first);
                ASSERT_TRUE(second);

                session->announcer_->startTorrent(tor);
                session->announcer_->upkeep();
                ASSERT_EQ(1U, udp->pending.size());
                EXPECT_EQ("udp://first.invalid:80/announce"sv, udp->pending[0].request.announce_url.sv());
                auto first_response = tr_announce_response{};
                first_response.info_hash = tor->info_hash();
                first_response.did_connect = true;
                first_response.interval = 60;
                first_response.pex.emplace_back(*first, 0U);
                udp->pending[0].complete(first_response);
                auto peers = tr_peerMgrGetPeers(tor, TR_AF_INET, TR_PEERS_INTERESTING, 20U);
                ASSERT_TRUE(std::ranges::any_of(peers, [&](auto const& peer) { return peer.socket_address == *first; }));

                ASSERT_TRUE(tr_torrentSetTrackerList(tor, "udp://second.invalid:80/announce"sv));
                session->announcer_->startTorrent(tor);
                session->announcer_->upkeep();
                ASSERT_EQ(2U, udp->pending.size());
                EXPECT_EQ("udp://second.invalid:80/announce"sv, udp->pending[1].request.announce_url.sv());
                auto second_response = tr_announce_response{};
                second_response.info_hash = tor->info_hash();
                second_response.did_connect = true;
                second_response.interval = 60;
                second_response.pex.emplace_back(*second, 0U);
                udp->pending[1].complete(second_response);

                // The tracker reply must still publish peers after tiers are reset.
                peers = tr_peerMgrGetPeers(tor, TR_AF_INET, TR_PEERS_INTERESTING, 20U);
                EXPECT_TRUE(std::ranges::any_of(peers, [&](auto const& peer) { return peer.socket_address == *second; }));
            });
        auto future = task->get_future();
        session->run_in_session_thread([task]() { (*task)(); });
        ASSERT_EQ(std::future_status::ready, future.wait_for(std::chrono::seconds{ 10 }));
        future.get();
    }
};

TEST_F(TrackerResetCallbackTest, publicTorrentPublishesPeersAfterEdit)
{
    checkReplacementTracker(false);
}

TEST_F(TrackerResetCallbackTest, privateTorrentPublishesPeersAfterEdit)
{
    checkReplacementTracker(true);
}
