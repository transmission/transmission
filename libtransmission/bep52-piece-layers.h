// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#include <iterator>
#include <map>
#include <span>
#include <string>

#include <fmt/format.h>

#include "libtransmission/types.h"

namespace tr::bep52
{
using PieceLayers = std::map<tr_sha256_digest_t, std::span<tr_sha256_digest_t const>>;

inline void append_piece_layers(std::string& benc, PieceLayers const& layers)
{
    benc += "12:piece layersd";
    for (auto const& [root, hashes] : layers)
    {
        benc += "32:";
        benc.append(reinterpret_cast<char const*>(root.data()), root.size());
        fmt::format_to(std::back_inserter(benc), "{}:", hashes.size_bytes());
        benc.append(reinterpret_cast<char const*>(hashes.data()), hashes.size_bytes());
    }
    benc += 'e';
}
} // namespace tr::bep52
