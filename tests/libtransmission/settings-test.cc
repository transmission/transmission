// This file Copyright (C) 2022 Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <cstddef> // size_t
#include <cstdint> // int64_t
#include <memory>
#include <string_view>

#include <small/vector.hpp>

#include <libtransmission/transmission.h>

#include <libtransmission/net.h>
#include <libtransmission/open-files.h>
#include <libtransmission/peer-io.h>
#include <libtransmission/quark.h>
#include <libtransmission/session.h>
#include <libtransmission/session-settings.h>
#include <libtransmission/variant.h>

#include "test-fixtures.h"

using SettingsTest = ::tr::test::TransmissionTest;
using namespace std::literals;

TEST_F(SettingsTest, canInstantiate)
{
    auto settings = tr_session::Settings{};

    auto map = settings.save();
    EXPECT_FALSE(std::empty(map));
}

TEST_F(SettingsTest, canLoadBools)
{
    static auto constexpr Key = TR_KEY_seed_queue_enabled;

    auto settings = tr_session::Settings{};
    auto const expected_value = !settings.seed_queue_enabled;

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, expected_value);
    settings.load(tr_variant{ std::move(map) });

    EXPECT_EQ(expected_value, settings.seed_queue_enabled);
}

TEST_F(SettingsTest, canSaveBools)
{
    static auto constexpr Key = TR_KEY_seed_queue_enabled;

    auto settings = tr_session::Settings{};
    auto const expected_value = !settings.seed_queue_enabled;
    settings.seed_queue_enabled = expected_value;

    auto const map = settings.save();
    auto const val = map.value_if<bool>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(expected_value, *val);
}

TEST_F(SettingsTest, canLoadDoubles)
{
    static auto constexpr Key = TR_KEY_seed_ratio_limit;

    auto settings = tr_session::Settings{};
    auto const expected_value = settings.ratio_limit + 1.0;

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, expected_value);
    settings.load(tr_variant{ std::move(map) });
    EXPECT_NEAR(expected_value, settings.ratio_limit, 0.001);
}

TEST_F(SettingsTest, canSaveDoubles)
{
    static auto constexpr Key = TR_KEY_seed_queue_enabled;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.seed_queue_enabled;
    auto const expected_value = !default_value;
    settings.seed_queue_enabled = expected_value;

    auto const map = settings.save();
    auto const val = map.value_if<bool>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(expected_value, *val);
}

TEST_F(SettingsTest, canLoadEncryptionMode)
{
    static auto constexpr Key = TR_KEY_encryption;
    static auto constexpr ExpectedValue = TR_ENCRYPTION_REQUIRED;

    auto settings = std::make_unique<tr_session::Settings>();
    ASSERT_NE(ExpectedValue, settings->encryption_mode);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ExpectedValue);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->encryption_mode);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "required"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->encryption_mode);
}

TEST_F(SettingsTest, canSaveEncryptionMode)
{
    static auto constexpr Key = TR_KEY_encryption;
    static auto constexpr SourceValue = TR_ENCRYPTION_REQUIRED;
    static auto constexpr ExpectedValue = "required"sv;

    auto settings = tr_session::Settings{};
    EXPECT_NE(SourceValue, settings.seed_queue_enabled);
    settings.encryption_mode = SourceValue;

    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(ExpectedValue, *val);
}

TEST_F(SettingsTest, canLoadLogLevel)
{
    static auto constexpr Key = TR_KEY_message_level;

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->log_level;
    auto constexpr ExpectedValue = TR_LOG_DEBUG;
    ASSERT_NE(ExpectedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ExpectedValue);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->log_level);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "debug"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->log_level);
}

TEST_F(SettingsTest, canSaveLogLevel)
{
    static auto constexpr Key = TR_KEY_message_level;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.log_level;
    auto constexpr ExpectedValue = TR_LOG_DEBUG;
    ASSERT_NE(ExpectedValue, default_value);

    settings.log_level = ExpectedValue;
    auto const map = settings.save();
    auto const val = map.value_if<int64_t>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(ExpectedValue, *val);
}

TEST_F(SettingsTest, canLoadMode)
{
    static auto constexpr Key = TR_KEY_umask;

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->umask;
    auto constexpr ExpectedValue = tr_mode_t{ 0777 };
    ASSERT_NE(ExpectedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ExpectedValue);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->umask);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "0777"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->umask);
}

TEST_F(SettingsTest, canSaveMode)
{
    static auto constexpr Key = TR_KEY_umask;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.log_level;
    auto constexpr ExpectedValue = tr_mode_t{ 0777 };
    ASSERT_NE(ExpectedValue, default_value);

    settings.umask = ExpectedValue;
    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ("0777"sv, *val);
}

TEST_F(SettingsTest, canLoadPort)
{
    static auto constexpr Key = TR_KEY_peer_port;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.peer_port;
    static auto constexpr ExpectedValue = tr_port::from_host(8080);
    ASSERT_NE(ExpectedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ExpectedValue.host());
    settings.load(std::move(map));
    EXPECT_EQ(ExpectedValue, settings.peer_port);

    static auto constexpr TooLargeValue = 0x10000;
    EXPECT_NE(TooLargeValue, default_value.host());
    settings = tr_session::Settings{};
    map = tr_variant::Map{ 1U };
    map.insert_or_assign(Key, TooLargeValue);
    settings.load(std::move(map));
    EXPECT_EQ(default_value, settings.peer_port);

    static auto constexpr TooSmallValue = -1;
    EXPECT_NE(TooSmallValue, default_value.host());
    settings = tr_session::Settings{};
    map = tr_variant::Map{ 1U };
    map.insert_or_assign(Key, TooSmallValue);
    settings.load(std::move(map));
    EXPECT_EQ(default_value, settings.peer_port);
}

TEST_F(SettingsTest, canSavePort)
{
    static auto constexpr Key = TR_KEY_peer_port;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.peer_port;
    auto constexpr ExpectedValue = tr_port::from_host(8080);
    ASSERT_NE(ExpectedValue, default_value);

    settings.peer_port = ExpectedValue;
    auto const map = settings.save();
    auto const val = map.value_if<int64_t>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(ExpectedValue.host(), *val);
}

TEST_F(SettingsTest, canLoadPreallocation)
{
    static auto constexpr Key = TR_KEY_preallocation;

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->preallocation_mode;
    auto constexpr ExpectedValue = tr_file_preallocation::Full;
    ASSERT_NE(ExpectedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, static_cast<int64_t>(ExpectedValue));
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->preallocation_mode);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "full"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->preallocation_mode);
}

TEST_F(SettingsTest, canSavePreallocation)
{
    static auto constexpr Key = TR_KEY_preallocation;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.preallocation_mode;
    auto constexpr ExpectedValue = tr_file_preallocation::Full;
    ASSERT_NE(ExpectedValue, default_value);

    settings.preallocation_mode = ExpectedValue;
    auto const map = settings.save();
    auto const val = map.value_if<int64_t>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(static_cast<int64_t>(ExpectedValue), *val);
}

TEST_F(SettingsTest, canLoadSizeT)
{
    static auto constexpr Key = TR_KEY_queue_stalled_minutes;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.queue_stalled_minutes;
    auto const expected_value = default_value + 5U;
    EXPECT_NE(expected_value, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, expected_value);
    settings.load(std::move(map));
    EXPECT_EQ(expected_value, settings.queue_stalled_minutes);

    static auto constexpr NegValue = -1;
    EXPECT_NE(default_value, NegValue);
    settings = tr_session::Settings{};
    map = tr_variant::Map{ 1U };
    map.insert_or_assign(Key, NegValue);
    settings.load(std::move(map));
    EXPECT_EQ(default_value, settings.queue_stalled_minutes);
}

TEST_F(SettingsTest, canSaveSizeT)
{
    static auto constexpr Key = TR_KEY_queue_stalled_minutes;

    auto settings = tr_session::Settings{};
    auto const expected_value = settings.queue_stalled_minutes + 5U;

    settings.queue_stalled_minutes = expected_value;
    auto const map = settings.save();
    auto const val = map.value_if<int64_t>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(expected_value, static_cast<size_t>(*val));
}

TEST_F(SettingsTest, canLoadString)
{
    static auto constexpr Key = TR_KEY_bind_address_ipv4;
    static auto constexpr ChangedValue = std::string_view{ "127.0.0.1" };

    auto settings = tr_session::Settings{};
    EXPECT_NE(ChangedValue, tr_session::Settings{}.bind_address_ipv4);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ChangedValue);
    settings.load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings.bind_address_ipv4);
}

TEST_F(SettingsTest, canSaveString)
{
    static auto constexpr Key = TR_KEY_bind_address_ipv4;
    static auto constexpr ChangedValue = std::string_view{ "127.0.0.1" };

    auto settings = tr_session::Settings{};
    EXPECT_NE(ChangedValue, tr_session::Settings{}.bind_address_ipv4);

    settings.bind_address_ipv4 = ChangedValue;
    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(ChangedValue, *val);
}

TEST_F(SettingsTest, canLoadNatpmpGateway)
{
    static auto constexpr Key = TR_KEY_natpmp_gateway;
    static auto constexpr ChangedValue = std::string_view{ "10.2.0.1" };

    auto settings = tr_session::Settings{};
    EXPECT_EQ("", settings.natpmp_gateway);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ChangedValue);
    settings.load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings.natpmp_gateway);
}

TEST_F(SettingsTest, canSaveNatpmpGateway)
{
    static auto constexpr Key = TR_KEY_natpmp_gateway;
    static auto constexpr ChangedValue = std::string_view{ "10.2.0.1" };

    auto settings = tr_session::Settings{};
    settings.natpmp_gateway = ChangedValue;
    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ(ChangedValue, *val);
}

TEST_F(SettingsTest, canLoadNullableString)
{
    static auto constexpr Key = TR_KEY_proxy_url;
    static auto constexpr ChangedValue = std::string_view{ "http://127.0.0.1" };

    auto settings = tr_session::Settings{};
    EXPECT_EQ(std::nullopt, settings.proxy_url);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ChangedValue);
    settings.load(std::move(map));
    EXPECT_EQ(ChangedValue, settings.proxy_url);

    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, nullptr);
    settings.load(std::move(map));
    EXPECT_EQ(std::nullopt, settings.proxy_url);
}

TEST_F(SettingsTest, canSaveNullableString)
{
    static auto constexpr Key = TR_KEY_proxy_url;
    static auto constexpr ChangedValue = std::string_view{ "http://127.0.0.1" };

    auto settings = tr_session::Settings{};
    EXPECT_EQ(std::nullopt, settings.proxy_url);

    settings.proxy_url = ChangedValue;
    auto map = settings.save();
    auto const sv = map.value_if<std::string_view>(Key);
    EXPECT_EQ(ChangedValue, sv);

    settings.proxy_url = std::nullopt;
    map = settings.save();
    auto const null_p = map.value_if<std::nullptr_t>(Key);
    EXPECT_TRUE(null_p);
}

TEST_F(SettingsTest, canLoadDiffServ)
{
    static auto constexpr Key = TR_KEY_peer_socket_diffserv;
    static auto constexpr ChangedValue = tr_diffserv_t{ 0x20 };

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->peer_socket_diffserv;
    ASSERT_NE(ChangedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, 0x20);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings->peer_socket_diffserv);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "cs1"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings->peer_socket_diffserv);
}

TEST_F(SettingsTest, canSaveDiffServ)
{
    static auto constexpr Key = TR_KEY_peer_socket_diffserv;
    static auto constexpr ChangedValue = tr_diffserv_t{ 0x20 };

    auto settings = tr_session::Settings{};
    ASSERT_NE(ChangedValue, settings.peer_socket_diffserv);

    settings.peer_socket_diffserv = ChangedValue;
    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ("cs1"sv, *val);
}

TEST_F(SettingsTest, canLoadVerify)
{
    static auto constexpr Key = TR_KEY_torrent_added_verify_mode;
    static auto constexpr ChangedValue = TR_VERIFY_ADDED_FULL;

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->torrent_added_verify_mode;
    ASSERT_NE(ChangedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "full"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings->torrent_added_verify_mode);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ChangedValue);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ChangedValue, settings->torrent_added_verify_mode);
}

TEST_F(SettingsTest, canSaveVerify)
{
    static auto constexpr Key = TR_KEY_torrent_added_verify_mode;
    static auto constexpr ChangedValue = TR_VERIFY_ADDED_FULL;

    auto settings = tr_session::Settings{};
    ASSERT_NE(ChangedValue, settings.torrent_added_verify_mode);

    settings.torrent_added_verify_mode = ChangedValue;
    auto const map = settings.save();
    auto const val = map.value_if<std::string_view>(Key);
    ASSERT_TRUE(val);
    EXPECT_EQ("full"sv, *val);
}

TEST_F(SettingsTest, canLoadPreferredTransport)
{
    static auto constexpr Key = TR_KEY_preferred_transports;
    auto const expected_value = small::max_size_vector<tr_preferred_transport, PreferredTransportCount>{
        tr_preferred_transport::TCP,
        tr_preferred_transport::UTP,
    };
    auto expected_value_vec = tr_variant::Vector{};
    expected_value_vec.reserve(std::size(expected_value));
    for (auto const ele : expected_value)
    {
        expected_value_vec.emplace_back(ele);
    }

    auto settings = std::make_unique<tr_session::Settings>();
    auto const& default_value = settings->preferred_transports;
    ASSERT_NE(expected_value, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, std::move(expected_value_vec));
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(expected_value, settings->preferred_transports);

    auto const expected_value_single = small::max_size_vector<tr_preferred_transport, PreferredTransportCount>{
        tr_preferred_transport::TCP
    };

    expected_value_vec = tr_variant::Vector{};
    expected_value_vec.reserve(std::size(expected_value_single));
    for (auto const ele : expected_value_single)
    {
        expected_value_vec.emplace_back(ele);
    }
    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, std::move(expected_value_vec));
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(expected_value_single, settings->preferred_transports);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, "tcp"sv);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(expected_value_single, settings->preferred_transports);
}

TEST_F(SettingsTest, canSavePreferredTransport)
{
    static auto constexpr Key = TR_KEY_preferred_transports;
    static auto constexpr ExpectedValue = std::array<int64_t, PreferredTransportCount>{
        static_cast<int64_t>(tr_preferred_transport::TCP),
        static_cast<int64_t>(tr_preferred_transport::UTP),
    };
    auto const setting_value = small::max_size_vector<tr_preferred_transport, PreferredTransportCount>{
        tr_preferred_transport::TCP,
        tr_preferred_transport::UTP,
    };

    auto settings = tr_session::Settings{};
    auto const& default_value = settings.preferred_transports;
    ASSERT_NE(setting_value, default_value);

    settings.preferred_transports = setting_value;
    auto const map = settings.save();
    auto* const l = map.find_if<tr_variant::Vector>(Key);
    ASSERT_NE(l, nullptr);
    ASSERT_EQ(std::size(ExpectedValue), std::size(*l));
    for (size_t i = 0, n = std::size(*l); i < n; ++i)
    {
        auto const expected = ExpectedValue[i];
        auto const& actual = (*l)[i];
        ASSERT_TRUE(actual.holds_alternative<int64_t>());
        EXPECT_EQ(expected, actual.value_if<int64_t>());
    }
}

TEST_F(SettingsTest, fixupToPreferredTransports)
{
    auto settings = tr_session::Settings{};

    // control case
    auto expected_value = decltype(settings.preferred_transports){
        tr_preferred_transport::UTP,
        tr_preferred_transport::TCP,
    };
    settings.utp_enabled = true;
    settings.tcp_enabled = true;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);

    // preserves order if no insert is needed
    settings.preferred_transports = { tr_preferred_transport::TCP, tr_preferred_transport::UTP };
    expected_value = { tr_preferred_transport::TCP, tr_preferred_transport::UTP };
    settings.utp_enabled = true;
    settings.tcp_enabled = true;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);

    // removes utp if needed
    expected_value = { tr_preferred_transport::TCP };
    settings.utp_enabled = false;
    settings.tcp_enabled = true;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);

    // inserts UTP in front of TCP
    expected_value = { tr_preferred_transport::UTP, tr_preferred_transport::TCP };
    settings.utp_enabled = true;
    settings.tcp_enabled = true;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);

    // removes tcp if needed
    expected_value = { tr_preferred_transport::UTP };
    settings.utp_enabled = true;
    settings.tcp_enabled = false;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);

    // inserts TCP behind UTP
    expected_value = { tr_preferred_transport::UTP, tr_preferred_transport::TCP };
    settings.utp_enabled = true;
    settings.tcp_enabled = true;
    settings.fixup_to_preferred_transports();
    EXPECT_EQ(expected_value, settings.preferred_transports);
}

TEST_F(SettingsTest, fixupFromPreferredTransports)
{
    auto settings = tr_session::Settings{};

    settings.fixup_from_preferred_transports();
    EXPECT_TRUE(settings.utp_enabled);
    EXPECT_TRUE(settings.tcp_enabled);

    settings.preferred_transports = { tr_preferred_transport::UTP };
    settings.fixup_from_preferred_transports();
    EXPECT_TRUE(settings.utp_enabled);
    EXPECT_FALSE(settings.tcp_enabled);

    settings.preferred_transports = { tr_preferred_transport::TCP };
    settings.fixup_from_preferred_transports();
    EXPECT_FALSE(settings.utp_enabled);
    EXPECT_TRUE(settings.tcp_enabled);
}

TEST_F(SettingsTest, canLoadSleepPerSecondsDuringVerify)
{
    static auto constexpr Key = TR_KEY_sleep_per_seconds_during_verify;
    auto constexpr ExpectedValue = 90ms;

    auto settings = std::make_unique<tr_session::Settings>();
    auto const default_value = settings->sleep_per_seconds_during_verify;
    ASSERT_NE(ExpectedValue, default_value);

    auto map = tr_variant::Map{ 1U };
    map.try_emplace(Key, ExpectedValue.count());
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->sleep_per_seconds_during_verify);

    settings = std::make_unique<tr_session::Settings>();
    map = tr_variant::Map{ 1U };
    map.try_emplace(Key, 90);
    settings->load(tr_variant{ std::move(map) });
    EXPECT_EQ(ExpectedValue, settings->sleep_per_seconds_during_verify);
}

TEST_F(SettingsTest, canSaveSleepPerSecondsDuringVerify)
{
    static auto constexpr Key = TR_KEY_sleep_per_seconds_during_verify;
    static auto constexpr ExpectedValue = 90ms;

    auto settings = tr_session::Settings{};
    auto const default_value = settings.sleep_per_seconds_during_verify;
    ASSERT_NE(ExpectedValue, default_value);

    settings.sleep_per_seconds_during_verify = ExpectedValue;
    auto const map = settings.save();
    auto const val_raw = map.value_if<int64_t>(Key);
    ASSERT_TRUE(val_raw);
    EXPECT_EQ(ExpectedValue, std::chrono::milliseconds{ *val_raw });
}

TEST_F(SettingsTest, canInstantiateAltSpeedSettings)
{
    auto settings = tr::SessionAltSpeedSettings{};

    auto map = settings.save();
    EXPECT_FALSE(std::empty(map));
}

TEST_F(SettingsTest, canLoadAndSaveAltSpeedSettings)
{
    auto settings = tr::SessionAltSpeedSettings{};

    auto map = tr_variant::Map{ 3U };
    map.try_emplace(TR_KEY_alt_speed_enabled, true);
    map.try_emplace(TR_KEY_alt_speed_time_enabled, true);
    map.try_emplace(TR_KEY_alt_speed_up, 321);
    settings.load(tr_variant{ std::move(map) });

    EXPECT_TRUE(settings.is_active);
    EXPECT_TRUE(settings.scheduler_enabled);
    EXPECT_EQ(321U, settings.speed_up_kbyps);

    auto const out = settings.save();
    EXPECT_EQ(true, out.value_if<bool>(TR_KEY_alt_speed_enabled));
    EXPECT_EQ(true, out.value_if<bool>(TR_KEY_alt_speed_time_enabled));
    EXPECT_EQ(321, out.value_if<int64_t>(TR_KEY_alt_speed_up));
}

TEST_F(SettingsTest, canInstantiateRpcServerSettings)
{
    auto settings = tr::RpcServerSettings{};

    auto map = settings.save();
    EXPECT_FALSE(std::empty(map));
}

TEST_F(SettingsTest, canLoadAndSaveRpcServerSettings)
{
    auto settings = tr::RpcServerSettings{};

    auto map = tr_variant::Map{ 4U };
    map.try_emplace(TR_KEY_rpc_enabled, true);
    map.try_emplace(TR_KEY_rpc_authentication_required, true);
    map.try_emplace(TR_KEY_rpc_username, "alice"sv);
    map.try_emplace(TR_KEY_rpc_port, 9091);
    settings.load(tr_variant{ std::move(map) });

    EXPECT_TRUE(settings.is_enabled);
    EXPECT_TRUE(settings.authentication_required);
    EXPECT_EQ("alice"sv, settings.username);
    EXPECT_EQ(9091, settings.port.host());

    auto const out = settings.save();
    EXPECT_EQ(true, out.value_if<bool>(TR_KEY_rpc_enabled));
    EXPECT_EQ(true, out.value_if<bool>(TR_KEY_rpc_authentication_required));
    EXPECT_EQ("alice"sv, out.value_if<std::string_view>(TR_KEY_rpc_username));
    EXPECT_EQ(9091, out.value_if<int64_t>(TR_KEY_rpc_port));
}

TEST_F(SettingsTest, snapshotCanLoadSaveAndClassify)
{
    auto snapshot = tr::SessionSettingsSnapshot{};
    snapshot.session.seed_queue_enabled = true;
    snapshot.alt_speeds.scheduler_enabled = true;
    snapshot.rpc_server.is_enabled = true;

    auto map = snapshot.save();
    auto settings = tr_variant::make_map();
    settings.merge(std::move(map));
    auto const loaded = tr::SessionSettingsSnapshot{ settings };

    EXPECT_TRUE(loaded.session.seed_queue_enabled);
    EXPECT_TRUE(loaded.alt_speeds.scheduler_enabled);
    EXPECT_TRUE(loaded.rpc_server.is_enabled);

    EXPECT_EQ(tr::SessionSettingsSnapshot::Group::Session, tr::SessionSettingsSnapshot::classify(TR_KEY_seed_queue_enabled));
    EXPECT_EQ(
        tr::SessionSettingsSnapshot::Group::AltSpeeds,
        tr::SessionSettingsSnapshot::classify(TR_KEY_alt_speed_time_enabled));
    EXPECT_EQ(tr::SessionSettingsSnapshot::Group::RpcServer, tr::SessionSettingsSnapshot::classify(TR_KEY_rpc_enabled));

    EXPECT_TRUE(tr::SessionSettingsSnapshot::has_key(TR_KEY_seed_queue_enabled));
    EXPECT_FALSE(tr::SessionSettingsSnapshot::has_key(TR_KEY_session_id));
}

TEST_F(SettingsTest, snapshotSupportsKeyedGetSetAndKeyval)
{
    auto snapshot = tr::SessionSettingsSnapshot{};

    ASSERT_TRUE(snapshot.set(TR_KEY_seed_queue_enabled, true));
    EXPECT_EQ(std::optional<bool>{ true }, snapshot.get<bool>(TR_KEY_seed_queue_enabled));
    EXPECT_FALSE(snapshot.set(TR_KEY_seed_queue_enabled, true));
    EXPECT_FALSE(snapshot.set(TR_KEY_seed_queue_enabled, 1));

    ASSERT_TRUE(snapshot.set(TR_KEY_alt_speed_up, size_t{ 777U }));
    EXPECT_EQ(std::optional<size_t>{ 777U }, snapshot.get<size_t>(TR_KEY_alt_speed_up));

    ASSERT_TRUE(snapshot.set(TR_KEY_rpc_enabled, true));
    EXPECT_EQ(std::optional<bool>{ true }, snapshot.get<bool>(TR_KEY_rpc_enabled));

    auto keyval = snapshot.keyval(TR_KEY_rpc_enabled);
    ASSERT_TRUE(keyval);
    EXPECT_EQ(TR_KEY_rpc_enabled, keyval->first);
    EXPECT_EQ(std::optional<bool>{ true }, keyval->second.value_if<bool>());

    EXPECT_FALSE(snapshot.keyval(TR_KEY_session_id));
}

TEST_F(SettingsTest, snapshotSupportsVariantSet)
{
    auto snapshot = tr::SessionSettingsSnapshot{};

    EXPECT_TRUE(snapshot.set(TR_KEY_seed_queue_enabled, tr_variant{ true }));
    EXPECT_TRUE(snapshot.session.seed_queue_enabled);
    EXPECT_FALSE(snapshot.set(TR_KEY_seed_queue_enabled, tr_variant{ true }));
    EXPECT_FALSE(snapshot.set(TR_KEY_seed_queue_enabled, tr_variant{ "wrong-type"sv }));
    EXPECT_TRUE(snapshot.session.seed_queue_enabled);

    EXPECT_TRUE(snapshot.set(TR_KEY_alt_speed_up, tr_variant{ int64_t{ 777 } }));
    EXPECT_EQ(777U, snapshot.alt_speeds.speed_up_kbyps);

    EXPECT_TRUE(snapshot.set(TR_KEY_rpc_username, tr_variant{ "alice"sv }));
    EXPECT_EQ("alice"sv, snapshot.rpc_server.username);

    EXPECT_TRUE(snapshot.set(TR_KEY_encryption, tr_variant{ "required"sv }));
    EXPECT_EQ(TR_ENCRYPTION_REQUIRED, snapshot.session.encryption_mode);

    EXPECT_TRUE(snapshot.set(TR_KEY_seed_ratio_limit, tr_variant{ 3.5 }));
    EXPECT_DOUBLE_EQ(3.5, snapshot.session.ratio_limit);
    EXPECT_FALSE(snapshot.set(TR_KEY_seed_ratio_limit, tr_variant{ 3.5 }));

    auto const keyval = snapshot.keyval(TR_KEY_seed_ratio_limit);
    ASSERT_TRUE(keyval);
    EXPECT_EQ(TR_KEY_seed_ratio_limit, keyval->first);
    ASSERT_TRUE(keyval->second.value_if<double>());
    EXPECT_DOUBLE_EQ(3.5, *keyval->second.value_if<double>());

    EXPECT_FALSE(snapshot.set(TR_KEY_session_id, tr_variant{ "unknown"sv }));
}
