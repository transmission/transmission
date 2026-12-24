// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <future>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/resource.h>
#endif

#include <libtransmission/transmission.h>

#include <libtransmission/bitfield.h>
#include <libtransmission/block-info.h>
#include <libtransmission/error.h>
#include <libtransmission/file.h>
#include <libtransmission/inout.h>
#include <libtransmission/log.h>
#include <libtransmission/makemeta.h>
#include <libtransmission/peer-common.h>
#include <libtransmission/peer-mgr.h>
#include <libtransmission/session.h>
#include <libtransmission/torrent-ctor.h>
#include <libtransmission/torrent.h>
#include <libtransmission/tr-strbuf.h>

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

namespace tr::test
{

// Tests that need local data which is not all zeros, so that
// a buffer that was never read into does not look like good data.
class TorrentDataTest : public SessionTest
{
protected:
    static auto constexpr PieceSize = uint32_t{ 2U * tr_block_info::BlockSize };
    static auto constexpr PiecesPerFile = tr_piece_index_t{ 4U };
    static auto constexpr FileSize = uint64_t{ PieceSize } * PiecesPerFile;

    // Returns a paused torrent of two files, with all of its local data.
    // Files do not share pieces.
    [[nodiscard]] tr_torrent* createSeed()
    {
        auto const top = tr_pathbuf{ tr_sessionGetDownloadDir(session_), "/test-data"sv };
        createFileWithContents(tr_pathbuf{ top, "/a"sv }, contents(0U, FileSize));
        createFileWithContents(tr_pathbuf{ top, "/b"sv }, contents(FileSize, FileSize));

        auto builder = tr_metainfo_builder{ top };
        EXPECT_TRUE(builder.set_piece_size(PieceSize));
        // pieces are only requested if a peer or webseed has them. Nothing listens on this port.
        builder.set_webseeds({ "http://127.0.0.1:1/" });
        EXPECT_FALSE(builder.make_checksums().get());

        auto ctor = tr_ctor{ session_ };
        EXPECT_TRUE(ctor.set_metainfo(builder.benc()));
        ctor.set_paused(TR_FORCE, true);
        auto* const tor = createTorrentAndWaitForVerifyDone(&ctor);
        EXPECT_TRUE(tor->is_done());
        return tor;
    }

    // Runs `func` in the session thread and waits until it is done.
    template<typename Func>
    void runInSessionThread(Func const& func)
    {
        auto done = std::promise<void>{};
        session_->run_in_session_thread(
            [&func, &done]()
            {
                func();
                done.set_value();
            });
        done.get_future().wait();
    }

    // Changes a piece on disk without telling the torrent.
    static void corruptPiece(tr_torrent const* const tor, tr_piece_index_t const piece)
    {
        writePiece(tor, piece, std::string(PieceSize, '\0'));
    }

    // Puts a piece's data on disk and tells the torrent that all of its blocks have arrived.
    static void receivePiece(tr_torrent* const tor, tr_piece_index_t const piece)
    {
        writePiece(tor, piece, contents(uint64_t{ piece } * PieceSize, PieceSize));
        receiveBlocks(tor, piece);
    }

    // Tells the torrent that all of a piece's blocks have arrived, which makes it test the piece.
    static void receiveBlocks(tr_torrent* const tor, tr_piece_index_t const piece)
    {
        for (auto [block, end] = tor->block_span_for_piece(piece); block < end; ++block)
        {
            tor->on_block_received(block);
        }
    }

    // Makes all pieces untested, as they are after loading a resume
    // file whose mtimes do not match the files on disk.
    static void forgetCheckedPieces(tr_torrent* const tor)
    {
        auto const mtimes = std::vector<time_t>(tor->file_count());
        tr_torrent::ResumeHelper{ *tor }.load_checked_pieces(tr_bitfield{ tor->piece_count() }, std::data(mtimes));
    }

    static void setDateDone(tr_torrent* const tor, time_t const when)
    {
        tr_torrent::ResumeHelper{ *tor }.load_date_done(when);
    }

    [[nodiscard]] static time_t dateDone(tr_torrent* const tor)
    {
        return tr_torrent::ResumeHelper{ *tor }.date_done();
    }

    // Returns the pieces that would be requested from a peer that has all of them.
    [[nodiscard]] static std::vector<tr_piece_index_t> requestedPieces(tr_torrent* const tor)
    {
        auto pieces = std::vector<tr_piece_index_t>{};
        auto const peer = MockSeed{ *tor };
        for (auto const& [begin, end] : tr_peerMgrGetNextRequests(tor, &peer, tor->block_count()))
        {
            for (auto block = begin; block < end; ++block)
            {
                if (auto const piece = tor->block_loc(block).piece; std::empty(pieces) || pieces.back() != piece)
                {
                    pieces.push_back(piece);
                }
            }
        }
        return pieces;
    }

private:
    class MockSeed final : public tr_peer
    {
    public:
        explicit MockSeed(tr_torrent const& tor)
            : tr_peer{ tor }
            , has_{ tor.piece_count() }
        {
            has_.set_has_all();
        }

        [[nodiscard]] Speed get_piece_speed(uint64_t /*now*/, tr_direction /*direction*/) const override
        {
            return {};
        }

        [[nodiscard]] std::string display_name() const override
        {
            return "seed";
        }

        [[nodiscard]] tr_bitfield const& has() const noexcept override
        {
            return has_;
        }

        [[nodiscard]] size_t active_req_count(tr_direction /*direction*/) const noexcept override
        {
            return {};
        }

        void request_blocks(tr_block_span_t const* /*block_spans*/, size_t /*n_spans*/) override
        {
        }

        void ban() override
        {
        }

    private:
        tr_bitfield has_;
    };

    static void writePiece(tr_torrent const* const tor, tr_piece_index_t const piece, std::string_view const data)
    {
        auto const file = piece / PiecesPerFile;
        auto const offset = uint64_t{ piece % PiecesPerFile } * PieceSize;
        auto const fd = tr_sys_file_open(tr_torrentFindFile(tor, file), TR_SYS_FILE_WRITE, 0600);
        ASSERT_NE(TR_BAD_SYS_FILE, fd);
        EXPECT_TRUE(tr_sys_file_write_at(fd, std::data(data), std::size(data), offset, nullptr));
        EXPECT_TRUE(tr_sys_file_close(fd));
    }

    // The torrent's data in [offset, offset + size). Has no zeros, and differs from piece to piece.
    [[nodiscard]] static std::string contents(uint64_t const offset, uint64_t const size)
    {
        auto ret = std::string(size, '\0');
        for (uint64_t i = 0U; i < size; ++i)
        {
            ret[i] = static_cast<char>(1U + ((offset + i) % 251U));
        }
        return ret;
    }
};

TEST_F(TorrentDataTest, readFailsIfFileIsTooShort)
{
    auto* const tor = createSeed();

    // cut the first file off after its first piece
    auto const fd = tr_sys_file_open(tr_torrentFindFile(tor, 0U), TR_SYS_FILE_WRITE, 0600);
    ASSERT_NE(TR_BAD_SYS_FILE, fd);
    EXPECT_TRUE(tr_sys_file_truncate(fd, PieceSize));
    EXPECT_TRUE(tr_sys_file_close(fd));

    runInSessionThread(
        [&]()
        {
            auto buf = std::array<uint8_t, tr_block_info::BlockSize>{};
            EXPECT_EQ(0, tr_ioRead(*tor, session_->openFiles(), tor->piece_loc(0U), buf));
            EXPECT_NE(0, tr_ioRead(*tor, session_->openFiles(), tor->piece_loc(1U), buf));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, pieceThatFailsItsLazyCheckIsRequested)
{
    static auto constexpr GoodPiece = tr_piece_index_t{ 0U };
    static auto constexpr BadPiece = tr_piece_index_t{ 1U };

    auto* const tor = createSeed();
    tr_torrentStartNow(tor);

    runInSessionThread(
        [&]()
        {
            corruptPiece(tor, BadPiece);
            forgetCheckedPieces(tor);

            EXPECT_TRUE(tor->ensure_piece_is_checked(GoodPiece));
            EXPECT_TRUE(tor->has_piece(GoodPiece));
            EXPECT_FALSE(tor->ensure_piece_is_checked(BadPiece));
            EXPECT_FALSE(tor->has_piece(BadPiece));

            tor->do_idle_work();
            EXPECT_EQ(TR_STATUS_DOWNLOAD, tor->activity());
            EXPECT_EQ(std::vector{ BadPiece }, requestedPieces(tor));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, pieceThatFailsItsLazyCheckAfterTorrentIsDoneIsRequested)
{
    static auto constexpr FirstPiece = tr_piece_index_t{ 1U };
    static auto constexpr SecondPiece = tr_piece_index_t{ 6U };

    auto* const tor = createSeed();
    tr_torrentStartNow(tor);

    runInSessionThread(
        [&]()
        {
            corruptPiece(tor, FirstPiece);
            corruptPiece(tor, SecondPiece);
            forgetCheckedPieces(tor);

            // a peer asks for one of the bad pieces, and it is downloaded again
            EXPECT_FALSE(tor->ensure_piece_is_checked(FirstPiece));
            tor->do_idle_work();
            EXPECT_FALSE(tor->is_done());
            receivePiece(tor, FirstPiece);
            tor->do_idle_work();
            EXPECT_TRUE(tor->is_done());

            // then a peer asks for the other one
            EXPECT_FALSE(tor->ensure_piece_is_checked(SecondPiece));
            tor->do_idle_work();
            EXPECT_FALSE(tor->is_done());
            EXPECT_EQ(std::vector{ SecondPiece }, requestedPieces(tor));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, repairedTorrentIsNotANewDownload)
{
    static auto constexpr File = tr_file_index_t{ 1U };
    static auto constexpr FirstPiece = tr_piece_index_t{ 0U };
    static auto constexpr SecondPiece = tr_piece_index_t{ PiecesPerFile };
    static auto constexpr DateDone = time_t{ 1000 };

    auto* const tor = createSeed();
    tr_torrentStartNow(tor);

    runInSessionThread(
        [&]()
        {
            auto new_downloads = std::vector<bool>{};
            auto const done_tag = tor->done_.connect_scoped([&new_downloads](tr_torrent*, bool is_new_download)
                                                            { new_downloads.push_back(is_new_download); });
            auto notifications = std::vector<bool>{};
            session_->setTorrentCompletenessCallback(
                [&notifications](tr_torrent_id_t, tr_completeness completeness, bool was_running)
                {
                    if (completeness != TR_LEECH)
                    {
                        notifications.push_back(was_running);
                    }
                });

            setDateDone(tor, DateDone);
            tor->bytes_downloaded_ += PieceSize;
            corruptPiece(tor, FirstPiece);
            corruptPiece(tor, SecondPiece);
            forgetCheckedPieces(tor);

            // a piece fails its lazy check and is downloaded again
            EXPECT_FALSE(tor->ensure_piece_is_checked(FirstPiece));
            tor->do_idle_work();
            EXPECT_FALSE(tor->is_done());
            receivePiece(tor, FirstPiece);
            tor->do_idle_work();
            EXPECT_TRUE(tor->is_done());
            EXPECT_EQ(std::vector{ false }, new_downloads);
            EXPECT_EQ(std::vector{ false }, notifications);
            EXPECT_EQ(DateDone, dateDone(tor));

            // but it is a new download if the user wants another file in the meantime
            EXPECT_FALSE(tor->ensure_piece_is_checked(SecondPiece));
            tor->do_idle_work();
            EXPECT_FALSE(tor->is_done());
            tr_torrentSetFileDLs(tor, &File, 1U, true);
            receivePiece(tor, SecondPiece);
            tor->do_idle_work();
            EXPECT_TRUE(tor->is_done());
            EXPECT_EQ((std::vector{ false, true }), new_downloads);
            EXPECT_EQ((std::vector{ false, true }), notifications);
            EXPECT_NE(DateDone, dateDone(tor));

            session_->setTorrentCompletenessCallback({});
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, unwantedPieceThatFailsItsLazyCheckIsKept)
{
    static auto constexpr File = tr_file_index_t{ 1U };
    static auto constexpr BadPiece = tr_piece_index_t{ PiecesPerFile };

    auto* const tor = createSeed();
    tr_torrentSetFileDLs(tor, &File, 1U, false);

    runInSessionThread(
        [&]()
        {
            corruptPiece(tor, BadPiece);
            forgetCheckedPieces(tor);

            EXPECT_FALSE(tor->ensure_piece_is_checked(BadPiece));
            EXPECT_TRUE(tor->has_piece(BadPiece));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, missingPieceIsKeptByItsLazyCheck)
{
    static auto constexpr File = tr_file_index_t{ 1U };
    static auto constexpr MissingPiece = tr_piece_index_t{ PiecesPerFile };

    auto* const tor = createSeed();

    runInSessionThread(
        [&]()
        {
            session_->close_torrent_files(tor->id());
            EXPECT_TRUE(tr_sys_path_remove(tr_torrentFindFile(tor, File)));
            forgetCheckedPieces(tor);

            EXPECT_FALSE(tor->ensure_piece_is_checked(MissingPiece));
            EXPECT_TRUE(tor->has_piece(MissingPiece));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, onlyPieceThatCanBeReadIsCountedAsCorrupt)
{
    static auto constexpr File = tr_file_index_t{ 1U };
    static auto constexpr CorruptPiece = tr_piece_index_t{ 0U };
    static auto constexpr MissingPiece = tr_piece_index_t{ PiecesPerFile };

    auto* const tor = createSeed();
    corruptPiece(tor, CorruptPiece);
    EXPECT_TRUE(tr_sys_path_remove(tr_torrentFindFile(tor, File)));
    blockingTorrentVerify(tor);
    tr_torrentStartNow(tor);

    runInSessionThread(
        [&]()
        {
            auto bad_pieces = std::vector<tr_piece_index_t>{};
            auto const bad_tag = tor->got_bad_piece_.connect_scoped([&bad_pieces](tr_torrent*, tr_piece_index_t piece)
                                                                    { bad_pieces.push_back(piece); });

            // the downloaded data is wrong, so the piece is tried again
            receiveBlocks(tor, CorruptPiece);
            EXPECT_FALSE(tor->has_piece(CorruptPiece));
            EXPECT_EQ(std::vector{ CorruptPiece }, bad_pieces);
            EXPECT_EQ(PieceSize, tor->bytes_corrupt_.ever());
            EXPECT_FALSE(tor->error().is_local_error());
            tor->do_idle_work();
            EXPECT_TRUE(tor->is_running());

            // The piece cannot be read back. Nothing shows that its data is
            // wrong, so it is not reported as bad, which blames peers.
            // The torrent stops, because trying again could go on forever.
            receiveBlocks(tor, MissingPiece);
            EXPECT_FALSE(tor->has_piece(MissingPiece));
            EXPECT_EQ(std::vector{ CorruptPiece }, bad_pieces);
            EXPECT_EQ(PieceSize, tor->bytes_corrupt_.ever());
            EXPECT_TRUE(tor->error().is_local_error());
            tor->do_idle_work();
            EXPECT_FALSE(tor->is_running());
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, fileIsRequestedWhenItIsWantedAfterTorrentIsDone)
{
    static auto constexpr File = tr_file_index_t{ 1U };
    static auto constexpr FirstFilePiece = tr_piece_index_t{ 0U };
    static auto constexpr SecondFilePiece = tr_piece_index_t{ PiecesPerFile };

    // each file misses a piece, and only the first file is wanted
    auto* const tor = createSeed();
    corruptPiece(tor, FirstFilePiece);
    corruptPiece(tor, SecondFilePiece);
    blockingTorrentVerify(tor);
    tr_torrentSetFileDLs(tor, &File, 1U, false);
    tr_torrentStartNow(tor);

    runInSessionThread(
        [&]()
        {
            EXPECT_FALSE(tor->is_done());
            receivePiece(tor, FirstFilePiece);
            tor->do_idle_work();
            EXPECT_TRUE(tor->is_done());

            tr_torrentSetFileDLs(tor, &File, 1U, true);
            EXPECT_FALSE(tor->is_done());
            EXPECT_EQ(std::vector{ SecondFilePiece }, requestedPieces(tor));
        });

    tr_torrentRemove(tor, false);
}

#ifndef _WIN32

// While this is alive, opening a file fails with EMFILE.
class NoMoreOpenFiles
{
public:
    NoMoreOpenFiles()
    {
        EXPECT_EQ(0, getrlimit(RLIMIT_NOFILE, &old_limit_));
        auto limit = old_limit_;
        limit.rlim_cur = 0U;
        EXPECT_EQ(0, setrlimit(RLIMIT_NOFILE, &limit));
    }

    ~NoMoreOpenFiles()
    {
        EXPECT_EQ(0, setrlimit(RLIMIT_NOFILE, &old_limit_));
    }

    NoMoreOpenFiles(NoMoreOpenFiles&&) = delete;
    NoMoreOpenFiles(NoMoreOpenFiles const&) = delete;
    NoMoreOpenFiles& operator=(NoMoreOpenFiles&&) = delete;
    NoMoreOpenFiles& operator=(NoMoreOpenFiles const&) = delete;

private:
    rlimit old_limit_ = {};
};

TEST_F(TorrentDataTest, ioFailsIfFileCannotBeOpened)
{
    auto* const tor = createSeed();

    runInSessionThread(
        [&]()
        {
            session_->close_torrent_files(tor->id());
            auto const no_more_open_files = NoMoreOpenFiles{};

            auto buf = std::array<uint8_t, tr_block_info::BlockSize>{};
            EXPECT_EQ(EMFILE, tr_ioRead(*tor, session_->openFiles(), tor->piece_loc(0U), buf));
            EXPECT_EQ(EMFILE, tr_ioWrite(*tor, session_->openFiles(), tor->piece_loc(0U), buf));
        });

    tr_torrentRemove(tor, false);
}

TEST_F(TorrentDataTest, pieceIsKeptIfItsFileCannotBeOpened)
{
    static auto constexpr Piece = tr_piece_index_t{ 0U };

    auto* const tor = createSeed();

    runInSessionThread(
        [&]()
        {
            session_->close_torrent_files(tor->id());
            forgetCheckedPieces(tor);

            {
                auto const no_more_open_files = NoMoreOpenFiles{};
                EXPECT_FALSE(tor->ensure_piece_is_checked(Piece));
                EXPECT_TRUE(tor->has_piece(Piece));
            }

            EXPECT_TRUE(tor->ensure_piece_is_checked(Piece));
        });

    tr_torrentRemove(tor, false);
}

#endif

} // namespace tr::test
