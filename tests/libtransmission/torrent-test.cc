// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <future>
#include <memory>
#include <ranges>
#include <utility>
#include <vector>

#include <libtransmission/transmission.h>

#include <libtransmission/bitfield.h>
#include <libtransmission/file.h>
#include <libtransmission/log.h>
#include <libtransmission/torrent.h>

#include "test-fixtures.h"

using TorrentTest = tr::test::SessionTest;

namespace
{
auto constexpr TorFilenames = std::array{
    "Android-x86 8.1 r6 iso.torrent"sv,
    "debian-11.2.0-amd64-DVD-1.iso.torrent"sv,
    "ubuntu-18.04.6-desktop-amd64.iso.torrent"sv,
    "ubuntu-20.04.4-desktop-amd64.iso.torrent"sv,
};

[[nodiscard]] std::future<std::vector<tr_stat>> statAsync(tr_session* const session)
{
    // shared, so that a callback that runs after the caller stops waiting still has its promise
    auto const promise = std::make_shared<std::promise<std::vector<tr_stat>>>();
    auto future = promise->get_future();
    tr_torrentStatAsync(session, [promise](std::vector<tr_stat> stats) { promise->set_value(std::move(stats)); });
    return future;
}

struct ReportedPieces
{
    std::vector<tr_piece_index_t> bad;
    std::vector<tr_piece_index_t> lost;
};

// Tells the torrent that every block of the piece has arrived, which makes it
// test the piece, and returns the pieces that it reported as bad or lost.
[[nodiscard]] ReportedPieces receivePiece(tr_session* const session, tr_torrent* const tor, tr_piece_index_t const piece)
{
    auto reported = ReportedPieces{};
    auto done = std::promise<void>{};
    session->run_in_session_thread(
        [&]()
        {
            auto const bad_tag = tor->got_bad_piece_.connect_scoped([&reported](tr_torrent*, tr_piece_index_t bad_piece)
                                                                    { reported.bad.push_back(bad_piece); });
            auto const lost_tag = tor->lost_piece_.connect_scoped([&reported](tr_torrent*, tr_piece_index_t lost_piece)
                                                                  { reported.lost.push_back(lost_piece); });

            for (auto [block, end] = tor->block_span_for_piece(piece); block < end; ++block)
            {
                tor->on_block_received(block);
            }

            done.set_value();
        });
    EXPECT_EQ(std::future_status::ready, done.get_future().wait_for(5s));
    return reported;
}
} // namespace

TEST_F(TorrentTest, queueMoveUp)
{
    static constexpr auto ExpectedQueuePosition = std::array{ 0, 1, 3, 2 };
    auto ctor = tr_ctor{ session_ };
    auto torrents = std::array<tr_torrent*, TorFilenames.size()>{};
    std::ranges::transform(
        TorFilenames,
        torrents.begin(),
        [this](auto const filename) { return torrentInitFromFile(filename); });
    auto const move_torrents = std::array{ torrents[0], torrents[1], torrents[3] };

    // Pre-test sanity checks
    for (size_t i = 0; i < torrents.size(); ++i)
    {
        ASSERT_EQ(i, torrents[i]->queue_position());
        ASSERT_EQ(i + 1U, torrents[i]->id());
    }

    tr_torrent::queue_move_up(move_torrents);

    for (size_t i = 0; i < ExpectedQueuePosition.size(); ++i)
    {
        EXPECT_EQ(ExpectedQueuePosition[i], torrents[i]->queue_position()) << i;
    }
}

TEST_F(TorrentTest, queueMoveDown)
{
    static constexpr auto ExpectedQueuePosition = std::array{ 1, 0, 2, 3 };
    auto ctor = tr_ctor{ session_ };
    auto torrents = std::array<tr_torrent*, TorFilenames.size()>{};
    std::ranges::transform(
        TorFilenames,
        torrents.begin(),
        [this](auto const filename) { return torrentInitFromFile(filename); });
    auto const move_torrents = std::array{ torrents[0], torrents[2], torrents[3] };

    // Pre-test sanity checks
    for (size_t i = 0; i < torrents.size(); ++i)
    {
        ASSERT_EQ(i, torrents[i]->queue_position());
        ASSERT_EQ(i + 1U, torrents[i]->id());
    }

    tr_torrent::queue_move_down(move_torrents);

    for (size_t i = 0; i < ExpectedQueuePosition.size(); ++i)
    {
        EXPECT_EQ(ExpectedQueuePosition[i], torrents[i]->queue_position()) << i;
    }
}

TEST_F(TorrentTest, queueMoveTop)
{
    static constexpr auto ExpectedQueuePosition = std::array{ 0, 3, 1, 2 };
    auto ctor = tr_ctor{ session_ };
    auto torrents = std::array<tr_torrent*, TorFilenames.size()>{};
    std::ranges::transform(
        TorFilenames,
        torrents.begin(),
        [this](auto const filename) { return torrentInitFromFile(filename); });
    auto const move_torrents = std::array{ torrents[0], torrents[2], torrents[3] };

    // Pre-test sanity checks
    for (size_t i = 0; i < torrents.size(); ++i)
    {
        ASSERT_EQ(i, torrents[i]->queue_position());
        ASSERT_EQ(i + 1U, torrents[i]->id());
    }

    tr_torrent::queue_move_top(move_torrents);

    for (size_t i = 0; i < ExpectedQueuePosition.size(); ++i)
    {
        EXPECT_EQ(ExpectedQueuePosition[i], torrents[i]->queue_position()) << i;
    }
}

TEST_F(TorrentTest, queueMoveBottom)
{
    static constexpr auto ExpectedQueuePosition = std::array{ 1, 2, 0, 3 };
    auto ctor = tr_ctor{ session_ };
    auto torrents = std::array<tr_torrent*, TorFilenames.size()>{};
    std::ranges::transform(
        TorFilenames,
        torrents.begin(),
        [this](auto const filename) { return torrentInitFromFile(filename); });
    auto const move_torrents = std::array{ torrents[0], torrents[1], torrents[3] };

    // Pre-test sanity checks
    for (size_t i = 0; i < torrents.size(); ++i)
    {
        ASSERT_EQ(i, torrents[i]->queue_position());
        ASSERT_EQ(i + 1U, torrents[i]->id());
    }

    tr_torrent::queue_move_bottom(move_torrents);

    for (size_t i = 0; i < ExpectedQueuePosition.size(); ++i)
    {
        EXPECT_EQ(ExpectedQueuePosition[i], torrents[i]->queue_position()) << i;
    }
}

TEST_F(TorrentTest, statAsyncCallsBackOnTheSessionThread)
{
    auto const on_session_thread = std::make_shared<std::promise<bool>>();
    auto future = on_session_thread->get_future();
    tr_torrentStatAsync(
        session_,
        [session = session_, on_session_thread](std::vector<tr_stat> const& /*stats*/)
        { on_session_thread->set_value(session->am_in_session_thread()); });

    ASSERT_EQ(std::future_status::ready, future.wait_for(5s));
    EXPECT_TRUE(future.get());
}

TEST_F(TorrentTest, statAsyncRunsAfterQueuedWork)
{
    auto* const tor = zeroTorrentInit(ZeroTorrentState::Complete);
    ASSERT_NE(nullptr, tor);
    tr_torrentStartNow(tor);
    ASSERT_EQ(TR_STATUS_SEED, tr_torrentStat(tor).activity);

    // Hold the session thread, so that the stop is still queued when the stats are requested.
    auto release = std::promise<void>{};
    session_->queue_session_thread([released = release.get_future().share()] { released.wait(); });
    tr_torrentStop(tor);
    EXPECT_EQ(TR_STATUS_SEED, tr_torrentStat(tor).activity); // a synchronous stat runs ahead of the stop
    auto future = statAsync(session_);
    release.set_value();

    ASSERT_EQ(std::future_status::ready, future.wait_for(5s));
    auto const stats = future.get();
    ASSERT_EQ(1U, std::size(stats));
    EXPECT_EQ(TR_STATUS_STOPPED, stats.front().activity);

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentTest, statAsyncReportsEveryTorrentById)
{
    auto torrents = std::array<tr_torrent*, TorFilenames.size()>{};
    std::ranges::transform(
        TorFilenames,
        torrents.begin(),
        [this](auto const filename) { return torrentInitFromFile(filename); });

    auto future = statAsync(session_);
    ASSERT_EQ(std::future_status::ready, future.wait_for(5s));
    auto stats = future.get();
    ASSERT_EQ(std::size(torrents), std::size(stats));
    for (auto const* const tor : torrents)
    {
        auto const iter = std::ranges::find(stats, tor->id(), &tr_stat::id);
        ASSERT_NE(std::end(stats), iter);
        EXPECT_EQ(tor->total_size(), iter->size_when_done); // each torrent has a different size
    }

    // the request queues behind the removal
    auto const removed_id = torrents.front()->id();
    tr_torrentRemove(torrents.front(), false);
    future = statAsync(session_);
    ASSERT_EQ(std::future_status::ready, future.wait_for(5s));
    stats = future.get();
    EXPECT_EQ(std::size(torrents) - 1U, std::size(stats));
    EXPECT_EQ(std::end(stats), std::ranges::find(stats, removed_id, &tr_stat::id));
}

TEST_F(TorrentTest, statAsyncIgnoresAnEmptyCallback)
{
    auto const old_level = tr_logGetLevel();
    tr_logClearQueue();
    tr_logSetLevel(TR_LOG_WARN);
    tr_logSetQueueEnabled(true);

    tr_torrentStatAsync(session_, {});
    auto const msgs = tr_logGetQueue();
    EXPECT_NE(std::end(msgs), std::ranges::find(msgs, "callback != nullptr"sv, &tr_log_message::message));

    // the session thread survives to answer the next request
    auto future = statAsync(session_);
    ASSERT_EQ(std::future_status::ready, future.wait_for(5s));
    EXPECT_TRUE(std::empty(future.get()));

    tr_logSetQueueEnabled(false);
    tr_logSetLevel(old_level);
}

TEST_F(TorrentTest, downloadedPieceThatFailsItsChecksumIsCorrupt)
{
    static auto constexpr Piece = tr_piece_index_t{ 0U };

    // the torrent is missing its first piece, and the data on disk in its place is wrong
    auto* const tor = zeroTorrentInit(ZeroTorrentState::Partial);
    ASSERT_NE(nullptr, tor);
    ASSERT_FALSE(tor->has_piece(Piece));

    auto const reported = receivePiece(session_, tor, Piece);

    EXPECT_FALSE(tor->has_piece(Piece));
    EXPECT_EQ(std::vector{ Piece }, reported.bad);
    EXPECT_TRUE(std::empty(reported.lost));
    EXPECT_EQ(tor->piece_size(Piece), tr_torrentStat(tor).corrupt_ever);

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentTest, downloadedPieceThatCannotBeReadIsNotCorrupt)
{
    static auto constexpr Piece = tr_piece_index_t{ 0U };

    // none of the torrent's files exist, so the piece cannot be read back
    auto* const tor = zeroTorrentInit(ZeroTorrentState::NoFiles);
    ASSERT_NE(nullptr, tor);
    ASSERT_FALSE(tor->has_piece(Piece));

    auto const reported = receivePiece(session_, tor, Piece);

    // the piece is wanted again, but nothing shows that its data
    // was wrong, so it is not reported as bad, which blames peers
    EXPECT_FALSE(tor->has_piece(Piece));
    EXPECT_TRUE(std::empty(reported.bad));
    EXPECT_EQ(std::vector{ Piece }, reported.lost);
    EXPECT_EQ(0U, tr_torrentStat(tor).corrupt_ever);

    tr_torrentRemove(tor, false);
}

namespace tr::test
{

TEST_F(TorrentTest, pieceThatFailsItsLazyCheckIsWantedAgain)
{
    static auto constexpr GoodPiece = tr_piece_index_t{ 1U };
    static auto constexpr BadPiece = tr_piece_index_t{ 2U };

    auto* const tor = zeroTorrentInit(ZeroTorrentState::Complete);
    ASSERT_NE(nullptr, tor);
    tr_torrentStartNow(tor);
    ASSERT_EQ(TR_STATUS_SEED, tr_torrentStat(tor).activity);

    // the last piece is the only one that holds the last file
    auto const unreadable_piece = tor->piece_count() - 1U;
    auto const last_file = tor->file_count() - 1U;
    ASSERT_EQ(unreadable_piece, tor->piece_span_for_file(last_file).begin);

    // change a piece behind the torrent's back
    static auto constexpr Garbage = "garbage"sv;
    auto const fd = tr_sys_file_open(tr_torrentFindFile(tor, 0U), TR_SYS_FILE_WRITE, 0600);
    ASSERT_NE(TR_BAD_SYS_FILE, fd);
    EXPECT_TRUE(tr_sys_file_write_at(fd, std::data(Garbage), std::size(Garbage), tor->piece_loc(BadPiece).byte, nullptr));
    tr_sys_file_close(fd);

    // make another piece unreadable
    EXPECT_TRUE(tr_sys_path_remove(tr_torrentFindFile(tor, last_file)));

    auto lost_pieces = std::vector<tr_piece_index_t>{};
    auto done = std::promise<void>{};
    session_->run_in_session_thread(
        [&]()
        {
            auto const tag = tor->lost_piece_.connect_scoped([&lost_pieces](tr_torrent*, tr_piece_index_t piece)
                                                             { lost_pieces.push_back(piece); });

            // the pieces are untested again, as they are after loading
            // a resume file whose mtimes do not match the files on disk
            auto const mtimes = std::vector<time_t>(tor->file_count());
            tr_torrent::ResumeHelper{ *tor }.load_checked_pieces(tr_bitfield{ tor->piece_count() }, std::data(mtimes));

            EXPECT_TRUE(tor->ensure_piece_is_checked(GoodPiece));
            EXPECT_TRUE(tor->has_piece(GoodPiece));

            EXPECT_TRUE(tor->has_piece(BadPiece));
            EXPECT_FALSE(tor->ensure_piece_is_checked(BadPiece));
            EXPECT_FALSE(tor->has_piece(BadPiece));

            // a piece that can't be read is not given up on:
            // its file may come back, e.g. when a drive is reconnected
            EXPECT_FALSE(tor->ensure_piece_is_checked(unreadable_piece));
            EXPECT_TRUE(tor->has_piece(unreadable_piece));

            done.set_value();
        });
    ASSERT_EQ(std::future_status::ready, done.get_future().wait_for(5s));

    // the bad piece is no longer counted as local data, so the torrent downloads it again
    EXPECT_EQ(std::vector{ BadPiece }, lost_pieces);
    EXPECT_TRUE(waitFor([tor] { return tr_torrentStat(tor).activity == TR_STATUS_DOWNLOAD; }, 5s));
    EXPECT_EQ(tor->piece_size(BadPiece), tr_torrentStat(tor).left_until_done);

    tr_torrentRemove(tor, false);
}

} // namespace tr::test
