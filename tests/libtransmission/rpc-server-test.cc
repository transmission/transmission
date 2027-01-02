// This file Copyright (C) Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <chrono>
#include <cstddef> // size_t
#include <cstdint> // uint16_t
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <event2/buffer.h>
#include <event2/http.h>

#include <fmt/format.h>

#include <libtransmission/transmission.h>

#include <libtransmission/quark.h>
#include <libtransmission/session.h>
#include <libtransmission/utils.h>
#include <libtransmission/variant.h>

#include "gtest/gtest.h"
#include "test-fixtures.h"

using namespace std::literals;

namespace libtransmission::test
{

// Keeps a `torrent_add` RPC pending by serving its URL from `origin_`,
// which holds the request until finishFetch() is called.
// The libevent objects live on the session thread's event base,
// so they are only used from that thread.
class RpcServerTest : public SessionTest
{
protected:
    void SetUp() override
    {
        auto* const map = settings()->get_if<tr_variant::Map>();
        map->insert_or_assign(TR_KEY_rpc_enabled, false);
        map->insert_or_assign(TR_KEY_rpc_bind_address, LocalHost);
        map->insert_or_assign(TR_KEY_rpc_whitelist_enabled, false);
        map->insert_or_assign(TR_KEY_proxy_url, ""sv); // so that fetch() ignores http_proxy

        SessionTest::SetUp();
    }

    void TearDown() override
    {
        blockingRunInSessionThread(
            [this]()
            {
                client_.reset();
                origin_.reset();
            });

        SessionTest::TearDown();
    }

    void blockingRunInSessionThread(std::function<void()> const& func) const
    {
        auto promise = std::promise<void>{};
        session_->run_in_session_thread(
            [&func, &promise]()
            {
                func();
                promise.set_value();
            });
        promise.get_future().wait();
    }

    [[nodiscard]] uint16_t pickFreePort() const
    {
        auto port = uint16_t{};
        blockingRunInSessionThread(
            [this, &port]()
            {
                auto const http = evhttp_ptr{ evhttp_new(session_->event_base()), &evhttp_free };
                port = bindToAnyPort(http.get());
            });
        return port;
    }

    void startRpcServer() const
    {
        auto const port = pickFreePort();
        ASSERT_NE(0U, port);
        tr_sessionSetRPCPort(session_, port);
        tr_sessionSetRPCEnabled(session_, true);
    }

    // Returns once the RPC is waiting on its fetch.
    void startTorrentAdd()
    {
        auto origin_port = uint16_t{};
        blockingRunInSessionThread(
            [this, &origin_port]()
            {
                origin_.reset(evhttp_new(session_->event_base()));
                evhttp_set_gencb(origin_.get(), &RpcServerTest::onFetchStarted, this);
                origin_port = bindToAnyPort(origin_.get());
            });
        ASSERT_NE(0U, origin_port);

        auto const body = fmt::format(
            R"({{"jsonrpc":"2.0","id":1,"method":"torrent_add","params":{{"paused":true,"filename":"http://{:s}:{:d}/a.torrent"}}}})",
            LocalHost,
            origin_port);
        blockingRunInSessionThread(
            [this, &body]()
            {
                client_.reset(
                    evhttp_connection_base_new(session_->event_base(), nullptr, LocalHost, tr_sessionGetRPCPort(session_)));
                auto* const req = evhttp_request_new(&RpcServerTest::onClientDone, this);
                auto* const headers = evhttp_request_get_output_headers(req);
                evhttp_add_header(headers, "Host", LocalHost);
                evhttp_add_header(headers, TR_RPC_SESSION_ID_HEADER, std::string{ session_->sessionId() }.c_str());
                evbuffer_add(evhttp_request_get_output_buffer(req), std::data(body), std::size(body));
                evhttp_make_request(client_.get(), req, EVHTTP_REQ_POST, "/transmission/rpc");
            });

        ASSERT_EQ(std::future_status::ready, fetch_started_.get_future().wait_for(Timeout));
    }

    // Returns once the RPC has handled the fetch's response.
    void finishFetch() const
    {
        auto torrent = std::vector<char>{};
        ASSERT_TRUE(tr_file_read(LIBTRANSMISSION_TEST_ASSETS_DIR "/ubuntu-20.04.4-desktop-amd64.iso.torrent", torrent));

        blockingRunInSessionThread(
            [this, &torrent]()
            {
                auto* const body = evbuffer_new();
                evbuffer_add(body, std::data(torrent), std::size(torrent));
                evhttp_send_reply(pending_fetch_, HTTP_OK, "OK", body);
                evbuffer_free(body);
            });

        // torrent_add adds the torrent and replies in one go on the session
        // thread, so the reply is done by the time the torrent is seen there
        auto const torrent_was_added = [this]()
        {
            auto n_torrents = size_t{};
            blockingRunInSessionThread([this, &n_torrents]() { n_torrents = std::size(session_->torrents()); });
            return n_torrents == 1U;
        };
        EXPECT_TRUE(waitFor(torrent_was_added, Timeout));
    }

    // The HTTP status that the RPC client got, or 0 if it was disconnected instead.
    [[nodiscard]] int clientStatus()
    {
        auto future = client_done_.get_future();
        if (future.wait_for(Timeout) != std::future_status::ready)
        {
            ADD_FAILURE() << "client is still waiting";
            return -1;
        }
        return future.get();
    }

private:
    using evhttp_ptr = std::unique_ptr<struct evhttp, decltype(&evhttp_free)>;
    using evhttp_connection_ptr = std::unique_ptr<struct evhttp_connection, decltype(&evhttp_connection_free)>;

    static auto constexpr* LocalHost = "127.0.0.1";
    static auto constexpr Timeout = 10s;

    [[nodiscard]] static uint16_t bindToAnyPort(struct evhttp* const http)
    {
        auto* const bound = evhttp_bind_socket_with_handle(http, LocalHost, 0);
        if (bound == nullptr)
        {
            return {};
        }

        auto sin = sockaddr_in{};
        auto len = socklen_t{ sizeof(sin) };
        if (getsockname(evhttp_bound_socket_get_fd(bound), reinterpret_cast<sockaddr*>(&sin), &len) != 0)
        {
            return {};
        }

        return ntohs(sin.sin_port);
    }

    static void onFetchStarted(struct evhttp_request* const req, void* const vself)
    {
        auto* const self = static_cast<RpcServerTest*>(vself);
        self->pending_fetch_ = req;
        self->fetch_started_.set_value();
    }

    static void onClientDone(struct evhttp_request* const req, void* const vself)
    {
        static_cast<RpcServerTest*>(vself)->client_done_.set_value(req != nullptr ? evhttp_request_get_response_code(req) : 0);
    }

    evhttp_ptr origin_{ nullptr, &evhttp_free };
    evhttp_connection_ptr client_{ nullptr, &evhttp_connection_free };
    struct evhttp_request* pending_fetch_ = nullptr;
    std::promise<void> fetch_started_;
    std::promise<int> client_done_;
};

TEST_F(RpcServerTest, asyncReplyReachesClient)
{
    ASSERT_NO_FATAL_FAILURE(startRpcServer());
    ASSERT_NO_FATAL_FAILURE(startTorrentAdd());
    ASSERT_NO_FATAL_FAILURE(finishFetch());
    EXPECT_EQ(HTTP_OK, clientStatus());
}

TEST_F(RpcServerTest, asyncReplyIsDroppedAfterServerStops)
{
    ASSERT_NO_FATAL_FAILURE(startRpcServer());
    ASSERT_NO_FATAL_FAILURE(startTorrentAdd());

    tr_sessionSetRPCEnabled(session_, false);
    EXPECT_EQ(0, clientStatus());

    ASSERT_NO_FATAL_FAILURE(finishFetch());
}

TEST_F(RpcServerTest, asyncReplyIsDroppedAfterServerRestarts)
{
    ASSERT_NO_FATAL_FAILURE(startRpcServer());
    ASSERT_NO_FATAL_FAILURE(startTorrentAdd());

    auto const new_port = pickFreePort();
    ASSERT_NE(0U, new_port);
    ASSERT_NE(tr_sessionGetRPCPort(session_), new_port);
    tr_sessionSetRPCPort(session_, new_port);
    EXPECT_EQ(0, clientStatus());

    ASSERT_NO_FATAL_FAILURE(finishFetch());
}

} // namespace libtransmission::test
