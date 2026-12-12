// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring> /* for strcspn() */
#include <ctime>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <event2/buffer.h>
#include <event2/http.h>
#include <event2/listener.h>

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <fmt/ranges.h> // fmt::join

#include <libdeflate.h>

#include "libtransmission/crypto-utils.h" /* tr_ssha1_matches() */
#include "libtransmission/error.h"
#include "libtransmission/file-utils.h"
#include "libtransmission/log.h"
#include "libtransmission/net.h"
#include "libtransmission/platform.h" /* tr_getWebClientDir() */
#include "libtransmission/quark.h"
#include "libtransmission/rpc-server.h"
#include "libtransmission/rpcimpl.h"
#include "libtransmission/session.h"
#include "libtransmission/string-utils.h"
#include "libtransmission/timer.h"
#include "libtransmission/tr-strbuf.h"
#include "libtransmission/types.h"
#include "libtransmission/variant.h"
#include "libtransmission/web-utils.h"

struct evbuffer;

/* session_id is used to make cross-site request forgery attacks difficult.
 * Don't disable this feature unless you really know what you're doing!
 * https://en.wikipedia.org/wiki/Cross-site_request_forgery
 * https://shiflett.org/articles/cross-site-request-forgeries
 * http://www.webappsec.org/lists/websecurity/archive/2008-04/msg00037.html */
#define REQUIRE_SESSION_ID

#define MY_REALM "Transmission"

using namespace std::literals;

namespace
{
auto constexpr TrUnixSocketPrefix = "unix:"sv;

/* The maximum size of a unix socket path is defined per-platform based on sockaddr_un.sun_path.
 * On Windows the fallback is the length of an ipv6 address. Subtracting one at the end is for
 * double counting null terminators from sun_path and TrUnixSocketPrefix. */
#ifdef _WIN32
auto inline constexpr TrUnixAddrStrLen = size_t{ INET6_ADDRSTRLEN };
#else
auto inline constexpr TrUnixAddrStrLen = size_t{ sizeof(std::declval<struct sockaddr_un>().sun_path) +
                                                 std::size(TrUnixSocketPrefix) };
#endif

enum tr_rpc_address_type : uint8_t
{
    TR_RPC_INET_ADDR,
    TR_RPC_UNIX_ADDR
};

class tr_unix_addr
{
public:
    [[nodiscard]] std::string to_string() const
    {
        return std::empty(unix_socket_path_) ? std::string(TrUnixSocketPrefix) : unix_socket_path_;
    }

    [[nodiscard]] bool from_string(std::string_view src)
    {
        if (!tr_strv_starts_with(src, TrUnixSocketPrefix))
        {
            return false;
        }

        if (std::size(src) >= TrUnixAddrStrLen)
        {
            tr_logAddError(
                fmt::format(
                    fmt::runtime(_("Unix socket path must be fewer than {count} characters (including '{prefix}' prefix)")),
                    fmt::arg("count", TrUnixAddrStrLen - 1),
                    fmt::arg("prefix", TrUnixSocketPrefix)));
            return false;
        }
        unix_socket_path_ = src;
        return true;
    }

private:
    std::string unix_socket_path_;
};
} // namespace

class tr_rpc_address
{
public:
    tr_rpc_address()
        : inet_addr_{ tr_address::any(TR_AF_INET) }
    {
    }

    [[nodiscard]] constexpr auto is_unix_addr() const noexcept
    {
        return type_ == TR_RPC_UNIX_ADDR;
    }

    [[nodiscard]] constexpr auto is_inet_addr() const noexcept
    {
        return type_ == TR_RPC_INET_ADDR;
    }

    bool from_string(std::string_view src)
    {
        if (auto address = tr_address::from_string(src); address.has_value())
        {
            type_ = TR_RPC_INET_ADDR;
            inet_addr_ = address.value();
            return true;
        }

        if (unix_addr_.from_string(src))
        {
            type_ = TR_RPC_UNIX_ADDR;
            return true;
        }

        return false;
    }

    [[nodiscard]] std::string to_string(tr_port port = {}) const
    {
        if (type_ == TR_RPC_UNIX_ADDR)
        {
            return unix_addr_.to_string();
        }

        if (std::empty(port))
        {
            return inet_addr_.display_name();
        }
        return tr_socket_address::display_name(inet_addr_, port);
    }

private:
    tr_rpc_address_type type_ = TR_RPC_INET_ADDR;
    struct tr_address inet_addr_;
    class tr_unix_addr unix_addr_;
};

namespace
{
int constexpr DeflateLevel = 6; // medium / default

// Prevent clickjacking on the browser-facing WebUI and RPC responses.
// https://github.com/transmission/transmission/issues/8726
// https://cheatsheetseries.owasp.org/cheatsheets/Clickjacking_Defense_Cheat_Sheet.html.
void add_clickjacking_prevention_headers(struct evkeyvalq* headers)
{
    // Send X-Frame-Options for older browsers + CSP frame-ancestors for newer ones
    evhttp_add_header(headers, "X-Frame-Options", "SAMEORIGIN");
    evhttp_add_header(headers, "Content-Security-Policy", "frame-ancestors 'self'");
}

void send_simple_response(struct evhttp_request* req, int code, char const* text = nullptr)
{
    char const* code_text = tr_webGetResponseStr(code);
    struct evbuffer* body = evbuffer_new();

    evbuffer_add_printf(body, "<h1>%d: %s</h1>", code, code_text);

    if (text != nullptr)
    {
        evbuffer_add_printf(body, "%s", text);
    }

    evhttp_send_reply(req, code, code_text, body);

    evbuffer_free(body);
}

// ---

[[nodiscard]] constexpr char const* mimetype_guess(std::string_view path)
{
    // these are the ones we need for serving the web client's files...
    auto constexpr Types = std::array<std::pair<std::string_view, char const*>, 7>{ {
        { ".css"sv, "text/css" },
        { ".gif"sv, "image/gif" },
        { ".html"sv, "text/html" },
        { ".ico"sv, "image/vnd.microsoft.icon" },
        { ".js"sv, "application/javascript" },
        { ".png"sv, "image/png" },
        { ".svg"sv, "image/svg+xml" },
    } };

    for (auto const& [suffix, mime_type] : Types)
    {
        if (tr_strv_ends_with(path, suffix))
        {
            return mime_type;
        }
    }

    return "application/octet-stream";
}

[[nodiscard]] evbuffer* make_response(struct evhttp_request* req, tr_rpc_server const* server, std::string_view content)
{
    auto* const out = evbuffer_new();
    auto const* const input_headers = evhttp_request_get_input_headers(req);
    auto* const output_headers = evhttp_request_get_output_headers(req);

    char const* encoding = evhttp_find_header(input_headers, "Accept-Encoding");

    if (bool const do_compress = encoding != nullptr && tr_strv_contains(encoding, "gzip"sv); !do_compress)
    {
        evbuffer_add(out, std::data(content), std::size(content));
    }
    else
    {
        auto const max_compressed_len = libdeflate_deflate_compress_bound(server->compressor.get(), std::size(content));

        auto iov = evbuffer_iovec{};
        evbuffer_reserve_space(out, static_cast<ev_ssize_t>(std::max(std::size(content), max_compressed_len)), &iov, 1);

        auto const compressed_len = libdeflate_gzip_compress(
            server->compressor.get(),
            std::data(content),
            std::size(content),
            iov.iov_base,
            iov.iov_len);
        if (0 < compressed_len && compressed_len < std::size(content))
        {
            iov.iov_len = compressed_len;
            evhttp_add_header(output_headers, "Content-Encoding", "gzip");
        }
        else
        {
            std::ranges::copy(content, static_cast<char*>(iov.iov_base));
            iov.iov_len = std::size(content);
        }

        evbuffer_commit_space(out, &iov, 1);
    }

    return out;
}

void add_time_header(struct evkeyvalq* headers, char const* key, time_t now)
{
    // RFC 2616 says this must follow RFC 1123's date format, so use gmtime instead of localtime
    evhttp_add_header(headers, key, fmt::format("{:%a %b %d %T %Y%n}", fmt::gmtime(now)).c_str());
}

void serve_file(struct evhttp_request* req, tr_rpc_server const* server, std::string_view filename)
{
    auto* const output_headers = evhttp_request_get_output_headers(req);
    if (auto const cmd = evhttp_request_get_command(req); cmd != EVHTTP_REQ_GET)
    {
        evhttp_add_header(output_headers, "Allow", "GET");
        send_simple_response(req, HTTP_BADMETHOD);
        return;
    }

    auto content = std::vector<char>{};

    if (auto error = tr_error{}; !tr_file_read(filename, content, &error))
    {
        send_simple_response(req, HTTP_NOTFOUND, fmt::format("{} ({})", filename, error.message()).c_str());
        return;
    }

    auto const now = tr_time();
    add_time_header(output_headers, "Date", now);
    add_time_header(output_headers, "Expires", now + (24 * 60 * 60));
    evhttp_add_header(output_headers, "Content-Type", mimetype_guess(filename));

    auto* const response = make_response(req, server, std::string_view{ std::data(content), std::size(content) });
    evhttp_send_reply(req, HTTP_OK, "OK", response);
    evbuffer_free(response);
}

void handle_web_client(struct evhttp_request* req, tr_rpc_server const* server)
{
    if (std::empty(server->web_client_dir_))
    {
        send_simple_response(
            req,
            HTTP_NOTFOUND,
            "<p>Couldn't find Transmission's web interface files!</p>"
            "<p>Users: to tell Transmission where to look, "
            "set the TRANSMISSION_WEB_HOME environment "
            "variable to the folder where the web interface's "
            "index.html is located.</p>"
            "<p>Package Builders: to set a custom default at compile time, "
            "#define PACKAGE_DATA_DIR in libtransmission/platform.c "
            "or tweak tr_getClutchDir() by hand.</p>");
        return;
    }

    // convert the URL path component into a filesystem path, e.g.
    // "/transmission/web/images/favicon.png" ->
    // "/usr/share/transmission/web/images/favicon.png")
    auto subpath = std::string_view{ evhttp_request_get_uri(req) };

    // remove the web base path eg "/transmission/web/"
    {
        auto const& base_path = server->url();
        static auto constexpr Web = TrHttpServerWebRelativePath;
        subpath = subpath.substr(std::size(base_path) + std::size(Web));
    }

    // remove any trailing query / fragment
    subpath = subpath.substr(0, subpath.find_first_of("?#"sv));

    // if the query is empty, use the default
    if (std::empty(subpath))
    {
        static auto constexpr DefaultPage = "index.html"sv;
        subpath = DefaultPage;
    }

    if (tr_strv_contains(subpath, ".."sv))
    {
        if (auto* const con = evhttp_request_get_connection(req); con != nullptr)
        {
#if LIBEVENT_VERSION_NUMBER >= 0x02020001
            char const* remote_host = nullptr;
#else
            char* remote_host = nullptr;
#endif
            auto remote_port = ev_uint16_t{};
            evhttp_connection_get_peer(con, &remote_host, &remote_port);
            tr_logAddWarn(
                fmt::format(
                    fmt::runtime(_("Rejected request from {host} (possible directory traversal attack)")),
                    fmt::arg("host", remote_host)));
        }
        send_simple_response(req, HTTP_NOTFOUND);
    }
    else
    {
        serve_file(req, server, tr_pathbuf{ server->web_client_dir_, '/', subpath });
    }
}

void handle_rpc_from_json(struct evhttp_request* req, tr_rpc_server* server, std::string_view json)
{
    tr_rpc_request_exec(
        server->session,
        json,
        // NOLINTNEXTLINE(cppcoreguidelines-rvalue-reference-param-not-moved)
        [req, server](tr_variant&& content)
        {
            if (!content.has_value())
            {
                evhttp_send_reply(req, HTTP_NOCONTENT, "OK", nullptr);
                return;
            }

            auto* const output_headers = evhttp_request_get_output_headers(req);
            auto* const response = make_response(req, server, tr_variant_serde::json().compact().to_string(content));
            evhttp_add_header(output_headers, "Content-Type", "application/json; charset=UTF-8");
            evhttp_send_reply(req, HTTP_OK, "OK", response);
            evbuffer_free(response);
        });
}

void handle_rpc(struct evhttp_request* req, tr_rpc_server* server)
{
    if (auto const cmd = evhttp_request_get_command(req); cmd == EVHTTP_REQ_POST)
    {
        auto* const input_buffer = evhttp_request_get_input_buffer(req);
        auto json = std::string_view{ reinterpret_cast<char const*>(evbuffer_pullup(input_buffer, -1)),
                                      evbuffer_get_length(input_buffer) };
        handle_rpc_from_json(req, server, json);
        return;
    }

    send_simple_response(req, HTTP_BADMETHOD);
}

bool is_address_allowed(tr_rpc_server const* server, char const* address)
{
    if (!server->is_whitelist_enabled())
    {
        return true;
    }

    // Convert IPv4-mapped address to IPv4 address
    // so that it can match with IPv4 whitelist entries
    auto native = std::string{};
    if (auto ipv4_mapped = tr_address::from_string(address); ipv4_mapped)
    {
        if (auto addr = ipv4_mapped->from_ipv4_mapped(); addr)
        {
            native = addr->display_name();
        }
    }
    auto const* const addr = std::empty(native) ? address : native.c_str();

    auto const& src = server->whitelist_;
    return std::ranges::any_of(src, [&addr](auto const& s) { return tr_wildmat(addr, s.c_str()); });
}

bool isIPAddressWithOptionalPort(char const* host)
{
    auto address = sockaddr_storage{};
    int address_len = sizeof(address);

    /* TODO: move to net.{c,h} */
    return evutil_parse_sockaddr_port(host, reinterpret_cast<sockaddr*>(&address), &address_len) != -1;
}

bool isHostnameAllowed(tr_rpc_server const* server, evhttp_request* const req)
{
    /* If password auth is enabled, any hostname is permitted. */
    if (server->is_password_enabled())
    {
        return true;
    }

    /* If whitelist is disabled, no restrictions. */
    if (!server->settings_.is_host_whitelist_enabled)
    {
        return true;
    }

    auto const* const host = evhttp_request_get_host(req);

    /* No host header, invalid request. */
    if (host == nullptr)
    {
        return false;
    }

    /* IP address is always acceptable. */
    if (isIPAddressWithOptionalPort(host))
    {
        return true;
    }

    /* Host header might include the port. */
    auto const hostname = std::string_view{ host, strcspn(host, ":") };

    /* localhost is always acceptable. */
    if (hostname == "localhost"sv || hostname == "localhost."sv)
    {
        return true;
    }

    auto const& src = server->host_whitelist_;
    auto const hostname_sz = tr_urlbuf{ hostname };
    return std::ranges::any_of(src, [&hostname_sz](auto const& str) { return tr_wildmat(hostname_sz, str.c_str()); });
}

bool test_session_id(tr_rpc_server const* server, evhttp_request* const req)
{
    auto const* const input_headers = evhttp_request_get_input_headers(req);
    char const* const session_id = evhttp_find_header(input_headers, std::data(TrRpcSessionIdHeader));
    return session_id != nullptr && server->session->sessionId() == session_id;
}

bool is_authorized(tr_rpc_server const* server, char const* auth_header)
{
    if (!server->is_password_enabled())
    {
        return true;
    }

    // https://datatracker.ietf.org/doc/html/rfc7617
    // `Basic ${base64(username:password)}`

    auto constexpr Prefix = "Basic "sv;
    auto auth = std::string_view{ auth_header != nullptr ? auth_header : "" };
    if (!tr_strv_starts_with(auth, Prefix))
    {
        return false;
    }

    auth.remove_prefix(std::size(Prefix));
    auto const decoded_str = tr_base64_decode(auth);
    auto decoded = std::string_view{ decoded_str };
    auto const username = tr_strv_sep(&decoded, ':');
    auto const password = decoded;
    return server->username() == username && tr_ssha1_matches(server->settings().salted_password, password);
}

auto constexpr HttpErrorUnauthorized = 401;
auto constexpr HttpErrorForbidden = 403;

void reject_failed_login(struct evhttp_request* req, tr_rpc_server* server, char const* remote_host)
{
    tr_logAddWarn(
        fmt::format(fmt::runtime(_("Rejected request from {host} (failed authentication)")), fmt::arg("host", remote_host)));

    if (server->is_anti_brute_force_enabled())
    {
        ++server->login_attempts_;
    }

    send_simple_response(req, HttpErrorUnauthorized);
}

// --- WEB CLIENT LOGINS

// The web client's login page trades the username and password for a random
// token in an HttpOnly cookie, so the browser never has to store the password.

auto constexpr WebSessionRelativePath = "session"sv;
auto constexpr WebLoginLifetimeSecs = time_t{ 7 * 24 * 60 * 60 };
auto constexpr MaxWebLogins = size_t{ 100U };

// Cookies are shared by every port of a host, so the name includes
// the port to keep several Transmission daemons from clashing.
[[nodiscard]] std::string web_login_cookie_name(tr_rpc_server const* server)
{
    return fmt::format("transmission-session-{:d}", server->port().host());
}

void set_web_login_cookie(struct evhttp_request* req, tr_rpc_server const* server, std::string_view token, time_t max_age_secs)
{
    // `Path=/` because a reverse proxy may serve us from a path that we don't know about.
    auto cookie = fmt::format(
        "{:s}={:s}; Path=/; Max-Age={:d}; HttpOnly; SameSite=Strict",
        web_login_cookie_name(server),
        token,
        max_age_secs);

    auto const* const proto = evhttp_find_header(evhttp_request_get_input_headers(req), "X-Forwarded-Proto");
    if (proto != nullptr && proto == "https"sv)
    {
        cookie += "; Secure";
    }

    evhttp_add_header(evhttp_request_get_output_headers(req), "Set-Cookie", cookie.c_str());
}

// Returns the request's unexpired login, or `web_logins_.end()`.
[[nodiscard]] auto find_web_login(struct evhttp_request* req, tr_rpc_server* server)
{
    auto& logins = server->web_logins_;

    auto const* const header = evhttp_find_header(evhttp_request_get_input_headers(req), "Cookie");
    if (header == nullptr)
    {
        return logins.end();
    }

    auto const name = web_login_cookie_name(server);
    auto cookies = std::string_view{ header };
    auto cookie = std::string_view{};
    while (tr_strv_sep(&cookies, &cookie, ';'))
    {
        auto value = tr_strv_strip(cookie);
        if (tr_strv_sep(&value, '=') != name)
        {
            continue;
        }

        auto const iter = logins.find(value);
        if (iter == logins.end())
        {
            continue;
        }

        auto const& login = iter->second;
        if (login.expires_at > tr_time() && login.username == server->username() &&
            login.salted_password == server->get_salted_password())
        {
            return iter;
        }

        logins.erase(iter);
    }

    return logins.end();
}

void renew_web_login(
    struct evhttp_request* req,
    tr_rpc_server const* server,
    std::string_view token,
    tr_rpc_server::WebLogin& login)
{
    login.expires_at = tr_time() + WebLoginLifetimeSecs;
    set_web_login_cookie(req, server, token, WebLoginLifetimeSecs);
}

[[nodiscard]] std::string add_web_login(tr_rpc_server* server)
{
    auto& logins = server->web_logins_;
    auto const now = tr_time();

    std::erase_if(logins, [now](auto const& item) { return item.second.expires_at <= now; });
    if (std::size(logins) >= MaxWebLogins)
    {
        logins.erase(std::ranges::min_element(logins, {}, [](auto const& item) { return item.second.expires_at; }));
    }

    auto token = fmt::format("{:02x}", fmt::join(tr_rand_obj<std::array<uint8_t, 32>>(), ""));
    logins.insert_or_assign(
        token,
        tr_rpc_server::WebLogin{ .username = server->username(),
                                 .salted_password = server->get_salted_password(),
                                 .expires_at = now + WebLoginLifetimeSecs });
    return token;
}

// GET: is this browser logged in? POST: log in. DELETE: log out.
//
// Failures don't send `WWW-Authenticate`, which would
// make the browser open its own login dialog.
void handle_web_session(struct evhttp_request* req, tr_rpc_server* server, char const* remote_host)
{
    auto* const output_headers = evhttp_request_get_output_headers(req);
    evhttp_add_header(output_headers, "Cache-Control", "no-store");

    auto const has_password = is_authorized(server, evhttp_find_header(evhttp_request_get_input_headers(req), "Authorization"));
    auto const login = find_web_login(req, server);
    auto const has_login = login != std::end(server->web_logins_);

    switch (evhttp_request_get_command(req))
    {
    case EVHTTP_REQ_GET:
        if (!has_password && !has_login)
        {
            send_simple_response(req, HttpErrorUnauthorized);
            return;
        }

        if (has_login)
        {
            renew_web_login(req, server, login->first, login->second);
        }

        {
            auto* const body = make_response(
                req,
                server,
                has_login ? R"({"can_log_out":true})"sv : R"({"can_log_out":false})"sv);
            evhttp_add_header(output_headers, "Content-Type", "application/json; charset=UTF-8");
            evhttp_send_reply(req, HTTP_OK, "OK", body);
            evbuffer_free(body);
        }
        return;

    case EVHTTP_REQ_POST:
        if (!has_password)
        {
            reject_failed_login(req, server, remote_host);
            return;
        }

        server->login_attempts_ = 0;

        if (has_login)
        {
            server->web_logins_.erase(login);
        }

        if (server->is_password_enabled())
        {
            set_web_login_cookie(req, server, add_web_login(server), WebLoginLifetimeSecs);
        }

        evhttp_send_reply(req, HTTP_NOCONTENT, "No Content", nullptr);
        return;

    case EVHTTP_REQ_DELETE:
        if (has_login)
        {
            server->web_logins_.erase(login);
        }

        set_web_login_cookie(req, server, {}, 0);
        evhttp_send_reply(req, HTTP_NOCONTENT, "No Content", nullptr);
        return;

    default:
        evhttp_add_header(output_headers, "Allow", "GET, POST, DELETE");
        send_simple_response(req, HTTP_BADMETHOD);
        return;
    }
}

// ---

void handle_request(struct evhttp_request* req, void* arg)
{
    if (req == nullptr)
    {
        return;
    }

    auto* const con = evhttp_request_get_connection(req);
    if (con == nullptr)
    {
        return;
    }

    auto* server = static_cast<tr_rpc_server*>(arg);

#if LIBEVENT_VERSION_NUMBER >= 0x02020001
    char const* remote_host = nullptr;
#else
    char* remote_host = nullptr;
#endif
    auto remote_port = ev_uint16_t{};
    evhttp_connection_get_peer(con, &remote_host, &remote_port);

    auto* const output_headers = evhttp_request_get_output_headers(req);
    evhttp_add_header(output_headers, "Server", MY_REALM);
    add_clickjacking_prevention_headers(output_headers);

    if (server->is_anti_brute_force_enabled() && server->login_attempts_ >= server->settings().anti_brute_force_limit)
    {
        tr_logAddWarn(
            fmt::format(
                fmt::runtime(_("Rejected request from {host} (brute force protection active)")),
                fmt::arg("host", remote_host)));
        send_simple_response(req, HttpErrorForbidden);
        return;
    }

    if (!is_address_allowed(server, remote_host))
    {
        tr_logAddWarn(
            fmt::format(fmt::runtime(_("Rejected request from {host} (IP not whitelisted)")), fmt::arg("host", remote_host)));
        send_simple_response(req, HttpErrorForbidden);
        return;
    }

    auto const* const input_headers = evhttp_request_get_input_headers(req);
    if (auto const cmd = evhttp_request_get_command(req); cmd == EVHTTP_REQ_OPTIONS)
    {
        send_simple_response(req, HTTP_OK);
        return;
    }

    // eg '/transmission/web/' and '/transmission/rpc'
    auto const& base_path = server->url();
    auto const web_base_path = tr_urlbuf{ base_path, TrHttpServerWebRelativePath };
    auto const rpc_base_path = tr_urlbuf{ base_path, TrHttpServerRpcRelativePath };
    auto const deprecated_web_path = tr_urlbuf{ base_path, "web" /*no trailing slash*/ };

    auto const uri = std::string_view{ evhttp_request_get_uri(req) };

    // Handle this redirect before the authorization check so all URLs leading
    // to the UI get funneled through the login redirect flow
    if (!tr_strv_starts_with(uri, base_path) || uri == deprecated_web_path)
    {
        evhttp_add_header(output_headers, "Location", web_base_path.c_str());
        send_simple_response(req, HTTP_MOVEPERM, nullptr);
        return;
    }

    if (uri == tr_urlbuf{ web_base_path, WebSessionRelativePath }.sv())
    {
        handle_web_session(req, server, remote_host);
        return;
    }

    auto const has_password = is_authorized(server, evhttp_find_header(input_headers, "Authorization"));
    auto const login = find_web_login(req, server);
    auto const has_login = login != std::end(server->web_logins_);

    // The web client's static files are public. They include the login page
    // and the code that sends logged-out users there.
    auto const is_public = tr_strv_starts_with(uri, web_base_path);

    if (!is_public && !has_password && !has_login)
    {
        // The web client handles this error itself by going to its login page.
        // Other clients need the header to know that a password is required.
        auto const* const suppress_dialog = evhttp_find_header(input_headers, "TransmissionRPC-Suppress-Basic-Auth-Popup");
        if (suppress_dialog == nullptr || suppress_dialog != "true"sv)
        {
            evhttp_add_header(output_headers, "WWW-Authenticate", "Basic realm=\"" MY_REALM "\"");
        }

        reject_failed_login(req, server, remote_host);
        return;
    }

    // Keep an open web client logged in. It sends requests every few
    // seconds, so wait for half of the time to pass before renewing.
    if (has_login && login->second.expires_at - tr_time() < WebLoginLifetimeSecs / 2)
    {
        renew_web_login(req, server, login->first, login->second);
    }

    // Only the password clears the count. A public file doesn't need one, and an
    // open web client would keep clearing it while someone else guesses passwords.
    if (has_password)
    {
        server->login_attempts_ = 0;
    }

    if (tr_strv_starts_with(uri, web_base_path))
    {
        handle_web_client(req, server);
    }
    else if (!isHostnameAllowed(server, req))
    {
        static auto constexpr Body =
            "<p>Transmission received your request, but the hostname was unrecognized.</p>"
            "<p>To fix this, choose one of the following options:"
            "<ul>"
            "<li>Enable password authentication, then any hostname is allowed.</li>"
            "<li>Add the hostname you want to use to the whitelist in settings.</li>"
            "</ul></p>"
            "<p>If you're editing settings.json, see the 'rpc_host_whitelist' and 'rpc_host_whitelist_enabled' entries.</p>"
            "<p>This requirement has been added to help prevent "
            "<a href=\"https://en.wikipedia.org/wiki/DNS_rebinding\">DNS Rebinding</a> "
            "attacks.</p>";
        tr_logAddWarn(
            fmt::format(fmt::runtime(_("Rejected request from {host} (Host not whitelisted)")), fmt::arg("host", remote_host)));
        send_simple_response(req, 421, Body);
    }
    else if (
        !uri.starts_with(rpc_base_path.sv()) ||
        (uri.size() != rpc_base_path.size() && uri.substr(rpc_base_path.size()) != "/"sv))
    {
        tr_logAddWarn(
            fmt::format(
                fmt::runtime(_("Unknown URI from {host}: '{uri}'")),
                fmt::arg("host", remote_host),
                fmt::arg("uri", uri)));
        // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage)
        send_simple_response(req, HTTP_NOTFOUND, uri.data());
    }
#ifdef REQUIRE_SESSION_ID
    else if (!test_session_id(server, req))
    {
        auto const session_id = std::string{ server->session->sessionId() };
        evhttp_add_header(output_headers, std::data(TrRpcSessionIdHeader), session_id.c_str());

        evhttp_add_header(output_headers, std::data(TrRpcVersionHeader), std::data(TrRpcVersionSemver));

        auto const body = fmt::format(
            "<p>Your request had an invalid session_id header.</p>"
            "<p>To fix this, follow these steps:"
            "<ol><li> When reading a response, get its {0:s} header and remember it"
            "<li> Add the updated header to your outgoing requests"
            "<li> When you get this 409 error message, resend your request with the updated header"
            "</ol></p>"
            "<p>This requirement has been added to help prevent "
            "<a href=\"https://en.wikipedia.org/wiki/Cross-site_request_forgery\">CSRF</a> "
            "attacks.</p>"
            "<p><code>{0:s}: {1:s}</code></p>",
            TrRpcSessionIdHeader,
            session_id);
        send_simple_response(req, 409, body.c_str());
    }
#endif
    else
    {
        handle_rpc(req, server);
    }
}

auto constexpr ServerStartRetryCount = 10;
auto constexpr ServerStartRetryDelayIncrement = 5s;
auto constexpr ServerStartRetryMaxDelay = 60s;

bool bindUnixSocket(
    [[maybe_unused]] struct event_base* base,
    [[maybe_unused]] struct evhttp* httpd,
    [[maybe_unused]] char const* path,
    [[maybe_unused]] tr_mode_t socket_mode)
{
#ifdef _WIN32
    tr_logAddError(
        fmt::format(
            _("Unix sockets are unsupported on Windows. Please change '{key}' in your settings."),
            fmt::arg("key", tr_quark_get_string_view(TR_KEY_rpc_bind_address))));
    return false;
#else
    auto addr = sockaddr_un{};
    addr.sun_family = AF_UNIX;
    *fmt::format_to_n(addr.sun_path, sizeof(addr.sun_path) - 1, "{:s}", path + std::size(TrUnixSocketPrefix)).out = '\0';

    unlink(addr.sun_path);

    struct evconnlistener* lev = evconnlistener_new_bind(
        base,
        nullptr,
        nullptr,
        LEV_OPT_CLOSE_ON_FREE,
        -1,
        reinterpret_cast<sockaddr const*>(&addr),
        sizeof(addr));

    if (lev == nullptr)
    {
        return false;
    }

    if (chmod(addr.sun_path, socket_mode) != 0)
    {
        tr_logAddWarn(
            fmt::format(
                fmt::runtime(_("Couldn't set RPC socket mode to {mode:#o}, defaulting to 0755")),
                fmt::arg("mode", socket_mode)));
    }

    return evhttp_bind_listener(httpd, lev) != nullptr;
#endif
}

void start_server(tr_rpc_server* server);

auto rpc_server_start_retry(tr_rpc_server* server)
{
    if (!server->start_retry_timer)
    {
        server->start_retry_timer = server->session->timerMaker().create([server]() { start_server(server); });
    }

    ++server->start_retry_counter;
    auto const interval = std::min(ServerStartRetryDelayIncrement * server->start_retry_counter, ServerStartRetryMaxDelay);
    server->start_retry_timer->start_single_shot(std::chrono::duration_cast<std::chrono::milliseconds>(interval));
    return interval;
}

void rpc_server_start_retry_cancel(tr_rpc_server* server)
{
    server->start_retry_timer.reset();
    server->start_retry_counter = 0;
}

int tr_evhttp_bind_socket(struct evhttp* httpd, char const* address, ev_uint16_t port)
{
#ifdef _WIN32
    struct addrinfo* result = nullptr;
    struct addrinfo hints = {};
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    if (getaddrinfo(address, std::to_string(port).c_str(), &hints, &result) != 0)
    {
        return evhttp_bind_socket(httpd, address, port);
    }

    auto const fd = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (!is_valid_socket(fd))
    {
        freeaddrinfo(result);
        return evhttp_bind_socket(httpd, address, port);
    }
    evutil_make_socket_nonblocking(static_cast<evutil_socket_t>(fd));
    evutil_make_listen_socket_reuseable(static_cast<evutil_socket_t>(fd));

    // Making dual stack
    if (result->ai_family == AF_INET6)
    {
        int off = 0;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<char*>(&off), sizeof(off));
    }
    // Set keep alive
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<char*>(&on), sizeof(on));
    if (bind(fd, result->ai_addr, static_cast<int>(result->ai_addrlen)) != 0 || listen(fd, 128) == -1)
    {
        closesocket(fd);
        freeaddrinfo(result);
        return evhttp_bind_socket(httpd, address, port);
    }
    if (evhttp_accept_socket(httpd, static_cast<evutil_socket_t>(fd)) == 0)
    {
        freeaddrinfo(result);
        return 0;
    }
    // Fallback
    closesocket(fd);
    freeaddrinfo(result);
#endif
    return evhttp_bind_socket(httpd, address, port);
}

void start_server(tr_rpc_server* server)
{
    if (server->httpd)
    {
        return;
    }

    auto* const base = server->session->event_base();
    auto* const httpd = evhttp_new(base);

    evhttp_set_allowed_methods(httpd, EVHTTP_REQ_GET | EVHTTP_REQ_POST | EVHTTP_REQ_DELETE | EVHTTP_REQ_OPTIONS);

    auto const address = server->get_bind_address();
    auto const port = server->port();

    bool const success = server->bind_address_->is_unix_addr() ?
        bindUnixSocket(base, httpd, address.c_str(), server->settings().socket_mode) :
        (tr_evhttp_bind_socket(httpd, address.c_str(), port.host()) != -1);

    auto const addr_port_str = server->bind_address_->to_string(port);

    if (!success)
    {
        evhttp_free(httpd);

        if (server->start_retry_counter < ServerStartRetryCount)
        {
            auto const retry_delay = rpc_server_start_retry(server);
            auto const seconds = std::chrono::duration_cast<std::chrono::seconds>(retry_delay).count();
            tr_logAddDebug(fmt::format("Couldn't bind to {}, retrying in {} seconds", addr_port_str, seconds));
            return;
        }

        tr_logAddError(
            fmt::format(
                fmt::runtime(tr_ngettext(
                    "Couldn't bind to {address} after {count} attempt, giving up",
                    "Couldn't bind to {address} after {count} attempts, giving up",
                    ServerStartRetryCount)),
                fmt::arg("address", addr_port_str),
                fmt::arg("count", ServerStartRetryCount)));
    }
    else
    {
        evhttp_set_gencb(httpd, handle_request, server);
        server->httpd.reset(httpd);

        tr_logAddInfo(
            fmt::format(
                fmt::runtime(_("Listening for RPC and Web requests on '{address}'")),
                fmt::arg("address", addr_port_str)));
    }

    rpc_server_start_retry_cancel(server);
}

void stop_server(tr_rpc_server* server)
{
    auto const lock = server->session->unique_lock();

    rpc_server_start_retry_cancel(server);

    auto& httpd = server->httpd;
    if (!httpd)
    {
        return;
    }

    auto const address = server->get_bind_address();

    httpd.reset();

    if (server->bind_address_->is_unix_addr())
    {
        unlink(address.c_str() + std::size(TrUnixSocketPrefix));
    }

    tr_logAddInfo(
        fmt::format(
            fmt::runtime(_("Stopped listening for RPC and Web requests on '{address}'")),
            fmt::arg("address", server->bind_address_->to_string(server->port()))));
}

void restart_server(tr_rpc_server* const server)
{
    if (server->is_enabled())
    {
        stop_server(server);
        start_server(server);
    }
}

auto parse_whitelist(std::string_view whitelist)
{
    auto list = std::vector<std::string>{};

    auto item = std::string_view{};
    while (tr_strv_sep(&whitelist, &item, ",;"sv))
    {
        item = tr_strv_strip(item);
        if (!std::empty(item))
        {
            list.emplace_back(item);
            tr_logAddInfo(fmt::format(fmt::runtime(_("Added '{entry}' to host whitelist")), fmt::arg("entry", item)));
        }
    }

    return list;
}

} // namespace

void tr_rpc_server::set_enabled(bool is_enabled)
{
    settings_.is_enabled = is_enabled;

    session->run_in_session_thread(
        [this]()
        {
            if (!settings_.is_enabled)
            {
                stop_server(this);
            }
            else
            {
                start_server(this);
            }
        });
}

void tr_rpc_server::set_port(tr_port port) noexcept
{
    if (settings_.port == port)
    {
        return;
    }

    settings_.port = port;

    if (is_enabled())
    {
        session->run_in_session_thread(&restart_server, this);
    }
}

void tr_rpc_server::set_url(std::string_view url)
{
    settings_.url = url;
    tr_logAddDebug(fmt::format("setting our URL to '{:s}'", url));
}

void tr_rpc_server::set_whitelist(std::string_view whitelist)
{
    settings_.whitelist_str = whitelist;
    whitelist_ = parse_whitelist(whitelist);
}

// --- PASSWORD

void tr_rpc_server::set_username(std::string_view username)
{
    settings_.username = username;
    tr_logAddDebug(fmt::format("setting our username to '{:s}'", username));
}

void tr_rpc_server::set_password(std::string_view password) noexcept
{
    auto const is_salted = tr_ssha1_test(password);
    settings_.salted_password = is_salted ? password : tr_ssha1(password);
    tr_logAddDebug(fmt::format("setting our salted password to '{:s}'", settings_.salted_password));
}

void tr_rpc_server::set_password_enabled(bool enabled)
{
    settings_.authentication_required = enabled;
    tr_logAddDebug(fmt::format("setting password-enabled to '{}'", enabled));
}

std::string tr_rpc_server::get_bind_address() const
{
    return bind_address_->to_string();
}

void tr_rpc_server::set_anti_brute_force_enabled(bool enabled) noexcept
{
    settings_.is_anti_brute_force_enabled = enabled;

    if (!enabled)
    {
        login_attempts_ = 0;
    }
}

// --- LIFECYCLE

tr_rpc_server::tr_rpc_server(tr_session* session_in, Settings&& settings)
    : compressor{ libdeflate_alloc_compressor(DeflateLevel), libdeflate_free_compressor }
    , web_client_dir_{ tr_getWebClientDir(session_in) }
    , bind_address_{ std::make_unique<class tr_rpc_address>() }
    , session{ session_in }
{
    load(std::move(settings));
}

void tr_rpc_server::load(Settings&& settings)
{
    settings_ = std::move(settings);

    if (std::string& path = settings_.url; !tr_strv_ends_with(path, '/'))
    {
        path = fmt::format("{:s}/", path);
    }

    host_whitelist_ = parse_whitelist(settings_.host_whitelist_str);
    set_password_enabled(settings_.authentication_required);
    set_whitelist(settings_.whitelist_str);
    set_username(settings_.username);
    set_password(settings_.salted_password);

    if (!bind_address_->from_string(settings_.bind_address_str))
    {
        // NOTE: bind_address_ is default initialized to INADDR_ANY
        tr_logAddWarn(
            fmt::format(
                fmt::runtime(_(
                    "The '{key}' setting is '{value}' but must be an IPv4 or IPv6 address or a Unix socket path. Using default value '0.0.0.0'")),
                fmt::arg("key", tr_quark_get_string_view(TR_KEY_rpc_bind_address)),
                fmt::arg("value", settings_.bind_address_str)));
    }

    if (bind_address_->is_unix_addr())
    {
        set_whitelist_enabled(false);
        settings_.is_host_whitelist_enabled = false;
    }
    if (this->is_enabled())
    {
        auto const& base_path = url();
        auto const rpc_uri = bind_address_->to_string(port()) + base_path;
        tr_logAddInfo(fmt::format(fmt::runtime(_("Serving RPC and Web requests on {address}")), fmt::arg("address", rpc_uri)));
        session->run_in_session_thread(start_server, this);

        if (this->is_whitelist_enabled())
        {
            tr_logAddInfo(_("Whitelist enabled"));
        }

        if (this->is_password_enabled())
        {
            tr_logAddInfo(_("Password required"));
        }
        else if (!this->is_whitelist_enabled())
        {
            tr_logAddWarn(
                "The RPC server has no password and its IP whitelist is disabled. "
                "Anyone who can reach it has full control. "
                "Consider enabling 'rpc_whitelist_enabled' or "
                "setting 'rpc_authentication_required' and 'rpc_password'.");
        }
    }
    else
    {
        session->run_in_session_thread(stop_server, this);
    }

    if (!std::empty(web_client_dir_))
    {
        tr_logAddInfo(
            fmt::format(fmt::runtime(_("Serving RPC and Web requests from '{path}'")), fmt::arg("path", web_client_dir_)));
    }
}

tr_rpc_server::~tr_rpc_server()
{
    stop_server(this);
}
