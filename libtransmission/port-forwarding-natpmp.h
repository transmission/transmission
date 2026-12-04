// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#ifndef LIBTRANSMISSION_PORT_FORWARDING_MODULE
#error only the libtransmission port forwarding module should #include this header.
#endif

#include <ctime> // time_t
#include <cstdint>
#include <optional>

#include "natpmp.h"

#include "libtransmission/net.h" // tr_port
#include "libtransmission/types.h"

class tr_natpmp
{
public:
    explicit tr_natpmp(std::optional<tr_address> gateway = {}, std::optional<tr_address> source = {})
        : gateway_{ gateway }
        , source_{ source }
    {
        natpmp_.s = static_cast<decltype(natpmp_.s)>(TR_BAD_SOCKET);
    }

    ~tr_natpmp()
    {
        closenatpmp(&natpmp_);
    }

    tr_natpmp(tr_natpmp const&) = delete;
    tr_natpmp(tr_natpmp&&) = delete;
    tr_natpmp& operator=(tr_natpmp const&) = delete;
    tr_natpmp& operator=(tr_natpmp&&) = delete;

    [[nodiscard]] constexpr auto renewTime() const noexcept
    {
        return renew_time_;
    }

    struct PulseResult
    {
        tr_port_forwarding_state state = TR_PORT_ERROR;

        tr_port local_port;
        tr_port advertised_port;
    };

    PulseResult pulse(tr_port local_port, bool is_enabled);

private:
    enum class State : uint8_t
    {
        Idle,
        Err,
        Discover,
        RecvPub,
        SendMap,
        RecvMap,
        SendUnmap,
        RecvUnmap
    };

    static constexpr auto LifetimeSecs = uint32_t{ 3600 };
    static constexpr auto CommandWaitSecs = time_t{ 8 };

    [[nodiscard]] bool canSendCommand() const;

    void setCommandTime();
    void bind_to_source();

    natpmp_t natpmp_ = {};

    // if set, use this gateway instead of the default route's
    std::optional<tr_address> gateway_;

    // if set, send requests from this address (the peer bind address)
    std::optional<tr_address> source_;

    tr_port local_port_;
    tr_port advertised_port_;

    time_t renew_time_ = 0;
    time_t command_time_ = 0;
    State state_ = State::Discover;

    bool has_discovered_ = false;
    bool is_mapped_ = false;
};
