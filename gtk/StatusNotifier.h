// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#pragma once

#include <sigc++/trackable.h>

#include <giomm/dbusconnection.h>
#include <giomm/dbusinterfacevtable.h>

#include <string>

struct _DbusmenuServer;

class StatusNotifier : public sigc::trackable
{
public:
    StatusNotifier();
    ~StatusNotifier();
    StatusNotifier(StatusNotifier const&) = delete;
    StatusNotifier& operator=(StatusNotifier const&) = delete;

    void set_tooltip(std::string text);
    [[nodiscard]] bool is_registered() const
    {
        return registered_;
    }

private:
    template<typename Callback>
    auto on_reply(Callback callback);
    void register_item(Glib::ustring const& owner);
    void monitor_host(Glib::ustring const& owner);
    void check_host(Glib::ustring const& owner);
    void stop_monitoring();
    void unavailable();
    [[nodiscard]] Glib::VariantBase property(Glib::ustring const& name) const;

    Gio::DBus::InterfaceVTable vtable_;
    Glib::RefPtr<Gio::DBus::Connection> bus_;
    _DbusmenuServer* menu_ = nullptr;
    guint name_id_ = 0;
    guint object_id_ = 0;
    guint watch_id_ = 0;
    guint subscription_ = 0;
    unsigned generation_ = 0;
    bool registered_ = false;
    std::string tooltip_;
    Glib::ustring name_;
};
