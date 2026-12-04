// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <array>
#include <cerrno>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <sys/socket.h> // AF_INET
#endif

#include <event2/util.h> /* evutil_inet_ntop() */

#include <fmt/format.h>

#define ENABLE_STRNATPMPERR
#include "natpmp.h"

#define LIBTRANSMISSION_PORT_FORWARDING_MODULE

#include "libtransmission/log.h"
#include "libtransmission/net.h"
#include "libtransmission/port-forwarding-natpmp.h"
#include "libtransmission/string-utils.h"
#include "libtransmission/utils.h"

namespace
{
void log_val(char const* func, int ret)
{
    if (ret == NATPMP_TRYAGAIN)
    {
        return;
    }

    if (ret >= 0)
    {
        tr_logAddDebug(fmt::format("{} succeeded ({})", func, ret));
    }
    else
    {
        tr_logAddDebug(
            fmt::format(
                "{} failed. Natpmp returned {} ({}); errno is {} ({})",
                func,
                ret,
                strnatpmperr(ret),
                errno,
                tr_strerror(errno)));
    }
}
} // namespace

bool tr_natpmp::canSendCommand() const
{
    return tr_time() >= command_time_;
}

void tr_natpmp::setCommandTime()
{
    command_time_ = tr_time() + CommandWaitSecs;
}

// libnatpmp doesn't let us choose the socket's source address, so the
// kernel picks one from the routing table. When peers listen on a
// specific address, send from that address too: the gateway maps the
// port to the request's source address, and policy routing (e.g. a VPN
// that only carries traffic from that address) may depend on it.
void tr_natpmp::bind_to_source()
{
    if (!source_ || !source_->is_ipv4() || source_->is_any())
    {
        return;
    }

    auto const [src_ss, src_sslen] = tr_socket_address::to_sockaddr(*source_, {});
    auto dst = sockaddr_in{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(NATPMP_PORT);
    dst.sin_addr.s_addr = natpmp_.gateway;

    auto const sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (!is_valid_socket(sock) || bind(sock, reinterpret_cast<sockaddr const*>(&src_ss), src_sslen) != 0 ||
        evutil_make_socket_nonblocking(static_cast<evutil_socket_t>(sock)) != 0 ||
        connect(sock, reinterpret_cast<sockaddr const*>(&dst), sizeof(dst)) != 0)
    {
        auto const err = sockerrno;
        tr_logAddWarn(
            fmt::format(
                fmt::runtime(_("Couldn't send NAT-PMP requests from '{address}': {error} ({error_code})")),
                fmt::arg("address", source_->display_name()),
                fmt::arg("error", tr_net_strerror(err)),
                fmt::arg("error_code", err)));
        if (is_valid_socket(sock))
        {
            tr_net_close_socket(sock);
        }
        return;
    }

    tr_logAddDebug(fmt::format("Sending NAT-PMP requests from {}", source_->display_name()));
    tr_net_close_socket(static_cast<tr_socket_t>(natpmp_.s));
    natpmp_.s = static_cast<decltype(natpmp_.s)>(sock);
}

tr_natpmp::PulseResult tr_natpmp::pulse(tr_port local_port, bool is_enabled)
{
    if (is_enabled && state_ == State::Discover)
    {
        auto const force_gateway = gateway_ && gateway_->is_ipv4();
        if (force_gateway)
        {
            tr_logAddDebug(fmt::format("Using NAT-PMP gateway {}", gateway_->display_name()));
        }
        int val = initnatpmp(&natpmp_, force_gateway ? 1 : 0, force_gateway ? gateway_->addr.addr4.s_addr : 0);
        log_val("initnatpmp", val);
        if (val >= 0)
        {
            bind_to_source();
        }
        val = sendpublicaddressrequest(&natpmp_);
        log_val("sendpublicaddressrequest", val);
        state_ = val < 0 ? State::Err : State::RecvPub;
        has_discovered_ = true;
        setCommandTime();
    }

    if (state_ == State::RecvPub && canSendCommand())
    {
        natpmpresp_t response;
        auto const val = readnatpmpresponseorretry(&natpmp_, &response);
        log_val("readnatpmpresponseorretry", val);

        if (val >= 0)
        {
            auto str = std::array<char, 128>{};
            evutil_inet_ntop(AF_INET, &response.pnu.publicaddress.addr, std::data(str), std::size(str));
            tr_logAddInfo(
                fmt::format(fmt::runtime(_("Found public address '{address}'")), fmt::arg("address", std::data(str))));
            state_ = State::Idle;
        }
        else if (val != NATPMP_TRYAGAIN)
        {
            state_ = State::Err;
        }
    }

    if ((state_ == State::Idle || state_ == State::Err) && is_mapped_ && (!is_enabled || local_port_ != local_port))
    {
        state_ = State::SendUnmap;
    }

    if (state_ == State::SendUnmap && canSendCommand())
    {
        auto const val = sendnewportmappingrequest(
            &natpmp_,
            NATPMP_PROTOCOL_TCP,
            local_port_.host(),
            advertised_port_.host(),
            0);
        log_val("sendnewportmappingrequest", val);
        state_ = val < 0 ? State::Err : State::RecvUnmap;
        setCommandTime();
    }

    if (state_ == State::RecvUnmap)
    {
        auto resp = natpmpresp_t{};
        auto const val = readnatpmpresponseorretry(&natpmp_, &resp);
        log_val("readnatpmpresponseorretry", val);

        if (val >= 0)
        {
            auto const unmapped_port = tr_port::from_host(resp.pnu.newportmapping.privateport);

            tr_logAddInfo(
                fmt::format(fmt::runtime(_("Port {port} is no longer forwarded")), fmt::arg("port", unmapped_port.host())));

            if (local_port_ == unmapped_port)
            {
                local_port_.clear();
                advertised_port_.clear();
                state_ = State::Idle;
                is_mapped_ = false;
            }
        }
        else if (val != NATPMP_TRYAGAIN)
        {
            state_ = State::Err;
        }
    }

    if ((state_ == State::Idle || state_ == State::Err) &&
        (is_mapped_ ? tr_time() >= renew_time_ : is_enabled && has_discovered_))
    {
        state_ = State::SendMap;
    }

    if (state_ == State::SendMap && canSendCommand())
    {
        auto const val = sendnewportmappingrequest(
            &natpmp_,
            NATPMP_PROTOCOL_TCP,
            local_port.host(),
            local_port.host(),
            LifetimeSecs);
        log_val("sendnewportmappingrequest", val);
        state_ = val < 0 ? State::Err : State::RecvMap;
        setCommandTime();
    }

    if (state_ == State::RecvMap)
    {
        auto resp = natpmpresp_t{};
        auto const val = readnatpmpresponseorretry(&natpmp_, &resp);
        log_val("readnatpmpresponseorretry", val);

        if (val >= 0)
        {
            state_ = State::Idle;
            is_mapped_ = true;
            renew_time_ = tr_time() + (resp.pnu.newportmapping.lifetime / 2);
            local_port_ = tr_port::from_host(resp.pnu.newportmapping.privateport);
            advertised_port_ = tr_port::from_host(resp.pnu.newportmapping.mappedpublicport);
            tr_logAddInfo(
                fmt::format(fmt::runtime(_("Port {port} forwarded successfully")), fmt::arg("port", local_port_.host())));
        }
        else if (val != NATPMP_TRYAGAIN)
        {
            state_ = State::Err;
        }
    }

    switch (state_)
    {
    case State::Idle:
        return {
            .state = is_mapped_ ? TR_PORT_MAPPED : TR_PORT_UNMAPPED,
            .local_port = local_port_,
            .advertised_port = advertised_port_,
        };

    case State::Discover:
        return { .state = TR_PORT_UNMAPPED, .local_port = {}, .advertised_port = {} };

    case State::RecvPub:
    case State::SendMap:
    case State::RecvMap:
        return { .state = TR_PORT_MAPPING, .local_port = {}, .advertised_port = {} };

    case State::SendUnmap:
    case State::RecvUnmap:
        return { .state = TR_PORT_UNMAPPING, .local_port = {}, .advertised_port = {} };

    default:
        return { .state = TR_PORT_ERROR, .local_port = {}, .advertised_port = {} };
    }
}
