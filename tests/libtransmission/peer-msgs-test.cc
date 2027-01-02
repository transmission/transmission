// This file Copyright (C) 2013-2026 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef> // size_t
#include <cstdint> // uint8_t, uint32_t
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <tuple> // std::ignore, std::tuple_size_v
#include <vector>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <event2/util.h>

#include <fmt/format.h>

#include <libtransmission/transmission.h>

#include <libtransmission/block-info.h>
#include <libtransmission/crypto-utils.h>
#include <libtransmission/error.h>
#include <libtransmission/net.h>
#include <libtransmission/peer-common.h>
#include <libtransmission/peer-socket.h>
#include <libtransmission/session.h>
#include <libtransmission/torrent-ctor.h>
#include <libtransmission/torrent.h>
#include <libtransmission/tr-macros.h>
#include <libtransmission/tr-strbuf.h>
#include <libtransmission/webseed.h>

#include "gtest/gtest.h"
#include "test-fixtures.h"

using namespace std::literals;

namespace libtransmission::test
{

// Connects scripted peers to a torrent that needs only its first few blocks.
class PeerMsgsTest : public SessionTest
{
protected:
    static auto constexpr BlockSize = tr_block_info::BlockSize;

    static auto constexpr NumPieces = tr_piece_index_t{ 64U };

    // long enough to see two bandwidth pulses
    static auto constexpr TwoPulses = 1100ms;

    enum MessageId : uint8_t
    {
        Choke = 0,
        Unchoke = 1,
        Interested = 2,
        Have = 4,
        Bitfield = 5,
        Request = 6,
        Piece = 7,
        Cancel = 8,
        FextHaveAll = 14
    };

    using Message = std::vector<uint8_t>;

    struct RemotePeer
    {
        evutil_socket_t sock = -1;
        Message inbuf;
        std::vector<tr_piece_index_t> requests;
        size_t n_cancels = 0U;
        bool got_handshake = false;
        bool is_wanted = false;
    };

    void TearDown() override
    {
        for (auto const& peer : peers_)
        {
            evutil_closesocket(peer->sock);
        }
        peers_.clear();

        SessionTest::TearDown();
    }

    // --- Torrents

    // Starts a torrent that needs only its first `n_missing` blocks.
    // Its first file holds the first piece, and its second file holds the others.
    [[nodiscard]] tr_torrent* startTorrent(size_t const n_missing, std::string_view const webseed = {})
    {
        static auto constexpr Name = "almost-done"sv;

        // every byte is zero, so a block of ones fails its piece's checksum
        auto contents = std::string(n_missing * BlockSize, '\1');
        contents.resize(size_t{ NumPieces } * piece_size_, '\0');
        auto const dir = tr_pathbuf{ tr_sessionGetDownloadDir(session_), '/', Name };
        createFileWithContents(tr_pathbuf{ dir, "/a"sv }, std::string_view{ contents }.substr(0U, piece_size_));
        createFileWithContents(tr_pathbuf{ dir, "/b"sv }, std::string_view{ contents }.substr(piece_size_));

        auto const digest = tr_sha1::digest(std::string(piece_size_, '\0'));
        auto hashes = std::string{};
        for (tr_piece_index_t i = 0U; i < NumPieces; ++i)
        {
            hashes.append(reinterpret_cast<char const*>(std::data(digest)), std::size(digest));
        }

        auto benc = fmt::format(
            "d4:infod5:filesld6:lengthi{:d}e4:pathl1:aeed6:lengthi{:d}e4:pathl1:beee4:name{:d}:{:s}12:piece lengthi{:d}e6:pieces{:d}:",
            piece_size_,
            std::size(contents) - piece_size_,
            std::size(Name),
            Name,
            piece_size_,
            std::size(hashes));
        benc += hashes;
        benc += 'e';
        if (!std::empty(webseed))
        {
            benc += fmt::format("8:url-list{:d}:{:s}", std::size(webseed), webseed);
        }
        benc += 'e';

        auto* const ctor = tr_ctorNew(session_);
        auto error = tr_error{};
        EXPECT_TRUE(tr_ctorSetMetainfo(ctor, std::data(benc), std::size(benc), &error)) << error;
        tr_ctorSetPaused(ctor, TR_FORCE, true);
        ctor->set_sequential_download(TR_FORCE, true);
        auto* const tor = createTorrentAndWaitForVerifyDone(ctor);
        tr_ctorFree(ctor);
        EXPECT_EQ(n_missing * BlockSize, tr_torrentStat(tor)->leftUntilDone);

        bystander_ = zeroTorrentMagnetInit();
        tr_torrentStart(tor);
        EXPECT_TRUE(waitFor([this, tor]() { return runInSessionThread([tor]() { return tor->is_running(); }); }, 5s));
        return tor;
    }

    // --- Remote peers

    static void addUint32(Message& setme, uint32_t const val)
    {
        for (auto const shift : { 24U, 16U, 8U, 0U })
        {
            setme.push_back(static_cast<uint8_t>(val >> shift));
        }
    }

    [[nodiscard]] static constexpr uint32_t getUint32(uint8_t const* const walk) noexcept
    {
        return uint32_t{ walk[0] } << 24U | uint32_t{ walk[1] } << 16U | uint32_t{ walk[2] } << 8U | uint32_t{ walk[3] };
    }

    [[nodiscard]] static Message makeMessage(MessageId const id, Message const& payload = {})
    {
        auto msg = Message{};
        addUint32(msg, static_cast<uint32_t>(1U + std::size(payload)));
        msg.push_back(id);
        msg.insert(std::end(msg), std::begin(payload), std::end(payload));
        return msg;
    }

    [[nodiscard]] static Message makePieceMessage(tr_piece_index_t const piece, size_t const len = BlockSize)
    {
        auto payload = Message{};
        addUint32(payload, piece);
        addUint32(payload, 0U);
        payload.resize(std::size(payload) + len);
        return makeMessage(Piece, payload);
    }

    static void send(RemotePeer const& peer, Message const& msg)
    {
        auto const deadline = std::chrono::steady_clock::now() + 5s;
        auto const* walk = reinterpret_cast<char const*>(std::data(msg));
        for (auto n_left = std::size(msg); n_left != 0U;)
        {
            if (auto const n_sent = ::send(peer.sock, walk, n_left, 0); n_sent > 0)
            {
                walk += n_sent;
                n_left -= static_cast<size_t>(n_sent);
                continue;
            }

            // the socket's buffer may be smaller than the message
            ASSERT_LT(std::chrono::steady_clock::now(), deadline);
            std::this_thread::sleep_for(1ms);
        }
    }

    // Sends a message whose last byte arrives in the same read as a choke.
    static void sendWithChokeBehind(RemotePeer const& peer, Message msg)
    {
        auto last = Message{ msg.back() };
        msg.pop_back();
        send(peer, msg);
        auto const choke = makeMessage(Choke);
        last.insert(std::end(last), std::begin(choke), std::end(choke));
        send(peer, last);
    }

    // Connects a peer that unchokes us and has every piece, or just `only_piece`.
    [[nodiscard]] RemotePeer& addPeer(tr_torrent const* const tor, bool const fext = true, int const only_piece = -1)
    {
        auto socks = std::array<evutil_socket_t, 2>{ -1, -1 };
        EXPECT_EQ(0, evutil_socketpair(TR_IF_WIN32(AF_INET, AF_UNIX), SOCK_STREAM, 0, std::data(socks)));
        EXPECT_EQ(0, evutil_make_socket_nonblocking(socks[0]));
        EXPECT_EQ(0, evutil_make_socket_nonblocking(socks[1]));

        auto& peer = *peers_.emplace_back(std::make_unique<RemotePeer>());
        peer.sock = socks[1];

        auto const n_peers = std::size(peers_);
        auto const address = tr_address::from_string(fmt::format("127.0.0.{:d}", n_peers + 1U));
        EXPECT_TRUE(address);
        auto const socket_address = tr_socket_address{ *address, tr_port::from_host(8080) };
        runInSessionThread(
            [this, &socks, &socket_address]()
            {
                session_->addIncoming({ session_, socket_address, static_cast<tr_socket_t>(socks[0]) });
                return true;
            });

        auto handshake = Message{};
        for (auto const ch : "\023BitTorrent protocol"sv)
        {
            handshake.push_back(static_cast<uint8_t>(ch));
        }
        handshake.resize(std::size(handshake) + 8U);
        handshake.back() = fext ? 4U : 0U;
        for (auto const byte : tor->info_hash())
        {
            handshake.push_back(static_cast<uint8_t>(byte));
        }
        handshake.resize(std::size(handshake) + std::tuple_size_v<tr_peer_id_t>, static_cast<uint8_t>(n_peers));
        send(peer, handshake);

        send(peer, makeMessage(Unchoke));
        if (only_piece >= 0)
        {
            auto payload = Message{};
            addUint32(payload, static_cast<uint32_t>(only_piece));
            send(peer, makeMessage(Have, payload));
        }
        else if (fext)
        {
            send(peer, makeMessage(FextHaveAll));
        }
        else
        {
            send(peer, makeMessage(Bitfield, Message(NumPieces / 8U, 0xFFU)));
        }

        // We get interested in new peers every ten seconds, or soon after any torrent starts.
        EXPECT_TRUE(waitFor([tor, n_peers]() { return countUnchokingPeers(tor) == n_peers; }, 5s));
        runInSessionThread(
            [this]()
            {
                tr_torrentStop(bystander_);
                tr_torrentStart(bystander_);
                return true;
            });
        EXPECT_TRUE(waitFor(
            [&peer]()
            {
                readMessages(peer);
                return peer.is_wanted;
            },
            5s));
        return peer;
    }

    static void readMessages(RemotePeer& peer)
    {
        auto buf = std::array<char, 4096>{};
        for (;;)
        {
            auto const n_read = recv(peer.sock, std::data(buf), std::size(buf), 0);
            if (n_read <= 0)
            {
                break;
            }
            peer.inbuf.insert(std::end(peer.inbuf), std::begin(buf), std::begin(buf) + n_read);
        }

        auto& inbuf = peer.inbuf;

        if (!peer.got_handshake)
        {
            static auto constexpr HandshakeSize = size_t{ 68U };
            if (std::size(inbuf) < HandshakeSize)
            {
                return;
            }
            inbuf.erase(std::begin(inbuf), std::begin(inbuf) + HandshakeSize);
            peer.got_handshake = true;
        }

        while (std::size(inbuf) >= 4U)
        {
            auto const len = size_t{ getUint32(std::data(inbuf)) };
            if (std::size(inbuf) < 4U + len)
            {
                return;
            }

            if (len != 0U)
            {
                switch (inbuf[4])
                {
                case Interested:
                    peer.is_wanted = true;
                    break;
                case Request:
                    peer.requests.push_back(getUint32(std::data(inbuf) + 5U));
                    break;
                case Cancel:
                    ++peer.n_cancels;
                    break;
                default:
                    break;
                }
            }
            inbuf.erase(std::begin(inbuf), std::begin(inbuf) + 4U + len);
        }
    }

    // how many requests the peers have got in all
    [[nodiscard]] size_t countRequests()
    {
        auto n_requests = size_t{};
        for (auto const& peer : peers_)
        {
            readMessages(*peer);
            n_requests += std::size(peer->requests);
        }
        return n_requests;
    }

    [[nodiscard]] bool waitForRequests(size_t const n_requests)
    {
        return waitFor([this, n_requests]() { return countRequests() == n_requests; }, 5s);
    }

    // Sends bursts of `n_blocks` blocks that we have until `test` passes.
    // They count towards the peer's speed, which is over the last two seconds,
    // so a burst makes it `n_blocks / 2` blocks per second.
    [[nodiscard]] static bool waitForAtSpeed(RemotePeer const& peer, size_t const n_blocks, std::function<bool()> const& test)
    {
        auto const msg = makePieceMessage(NumPieces - 1U);
        for (auto n_bursts = 0; n_bursts < 4; ++n_bursts)
        {
            for (size_t i = 0U; i < n_blocks; ++i)
            {
                send(peer, msg);
            }

            // long enough that bursts don't add up
            if (waitFor(test, 2500ms))
            {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] static size_t countUnchokingPeers(tr_torrent const* const tor)
    {
        auto n_peers = size_t{};
        auto* const stats = tr_torrentPeers(tor, &n_peers);
        auto const n_unchoking = std::count_if(stats, stats + n_peers, [](auto const& peer) { return !peer.clientIsChoked; });
        tr_torrentPeersFree(stats, n_peers);
        return static_cast<size_t>(n_unchoking);
    }

    // stats of the torrent's only peer
    [[nodiscard]] static tr_peer_stat getPeerStat(tr_torrent const* const tor)
    {
        auto n_peers = size_t{};
        auto* const stats = tr_torrentPeers(tor, &n_peers);
        EXPECT_EQ(1U, n_peers);
        auto const ret = n_peers != 0U ? stats[0] : tr_peer_stat{};
        tr_torrentPeersFree(stats, n_peers);
        return ret;
    }

    // by default, each piece is one block
    uint32_t piece_size_ = BlockSize;

    std::vector<std::unique_ptr<RemotePeer>> peers_;
    tr_torrent* bystander_ = nullptr;
};

TEST_F(PeerMsgsTest, secondPeerRacesForTheLastBlocks)
{
    auto* const tor = startTorrent(2U);
    auto const& first = addPeer(tor);
    ASSERT_TRUE(waitForRequests(2U));

    // a peer without a known speed gets one block at a time
    auto const& second = addPeer(tor);
    ASSERT_TRUE(waitForRequests(3U));
    EXPECT_FALSE(waitFor([this]() { return countRequests() != 3U; }, TwoPulses));

    // the first copy wins
    send(second, makePieceMessage(second.requests.front()));
    EXPECT_TRUE(waitFor([this, &first]() { return countRequests() == 4U && first.n_cancels == 1U; }, 5s));
    EXPECT_NE(second.requests.front(), second.requests.back());
}

TEST_F(PeerMsgsTest, slowPeerGetsOneSecondOfDuplicates)
{
    auto* const tor = startTorrent(6U);
    auto const& first = addPeer(tor);
    ASSERT_TRUE(waitForRequests(6U));

    // 3 blocks per second is 48 KiB/s
    auto const& second = addPeer(tor);
    EXPECT_TRUE(waitForAtSpeed(second, 6U, [this]() { return countRequests() == 9U; }));
    EXPECT_FALSE(waitFor([this]() { return countRequests() != 9U; }, TwoPulses));
    EXPECT_EQ(3U, std::size(second.requests));
    EXPECT_EQ(0U, first.n_cancels);
}

TEST_F(PeerMsgsTest, fastPeerGetsTwoSecondsOfDuplicatesAndOneOfTakeovers)
{
    // two slow peers share piece 5
    auto* const tor = startTorrent(7U);
    auto const& slow1 = addPeer(tor);
    ASSERT_TRUE(waitForRequests(7U));
    auto const& slow2 = addPeer(tor, true, 5);
    ASSERT_TRUE(waitForRequests(8U));

    // 5 blocks per second leaves room for the six second copies,
    // and then none for taking piece 5 over
    auto const& fast1 = addPeer(tor);
    EXPECT_TRUE(waitForAtSpeed(fast1, 10U, [this]() { return countRequests() == 14U; }));
    EXPECT_EQ(6U, std::size(fast1.requests));
    EXPECT_EQ(0U, std::count(std::begin(fast1.requests), std::end(fast1.requests), 5U));
    EXPECT_EQ(0U, slow1.n_cancels + slow2.n_cancels);

    // 4 blocks per second is just fast enough to take piece 5 from an idle peer
    auto const& fast2 = addPeer(tor, true, 5);
    EXPECT_FALSE(waitFor([this]() { return countRequests() != 14U; }, TwoPulses));
    EXPECT_TRUE(waitForAtSpeed(
        fast2,
        8U,
        [this, &slow1, &slow2]() { return countRequests() == 15U && slow1.n_cancels + slow2.n_cancels == 1U; }));
    EXPECT_EQ((std::vector<tr_piece_index_t>{ 5U }), fast2.requests);
    EXPECT_EQ(0U, fast1.n_cancels);
}

TEST_F(PeerMsgsTest, blockInTwoPiecesIsDuplicatedOnlyByAPeerThatHasBoth)
{
    // block 1 is in pieces 0 and 1
    piece_size_ = BlockSize / 2U * 3U;
    auto* const tor = startTorrent(3U);
    std::ignore = addPeer(tor);
    ASSERT_TRUE(waitForRequests(4U));

    auto const& second = addPeer(tor, true, 0);
    EXPECT_TRUE(waitForRequests(5U));
    EXPECT_EQ((std::vector<tr_piece_index_t>{ 0U }), second.requests);
}

TEST_F(PeerMsgsTest, blockThatAWebseedIsFetchingIsNotDuplicated)
{
    // a server that never replies
    auto const sock = tr_netBindTCP(*tr_address::from_string("127.0.0.1"), tr_port{}, true);
    ASSERT_NE(TR_BAD_SOCKET, sock);
    ASSERT_EQ(0, listen(sock, 8));
    auto addr = sockaddr_in{};
    auto addrlen = socklen_t{ sizeof(addr) };
    ASSERT_EQ(0, getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &addrlen));

    auto* const tor = startTorrent(2U, fmt::format("http://127.0.0.1:{:d}/", ntohs(addr.sin_port)));
    ASSERT_TRUE(waitFor(
        [this, tor]() { return runInSessionThread([tor]() { return tr_torrentWebseed(tor, 0U).is_downloading; }); },
        5s));

    std::ignore = addPeer(tor);
    EXPECT_FALSE(waitFor([this]() { return countRequests() != 0U; }, TwoPulses));

    tr_net_close_socket(sock);
}

// A banned webseed's tasks never finish, so its blocks are
// reported as rejected for others to request.
TEST_F(PeerMsgsTest, bannedWebseedRejectsItsRequests)
{
    auto* const tor = startTorrent(4U);

    runInSessionThread(
        [tor]()
        {
            static auto constexpr CountRejected = [](tr_peer* /*peer*/, tr_peer_event const& event, void* const vcount)
            {
                if (event.type == tr_peer_event::Type::ClientGotRej)
                {
                    ++*static_cast<size_t*>(vcount);
                }
            };

            // nothing listens there
            auto n_rejected = size_t{};
            auto const webseed = tr_webseed::create(*tor, "http://127.0.0.1:1/"sv, CountRejected, &n_rejected);
            auto const span = tr_block_span_t{ 1U, 4U };
            webseed->request_blocks(&span, 1U);
            EXPECT_EQ(3U, webseed->active_requests.count());

            webseed->ban();
            EXPECT_EQ(3U, n_rejected);
            EXPECT_EQ(0U, webseed->active_requests.count());
            return true;
        });
}

// Without the fast extension, a choke drops our requests.
TEST_F(PeerMsgsTest, chokingPeersBlocksAreRequestedOnceFromAnother)
{
    auto* const tor = startTorrent(2U);
    auto const& choking = addPeer(tor, false);
    ASSERT_TRUE(waitForRequests(2U));
    auto const& other = addPeer(tor);
    ASSERT_TRUE(waitForRequests(3U));

    // the other peer still has our request for one of the blocks
    send(choking, makeMessage(Choke));
    EXPECT_TRUE(waitForRequests(4U));
    EXPECT_FALSE(waitFor([this]() { return countRequests() != 4U; }, TwoPulses));
    EXPECT_NE(other.requests.front(), other.requests.back());
}

// A block can arrive after another peer's copy of it did.
TEST_F(PeerMsgsTest, messageBehindALateBlockIsRead)
{
    auto* const tor = startTorrent(2U);
    auto const& peer = addPeer(tor);
    ASSERT_TRUE(waitForRequests(2U));

    auto const late = makePieceMessage(peer.requests.front());
    send(peer, late);
    ASSERT_TRUE(waitFor([tor]() { return getPeerStat(tor).activeReqsToPeer == 1U; }, 5s));

    sendWithChokeBehind(peer, late);
    EXPECT_TRUE(waitFor([tor]() { return getPeerStat(tor).clientIsChoked; }, 5s));
}

// A message can hold just part of a block.
TEST_F(PeerMsgsTest, messageBehindAPartialBlockIsRead)
{
    auto* const tor = startTorrent(1U);
    auto const& peer = addPeer(tor);
    ASSERT_TRUE(waitForRequests(1U));

    sendWithChokeBehind(peer, makePieceMessage(0U, BlockSize / 2U));
    EXPECT_TRUE(waitFor([tor]() { return getPeerStat(tor).clientIsChoked; }, 5s));
}

// A block that arrives while it's unwanted is dropped.
TEST_F(PeerMsgsTest, droppedBlockIsRequestedAgainOnceReselected)
{
    static auto constexpr File = tr_file_index_t{ 0U };

    auto* const tor = startTorrent(2U);
    auto const& peer = addPeer(tor);
    ASSERT_TRUE(waitForRequests(2U));

    tr_torrentSetFileDLs(tor, &File, 1U, false);
    send(peer, makePieceMessage(0U));
    ASSERT_TRUE(waitFor([tor]() { return getPeerStat(tor).activeReqsToPeer == 1U; }, 5s));

    tr_torrentSetFileDLs(tor, &File, 1U, true);
    ASSERT_TRUE(waitForRequests(3U));
    EXPECT_EQ(0U, peer.requests.back());
}

} // namespace libtransmission::test
