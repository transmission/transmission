// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <event2/event.h>
#include <event2/http.h>

#include "libtransmission/utils-ev.h"

namespace libtransmission::evhelpers
{

void EventBaseDeleter::operator()(struct event_base* evbase) const noexcept
{
    if (evbase != nullptr)
    {
        event_base_free(evbase);
    }
}

void EventDeleter::operator()(struct event* event) const
{
    if (event != nullptr)
    {
        event_del(event);
        event_free(event);
    }
}

} // namespace libtransmission::evhelpers
