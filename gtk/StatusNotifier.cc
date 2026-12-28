// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include "StatusNotifier.h"

#include "Actions.h"
#include <libdbusmenu-glib/menuitem.h>
#include <libdbusmenu-glib/server.h>
#include <unistd.h>

#include <giomm/dbusintrospection.h>
#include <giomm/dbusmethodinvocation.h>
#include <giomm/dbusownname.h>
#include <giomm/dbuswatchname.h>
#include <giomm/menu.h>
#include <glibmm/miscutils.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
constexpr auto Watcher = "org.kde.StatusNotifierWatcher";
constexpr int TimeoutMs = 5000;
constexpr auto WatcherPath = "/StatusNotifierWatcher";
constexpr auto HostRegistered = "IsStatusNotifierHostRegistered";
constexpr auto Properties = "org.freedesktop.DBus.Properties";
constexpr auto ItemPath = "/StatusNotifierItem";
constexpr auto MenuPath = "/MenuBar";
constexpr auto Interface = "org.kde.StatusNotifierItem";
constexpr auto Xml = R"xml(
<node>
  <interface name="org.kde.StatusNotifierItem">
    <property name="Category" type="s" access="read"/>
    <property name="Id" type="s" access="read"/>
    <property name="Title" type="s" access="read"/>
    <property name="Status" type="s" access="read"/>
    <property name="IconName" type="s" access="read"/>
    <property name="ToolTip" type="(sa(iiay)ss)" access="read"/>
    <property name="ItemIsMenu" type="b" access="read"/>
    <property name="Menu" type="o" access="read"/>
    <method name="Activate"><arg type="i"/><arg type="i"/></method>
    <method name="SecondaryActivate"><arg type="i"/><arg type="i"/></method>
    <signal name="NewToolTip"/>
  </interface>
</node>)xml";

using String = Glib::Variant<Glib::ustring>;
using PropertyMap = std::map<Glib::ustring, Glib::VariantBase>;

bool host_changed(Glib::VariantContainerBase const& args)
{
    using Changes = Glib::Variant<std::tuple<Glib::ustring, PropertyMap, std::vector<Glib::ustring>>>;
    if (!args.is_of_type(Changes::variant_type()))
    {
        return false;
    }
    auto const [interface_name, changed, invalidated] = Glib::VariantBase::cast_dynamic<Changes>(args).get();
    return interface_name == Watcher &&
        (changed.count(HostRegistered) != 0 ||
         std::find(invalidated.begin(), invalidated.end(), HostRegistered) != invalidated.end());
}

void update_item(GSimpleAction* action, GParamSpec*, DbusmenuMenuitem* item)
{
    dbusmenu_menuitem_property_set_bool(item, DBUSMENU_MENUITEM_PROP_ENABLED, g_action_get_enabled(G_ACTION(action)));
    if (auto* const state = g_action_get_state(G_ACTION(action)); state != nullptr)
    {
        dbusmenu_menuitem_property_set(item, DBUSMENU_MENUITEM_PROP_TOGGLE_TYPE, DBUSMENU_MENUITEM_TOGGLE_CHECK);
        dbusmenu_menuitem_property_set_int(item, DBUSMENU_MENUITEM_PROP_TOGGLE_STATE, g_variant_get_boolean(state));
        g_variant_unref(state);
    }
}

void activate_item(DbusmenuMenuitem*, guint, GSimpleAction* action)
{
    g_action_activate(G_ACTION(action), nullptr);
}

// The existing icon-popup model contains sections of parameterless window actions.
DbusmenuServer* create_menu()
{
    auto* const server = dbusmenu_server_new(MenuPath);
    auto* const root = dbusmenu_menuitem_new();
    auto const menu = gtr_action_get_object<Gio::Menu>("icon-popup");
    for (int i = 0; i < menu->get_n_items(); ++i)
    {
        auto const section = menu->get_item_link(i, Gio::MenuModel::Link::SECTION);
        if (!section)
        {
            continue;
        }

        if (dbusmenu_menuitem_get_children(root) != nullptr)
        {
            auto* const separator = dbusmenu_menuitem_new();
            dbusmenu_menuitem_property_set(separator, DBUSMENU_MENUITEM_PROP_TYPE, "separator");
            dbusmenu_menuitem_child_append(root, separator);
            g_object_unref(separator);
        }

        for (int j = 0; j < section->get_n_items(); ++j)
        {
            using Attribute = Gio::MenuModel::Attribute;
            auto const attribute = [&](Attribute key)
            {
                return section->get_item_attribute(j, key, String::variant_type());
            };
            auto const action_name = attribute(Attribute::ACTION);
            auto const name = action_name ? Glib::VariantBase::cast_dynamic<String>(action_name).get() : Glib::ustring{};
            if (!g_str_has_prefix(name.c_str(), "win."))
            {
                continue;
            }

            auto* const item = dbusmenu_menuitem_new();
            dbusmenu_menuitem_property_set_variant(item, DBUSMENU_MENUITEM_PROP_LABEL, attribute(Attribute::LABEL).gobj());
            if (auto icon = attribute(Attribute::ICON))
            {
                dbusmenu_menuitem_property_set_variant(item, DBUSMENU_MENUITEM_PROP_ICON_NAME, icon.gobj());
            }

            auto const action = gtr_action_get(name.substr(4));
            auto* const source = action->gobj();
            update_item(source, nullptr, item);
            g_signal_connect_object(source, "notify::enabled", G_CALLBACK(update_item), item, G_CONNECT_DEFAULT);
            g_signal_connect_object(source, "notify::state", G_CALLBACK(update_item), item, G_CONNECT_DEFAULT);
            auto const activated = DBUSMENU_MENUITEM_SIGNAL_ITEM_ACTIVATED;
            g_signal_connect_object(item, activated, G_CALLBACK(activate_item), source, G_CONNECT_DEFAULT);
            dbusmenu_menuitem_child_append(root, item);
            g_object_unref(item);
        }
    }
    dbusmenu_server_set_root(server, root);
    g_object_unref(root);
    return server;
}
} // namespace

StatusNotifier::StatusNotifier()
    : vtable_{ [](auto const&, auto const&, auto const&, auto const&, auto const&, auto const&, auto const& invocation)
               {
                   invocation->return_value({});
                   gtr_action_activate("toggle-main-window");
               },
               [this](auto& value, auto const&, auto const&, auto const&, auto const&, auto const& name)
               { value = property(name); } }
    , name_{ "org.kde.StatusNotifierItem-" + std::to_string(getpid()) + "-1" }
{
    auto const on_lost = [this](auto const&, auto const&)
    {
        stop_monitoring();
        unavailable();
    };

    // A separate name lets us withdraw the icon without disconnecting Gtk::Application.
    auto const acquired = [this, on_lost](auto const& bus, auto const&)
    {
        bus_ = bus;
        auto const info = Gio::DBus::NodeInfo::create_for_xml(Xml);
        try
        {
            object_id_ = bus_->register_object(ItemPath, info->lookup_interface(Interface), vtable_);
        }
        catch (Glib::Error const&)
        {
            unavailable();
            return;
        }
        menu_ = create_menu();
        auto const appeared = [this](auto const&, auto const&, auto const& owner)
        {
            register_item(owner);
        };
        watch_id_ = Gio::DBus::watch_name(bus_, Watcher, appeared, on_lost);
    };
    name_id_ = Gio::DBus::own_name(Gio::DBus::BusType::SESSION, name_, {}, acquired, on_lost);
}

StatusNotifier::~StatusNotifier()
{
    stop_monitoring();
    g_clear_handle_id(&watch_id_, Gio::DBus::unwatch_name);
    if (object_id_ != 0)
    {
        bus_->unregister_object(object_id_);
    }
    g_clear_object(&menu_);
    g_clear_handle_id(&name_id_, Gio::DBus::unown_name);
}

template<typename Callback>
auto StatusNotifier::on_reply(Callback callback)
{
    // Only the newest watcher request may change the window's visibility.
    auto const finish = [this, generation = ++generation_, callback](auto const& result)
    {
        if (generation != generation_)
        {
            return;
        }
        try
        {
            callback(bus_->call_finish(result));
        }
        catch (Glib::Error const&)
        {
            unavailable();
        }
    };
    return sigc::track_object(finish, *this);
}

void StatusNotifier::register_item(Glib::ustring const& owner)
{
    auto const params = Glib::Variant<std::tuple<Glib::ustring>>::create({ name_ });
    auto const ready = on_reply([this, owner](auto const&) { monitor_host(owner); });
    bus_->call(WatcherPath, Watcher, "RegisterStatusNotifierItem", params, ready, owner, TimeoutMs);
}

void StatusNotifier::monitor_host(Glib::ustring const& owner)
{
    // A watcher can accept our item even when no panel is displaying icons.
    auto const changed =
        [this](auto const&, auto const& sender, auto const&, auto const& iface, auto const& signal, auto const& args)
    {
        if ((iface == Watcher && (signal == "StatusNotifierHostRegistered" || signal == "StatusNotifierHostUnregistered")) ||
            (iface == Properties && signal == "PropertiesChanged" && host_changed(args)))
        {
            check_host(sender);
        }
    };
    subscription_ = bus_->signal_subscribe(changed, owner, {}, {}, WatcherPath);
    check_host(owner);
}

void StatusNotifier::stop_monitoring()
{
    if (subscription_ != 0)
    {
        bus_->signal_unsubscribe(std::exchange(subscription_, 0U));
    }
}

void StatusNotifier::check_host(Glib::ustring const& owner)
{
    // If one host disappears, another may still be displaying our icon.
    auto const update = [this](Glib::VariantContainerBase const& reply)
    {
        using Boolean = Glib::Variant<bool>;
        Glib::Variant<Glib::VariantBase> value;
        reply.get_child(value);
        auto const host = value.get();
        registered_ = host.is_of_type(Boolean::variant_type()) && Glib::VariantBase::cast_dynamic<Boolean>(host).get();
        if (!registered_)
        {
            unavailable();
        }
    };
    auto const params = Glib::Variant<std::tuple<Glib::ustring, Glib::ustring>>::create({ Watcher, HostRegistered });
    using Gio::DBus::CallFlags;
    auto const reply_type = Glib::VariantType("(v)");
    bus_->call(WatcherPath, Properties, "Get", params, on_reply(update), owner, TimeoutMs, CallFlags::NONE, reply_type);
}

void StatusNotifier::unavailable()
{
    ++generation_;
    registered_ = false;
    // Do not leave a minimized window unreachable, or raise a visible window over another app.
    bool visible = false;
    gtr_action_get("toggle-main-window")->get_state(visible);
    if (!visible)
    {
        gtr_action_activate("present-main-window");
    }
}

Glib::VariantBase StatusNotifier::property(Glib::ustring const& name) const
{
    if (name == "ToolTip")
    {
        return Glib::VariantBase(g_variant_new("(sa(iiay)ss)", "", nullptr, g_get_application_name(), tooltip_.c_str()));
    }

    static PropertyMap const properties{
        { "Category", String::create("ApplicationStatus") },
        { "Id", String::create("transmission-gtk") },
        { "Title", String::create(Glib::get_application_name()) },
        { "Status", String::create("Active") },
        { "IconName", String::create("transmission-gtk") },
        { "ItemIsMenu", Glib::Variant<bool>::create(false) },
        { "Menu", Glib::VariantBase(g_variant_new_object_path(MenuPath)) },
    };
    return properties.at(name);
}

void StatusNotifier::set_tooltip(std::string text)
{
    if (tooltip_ != text)
    {
        tooltip_ = std::move(text);
        if (registered_)
        {
            bus_->emit_signal(ItemPath, Interface, "NewToolTip");
        }
    }
}
