// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <cstdint> // uint64_t
#include <future>
#include <memory>
#include <tuple> // std::ignore
#include <type_traits> // std::invoke_result_t
#include <utility>

#include <libtransmission/transmission.h>

#include <libtransmission/block-info.h>
#include <libtransmission/cache.h>
#include <libtransmission/torrent.h>
#include <libtransmission/torrent-ctor.h>
#include <libtransmission/tr-strbuf.h>
#include <libtransmission/values.h>

#include "gtest/gtest.h"
#include "test-fixtures.h"

using namespace std::literals;

namespace libtransmission::test
{

class CacheTest : public SessionTest
{
protected:
    static auto constexpr MaxBlocks = tr_block_index_t{ 4U };

    // Cache writes can stop torrents, so they must run in the session thread.
    template<typename Func>
    auto run_in_session_thread(Func&& func)
    {
        auto promise = std::promise<std::invoke_result_t<Func>>{};
        auto future = promise.get_future();
        session_->run_in_session_thread([&promise, &func]() { promise.set_value(func()); });
        return future.get();
    }

    void SetUp() override
    {
        SessionTest::SetUp();

#ifdef _WIN32
        // add_unwritable_torrent() can't make writes fail on Windows,
        // which reports the failed folder creation as success (#9072).
        GTEST_SKIP();
#endif

        auto const limit = Cache::Memory{ uint64_t{ MaxBlocks } * tr_block_info::BlockSize, Cache::Memory::Units::Bytes };
        EXPECT_EQ(0, run_in_session_thread([this, limit]() { return session_->cache->set_limit(limit); }));
    }

    // Adds a paused torrent whose writes all fail:
    // a regular file sits where its download folder's parent should be.
    [[nodiscard]] tr_torrent* add_unwritable_torrent()
    {
        auto const not_a_folder = tr_pathbuf{ sandboxDir(), "/not-a-folder"sv };
        createFileWithContents(not_a_folder, "x"sv);

        auto* const ctor = tr_ctorNew(session_);
        EXPECT_TRUE(ctor->set_metainfo_from_file(tr_pathbuf{ LIBTRANSMISSION_TEST_ASSETS_DIR, "/perfect-pieces.torrent"sv }));
        tr_ctorSetPaused(ctor, TR_FORCE, true);
        tr_ctorSetDownloadDir(ctor, TR_FORCE, tr_pathbuf{ not_a_folder, "/Downloads"sv });
        auto* const tor = createTorrentAndWaitForVerifyDone(ctor);
        tr_ctorFree(ctor);
        return tor;
    }

    [[nodiscard]] int write_block(tr_torrent const* const tor, tr_block_index_t const block)
    {
        return run_in_session_thread(
            [this, tor, block]()
            {
                auto buf = std::make_unique<Cache::BlockData>(tor->block_size(block));
                return session_->cache->write_block(tor->id(), block, std::move(buf));
            });
    }
};

TEST_F(CacheTest, writeErrorDoesNotFailOtherTorrents)
{
    auto* const bad = add_unwritable_torrent();
    auto* const good = zeroTorrentInit(ZeroTorrentState::NoFiles);

    // overfill the cache with blocks that can't be saved.
    // the failed flush stops their torrent with an error.
    for (tr_block_index_t block = 0; block < MaxBlocks; ++block)
    {
        EXPECT_EQ(0, write_block(bad, block));
    }
    EXPECT_NE(0, write_block(bad, MaxBlocks));
    EXPECT_EQ(TR_STAT_LOCAL_ERROR, run_in_session_thread([bad]() { return bad->error().error_type(); }));

    for (tr_block_index_t block = 0; block < MaxBlocks * 2U; ++block)
    {
        EXPECT_EQ(0, write_block(good, block)) << "block " << block;
    }
}

TEST_F(CacheTest, writeErrorFailsAnotherTorrentOnlyOnce)
{
    auto* const bad = add_unwritable_torrent();
    auto* const good = zeroTorrentInit(ZeroTorrentState::NoFiles);

    // fill the cache with blocks that can't be saved; nothing has tried to save them yet
    for (tr_block_index_t block = 0; block < MaxBlocks; ++block)
    {
        EXPECT_EQ(0, write_block(bad, block));
    }

    // the trim this write triggers tries to save bad's blocks, so it can fail
    std::ignore = write_block(good, 0U);
    EXPECT_EQ(TR_STAT_LOCAL_ERROR, run_in_session_thread([bad]() { return bad->error().error_type(); }));

    for (tr_block_index_t block = 1U; block < MaxBlocks * 2U; ++block)
    {
        EXPECT_EQ(0, write_block(good, block)) << "block " << block;
    }
}

TEST_F(CacheTest, writeErrorStopsRunningTorrentWithLocalError)
{
    auto* const bad = add_unwritable_torrent();
    auto* const good = zeroTorrentInit(ZeroTorrentState::NoFiles);

    // a running torrent with an earlier local error, e.g. a resume file that couldn't be saved
    EXPECT_TRUE(tr_torrentSetTrackerList(bad, "")); // stay off the network
    tr_torrentStartNow(bad);
    run_in_session_thread(
        [bad]()
        {
            bad->error().set_local_error("Unable to save resume file");
            return 0;
        });

    for (tr_block_index_t block = 0; block < MaxBlocks; ++block)
    {
        EXPECT_EQ(0, write_block(bad, block));
    }
    EXPECT_NE(0, write_block(bad, MaxBlocks));
    EXPECT_FALSE(run_in_session_thread([bad]() { return bad->is_running(); }));

    for (tr_block_index_t block = 0; block < MaxBlocks * 2U; ++block)
    {
        EXPECT_EQ(0, write_block(good, block)) << "block " << block;
    }
}

TEST_F(CacheTest, removedTorrentDoesNotFailOtherTorrents)
{
    auto* const bad = add_unwritable_torrent();
    auto* const good = zeroTorrentInit(ZeroTorrentState::NoFiles);

    // fill the cache with blocks that can't be saved, then remove their torrent
    for (tr_block_index_t block = 0; block < MaxBlocks; ++block)
    {
        EXPECT_EQ(0, write_block(bad, block));
    }
    auto const bad_id = tr_torrentId(bad);
    EXPECT_TRUE(run_in_session_thread(
        [this, bad, bad_id]()
        {
            tr_torrentRemove(bad, false, nullptr, nullptr);
            return session_->torrents().get(bad_id) == nullptr;
        }));

    for (tr_block_index_t block = 0; block < MaxBlocks * 2U; ++block)
    {
        EXPECT_EQ(0, write_block(good, block)) << "block " << block;
    }
}

} // namespace libtransmission::test
