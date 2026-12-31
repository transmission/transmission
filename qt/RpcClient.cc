// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <string_view>
#include <utility>

#include <fmt/format.h>

#include "RpcClient.h"

#include <QApplication>
#include <QAuthenticator>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QVersionNumber>

#include <libtransmission/api-compat.h>
#include <libtransmission/rpcimpl.h>
#include <libtransmission/transmission.h>
#include <libtransmission/version.h> // LONG_VERSION_STRING

#include "QtCompat.h"
#include "VariantHelpers.h"

using ::trqt::variant_helpers::dictFind;
namespace api_compat = tr::api_compat;

namespace
{

char constexpr const* const RequestBodyKey{ "requestBody" };
char constexpr const* const RequestFutureinterfacePropertyKey{ "requestReplyFutureInterface" };

[[nodiscard]] int64_t nextId()
{
    static int64_t id = {};
    return id++;
}

[[nodiscard]] std::pair<tr_variant, int64_t> buildRequest(tr_quark const method, tr_variant* params)
{
    auto const id = nextId();

    auto req = tr_variant::Map{ 4U };
    req.try_emplace(TR_KEY_jsonrpc, tr_variant::unmanaged_string(JsonRpc::Version));
    req.try_emplace(TR_KEY_method, tr_variant::unmanaged_string(method));
    req.try_emplace(TR_KEY_id, id);
    if (params != nullptr)
    {
        req.try_emplace(TR_KEY_params, params->clone());
    }

    return { std::move(req), id };
}
} // namespace

RpcClient::RpcClient(QNetworkAccessManager& nam, QObject* parent)
    : QObject{ parent }
    , nam_{ &nam }
{
    qRegisterMetaType<TrVariantPtr>("TrVariantPtr");
}

void RpcClient::stop()
{
    session_ = nullptr;
    session_id_.clear();
    rpc_version_.clear();
    url_.clear();
    network_style_ = tr::api_compat::default_style();

    QObject::disconnect(nam_, nullptr, this, nullptr);
}

void RpcClient::start(tr_session* session)
{
    session_ = session;
}

void RpcClient::start(QUrl const& url)
{
    connectNetworkAccessManager();
    url_ = url;
    url_is_loopback_ = QHostAddress{ url_.host() }.isLoopback();
}

RpcResponseFuture RpcClient::exec(tr_quark const method, tr_variant* args)
{
    auto [req, id] = buildRequest(method, args);

    auto promise = QFutureInterface<RpcResponse>{};
    promise.setExpectedResultCount(1);
    promise.setProgressRange(0, 1);
    promise.setProgressValue(0);
    promise.reportStarted();

    if (session_ != nullptr)
    {
        sendLocalRequest(req, promise, id);
    }
    else if (!url_.isEmpty())
    {
        api_compat::convert(req, network_style_);
        auto const json = tr_variant_serde::json().compact().to_string(req);
        auto const body = QByteArray::fromStdString(json);
        sendNetworkRequest(body, promise);
    }

    return promise.future();
}

void RpcClient::sendNetworkRequest(QByteArray const& body, QFutureInterface<RpcResponse> const& promise)
{
    auto req = QNetworkRequest{};
    req.setUrl(url_);
    req.setRawHeader("Content-Type", "application/json; charset=UTF-8");
    req.setRawHeader(std::data(TrRpcRequestHeader), std::data(TrRpcRequestHeaderValue));
    req.setRawHeader("User-Agent", "Transmission/" SHORT_VERSION_STRING);
    if (!session_id_.isEmpty())
    {
        req.setRawHeader(SessionIdHeaderName, session_id_);
    }

    if (verbose_)
    {
        qInfo() << "sending POST " << qPrintable(url_.path());

        for (QByteArray const& name : req.rawHeaderList())
        {
            qInfo() << name.constData() << ": " << req.rawHeader(name).constData();
        }

        qInfo() << "Body:";
        qInfo() << body.constData();
    }

    if (QNetworkReply* reply = nam_->post(req, body))
    {
        reply->setProperty(RequestBodyKey, body);
        reply->setProperty(RequestFutureinterfacePropertyKey, QVariant::fromValue(promise));

        connect(reply, &QNetworkReply::downloadProgress, this, &RpcClient::dataReadProgress);
        connect(reply, &QNetworkReply::uploadProgress, this, &RpcClient::dataSendProgress);
    }
}

void RpcClient::sendLocalRequest(tr_variant& req, QFutureInterface<RpcResponse> const& promise, int64_t const id)
{
    if (verbose_)
    {
        fmt::print("{:s}:{:d} sending req:\n{:s}\n", __FILE__, __LINE__, tr_variant_serde::json().to_string(req));
    }

    local_requests_.try_emplace(id, promise);
    tr_rpc_request_exec(
        session_,
        req,
        [this](tr_variant&& response)
        {
            api_compat::convert_incoming_data(response);

            if (verbose_)
            {
                auto serde = tr_variant_serde::json();
                serde.compact();
                fmt::print("{:s}:{:d} got response:\n{:s}\n", __FILE__, __LINE__, serde.to_string(response));
            }

            // this callback is invoked in the libtransmission thread, so we don't want
            // to process the response here... let's push it over to the Qt thread.
            auto shared = std::make_shared<tr_variant>(std::move(response));
            QMetaObject::invokeMethod(this, "localRequestFinished", Qt::QueuedConnection, Q_ARG(TrVariantPtr, shared));
        });
}

void RpcClient::connectNetworkAccessManager()
{
    QObject::disconnect(nam_, nullptr, this, nullptr);
    connect(nam_, &QNetworkAccessManager::finished, this, &RpcClient::networkRequestFinished);
    connect(nam_, &QNetworkAccessManager::authenticationRequired, this, &RpcClient::httpAuthenticationRequired);
}

void RpcClient::networkRequestFinished(QNetworkReply* reply)
{
    reply->deleteLater();

    auto promise = reply->property(RequestFutureinterfacePropertyKey).value<QFutureInterface<RpcResponse>>();

    if (verbose_)
    {
        qInfo() << "http response header:";

        for (QByteArray const& b : reply->rawHeaderList())
        {
            qInfo() << b.constData() << ": " << reply->rawHeader(b).constData();
        }
    }

    auto const session_id_required = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 409 &&
        reply->hasRawHeader(SessionIdHeaderName);
    auto const version = reply->rawHeader(VersionHeaderName);
    if (session_id_required || (!version.isEmpty() && version != rpc_version_))
    {
        rpc_version_ = version;
        auto version_str = QString::fromUtf8("unknown");

        if (!version.isEmpty())
        {
            network_style_ = api_compat::Style::Tr5;

            version_str = QString::fromUtf8(version);
            if (QVersionNumber::fromString(version_str).majorVersion() > TrRpcVersionSemverMajor)
            {
                fmt::print(
                    stderr,
                    "Server '{:s}' RPC version is {:s}, which may be incompatible with our version {:s}.\n",
                    url_.toDisplayString().toStdString(),
                    version_str.toStdString(),
                    TrRpcVersionSemver);
            }
        }
        else
        {
            network_style_ = api_compat::Style::Tr4;
        }

        if (verbose_)
        {
            fmt::print(
                "Server '{:s}' RPC version is {:s}. Using style {:d}\n",
                url_.toDisplayString().toStdString(),
                version_str.toStdString(),
                static_cast<int>(network_style_));
        }
    }

    if (session_id_required)
    {
        session_id_ = reply->rawHeader(SessionIdHeaderName);
        sendNetworkRequest(reply->property(RequestBodyKey).toByteArray(), promise);
        return;
    }

    emit networkResponse(reply->error(), reply->errorString());

    if (reply->error() != QNetworkReply::NoError)
    {
        RpcResponse result;
        result.networkError = reply->error();

        promise.setProgressValueAndText(1, reply->errorString());
        promise.reportFinished(&result);
    }
    else
    {
        auto const json = reply->readAll().trimmed().toStdString();

        if (verbose_)
        {
            fmt::print("{:s}:{:d} got raw response:\n{:s}\n", __FILE__, __LINE__, json);
        }

        auto response = RpcResponse{};

        if (auto var = tr_variant_serde::json().parse(json))
        {
            api_compat::convert_incoming_data(*var);

            if (verbose_)
            {
                auto serde = tr_variant_serde::json();
                serde.compact();
                fmt::print("{:s}:{:d} compat response:\n{:s}\n", __FILE__, __LINE__, serde.to_string(*var));
            }

            response = parseResponseData(*var);
        }

        promise.setProgressValue(1);
        promise.reportFinished(&response);
    }
}

// NOLINTNEXTLINE(performance-unnecessary-value-param): DO NOT make the parameter a reference as this method is called from another thread
void RpcClient::localRequestFinished(TrVariantPtr response)
{
    if (auto node = local_requests_.extract(parseResponseId(*response)))
    {
        auto const result = parseResponseData(*response);

        auto& promise = node.mapped();
        promise.setProgressRange(0, 1);
        promise.setProgressValue(1);
        promise.reportFinished(&result);
    }
}

int64_t RpcClient::parseResponseId(tr_variant& response) const
{
    return dictFind<int>(&response, TR_KEY_id).value_or(-1);
}

RpcResponse RpcClient::parseResponseData(tr_variant& response) const
{
    auto ret = RpcResponse{};

    ret.success = false;
    ret.errmsg = QStringLiteral("unknown error");

    if (auto* response_map = response.get_if<tr_variant::Map>())
    {
        if (auto* result = response_map->find_if<tr_variant::Map>(TR_KEY_result))
        {
            ret.success = true;
            ret.errmsg.clear();
            ret.args = std::make_shared<tr_variant>(std::move(*result));
        }

        if (auto* error_map = response_map->find_if<tr_variant::Map>(TR_KEY_error))
        {
            if (auto const errmsg = error_map->value_if<std::string_view>(TR_KEY_message))
            {
                ret.errmsg = QString::fromUtf8(std::data(*errmsg), static_cast<IF_QT6(qsizetype, int)>(std::size(*errmsg)));
            }

            if (auto* const data = error_map->find_if<tr_variant::Map>(TR_KEY_data))
            {
                if (auto const errstr = data->value_if<std::string_view>(TR_KEY_error_string))
                {
                    ret.errmsg = QString::fromUtf8(std::data(*errstr), static_cast<IF_QT6(qsizetype, int)>(std::size(*errstr)));
                }

                if (auto* const result = data->find_if<tr_variant::Map>(TR_KEY_result))
                {
                    ret.args = std::make_shared<tr_variant>(std::move(*result));
                }
            }
        }
    }

    return ret;
}
