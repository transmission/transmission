// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <bit>
#include <bitset>
#include <cerrno>
#include <cstddef>
#include <cstdint> // uint8_t, uint32_t, int64_t
#include <ctime>
#include <deque>
#include <iterator>
#include <list>
#include <memory> // std::unique_ptr
#include <optional>
#include <queue>
#include <ratio>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <small/vector.hpp>

#include "libtransmission/bep55-holepunch.h"
#include "libtransmission/bitfield.h"
#include "libtransmission/block-info.h"
#include "libtransmission/clients.h"
#include "libtransmission/crypto-utils.h"
#include "libtransmission/inout.h"
#include "libtransmission/interned-string.h"
#include "libtransmission/log.h"
#include "libtransmission/peer-common.h"
#include "libtransmission/peer-io.h"
#include "libtransmission/peer-mgr.h"
#include "libtransmission/peer-msgs.h"
#include "libtransmission/quark.h"
#include "libtransmission/session.h"
#include "libtransmission/string-utils.h"
#include "libtransmission/timer.h"
#include "libtransmission/torrent-magnet.h"
#include "libtransmission/torrent.h"
#include "libtransmission/tr-assert.h"
#include "libtransmission/tr-buffer.h"
#include "libtransmission/types.h"
#include "libtransmission/variant.h"
#include "libtransmission/version.h"

struct tr_error;

#ifndef EBADMSG
#define EBADMSG EINVAL
#endif

using namespace std::literals;

namespace
{
// initial capacity is big enough to hold a BtPeerMsgs::Piece message
using MessageBuffer = tr::StackBuffer<tr_block_info::BlockSize + 16U, std::byte, std::ratio<5, 1>>;
using MessageReader = tr::BufferReader<std::byte>;
using MessageWriter = tr::BufferWriter<std::byte>;

// these values are hardcoded by various BEPs as noted
namespace BtPeerMsgs
{
// https://www.bittorrent.org/beps/bep_0003.html#peer-messages
auto constexpr Choke = uint8_t{ 0 };
auto constexpr Unchoke = uint8_t{ 1 };
auto constexpr Interested = uint8_t{ 2 };
auto constexpr NotInterested = uint8_t{ 3 };
auto constexpr Have = uint8_t{ 4 };
auto constexpr Bitfield = uint8_t{ 5 };
auto constexpr Request = uint8_t{ 6 };
auto constexpr Piece = uint8_t{ 7 };
auto constexpr Cancel = uint8_t{ 8 };

// https://www.bittorrent.org/beps/bep_0005.html#bittorrent-protocol-extension
auto constexpr DhtPort = uint8_t{ 9 };

// https://www.bittorrent.org/beps/bep_0006.html
auto constexpr FextSuggest = uint8_t{ 13 };
auto constexpr FextHaveAll = uint8_t{ 14 };
auto constexpr FextHaveNone = uint8_t{ 15 };
auto constexpr FextReject = uint8_t{ 16 };
auto constexpr FextAllowedFast = uint8_t{ 17 };

// https://www.bittorrent.org/beps/bep_0010.html
// see also LtepMessageIds below
auto constexpr Ltep = uint8_t{ 20 };

// https://www.bittorrent.org/beps/bep_0052.html
auto constexpr HashRequest = uint8_t{ 21 };
auto constexpr Hashes = uint8_t{ 22 };
auto constexpr HashReject = uint8_t{ 23 };

[[nodiscard]] constexpr std::string_view debug_name(uint8_t type) noexcept
{
    switch (type)
    {
    case Bitfield:
        return "bitfield"sv;
    case Cancel:
        return "cancel"sv;
    case Choke:
        return "choke"sv;
    case FextAllowedFast:
        return "fext-allow-fast"sv;
    case FextHaveAll:
        return "fext-have-all"sv;
    case FextHaveNone:
        return "fext-have-none"sv;
    case FextReject:
        return "fext-reject"sv;
    case FextSuggest:
        return "fext-suggest"sv;
    case Have:
        return "have"sv;
    case HashRequest:
        return "hash request"sv;
    case Hashes:
        return "hashes"sv;
    case HashReject:
        return "hash reject"sv;
    case Interested:
        return "interested"sv;
    case Ltep:
        return "ltep"sv;
    case NotInterested:
        return "not-interested"sv;
    case Piece:
        return "piece"sv;
    case DhtPort:
        return "dht-port"sv;
    case Request:
        return "request"sv;
    case Unchoke:
        return "unchoke"sv;
    default:
        return "unknown"sv;
    }
}

} // namespace BtPeerMsgs

namespace LtepMessages
{

// https://www.bittorrent.org/beps/bep_0010.html
auto constexpr Handshake = uint8_t{ 0 };

} // namespace LtepMessages

// https://www.bittorrent.org/beps/bep_0010.html
// Client-defined extension message IDs that we tell peers about
// in the LTEP handshake and will respond to when sent in an LTEP
// message.
enum LtepMessageIds : uint8_t
{
    // we support peer exchange (bep 11)
    // https://www.bittorrent.org/beps/bep_0011.html
    UT_PEX_ID = 1,

    // we support holepunch (bep 55)
    // https://www.bittorrent.org/beps/bep_0055.html
    UT_HOLEPUNCH_ID = bep55::LtepExtensionId,

    // we support sending metadata files (bep 9)
    // https://www.bittorrent.org/beps/bep_0009.html
    // see also MetadataMsgType below
    UT_METADATA_ID = 3,
};

// https://www.bittorrent.org/beps/bep_0009.html
namespace MetadataMsgType
{

auto constexpr Request = 0;
auto constexpr Data = 1;
auto constexpr Reject = 2;

} // namespace MetadataMsgType

auto constexpr MinChokePeriodSec = time_t{ 10 };

// idle seconds before we send a keepalive
auto constexpr KeepaliveIntervalSecs = time_t{ 100 };

auto constexpr MetadataReqQ = size_t{ 64U };

auto constexpr PeerReqQDefault = 500U;

// when we're making requests from another peer,
// batch them together to send enough requests to
// meet our bandwidth goals for the next N seconds
auto constexpr RequestBufSecs = time_t{ 10 };

// ---

auto constexpr MaxPexPeerCount = size_t{ 50U };

// ---

struct peer_request
{
    uint32_t index = 0;
    uint32_t offset = 0;
    uint32_t length = 0;

    [[nodiscard]] auto constexpr operator==(peer_request const& that) const noexcept
    {
        return this->index == that.index && this->offset == that.offset && this->length == that.length;
    }

    [[nodiscard]] static auto from_block(tr_torrent const& tor, tr_block_index_t block) noexcept
    {
        auto const loc = tor.block_loc(block);
        return peer_request{ .index = loc.piece, .offset = loc.piece_offset, .length = tor.block_size(block) };
    }
};

// ---

/* this is raw, unchanged data from the peer regarding
 * the current message that it's sending us. */
struct tr_incoming
{
    std::optional<uint32_t> length; // the full message payload length. Includes the +1 for id length
    std::optional<uint8_t> id; // the protocol message, e.g. BtPeerMsgs::Piece
    MessageBuffer payload;

    struct incoming_piece_data
    {
        incoming_piece_data(tr_block_index_t block_in, uint32_t block_size)
            : block{ block_in }
            , block_size_{ block_size }
        {
            buf.resize(block_size);
        }

        [[nodiscard]] bool add_span(size_t begin, size_t end)
        {
            if (begin > end || end > block_size_)
            {
                return false;
            }

            for (; begin < end; ++begin)
            {
                have_.set(begin);
            }

            return true;
        }

        [[nodiscard]] auto has_all() const noexcept
        {
            return have_.count() >= block_size_;
        }

        tr_block_index_t const block;
        std::vector<uint8_t> buf;

    private:
        std::bitset<tr_block_info::BlockSize> have_;
        uint32_t const block_size_;
    };

    // Blocks arriving in more than one Piece message, oldest first.
    // A peer sends a block's parts back to back, so one that still waits
    // for parts while newer blocks arrive was most likely abandoned.
    // Starting one more than MaxPartialBlocks drops the oldest.
    static constexpr auto MaxPartialBlocks = size_t{ 8U };
    std::list<incoming_piece_data> blocks;
};

#define myLogMacro(msgs, level, text) \
    do \
    { \
        if (tr_logLevelIsActive(level)) \
        { \
            tr_logAddMessage( \
                __FILE__, \
                __LINE__, \
                (level), \
                fmt::format("{:s} [{:s}]: {:s}", (msgs)->display_name(), (msgs)->user_agent().sv(), text), \
                (msgs)->tor_.name()); \
        } \
    } while (0)

#define logdbg(msgs, text) myLogMacro(msgs, TR_LOG_DEBUG, text)
#define logtrace(msgs, text) myLogMacro(msgs, TR_LOG_TRACE, text)
#define logwarn(msgs, text) myLogMacro(msgs, TR_LOG_WARN, text)

using ReadResult = std::pair<ReadState, size_t /*n_piece_data_bytes_read*/>;

/**
 * Low-level communication state information about a connected peer.
 *
 * This structure remembers the low-level protocol states that we're
 * in with this peer, such as active requests, pex messages, and so on.
 * Its fields are all private to peer-msgs.c.
 *
 * Data not directly involved with sending & receiving messages is
 * stored in tr_peer, where it can be accessed by both peermsgs and
 * the peer manager.
 *
 * @see tr_peer
 * @see tr_peer_info
 */
class tr_peerMsgsImpl final
    : public tr_peerMsgs
    , public std::enable_shared_from_this<tr_peerMsgsImpl>
{
public:
    tr_peerMsgsImpl(
        tr_torrent& torrent_in,
        std::shared_ptr<tr_peer_info> peer_info_in,
        std::shared_ptr<tr_peerIo> io_in,
        tr_peer_id_t peer_id,
        tr_peer_callback_bt callback,
        void* callback_data)
        : tr_peerMsgs{ torrent_in,           std::move(peer_info_in), peer_id, io_in->is_encrypted(),
                       io_in->is_incoming(), io_in->is_utp() }
        , tor_{ torrent_in }
        , io_{ std::move(io_in) }
        , have_{ torrent_in.piece_count() }
        , callback_{ callback }
        , callback_data_{ callback_data }
    {
        if (io_->supports_ltep())
        {
            send_ltep_handshake();
        }

        protocol_send_bitfield();

        if (session->allowsDHT() && io_->supports_dht())
        {
            protocol_send_dht_port(session->udpPort());
        }

        io_->set_callbacks(can_read, did_write, got_error, this);
        update_desired_request_count();

        update_active();
    }

    tr_peerMsgsImpl(tr_peerMsgsImpl&&) = delete;
    tr_peerMsgsImpl(tr_peerMsgsImpl const&) = delete;
    tr_peerMsgsImpl& operator=(tr_peerMsgsImpl&&) = delete;
    tr_peerMsgsImpl& operator=(tr_peerMsgsImpl const&) = delete;

    ~tr_peerMsgsImpl() override
    {
        set_active(tr_direction::Up, false);
        set_active(tr_direction::Down, false);

        logtrace(this, "in ~tr_peerMsgsImpl");
        if (io_)
        {
            io_->clear();
        }
    }

    // ---

    [[nodiscard]] Speed get_piece_speed(uint64_t now, tr_direction dir) const override
    {
        return io_->get_piece_speed(now, dir);
    }

    [[nodiscard]] size_t active_req_count(tr_direction dir) const noexcept override
    {
        switch (dir)
        {
        case tr_direction::ClientToPeer: // requests we sent
            return active_requests.count();

        case tr_direction::PeerToClient: // requests they sent
            return std::size(peer_requested_);

        default:
            TR_ASSERT(0);
            return {};
        }
    }

    [[nodiscard]] tr_socket_address socket_address() const override
    {
        return io_->socket_address();
    }

    [[nodiscard]] bool is_v2_swarm() const noexcept override
    {
        return tor_.metainfo().is_v2_swarm(io_->torrent_hash());
    }

    [[nodiscard]] bool can_exchange_payload() const noexcept
    {
        return !is_v2_swarm() || (tor_.has_metainfo() && !tor_.metainfo().needs_v2_hashes());
    }

    [[nodiscard]] std::string display_name() const override
    {
        return socket_address().display_name();
    }

    [[nodiscard]] tr_bitfield const& has() const noexcept override
    {
        return have_;
    }

    // ---

    void ban() override
    {
        peer_info->ban();
        disconnect_soon();
    }

    void on_torrent_got_metainfo() noexcept override
    {
        // A peer may not be interesting to us anymore after
        // sending us metadata, so do a status update
        update_active();
    }

    void cancel_block_request(tr_block_index_t block)
    {
        cancels_sent_to_peer.add(tr_time(), 1);
        active_requests.unset(block);
        publish(tr_peer_event::SentCancel(tor_.block_info(), block));
        protocol_send_cancel(peer_request::from_block(tor_, block));
    }

    void maybe_cancel_block_request(tr_block_index_t block) override
    {
        if (active_requests.test(block))
        {
            cancel_block_request(block);
        }
    }

    void set_choke(bool peer_is_choked) override
    {
        auto const now = tr_time();
        auto const fibrillation_time = now - MinChokePeriodSec;

        if (choke_changed_at_ > fibrillation_time)
        {
            logtrace(this, fmt::format("Not changing choke to {} to avoid fibrillation", peer_is_choked));
        }
        else if (this->peer_is_choked() != peer_is_choked)
        {
            set_peer_choked(peer_is_choked);

            // https://www.bittorrent.org/beps/bep_0006.html#reject-request
            // A peer SHOULD choke first and then reject requests so that
            // the peer receiving the choke does not re-request the pieces.
            protocol_send_choke(peer_is_choked);
            if (peer_is_choked)
            {
                reject_all_requests();
            }

            choke_changed_at_ = now;
            update_active(tr_direction::ClientToPeer);
        }
    }

    void pulse() override;

    void on_piece_completed(tr_piece_index_t piece) override
    {
        if (can_exchange_payload())
        {
            protocol_send_have(piece);
        }

        // since we have more pieces now, we might not be interested in this peer
        update_interest();
    }

    void set_interested(bool interested) override
    {
        if (client_is_interested() != interested)
        {
            set_client_interested(interested);
            protocol_send_interest(interested);
            update_active(tr_direction::PeerToClient);

            // make sure this is after we send the "interested" msg
            update_desired_request_count();
            maybe_send_block_requests();
        }
    }

    // ---

    void request_blocks(tr_block_span_t const* block_spans, size_t n_spans) override
    {
        TR_ASSERT(tor_.client_can_download());
        TR_ASSERT(client_is_interested());
        TR_ASSERT(!client_is_choked());

        auto const timeout = tr_time() + RequestTimeoutSecs;
        for (auto const *span = block_spans, *span_end = span + n_spans; span != span_end; ++span)
        {
            auto const [block_begin, block_end] = *span;
            for (auto block = block_begin; block < block_end; ++block)
            {
                // Note that requests can't cross over a piece boundary.
                // So if a piece isn't evenly divisible by the block size,
                // we need to split our block request info per-piece chunks.
                auto const byte_begin = tor_.block_loc(block).byte;
                auto const block_size = tor_.block_size(block);
                auto const byte_end = byte_begin + block_size;
                for (auto offset = byte_begin; offset < byte_end;)
                {
                    auto const loc = tor_.byte_loc(offset);
                    auto const left_in_block = block_size - loc.block_offset;
                    auto const left_in_piece = tor_.piece_size(loc.piece) - loc.piece_offset;
                    auto const req_len = std::min(left_in_block, left_in_piece);
                    protocol_send_request({ .index = loc.piece, .offset = loc.piece_offset, .length = req_len });
                    offset += req_len;
                }

                request_timeouts_.emplace_back(block, timeout);
            }

            active_requests.set_span(block_begin, block_end);
            publish(tr_peer_event::SentRequest(tor_.block_info(), *span));
        }
    }

    void update_active()
    {
        update_active(tr_direction::ClientToPeer);
        update_active(tr_direction::PeerToClient);
    }

    void update_active(tr_direction direction)
    {
        set_active(direction, calculate_active(direction));
    }

    [[nodiscard]] bool calculate_active(tr_direction direction) const
    {
        if (direction == tr_direction::ClientToPeer)
        {
            return peer_is_interested() && !peer_is_choked();
        }

        // tr_direction::PeerToClient

        if (!tor_.has_metainfo())
        {
            return true;
        }

        auto const active = client_is_interested() && !client_is_choked();
        TR_ASSERT(!active || !tor_.is_done());
        return active;
    }

    [[nodiscard]] bool can_ut_holepunch() const noexcept override
    {
        return tor_.allows_holepunch() && ut_holepunch_id_ != 0U;
    }

    void send_ut_holepunch(bep55::MsgType const msg_type, tr_socket_address const& addr, bep55::ErrorCode const err_code)
        override
    {
        auto payload = tr::StackBuffer<bep55::PayloadFullIPv6>{};
        if (can_ut_holepunch() && bep55::encode(payload, msg_type, addr, err_code))
        {
            protocol_send_message(BtPeerMsgs::Ltep, ut_holepunch_id_, payload);
        }
    }

private:
    // ---

    void update_interest()
    {
        // TODO(ckerr) -- might need to poke the mgr on startup

        // additional note (tearfur)
        // by "poke the mgr", Charles probably meant calling isPeerInteresting(),
        // then pass the result to set_interesting()
    }

    // ---

    [[nodiscard]] bool is_valid_request(peer_request const& req) const;

    void reject_all_requests()
    {
        auto& queue = peer_requested_;

        if (auto const must_send_rej = io_->supports_fext(); must_send_rej)
        {
            std::ranges::for_each(queue, [this](peer_request const& req) { protocol_send_reject(req); });
        }

        queue.clear();
    }

    [[nodiscard]] bool can_add_request_from_peer(peer_request const& req);

    void on_peer_made_request(peer_request const& req)
    {
        if (can_add_request_from_peer(req))
        {
            peer_requested_.emplace_back(req);

            fill_output_buffer(tr_time(), tr_time_msec());
        }
        else if (io_->supports_fext())
        {
            protocol_send_reject(req);
        }
    }

    // how many blocks could we request from this peer right now?
    [[nodiscard]] size_t max_available_reqs() const;

    void update_desired_request_count()
    {
        desired_request_count_ = max_available_reqs();
    }

    void maybe_send_block_requests();

    void check_request_timeout(time_t now);

    [[nodiscard]] constexpr auto client_reqq() const noexcept
    {
        return session->reqq();
    }

    // ---

    [[nodiscard]] constexpr bool can_xfer_metadata() const noexcept
    {
        return tor_.is_public() && ut_metadata_id_ != 0U;
    }

    [[nodiscard]] std::optional<int64_t> pop_next_metadata_request()
    {
        auto& reqs = peer_requested_metadata_pieces_;

        if (std::empty(reqs))
        {
            return {};
        }

        auto next = reqs.front();
        reqs.pop();
        return next;
    }

    void maybe_send_metadata_requests(time_t now) const;
    void maybe_send_v2_hash_request(time_t now);
    ReadResult process_v2_hash_message(uint8_t id, MessageReader& payload);
    [[nodiscard]] size_t add_next_metadata_piece();
    [[nodiscard]] size_t add_next_block(time_t now_sec, uint64_t now_msec);

    [[nodiscard]] size_t fill_output_buffer_impl(time_t now_sec, uint64_t now_msec);
    void fill_output_buffer(time_t now_sec, uint64_t now_msec)
    {
        while (fill_output_buffer_impl(now_sec, now_msec) != 0U)
        {
        }
    }

    // ---

    void send_ltep_handshake();
    void parse_ltep_handshake(MessageReader& payload);
    void parse_ut_metadata(MessageReader& payload_in);
    void parse_ut_pex(MessageReader& payload);
    void parse_ut_holepunch(MessageReader& payload);
    void parse_ltep(MessageReader& payload);

    [[nodiscard]] constexpr bool can_send_ut_pex() const noexcept
    {
        // only send pex if both the torrent and peer support it
        return tor_.allows_pex() && ut_pex_id_ != 0U;
    }

    void send_ut_pex();

    tr_error_code_t client_got_block(std::span<uint8_t const> block_data, tr_block_index_t block);
    ReadResult read_piece_data(MessageReader& payload);
    ReadResult process_peer_message(uint8_t id, MessageReader& payload);

    // ---

    size_t protocol_send_keepalive() const; // NOLINT(modernize-use-nodiscard)

    template<typename... Args>
    size_t protocol_send_message(uint8_t type, Args const&... args) const;

    size_t protocol_send_reject(peer_request const& req) const // NOLINT(modernize-use-nodiscard)
    {
        TR_ASSERT(io_->supports_fext());
        return protocol_send_message(BtPeerMsgs::FextReject, req.index, req.offset, req.length);
    }

    size_t protocol_send_cancel(peer_request const& req) const // NOLINT(modernize-use-nodiscard)
    {
        return protocol_send_message(BtPeerMsgs::Cancel, req.index, req.offset, req.length);
    }

    size_t protocol_send_request(peer_request const& req) const // NOLINT(modernize-use-nodiscard)
    {
        TR_ASSERT(is_valid_request(req));
        return protocol_send_message(BtPeerMsgs::Request, req.index, req.offset, req.length);
    }

    size_t protocol_send_dht_port(tr_port const port) const // NOLINT(modernize-use-nodiscard)
    {
        return protocol_send_message(BtPeerMsgs::DhtPort, port.host());
    }

    size_t protocol_send_have(tr_piece_index_t const index) const // NOLINT(modernize-use-nodiscard)
    {
        static_assert(sizeof(tr_piece_index_t) == sizeof(uint32_t));
        return protocol_send_message(BtPeerMsgs::Have, index);
    }

    size_t protocol_send_choke(bool const choke) const // NOLINT(modernize-use-nodiscard)
    {
        return protocol_send_message(choke ? BtPeerMsgs::Choke : BtPeerMsgs::Unchoke);
    }

    void protocol_send_interest(bool const b) const
    {
        protocol_send_message(b ? BtPeerMsgs::Interested : BtPeerMsgs::NotInterested);
    }

    void protocol_send_bitfield();

    // ---

    void publish(tr_peer_event const& peer_event)
    {
        if (callback_ != nullptr)
        {
            (*callback_)(this, peer_event, callback_data_);
        }
    }

    // ---

    ReadResult can_read_impl(tr_peerIo* io);

    static void did_write(tr_peerIo* /*io*/, size_t bytes_written, bool was_piece_data, void* vmsgs);
    static ReadState can_read(tr_peerIo* io, void* vmsgs, size_t* piece);
    static void got_error(tr_peerIo* /*io*/, tr_error const& /*error*/, void* vmsgs);

    // ---

    bool client_sent_ltep_handshake_ = false;

    size_t desired_request_count_ = 0;

    uint8_t ut_pex_id_ = 0;
    uint8_t ut_metadata_id_ = 0;
    uint8_t ut_holepunch_id_ = 0;

    tr_port dht_port_;

    tr_torrent& tor_;

    std::shared_ptr<tr_peerIo> const io_;

    std::deque<peer_request> peer_requested_;

    std::array<std::vector<tr_pex>, NUM_TR_AF_INET_TYPES> pex_;

    std::queue<int64_t> peer_requested_metadata_pieces_;
    std::optional<tr::bep52::HashRequest> pending_hash_request_;
    time_t hash_request_sent_at_ = 0;
    time_t hash_serving_at_ = 0;
    size_t hash_serving_budget_ = 0;

    time_t client_sent_at_ = 0;

    time_t choke_changed_at_ = 0;

    std::vector<std::pair<tr_block_index_t, time_t>> request_timeouts_;

    tr_incoming incoming_ = {};

    // if the peer supports the Extension Protocol in BEP 10 and
    // supplied a reqq argument, it's stored here.
    std::optional<size_t> peer_reqq_;

    std::unique_ptr<tr::Timer> pex_timer_;

    tr_bitfield have_;

    tr_peer_callback_bt const callback_;
    void* const callback_data_;

    // seconds between periodic send_ut_pex() calls
    static auto constexpr SendPexInterval = 90s;

    // how many seconds we expect the next piece block to arrive
    static auto constexpr RequestTimeoutSecs = time_t{ 25 };
};

// ---

[[nodiscard]] constexpr bool is_message_length_correct(tr_torrent const& tor, uint8_t id, uint32_t len)
{
    switch (id)
    {
    case BtPeerMsgs::Choke:
    case BtPeerMsgs::Unchoke:
    case BtPeerMsgs::Interested:
    case BtPeerMsgs::NotInterested:
    case BtPeerMsgs::FextHaveAll:
    case BtPeerMsgs::FextHaveNone:
        return len == 1U;

    case BtPeerMsgs::Have:
    case BtPeerMsgs::FextSuggest:
    case BtPeerMsgs::FextAllowedFast:
        return len == 5U;

    case BtPeerMsgs::Bitfield:
        return !tor.has_metainfo() || len == 1 + ((tor.piece_count() + 7U) / 8U);

    case BtPeerMsgs::Request:
    case BtPeerMsgs::Cancel:
    case BtPeerMsgs::FextReject:
        return len == 13U;

    case BtPeerMsgs::Piece:
        len -= sizeof(id) + sizeof(uint32_t /*piece*/) + sizeof(uint32_t /*offset*/);
        return len <= tr_block_info::BlockSize;

    case BtPeerMsgs::DhtPort:
        return len == 3U;

    case BtPeerMsgs::Ltep:
        return len >= 2U;

    case BtPeerMsgs::HashRequest:
    case BtPeerMsgs::HashReject:
        return len == 1U + tr::bep52::HashRequestSize;

    case BtPeerMsgs::Hashes:
        return len > 1U + tr::bep52::HashRequestSize &&
            len <= 1U + tr::bep52::HashRequestSize + (tr::bep52::MaxHashesPerRequest + 32U) * sizeof(tr_sha256_digest_t) &&
            (len - 1U - tr::bep52::HashRequestSize) % sizeof(tr_sha256_digest_t) == 0U;

    default: // unrecognized message
        return false;
    }
}

namespace protocol_send_message_helpers
{
[[nodiscard]] constexpr auto get_param_length(uint8_t param) noexcept
{
    return sizeof(param);
}

[[nodiscard]] constexpr auto get_param_length(uint16_t param) noexcept
{
    return sizeof(param);
}

[[nodiscard]] constexpr auto get_param_length(uint32_t param) noexcept
{
    return sizeof(param);
}

template<typename T>
[[nodiscard]] constexpr auto get_param_length(T const& param) noexcept
{
    return std::size(param);
}

// ---

void add_param(MessageWriter& buffer, uint8_t param) noexcept
{
    buffer.add_uint8(param);
}

void add_param(MessageWriter& buffer, uint16_t param) noexcept
{
    buffer.add_uint16(param);
}

void add_param(MessageWriter& buffer, uint32_t param) noexcept
{
    buffer.add_uint32(param);
}

template<typename T>
void add_param(MessageWriter& buffer, T const& param) noexcept
{
    buffer.add(param);
}

// ---

[[nodiscard]] std::string log_param(uint8_t param)
{
    return fmt::format(" {:d}", static_cast<int>(param));
}

[[nodiscard]] std::string log_param(uint16_t param)
{
    return fmt::format(" {:d}", static_cast<int>(param));
}

[[nodiscard]] std::string log_param(uint32_t param)
{
    return fmt::format(" {:d}", static_cast<int>(param));
}

template<typename T>
[[nodiscard]] std::string log_param(T const& /*unused*/)
{
    return " []";
}

template<typename... Args>
[[nodiscard]] std::string build_log_message(uint8_t type, Args const&... args)
{
    auto text = fmt::format("sending '{:s}'", BtPeerMsgs::debug_name(type));
    (text.append(log_param(args)), ...);
    return text;
}

template<typename... Args>
size_t build_peer_message(MessageWriter& out, uint8_t type, Args const&... args)
{
    auto msg_len = sizeof(type);
    ((msg_len += get_param_length(args)), ...);
    out.add_uint32(msg_len);
    out.add_uint8(type);
    (add_param(out, args), ...);

    return msg_len;
}
} // namespace protocol_send_message_helpers

template<typename... Args>
size_t tr_peerMsgsImpl::protocol_send_message(uint8_t type, Args const&... args) const
{
    using namespace protocol_send_message_helpers;

    logtrace(this, build_log_message(type, args...));

    auto out = MessageBuffer{};
    [[maybe_unused]] auto const msg_len = build_peer_message(out, type, args...);
    TR_ASSERT(is_message_length_correct(tor_, type, msg_len));
    auto const n_bytes_added = std::size(out);
    io_->write(out, type == BtPeerMsgs::Piece);
    return n_bytes_added;
}

void tr_peerMsgsImpl::protocol_send_bitfield()
{
    bool const fext = io_->supports_fext();

    if (!can_exchange_payload())
    {
        if (fext)
        {
            protocol_send_message(BtPeerMsgs::FextHaveNone);
        }
    }
    else if (fext && tor_.has_all())
    {
        protocol_send_message(BtPeerMsgs::FextHaveAll);
    }
    else if (fext && tor_.has_none())
    {
        protocol_send_message(BtPeerMsgs::FextHaveNone);
    }
    else if (!tor_.has_none())
    {
        // https://www.bittorrent.org/beps/bep_0003.html#peer-messages
        // Downloaders which don't have anything yet may skip the 'bitfield' message.
        protocol_send_message(BtPeerMsgs::Bitfield, tor_.create_piece_bitfield());
    }
}

size_t tr_peerMsgsImpl::protocol_send_keepalive() const
{
    logtrace(this, "sending 'keepalive'");

    auto out = MessageBuffer{};
    out.add_uint32(0);

    auto const n_bytes_added = std::size(out);
    io_->write(out, false);
    return n_bytes_added;
}

// ---

void tr_peerMsgsImpl::parse_ltep(MessageReader& payload)
{
    TR_ASSERT(!std::empty(payload));

    auto const ltep_msgid = payload.to_uint8();

    if (ltep_msgid == LtepMessages::Handshake)
    {
        parse_ltep_handshake(payload);

        // The peer most likely supports LTEP, so send our LTEP handshake in
        // case we haven't yet. Usually we would have sent our LTEP handshake
        // by this point, unless the peer didn't set the "extended" bit (20)
        // in the reserved bytes of the BT handshake.
        send_ltep_handshake();

        if (can_send_ut_pex())
        {
            pex_timer_ = session->timerMaker().create([this]() { send_ut_pex(); });
            pex_timer_->start_repeating(SendPexInterval);
            send_ut_pex();
        }
    }
    else if (ltep_msgid == UT_PEX_ID)
    {
        parse_ut_pex(payload);
    }
    else if (ltep_msgid == UT_METADATA_ID)
    {
        parse_ut_metadata(payload);
    }
    else if (ltep_msgid == UT_HOLEPUNCH_ID)
    {
        parse_ut_holepunch(payload);
    }
    else
    {
        logtrace(this, fmt::format("skipping unknown ltep message ({:d})", static_cast<int>(ltep_msgid)));
    }
}

void tr_peerMsgsImpl::parse_ut_pex(MessageReader& payload)
{
    if (!tor_.allows_pex())
    {
        if (tor_.is_private())
        {
            logwarn(this, "got ut pex in private torrent, rejecting");
        }
        return;
    }

    auto const var = tr_variant_serde::benc().inplace().parse(payload.to_string_view());
    if (!var)
    {
        return;
    }

    auto const* const map = var->get_if<tr_variant::Map>();
    if (map == nullptr)
    {
        return;
    }

    logtrace(this, "got ut pex");

    if (auto const added = map->value_if<std::string_view>(TR_KEY_added))
    {
        auto const added_f_sv = map->value_if<std::string_view>(TR_KEY_added_f);
        auto const* const added_f = added_f_sv ? reinterpret_cast<uint8_t const*>(std::data(*added_f_sv)) : nullptr;
        auto const added_f_len = added_f_sv ? std::size(*added_f_sv) : 0U;

        auto pex = tr_pex::from_compact_ipv4(std::data(*added), std::size(*added), added_f, added_f_len);
        pex.resize(std::min(MaxPexPeerCount, std::size(pex)));
        tr_peerMgrAddPex(&tor_, TR_PEER_FROM_PEX, std::data(pex), std::size(pex), is_v2_swarm());
        tr_peerMgrRecordPexIntroducers(&tor_, io_->socket_address(), pex);
    }

    if (auto const added = map->value_if<std::string_view>(TR_KEY_added6))
    {
        auto const added_f_sv = map->value_if<std::string_view>(TR_KEY_added6_f);
        auto const* const added_f = added_f_sv ? reinterpret_cast<uint8_t const*>(std::data(*added_f_sv)) : nullptr;
        auto const added_f_len = added_f_sv ? std::size(*added_f_sv) : 0U;

        auto pex = tr_pex::from_compact_ipv6(std::data(*added), std::size(*added), added_f, added_f_len);
        pex.resize(std::min(MaxPexPeerCount, std::size(pex)));
        tr_peerMgrAddPex(&tor_, TR_PEER_FROM_PEX, std::data(pex), std::size(pex), is_v2_swarm());
        tr_peerMgrRecordPexIntroducers(&tor_, io_->socket_address(), pex);
    }
}

[[nodiscard]] constexpr std::string_view get_bep55_error_name(uint32_t const c) noexcept
{
    switch (c)
    {
    case bep55::ErrNoSuchPeer:
        return "NoSuchPeer";
    case bep55::ErrNotConnected:
        return "NotConnected";
    case bep55::ErrNoSupport:
        return "NoSupport";
    case bep55::ErrNoSelf:
        return "NoSelf";
    default:
        return "Unknown";
    }
}

void tr_peerMsgsImpl::parse_ut_holepunch(MessageReader& payload)
{
    if (!can_ut_holepunch())
    {
        return;
    }

    auto const msg = bep55::decode(payload);
    if (!msg)
    {
        logdbg(this, "got malformed ut_holepunch message");
        return;
    }

    switch (msg->msg_type)
    {
    case bep55::MsgRendezvous:
        logdbg(
            this,
            fmt::format("got ut_holepunch rendezvous from {} -> {}", io_->display_name(), msg->socket_address.display_name()));
        tr_peerMgrHandleHolepunchRendezvous(&tor_, *this, msg->socket_address);
        break;

    case bep55::MsgConnect:
        logdbg(
            this,
            fmt::format("got ut_holepunch connect from {} -> {}", io_->display_name(), msg->socket_address.display_name()));
        tr_peerMgrConnectHolepunch(&tor_, msg->socket_address, is_v2_swarm());
        break;

    case bep55::MsgError:
        // Intentionally dropping MsgError instead of failing the peer to prevent
        // spoofing attacks. Failed attempts will naturally clean themselves up via
        // standard connection timeouts. Matches libtorrent behavior.
        logdbg(
            this,
            fmt::format(
                "got ut_holepunch error {} ({}) from {}",
                msg->err_code,
                get_bep55_error_name(msg->err_code),
                io_->display_name()));
        break;

    default:
        logdbg(this, fmt::format("got unknown ut_holepunch message type {:d}", static_cast<int>(msg->msg_type)));
        break;
    }
}

void tr_peerMsgsImpl::send_ut_pex()
{
    if (!can_send_ut_pex())
    {
        return;
    }

    static auto constexpr MaxPexAdded = size_t{ 50U };
    static auto constexpr MaxPexDropped = size_t{ 50U };

    auto map = tr_variant::Map{ 4U };
    auto tmpbuf = small::vector<std::byte, std::max(MaxPexAdded, MaxPexDropped) * tr_socket_address::CompactSockAddrMaxBytes>{};
    for (uint8_t i = 0; i < NUM_TR_AF_INET_TYPES; ++i)
    {
        static auto constexpr AddedMap = std::array{ TR_KEY_added, TR_KEY_added6 };
        static auto constexpr AddedFMap = std::array{ TR_KEY_added_f, TR_KEY_added6_f };
        static auto constexpr DroppedMap = std::array{ TR_KEY_dropped, TR_KEY_dropped6 };
        auto const ip_type = static_cast<tr_address_type>(i);

        auto& old_pex = pex_[i];
        auto new_pex = tr_peerMgrGetPeers(&tor_, ip_type, TR_PEERS_CONNECTED, MaxPexPeerCount, is_v2_swarm());
        auto added = std::vector<tr_pex>{};
        added.reserve(std::size(new_pex));
        std::ranges::set_difference(new_pex, old_pex, std::back_inserter(added));
        auto dropped = std::vector<tr_pex>{};
        dropped.reserve(std::size(old_pex));
        std::ranges::set_difference(old_pex, new_pex, std::back_inserter(dropped));

        // Some peers give us error messages if we send
        // more than this many peers in a single pex message.
        // https://wiki.theory.org/BitTorrentPeerExchangeConventions
        added.resize(std::min(std::size(added), MaxPexAdded));
        dropped.resize(std::min(std::size(dropped), MaxPexDropped));

        logtrace(
            this,
            fmt::format(
                "pex: old {:s} peer count {:d}, new peer count {:d}, added {:d}, dropped {:d}",
                tr_ip_protocol_to_sv(ip_type),
                std::size(old_pex),
                std::size(new_pex),
                std::size(added),
                std::size(dropped)));

        // if there's nothing to send, then we're done
        if (std::empty(added) && std::empty(dropped))
        {
            continue;
        }

        // update msgs
        std::swap(old_pex, new_pex);

        // build the pex payload
        if (!std::empty(added))
        {
            // "added"
            tmpbuf.clear();
            tmpbuf.reserve(std::size(added) * tr_socket_address::CompactSockAddrBytes[i]);
            tr_pex::to_compact(std::back_inserter(tmpbuf), std::data(added), std::size(added));
            TR_ASSERT(std::size(tmpbuf) == std::size(added) * tr_socket_address::CompactSockAddrBytes[i]);
            map.try_emplace(AddedMap[i], std::string_view{ reinterpret_cast<char*>(std::data(tmpbuf)), std::size(tmpbuf) });

            // "added.f"
            tmpbuf.resize(std::size(added));
            auto* begin = std::data(tmpbuf);
            auto* walk = begin;
            for (auto const& p : added)
            {
                *walk++ = std::byte{ p.flags };
            }

            auto const f_len = static_cast<size_t>(walk - begin);
            TR_ASSERT(f_len == std::size(added));
            map.try_emplace(AddedFMap[i], std::string_view{ reinterpret_cast<char*>(begin), f_len });
        }

        if (!std::empty(dropped))
        {
            // "dropped"
            tmpbuf.clear();
            tmpbuf.reserve(std::size(dropped) * tr_socket_address::CompactSockAddrBytes[i]);
            tr_pex::to_compact(std::back_inserter(tmpbuf), std::data(dropped), std::size(dropped));
            TR_ASSERT(std::size(tmpbuf) == std::size(dropped) * tr_socket_address::CompactSockAddrBytes[i]);
            map.try_emplace(DroppedMap[i], std::string_view{ reinterpret_cast<char*>(std::data(tmpbuf)), std::size(tmpbuf) });
        }
    }

    protocol_send_message(BtPeerMsgs::Ltep, ut_pex_id_, tr_variant_serde::benc().to_string(tr_variant{ std::move(map) }));
}

void tr_peerMsgsImpl::send_ltep_handshake()
{
    if (client_sent_ltep_handshake_)
    {
        return;
    }

    logtrace(this, "sending an ltep handshake");
    client_sent_ltep_handshake_ = true;

    /* decide if we want to advertise metadata xfer support (BEP 9) */
    bool const allow_metadata_xfer = tor_.is_public();

    /* decide if we want to advertise pex support */
    bool const allow_pex = tor_.allows_pex();

    /* decide if we want to advertise holepunch support (bep 55) */
    bool const allow_holepunch = tor_.allows_holepunch();

    auto val = tr_variant::Map{ 8U };
    val.try_emplace(TR_KEY_e, session->encryptionMode() != TR_CLEAR_PREFERRED);

    // If connecting to global peer, then use global address
    // Otherwise we are connecting to local peer, use bind address directly
    if (auto const addr = io_->address().is_global_unicast() ? session->global_address(TR_AF_INET) :
                                                               session->bind_address(TR_AF_INET);
        addr && !addr->is_any())
    {
        TR_ASSERT(addr->is_ipv4());
        val.try_emplace(
            TR_KEY_ipv4,
            std::string_view{ reinterpret_cast<char const*>(&addr->addr.addr4), sizeof(addr->addr.addr4) });
    }
    if (auto const addr = io_->address().is_global_unicast() ? session->global_address(TR_AF_INET6) :
                                                               session->bind_address(TR_AF_INET6);
        addr && !addr->is_any())
    {
        TR_ASSERT(addr->is_ipv6());
        val.try_emplace(
            TR_KEY_ipv6,
            std::string_view{ reinterpret_cast<char const*>(&addr->addr.addr6), sizeof(addr->addr.addr6) });
    }

    // https://www.bittorrent.org/beps/bep_0009.html
    // It also adds "metadata_size" to the handshake message (not the
    // "m" dictionary) specifying an integer value of the number of
    // bytes of the metadata.
    if (auto const info_dict_size = tor_.info_dict_size(); allow_metadata_xfer && tor_.has_metainfo() && info_dict_size > 0)
    {
        val.try_emplace(TR_KEY_metadata_size, info_dict_size);
    }

    // https://www.bittorrent.org/beps/bep_0010.html
    // Local TCP listen port. Allows each side to learn about the TCP
    // port number of the other side. Note that there is no need for the
    // receiving side of the connection to send this extension message,
    // since its port number is already known.
    val.try_emplace(TR_KEY_p, session->advertisedPeerPort().host());

    // https://www.bittorrent.org/beps/bep_0010.html
    // An integer, the number of outstanding request messages this
    // client supports without dropping any.
    val.try_emplace(TR_KEY_reqq, client_reqq());

    // https://www.bittorrent.org/beps/bep_0010.html
    // A string containing the compact representation of the ip address this peer sees
    // you as. i.e. this is the receiver's external ip address (no port is included).
    // This may be either an IPv4 (4 bytes) or an IPv6 (16 bytes) address.
    {
        auto buf = std::array<std::byte, TrAddrStrlen>{};
        auto const begin = std::data(buf);
        auto const end = io_->address().to_compact(begin);
        auto const len = static_cast<size_t>(end - begin);
        TR_ASSERT(len == tr_address::CompactAddrBytes[0] || len == tr_address::CompactAddrBytes[1]);
        val.try_emplace(TR_KEY_yourip, std::string_view{ reinterpret_cast<char*>(begin), len });
    }

    // https://www.bittorrent.org/beps/bep_0010.html
    // Client name and version (as a utf-8 string). This is a much more
    // reliable way of identifying the client than relying on the
    // peer id encoding.
    val.try_emplace(TR_KEY_v, tr_variant::unmanaged_string(TR_NAME " " USERAGENT_PREFIX));

    // https://www.bittorrent.org/beps/bep_0021.html
    // A peer that is a partial seed SHOULD include an extra header in
    // the extension handshake 'upload_only'. Setting the value of this
    // key to 1 indicates that this peer is not interested in downloading
    // anything.
    val.try_emplace(TR_KEY_upload_only, tor_.is_done());

    if (allow_metadata_xfer || allow_pex || allow_holepunch)
    {
        auto m = tr_variant::Map{ 3U };

        if (allow_metadata_xfer)
        {
            m.try_emplace(TR_KEY_ut_metadata, UT_METADATA_ID);
        }

        if (allow_pex)
        {
            m.try_emplace(TR_KEY_ut_pex, UT_PEX_ID);
        }

        if (allow_holepunch)
        {
            m.try_emplace(TR_KEY_ut_holepunch, UT_HOLEPUNCH_ID);
        }

        val.try_emplace(TR_KEY_m, std::move(m));
    }

    protocol_send_message(BtPeerMsgs::Ltep, LtepMessages::Handshake, tr_variant_serde::benc().to_string(std::move(val)));
}

void tr_peerMsgsImpl::parse_ltep_handshake(MessageReader& payload)
{
    auto const handshake_sv = payload.to_string_view();

    auto var = tr_variant_serde::benc().inplace().parse(handshake_sv);
    if (!var || !var->holds_alternative<tr_variant::Map>())
    {
        logtrace(this, "got ltep handshake, couldn't get dictionary");
        return;
    }

    logtrace(this, fmt::format("got ltep handshake, base64-encoded body: [{:s}]", tr_base64_encode(handshake_sv)));

    if (!io_->supports_ltep())
    {
        logwarn(this, "got ltep handshake, but peer did not advertise support in reserved bytes");
    }

    auto const* const map = var->get_if<tr_variant::Map>();
    TR_ASSERT(map != nullptr);

    // does the peer prefer encrypted connections?
    if (auto const e = map->value_if<int64_t>(TR_KEY_e))
    {
        peer_info->set_encryption_preferred(*e != 0);
    }

    // check supported messages for utorrent pex
    auto holepunch_supported = false;
    if (auto const* const sub = map->find_if<tr_variant::Map>(TR_KEY_m))
    {
        if (tor_.is_public())
        {
            if (auto const ut_pex = sub->value_if<int64_t>(TR_KEY_ut_pex))
            {
                ut_pex_id_ = static_cast<uint8_t>(*ut_pex);
                logtrace(this, fmt::format("msgs->ut_pex is {:d}", ut_pex_id_));
            }

            if (auto const ut_metadata = sub->value_if<int64_t>(TR_KEY_ut_metadata))
            {
                ut_metadata_id_ = static_cast<uint8_t>(*ut_metadata);
                logtrace(this, fmt::format("msgs->ut_metadata_id_ is {:d}", ut_metadata_id_));
            }
        }

        if (auto const ut_holepunch = sub->value_if<uint8_t>(TR_KEY_ut_holepunch))
        {
            ut_holepunch_id_ = *ut_holepunch;
            holepunch_supported = *ut_holepunch != 0;
        }
    }

    if (holepunch_supported)
    {
        peer_info->set_utp_supported();
    }
    peer_info->set_holepunch_supported(holepunch_supported);

    // look for metainfo size (BEP 9)
    if (can_xfer_metadata())
    {
        if (auto const metadata_size = map->value_if<int64_t>(TR_KEY_metadata_size))
        {
            if (!tr_metadata_download::is_valid_metadata_size(*metadata_size))
            {
                ut_metadata_id_ = 0U;
            }
            else
            {
                tor_.maybe_start_metadata_transfer(*metadata_size);
            }
        }
    }

    // look for upload_only (BEP 21)
    if (auto const upload_only = map->value_if<int64_t>(TR_KEY_upload_only))
    {
        peer_info->set_upload_only(*upload_only != 0);
    }

    // https://www.bittorrent.org/beps/bep_0010.html
    // Client name and version (as a utf-8 string). This is a much more
    // reliable way of identifying the client than relying on the
    // peer id encoding.
    if (auto const sv = map->value_if<std::string_view>(TR_KEY_v))
    {
        set_user_agent(tr_interned_string{ tr_strv_to_utf8_string(*sv) });
    }

    // https://www.bittorrent.org/beps/bep_0010.html
    // A string containing the compact representation of the ip address
    // this peer sees you as. i.e. this is the receiver's external ip
    // address (no port is included). This may be either an IPv4 (4 bytes)
    // or an IPv6 (16 bytes) address.
    if (auto const sv = map->value_if<std::string_view>(TR_KEY_yourip))
    {
        auto const* const bytes = reinterpret_cast<std::byte const*>(std::data(*sv));
        switch (std::size(*sv))
        {
        case tr_address::CompactAddrBytes[TR_AF_INET]:
            peer_info->maybe_update_canonical_priority(tr_address::from_compact_ipv4(bytes).first);
            break;
        case tr_address::CompactAddrBytes[TR_AF_INET6]:
            peer_info->maybe_update_canonical_priority(tr_address::from_compact_ipv6(bytes).first);
            break;
        default:
            break;
        }
    }

    /* get peer's listening port */
    if (auto const p = map->value_if<int64_t>(TR_KEY_p).value_or(0); p > 0)
    {
        publish(tr_peer_event::GotPort(tr_port::from_host(p)));
        logtrace(this, fmt::format("peer's port is now {:d}", p));
    }

    if (io_->is_incoming())
    {
        if (auto const addr_compact = map->value_if<std::string_view>(TR_KEY_ipv4);
            addr_compact && std::size(*addr_compact) == tr_address::CompactAddrBytes[TR_AF_INET])
        {
            auto pex = tr_pex{ peer_info->listen_socket_address(), peer_info->pex_flags() };
            auto const* const bytes = reinterpret_cast<std::byte const*>(std::data(*addr_compact));
            pex.socket_address.address_ = tr_address::from_compact_ipv4(bytes).first;
            tr_peerMgrAddPex(&tor_, TR_PEER_FROM_LTEP, &pex, 1, is_v2_swarm());
        }

        if (auto const addr_compact = map->value_if<std::string_view>(TR_KEY_ipv6);
            addr_compact && std::size(*addr_compact) == tr_address::CompactAddrBytes[TR_AF_INET6])
        {
            auto pex = tr_pex{ peer_info->listen_socket_address(), peer_info->pex_flags() };
            auto const* const bytes = reinterpret_cast<std::byte const*>(std::data(*addr_compact));
            pex.socket_address.address_ = tr_address::from_compact_ipv6(bytes).first;
            tr_peerMgrAddPex(&tor_, TR_PEER_FROM_LTEP, &pex, 1, is_v2_swarm());
        }
    }

    /* get peer's maximum request queue size */
    if (auto const reqq_in = map->value_if<int64_t>(TR_KEY_reqq).value_or(0); reqq_in > 0)
    {
        peer_reqq_ = reqq_in;
    }
}

void tr_peerMsgsImpl::parse_ut_metadata(MessageReader& payload_in)
{
    auto const tmp = payload_in.to_string_view();
    auto const* const msg_end = std::data(tmp) + std::size(tmp);

    auto serde = tr_variant_serde::benc();
    auto const var = serde.inplace().parse(tmp);
    if (!var)
    {
        auto const base64 = tr_base64_encode(tmp);
        logdbg(this, fmt::format("failed to parse ut_metadata msg: {}", base64));
        return;
    }

    auto const* const map = var->get_if<tr_variant::Map>();
    if (map == nullptr)
    {
        auto const base64 = tr_base64_encode(tmp);
        logdbg(this, fmt::format("got ut_metadata msg that is not a dict: {}", base64));
        return;
    }

    auto const msg_type = map->value_if<int64_t>(TR_KEY_msg_type).value_or(-1);
    auto const piece = map->value_if<int64_t>(TR_KEY_piece).value_or(-1);
    auto const total_size = map->value_if<int64_t>(TR_KEY_total_size).value_or(0);

    logtrace(this, fmt::format("got ut_metadata msg: type {:d}, piece {:d}, total_size {:d}", msg_type, piece, total_size));
    if (tor_.is_private())
    {
        logwarn(this, "got ut metadata in private torrent, rejecting");
    }

    switch (msg_type)
    {
    case MetadataMsgType::Data:
        if (auto const piece_len = msg_end - serde.end(); piece * MetadataPieceSize + piece_len <= total_size)
        {
            tor_.set_metadata_piece(piece, serde.end(), piece_len);
        }
        break;

    case MetadataMsgType::Request:
        if (auto& reqs = peer_requested_metadata_pieces_;
            piece >= 0 && tor_.has_metainfo() && can_xfer_metadata() && std::size(reqs) < MetadataReqQ)
        {
            reqs.push(piece);
        }
        else
        {
            // send a rejection message
            auto v = tr_variant::Map{ 2U };
            v.try_emplace(TR_KEY_msg_type, MetadataMsgType::Reject);
            v.try_emplace(TR_KEY_piece, piece);
            protocol_send_message(BtPeerMsgs::Ltep, ut_metadata_id_, serde.to_string(std::move(v)));
        }
        break;

    case MetadataMsgType::Reject:
    default:
        break;
    }
}

// ---

ReadResult tr_peerMsgsImpl::process_peer_message(uint8_t id, MessageReader& payload)
{
    bool const fext = io_->supports_fext();

    auto ui32 = uint32_t{};

    logtrace(
        this,
        fmt::format(
            "got peer msg '{:s}' ({:d}) with payload len {:d}",
            BtPeerMsgs::debug_name(id),
            static_cast<int>(id),
            std::size(payload)));

    if (!is_message_length_correct(tor_, id, sizeof(id) + std::size(payload)))
    {
        logdbg(
            this,
            fmt::format(
                "bad msg: '{:s}' ({:d}) with payload len {:d}",
                BtPeerMsgs::debug_name(id),
                static_cast<int>(id),
                std::size(payload)));
        publish(tr_peer_event::GotError(EMSGSIZE));
        return { ReadState::Err, {} };
    }

    switch (id)
    {
    case BtPeerMsgs::Choke:
        logtrace(this, "got Choke");
        set_client_choked(true);

        if (!fext)
        {
            publish(tr_peer_event::GotChoke());
            active_requests.set_has_none();
            request_timeouts_.clear();
        }

        update_active(tr_direction::PeerToClient);
        update_desired_request_count(); // set desired request count to 0
        break;

    case BtPeerMsgs::Unchoke:
        logtrace(this, "got Unchoke");
        set_client_choked(false);
        update_active(tr_direction::PeerToClient);
        update_desired_request_count();
        maybe_send_block_requests();
        break;

    case BtPeerMsgs::Interested:
        logtrace(this, "got Interested");
        set_peer_interested(true);
        update_active(tr_direction::ClientToPeer);
        break;

    case BtPeerMsgs::NotInterested:
        logtrace(this, "got Not Interested");
        set_peer_interested(false);
        update_active(tr_direction::ClientToPeer);
        break;

    case BtPeerMsgs::Have:
        ui32 = payload.to_uint32();
        logtrace(this, fmt::format("got Have: {:d}", ui32));

        // Without the metainfo there is no piece count to check the index against.
        if (!tor_.has_metainfo())
        {
            break;
        }

        if (ui32 >= tor_.piece_count())
        {
            publish(tr_peer_event::GotError(ERANGE));
            return { ReadState::Err, {} };
        }

        /* a peer can send the same HAVE message twice... */
        if (!have_.test(ui32))
        {
            have_.set(ui32);
            peer_info->set_seed(is_seed());
            publish(tr_peer_event::GotHave(ui32));

            // make sure this is after publishing event, so that the wishlist
            // will have the latest info when choosing blocks to request
            maybe_send_block_requests();
        }

        break;

    case BtPeerMsgs::Bitfield:
        logtrace(this, "got a bitfield");
        have_ = tr_bitfield{ tor_.has_metainfo() ? tor_.piece_count() : std::size(payload) * 8 };
        have_.set_raw(reinterpret_cast<uint8_t const*>(std::data(payload)), std::size(payload));
        peer_info->set_seed(is_seed());
        publish(tr_peer_event::GotBitfield(&have_));

        // make sure these are after publishing event, so that the wishlist
        // will have the latest info when choosing blocks to request
        update_desired_request_count();
        maybe_send_block_requests();
        break;

    case BtPeerMsgs::Request:
        {
            struct peer_request r;
            r.index = payload.to_uint32();
            r.offset = payload.to_uint32();
            r.length = payload.to_uint32();
            logtrace(this, fmt::format("got Request: {:d}:{:d}->{:d}", r.index, r.offset, r.length));
            on_peer_made_request(r);
            break;
        }

    case BtPeerMsgs::Cancel:
        {
            struct peer_request r;
            r.index = payload.to_uint32();
            r.offset = payload.to_uint32();
            r.length = payload.to_uint32();
            cancels_sent_to_client.add(tr_time(), 1);
            logtrace(this, fmt::format("got a Cancel {:d}:{:d}->{:d}", r.index, r.offset, r.length));

            auto& requests = peer_requested_;
            if (auto iter = std::ranges::find(requests, r); iter != std::ranges::end(requests))
            {
                requests.erase(iter);

                // bep6: "Even when a request is cancelled, the peer
                // receiving the cancel should respond with either the
                // corresponding reject or the corresponding piece"
                if (fext)
                {
                    protocol_send_reject(r);
                }
            }
            break;
        }

    case BtPeerMsgs::Piece:
        return read_piece_data(payload);

    case BtPeerMsgs::DhtPort:
        // https://www.bittorrent.org/beps/bep_0005.html
        // Peers supporting the DHT set the last bit of the 8-byte reserved flags
        // exchanged in the BitTorrent protocol handshake. Peer receiving a handshake
        // indicating the remote peer supports the DHT should send a PORT message.
        // It begins with byte 0x09 and has a two byte payload containing the UDP
        // port of the DHT node in network byte order.
        {
            logtrace(this, "Got a BtPeerMsgs::DhtPort");

            auto const hport = payload.to_uint16();
            if (auto const dht_port = tr_port::from_host(hport); !std::empty(dht_port))
            {
                dht_port_ = dht_port;
                session->maybe_add_dht_node(io_->address(), dht_port_);
            }
        }
        break;

    case BtPeerMsgs::FextSuggest:
        logtrace(this, "Got a BtPeerMsgs::FextSuggest");

        if (fext)
        {
            auto const piece = payload.to_uint32();
            publish(tr_peer_event::GotSuggest(piece));
        }
        else
        {
            publish(tr_peer_event::GotError(EMSGSIZE));
            return { ReadState::Err, {} };
        }

        break;

    case BtPeerMsgs::FextAllowedFast:
        logtrace(this, "Got a BtPeerMsgs::FextAllowedFast");

        if (fext)
        {
            auto const piece = payload.to_uint32();
            publish(tr_peer_event::GotAllowedFast(piece));
        }
        else
        {
            publish(tr_peer_event::GotError(EMSGSIZE));
            return { ReadState::Err, {} };
        }

        break;

    case BtPeerMsgs::FextHaveAll:
        logtrace(this, "Got a BtPeerMsgs::FextHaveAll");

        if (fext)
        {
            have_.set_has_all();
            peer_info->set_seed();
            publish(tr_peer_event::GotHaveAll());

            // make sure these are after publishing event, so that the wishlist
            // will have the latest info when choosing blocks to request
            update_desired_request_count();
            maybe_send_block_requests();
        }
        else
        {
            publish(tr_peer_event::GotError(EMSGSIZE));
            return { ReadState::Err, {} };
        }

        break;

    case BtPeerMsgs::FextHaveNone:
        logtrace(this, "Got a BtPeerMsgs::FextHaveNone");

        if (fext)
        {
            have_.set_has_none();
            peer_info->set_seed(false);
            publish(tr_peer_event::GotHaveNone());
        }
        else
        {
            publish(tr_peer_event::GotError(EMSGSIZE));
            return { ReadState::Err, {} };
        }

        break;

    case BtPeerMsgs::FextReject:
        {
            struct peer_request r;
            r.index = payload.to_uint32();
            r.offset = payload.to_uint32();
            r.length = payload.to_uint32();

            if (fext)
            {
                if (auto const block = tor_.piece_loc(r.index, r.offset).block; active_requests.test(block))
                {
                    active_requests.unset(block);

                    // Make sure maybe_send_block_requests() is called before removing the request
                    // from the wishlist, so that it will choose a block other than the rejected block.
                    maybe_send_block_requests();

                    publish(tr_peer_event::GotRejected(tor_.block_info(), block));
                }
            }
            else
            {
                publish(tr_peer_event::GotError(EMSGSIZE));
                return { ReadState::Err, {} };
            }

            break;
        }

    case BtPeerMsgs::Ltep:
        logtrace(this, "Got a BtPeerMsgs::Ltep");
        parse_ltep(payload);
        break;

    case BtPeerMsgs::HashRequest:
    case BtPeerMsgs::Hashes:
    case BtPeerMsgs::HashReject:
        return process_v2_hash_message(id, payload);

    default:
        logtrace(this, fmt::format("peer sent us an UNKNOWN: {:d}", static_cast<int>(id)));
        break;
    }

    return { ReadState::Now, {} };
}

ReadResult tr_peerMsgsImpl::read_piece_data(MessageReader& payload)
{
    // <index><begin><block>
    auto const piece = payload.to_uint32();
    auto const offset = payload.to_uint32();
    auto const len = std::size(payload);

    if (!can_exchange_payload() || piece >= tor_.piece_count() || offset >= tor_.piece_size(piece) || len == 0U ||
        len > tor_.piece_size(piece) - offset)
    {
        return { ReadState::Err, len };
    }

    auto const loc = tor_.piece_loc(piece, offset);
    auto const block = loc.block;
    auto const block_size = tor_.block_size(block);

    logtrace(this, fmt::format("got {:d} bytes for req {:d}:{:d}->{:d}", len, piece, offset, len));

    // Not a block of this torrent, which has none until its metainfo arrives.
    if (loc.byte >= tor_.total_size())
    {
        logwarn(this, fmt::format("got a block past the end of the torrent ({:d}:{:d}->{:d})", piece, offset, len));
        return { ReadState::Err, len };
    }

    if (loc.block_offset + len > block_size)
    {
        logwarn(this, fmt::format("got unaligned block {:d} ({:d}:{:d}->{:d})", block, piece, offset, len));
        return { ReadState::Err, len };
    }

    if (tor_.has_block(block))
    {
        logtrace(this, fmt::format("got completed block {:d} ({:d}:{:d}->{:d})", block, piece, offset, len));
        return { ReadState::Err, len };
    }

    if (auto const block_loc = tor_.block_loc(block); !tor_.piece_is_wanted(block_loc.piece))
    {
        if (auto const block_last_loc = tor_.block_last_loc(block);
            block_loc.piece == block_last_loc.piece || !tor_.piece_is_wanted(block_last_loc.piece))
        {
            logwarn(this, fmt::format("got unwanted block {:d} ({:d}:{:d}->{:d})", block, piece, offset, len));
            return { ReadState::Err, len };
        }
    }

    peer_info->set_latest_piece_data_time(tr_time());
    bytes_sent_to_client.add(tr_time(), len);
    publish(tr_peer_event::GotPieceData(len));

    if (loc.block_offset == 0U && len == block_size) // simple case: one message has entire block
    {
        auto buf = std::array<uint8_t, tr_block_info::BlockSize>{};
        auto const content = std::span{ buf }.first(block_size);
        payload.to_buf(content);
        auto const ok = client_got_block(content, block) == 0;
        return { ok ? ReadState::Now : ReadState::Err, len };
    }

    auto& blocks = incoming_.blocks;
    auto iter = std::ranges::find_if(blocks, [block](auto const& item) { return item.block == block; });
    if (iter == std::end(blocks))
    {
        if (std::size(blocks) >= tr_incoming::MaxPartialBlocks)
        {
            blocks.pop_front();
        }

        iter = blocks.emplace(std::end(blocks), block, block_size);
    }

    auto& incoming_block = *iter;
    payload.to_buf(std::span{ std::data(incoming_block.buf) + loc.block_offset, len });

    if (!incoming_block.add_span(loc.block_offset, loc.block_offset + len))
    {
        return { ReadState::Err, len }; // invalid span
    }

    if (!incoming_block.has_all())
    {
        return { ReadState::Later, len }; // we don't have the full block yet
    }

    auto block_buf = std::move(incoming_block.buf);
    blocks.erase(iter); // note: invalidates `incoming_block` local
    auto const ok = client_got_block(block_buf, block) == 0;
    return { ok ? ReadState::Now : ReadState::Err, len };
}

// returns 0 on success, or an errno on failure
tr_error_code_t tr_peerMsgsImpl::client_got_block(std::span<uint8_t const> block_data, tr_block_index_t const block)
{
    auto const n_expected = tor_.block_size(block);
    auto const n_actual = std::size(block_data);
    if (n_actual != n_expected)
    {
        logdbg(this, fmt::format("wrong block size: expected {:d}, got {:d}", n_expected, n_actual));
        return EMSGSIZE;
    }

    logtrace(this, fmt::format("got block {:d}", block));

    // NB: if writeBlock() fails the torrent may be paused.
    // If this happens, `this` will be destructed and must no longer be used.
    if (auto const err = tr_ioWrite(tor_, session->openFiles(), tor_.block_loc(block), block_data); err != 0)
    {
        return err;
    }

    active_requests.unset(block);
    publish(tr_peer_event::GotBlock(tor_.block_info(), block));

    return 0;
}

// ---

void tr_peerMsgsImpl::did_write(tr_peerIo* /*io*/, size_t bytes_written, bool was_piece_data, void* vmsgs)
{
    auto const msgs = static_cast<tr_peerMsgsImpl*>(vmsgs)->shared_from_this();

    if (was_piece_data)
    {
        msgs->peer_info->set_latest_piece_data_time(tr_time());
        msgs->publish(tr_peer_event::SentPieceData(bytes_written));
        msgs->bytes_sent_to_peer.add(tr_time(), bytes_written);
    }
}

ReadResult tr_peerMsgsImpl::can_read_impl(tr_peerIo* io)
{
    // https://www.bittorrent.org/beps/bep_0003.html
    // Next comes an alternating stream of length prefixes and messages.
    // Messages of length zero are keepalives, and ignored.
    // All non-keepalive messages start with a single byte which gives their type.
    //
    // https://wiki.theory.org/BitTorrentSpecification
    // All of the remaining messages in the protocol take the form of
    // <length prefix><message ID><payload>. The length prefix is a four byte
    // big-endian value. The message ID is a single decimal byte.
    // The payload is message dependent.

    // read <length prefix>
    auto& current_message_len = incoming_.length; // the full message payload length. Includes the +1 for id length
    if (!current_message_len)
    {
        auto message_len = uint32_t{};
        if (io->read_buffer_size() < sizeof(message_len))
        {
            return { ReadState::Later, {} };
        }

        io->read_uint32(&message_len);

        // The keep-alive message is a message with zero bytes,
        // specified with the length prefix set to zero.
        // There is no message ID and no payload.
        if (message_len == 0U)
        {
            logtrace(this, "got KeepAlive");
            return { ReadState::Now, {} };
        }

        current_message_len = message_len;
    }

    // read <message ID>
    auto& current_message_type = incoming_.id;
    if (!current_message_type)
    {
        auto message_type = uint8_t{};
        if (io->read_buffer_size() < sizeof(message_type))
        {
            return { ReadState::Later, {} };
        }

        io->read_uint8(&message_type);
        if (message_type >= BtPeerMsgs::HashRequest && message_type <= BtPeerMsgs::HashReject &&
            !is_message_length_correct(tor_, message_type, *current_message_len))
        {
            return { ReadState::Err, {} };
        }
        current_message_type = message_type;
    }

    // read <payload>
    auto& current_payload = incoming_.payload;
    auto const full_payload_len = *current_message_len - sizeof(*current_message_type);
    auto n_left = full_payload_len - std::size(current_payload);
    auto const [buf, n_this_pass] = current_payload.reserve_space(std::min(n_left, io->read_buffer_size()));
    io->read_bytes(buf, n_this_pass);
    current_payload.commit_space(n_this_pass);
    n_left -= n_this_pass;
    logtrace(this, fmt::format("read {:d} payload bytes; {:d} left to go", n_this_pass, n_left));

    if (n_left > 0U)
    {
        return { ReadState::Later, {} };
    }

    // The incoming message is now complete. After processing the message
    // with `process_peer_message()`, reset the peerMsgs' incoming
    // field so it's ready to receive the next message.

    auto const ret = process_peer_message(*current_message_type, current_payload);

    current_message_len.reset();
    current_message_type.reset();
    current_payload.clear();

    return ret;
}

ReadState tr_peerMsgsImpl::can_read(tr_peerIo* io, void* vmsgs, size_t* piece)
{
    // Some errors (e.g. disk IO error) can immediately remove this peer from the peer mgr,
    // which will destroy this object if we don't keep it alive
    auto const msgs = static_cast<tr_peerMsgsImpl*>(vmsgs)->shared_from_this();

    auto ret = ReadState::Now;
    *piece = 0U;
    while (ret == ReadState::Now)
    {
        auto const [read_state, n_piece_bytes_read] = msgs->can_read_impl(io);
        ret = read_state;
        *piece += n_piece_bytes_read;
    }

    // If we received piece data, then we might have quota to request new blocks
    if (*piece > 0U)
    {
        msgs->update_desired_request_count();
        msgs->maybe_send_block_requests();
    }

    return ret;
}

void tr_peerMsgsImpl::got_error(tr_peerIo* /*io*/, tr_error const& /*error*/, void* vmsgs)
{
    static_cast<tr_peerMsgsImpl*>(vmsgs)->publish(tr_peer_event::GotError(ENOTCONN));
}

// ---

void tr_peerMsgsImpl::pulse()
{
    auto const now_sec = tr_time();
    auto const now_msec = tr_time_msec();

    check_request_timeout(now_sec);
    update_desired_request_count();
    maybe_send_block_requests();
    maybe_send_metadata_requests(now_sec);
    maybe_send_v2_hash_request(now_sec);
    fill_output_buffer(now_sec, now_msec);
}

void tr_peerMsgsImpl::maybe_send_metadata_requests(time_t now) const
{
    if (!can_xfer_metadata())
    {
        return;
    }

    if (auto const piece = tor_.get_next_metadata_request(now); piece)
    {
        auto tmp = tr_variant::Map{ 2U };
        tmp.try_emplace(TR_KEY_msg_type, MetadataMsgType::Request);
        tmp.try_emplace(TR_KEY_piece, *piece);
        protocol_send_message(BtPeerMsgs::Ltep, ut_metadata_id_, tr_variant_serde::benc().to_string(std::move(tmp)));
    }
}

void tr_peerMsgsImpl::maybe_send_v2_hash_request(time_t now)
{
    if (!is_v2_swarm() || now < hash_request_sent_at_ + 10)
    {
        return;
    }
    if (auto const request = tor_.next_v2_hash_request())
    {
        pending_hash_request_ = request;
        hash_request_sent_at_ = now;
        protocol_send_message(
            BtPeerMsgs::HashRequest,
            request->root,
            request->base,
            request->index,
            request->length,
            request->proof_layers);
    }
}

namespace
{
std::vector<tr_sha256_digest_t> get_v2_hashes(tr_torrent const& torrent, tr::bep52::HashRequest const& request, size_t& budget)
{
    auto const& meta = torrent.metainfo();
    auto const file = meta.v2_file(request.root);
    if (!file || meta.needs_v2_hashes() || budget == 0U || request.length < 2U || !std::has_single_bit(request.length) ||
        request.length > tr::bep52::MaxHashesPerRequest || request.index % request.length != 0U)
    {
        return {};
    }

    auto constexpr BlockSize = tr_block_info::BlockSize;
    auto const leaves_per_piece = meta.piece_size() / BlockSize;
    auto const piece_base = static_cast<uint32_t>(std::countr_zero(leaves_per_piece));
    if (request.base != 0U && request.base != piece_base)
    {
        return {};
    }

    auto const file_blocks = 1U + (file->size - 1U) / BlockSize;
    auto const tree_width = std::bit_ceil(file_blocks);
    auto const stride = uint64_t{ 1 } << request.base;
    auto const tree_levels = std::bit_width(tree_width) - 1U;
    if (tree_levels <= request.base || request.proof_layers >= tree_levels - request.base ||
        uint64_t{ request.index } * stride >= file_blocks || (uint64_t{ request.index } + request.length) * stride > tree_width)
    {
        return {};
    }

    --budget; // Bound repeated requests for already-computed nodes as well as disk reads.
    auto const pieces = meta.v2_piece_layer(*file);
    auto const piece_pad = tr::bep52::padding_hash(leaves_per_piece);
    auto const read_hash = [&](uint64_t first, uint64_t width) -> std::optional<tr_sha256_digest_t>
    {
        if (first >= file_blocks)
        {
            return tr::bep52::padding_hash(width);
        }
        if (first == 0U && width == tree_width)
        {
            return file->root;
        }
        if (width >= leaves_per_piece)
        {
            auto const start = static_cast<size_t>(first / leaves_per_piece);
            auto const count = std::min<size_t>(width / leaves_per_piece, pieces.size() - start);
            return tr::bep52::root(pieces.subspan(start, count), width / leaves_per_piece, piece_pad);
        }

        auto const count = std::min(width, file_blocks - first);
        auto const piece = file->first_piece + static_cast<tr_piece_index_t>(first / leaves_per_piece);
        if (!torrent.has_piece(piece) || count > budget)
        {
            return {};
        }
        budget -= count;
        auto buf = std::array<uint8_t, BlockSize>{};
        auto leaves = std::vector<tr_sha256_digest_t>{};
        leaves.reserve(count);
        auto& open_files = torrent.session->openFiles();
        for (auto i = first; i < first + count; ++i)
        {
            auto const offset = i * BlockSize;
            auto const bytes = std::span{ buf }.first(std::min<uint64_t>(BlockSize, file->size - offset));
            auto const loc = torrent.piece_loc(piece, static_cast<uint32_t>(offset % torrent.piece_size()));
            if (tr_ioRead(torrent, open_files, loc, bytes) != 0)
            {
                return {};
            }
            leaves.push_back(tr_sha256::digest(bytes));
        }
        return tr::bep52::root(leaves, width);
    };

    auto result = std::vector<tr_sha256_digest_t>{};
    auto begin = uint64_t{ request.index } * stride;
    for (uint32_t i = 0U; i < request.length; ++i)
    {
        auto const hash = read_hash(begin + i * stride, stride);
        if (!hash)
        {
            return {};
        }
        result.push_back(*hash);
    }

    auto width = request.length * stride;
    for (auto level = static_cast<uint32_t>(std::countr_zero(request.length)); level <= request.proof_layers; ++level)
    {
        auto const sibling = read_hash(begin ^ width, width);
        if (!sibling)
        {
            return {};
        }
        result.push_back(*sibling);
        begin &= ~width;
        width *= 2U;
    }
    return result;
}
} // namespace

ReadResult tr_peerMsgsImpl::process_v2_hash_message(uint8_t id, MessageReader& payload)
{
    if (!is_v2_swarm() || std::size(payload) < tr::bep52::HashRequestSize)
    {
        return { ReadState::Err, {} };
    }
    auto request = tr::bep52::HashRequest{};
    payload.to_buf(request.root.data(), request.root.size());
    request.base = payload.to_uint32();
    request.index = payload.to_uint32();
    request.length = payload.to_uint32();
    request.proof_layers = payload.to_uint32();

    if (id == BtPeerMsgs::HashRequest)
    {
        if (auto const now = tr_time(); now != hash_serving_at_)
        {
            hash_serving_at_ = now;
            hash_serving_budget_ = 1024U;
        }
        auto const hashes = get_v2_hashes(tor_, request, hash_serving_budget_);
        if (hashes.empty())
        {
            protocol_send_message(
                BtPeerMsgs::HashReject,
                request.root,
                request.base,
                request.index,
                request.length,
                request.proof_layers);
        }
        else
        {
            protocol_send_message(
                BtPeerMsgs::Hashes,
                request.root,
                request.base,
                request.index,
                request.length,
                request.proof_layers,
                std::as_bytes(std::span{ hashes }));
        }
    }
    else if (pending_hash_request_ == request)
    {
        pending_hash_request_.reset();
        if (id == BtPeerMsgs::Hashes)
        {
            auto hashes = std::vector<tr_sha256_digest_t>(std::size(payload) / sizeof(tr_sha256_digest_t));
            payload.to_buf(hashes.data(), std::size(payload));
            if (!tor_.accept_v2_hashes(request, hashes) && tor_.next_v2_hash_request())
            {
                return { ReadState::Err, {} };
            }
            hash_request_sent_at_ = 0;
            maybe_send_v2_hash_request(tr_time());
        }
    }
    return { ReadState::Now, {} };
}

void tr_peerMsgsImpl::maybe_send_block_requests()
{
    if (!can_exchange_payload() || !tor_.client_can_download() || !client_is_interested() || client_is_choked())
    {
        return;
    }

    auto const n_active = active_req_count(tr_direction::ClientToPeer);
    if (n_active >= desired_request_count_)
    {
        return;
    }

    auto const n_wanted = desired_request_count_ - n_active;
    if (auto const requests = tr_peerMgrGetNextRequests(&tor_, this, n_wanted); !std::empty(requests))
    {
        request_blocks(std::data(requests), std::size(requests));
    }
}

void tr_peerMsgsImpl::check_request_timeout(time_t const now)
{
    std::ranges::sort(request_timeouts_);

    for (auto it = std::begin(request_timeouts_); it != std::end(request_timeouts_);)
    {
        auto const [block, timeout] = *it;

        if (auto const next = std::next(it); next != std::end(request_timeouts_) && block == next->first)
        {
            // A new request superseded this request, discard
            it = request_timeouts_.erase(it);
            continue;
        }

        if (!active_requests.test(block))
        {
            // request no longer active, discard
            it = request_timeouts_.erase(it);
            continue;
        }

        if (now >= timeout)
        {
            // request timed out, discard
            cancel_block_request(block);
            it = request_timeouts_.erase(it);
            continue;
        }

        ++it;
    }
}

[[nodiscard]] size_t tr_peerMsgsImpl::fill_output_buffer_impl(time_t now_sec, uint64_t now_msec)
{
    auto n_bytes_written = size_t{};

    // fulfill metadata requests
    for (;;)
    {
        auto const old_len = n_bytes_written;
        n_bytes_written += add_next_metadata_piece();
        if (old_len == n_bytes_written)
        {
            break;
        }
    }

    // fulfill piece requests
    for (;;)
    {
        auto const old_len = n_bytes_written;
        n_bytes_written += add_next_block(now_sec, now_msec);
        if (old_len == n_bytes_written)
        {
            break;
        }
    }

    if (client_sent_at_ != 0 && now_sec - client_sent_at_ > KeepaliveIntervalSecs)
    {
        n_bytes_written += protocol_send_keepalive();
    }

    return n_bytes_written;
}

[[nodiscard]] size_t tr_peerMsgsImpl::add_next_metadata_piece()
{
    auto const piece = pop_next_metadata_request();

    if (!piece.has_value()) // no pending requests
    {
        return {};
    }

    auto const data = tor_.get_metadata_piece(*piece);
    if (!data)
    {
        // send a reject
        auto tmp = tr_variant::Map{ 2U };
        tmp.try_emplace(TR_KEY_msg_type, MetadataMsgType::Reject);
        tmp.try_emplace(TR_KEY_piece, *piece);
        return protocol_send_message(BtPeerMsgs::Ltep, ut_metadata_id_, tr_variant_serde::benc().to_string(std::move(tmp)));
    }

    // send the metadata
    auto tmp = tr_variant::Map{ 3U };
    tmp.try_emplace(TR_KEY_msg_type, MetadataMsgType::Data);
    tmp.try_emplace(TR_KEY_piece, *piece);
    tmp.try_emplace(TR_KEY_total_size, tor_.info_dict_size());
    return protocol_send_message(BtPeerMsgs::Ltep, ut_metadata_id_, tr_variant_serde::benc().to_string(std::move(tmp)), *data);
}

[[nodiscard]] size_t tr_peerMsgsImpl::add_next_block(time_t now_sec, uint64_t now_msec)
{
    if (std::empty(peer_requested_) || io_->get_write_buffer_space(now_msec) == 0U)
    {
        return {};
    }

    auto const req = peer_requested_.front();
    peer_requested_.pop_front();

    auto buf = std::array<uint8_t, tr_block_info::BlockSize>{};
    auto ok = can_exchange_payload() && is_valid_request(req) && tor_.has_piece(req.index);

    if (ok)
    {
        ok = tor_.ensure_piece_is_checked(req.index);

        if (!ok)
        {
            tor_.error().set_local_error(fmt::format("Please Verify Local Data! Piece #{:d} is corrupt.", req.index));
        }
    }

    if (ok)
    {
        // Some v2 peers request the zero padding at the end of an aligned file.
        // Read only the payload so a request cannot read from the next file.
        auto const size = tor_.piece_size(req.index);
        auto const actual = std::min(req.length, size - std::min(req.offset, size));
        if (actual != 0U)
        {
            ok = tr_ioRead(
                     tor_,
                     session->openFiles(),
                     tor_.piece_loc(req.index, req.offset),
                     std::span{ std::data(buf), actual }) == 0;
        }
        std::fill_n(std::data(buf) + actual, req.length - actual, uint8_t{});
    }

    if (ok)
    {
        blocks_sent_to_peer.add(now_sec, 1);
        auto const piece_data = std::string_view{ reinterpret_cast<char const*>(std::data(buf)), req.length };
        return protocol_send_message(BtPeerMsgs::Piece, req.index, req.offset, piece_data);
    }

    if (io_->supports_fext())
    {
        return protocol_send_reject(req);
    }

    return {};
}

// ---

bool tr_peerMsgsImpl::is_valid_request(peer_request const& req) const
{
    int err = 0;

    if (req.index >= tor_.piece_count())
    {
        err = 1;
    }
    else if (req.length < 1)
    {
        err = 2;
    }
    else if (auto const wire_size = is_v2_swarm() ? tor_.piece_size() :
                                                    tor_.piece_size(req.index) + tor_.metainfo().v1_padding(req.index);
             uint64_t{ req.offset } + req.length > wire_size)
    {
        err = 3;
    }
    else if (req.length > tr_block_info::BlockSize)
    {
        err = 4;
    }
    else if (!tor_.block_info().is_file_aligned() && tor_.piece_loc(req.index, req.offset, req.length).byte > tor_.total_size())
    {
        err = 5;
    }

    if (err != 0)
    {
        tr_logAddTraceTor(&tor_, fmt::format("index {} offset {} length {} err {}", req.index, req.offset, req.length, err));
    }

    return err == 0;
}

[[nodiscard]] bool tr_peerMsgsImpl::can_add_request_from_peer(peer_request const& req)
{
    if (peer_is_choked())
    {
        logtrace(this, "rejecting request from choked peer");
        return false;
    }

    if (std::size(peer_requested_) >= client_reqq())
    {
        logtrace(this, "rejecting request ... reqq is full");
        return false;
    }

    if (!is_valid_request(req))
    {
        logtrace(this, "rejecting an invalid request.");
        return false;
    }

    if (!can_exchange_payload() || !tor_.has_piece(req.index))
    {
        logtrace(this, "rejecting request for a piece we don't have.");
        return false;
    }

    return true;
}

size_t tr_peerMsgsImpl::max_available_reqs() const
{
    if (tor_.is_done() || !tor_.has_metainfo() || !tor_.client_can_download() || client_is_choked() || !client_is_interested())
    {
        return 0;
    }

    // Get the rate limit we should use.
    // TODO: this needs to consider all the other peers as well...
    uint64_t const now = tr_time_msec();
    auto rate = get_piece_speed(now, tr_direction::PeerToClient);
    if (tor_.uses_speed_limit(tr_direction::PeerToClient))
    {
        rate = std::min(rate, tor_.speed_limit(tr_direction::PeerToClient));
    }

    // honor the session limits, if enabled
    if (tor_.uses_session_limits())
    {
        if (auto const limit = session->active_speed_limit(tr_direction::PeerToClient))
        {
            rate = std::min(rate, *limit);
        }
    }

    // use this desired rate to figure out how
    // many requests we should send to this peer
    static auto constexpr Floor = size_t{ 32 };
    static size_t constexpr Seconds = RequestBufSecs;
    size_t const estimated_blocks_in_period = (rate.base_quantity() * Seconds) / tr_block_info::BlockSize;
    auto const ceil = peer_reqq_.value_or(PeerReqQDefault);

    // - Don't use std::clamp as `ceil` can be smaller than `Floor`
    // - Peer-supplied ReqQ should take the highest priority
    return std::min(ceil, std::max(estimated_blocks_in_period, Floor));
}

} // namespace

tr_peerMsgs::tr_peerMsgs(
    tr_torrent const& tor,
    std::shared_ptr<tr_peer_info> peer_info_in,
    tr_peer_id_t peer_id,
    bool connection_is_encrypted,
    bool connection_is_incoming,
    bool connection_is_utp)
    : tr_peer{ tor }
    , peer_info{ std::move(peer_info_in) }
    , peer_id_{ peer_id }
    , connection_is_encrypted_{ connection_is_encrypted }
    , connection_is_incoming_{ connection_is_incoming }
    , connection_is_utp_{ connection_is_utp }
{
    auto client = tr_interned_string{};
    if (peer_id != tr_peer_id_t{})
    {
        auto buf = std::array<char, 128>{};
        tr_clientForId(std::data(buf), sizeof(buf), peer_id);
        client = tr_interned_string{ tr_quark_new(std::data(buf)) };
    }
    set_user_agent(client);
    peer_info->set_connected(tr_time());
    ++n_peers;
}

tr_peerMsgs::~tr_peerMsgs()
{
    peer_info->set_connected(tr_time(), false, is_disconnecting());
    TR_ASSERT(n_peers > 0U);
    --n_peers;
}

std::shared_ptr<tr_peerMsgs> tr_peerMsgs::create(
    tr_torrent& torrent,
    std::shared_ptr<tr_peer_info> peer_info,
    std::shared_ptr<tr_peerIo> io,
    tr_peer_id_t peer_id,
    tr_peer_callback_bt callback,
    void* callback_data)
{
    return std::make_shared<tr_peerMsgsImpl>(torrent, std::move(peer_info), std::move(io), peer_id, callback, callback_data);
}
