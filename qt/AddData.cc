// This file Copyright © Mnemosyne LLC.
// It may be used under GPLv2 (SPDX: GPL-2.0-only), GPLv3 (SPDX: GPL-3.0-only),
// or any future license endorsed by Mnemosyne LLC.
// License text can be found in the licenses/ folder.

#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <libtransmission/transmission.h>

#include <libtransmission-app/interop.h> // is_metainfo_link()

#include <libtransmission/crypto-utils.h> // tr_base64_decode()
#include <libtransmission/error.h>
#include <libtransmission/torrent-metainfo.h>
#include <libtransmission/utils.h>
#include <libtransmission/web-utils.h>

#include "AddData.h"
#include "Utils.h"

namespace
{

QString getNameFromMetainfo(QByteArray const& benc)
{
    if (auto metainfo = tr_torrent_metainfo{}; metainfo.parse_benc({ benc.constData(), static_cast<size_t>(benc.size()) }))
    {
        return QString::fromStdString(metainfo.name());
    }

    return {};
}

QString getNameFromMagnet(QString const& magnet)
{
    auto tmp = tr_magnet_metainfo{};

    if (!tmp.parseMagnet(magnet.toStdString()))
    {
        return magnet;
    }

    if (!std::empty(tmp.name()))
    {
        return QString::fromStdString(tmp.name());
    }

    auto const& hashstr = tmp.info_hash_string();
    return QString::fromUtf8(std::data(hashstr), std::size(hashstr));
}

} // namespace

int AddData::set(QString const& key)
{
    if (auto const key_std = key.toStdString(); tr_urlIsValid(key_std))
    {
        this->url = key;
        this->type = URL;
    }
    else if (tr_magnet_metainfo{}.parseMagnet(key_std))
    {
        this->magnet = key;
        this->type = MAGNET;
    }
    else if (auto const kurl = QUrl::fromUserInput(key, QDir::currentPath()); kurl.isValid() && kurl.isLocalFile())
    {
        if (auto file = QFile{ kurl.toLocalFile() }; file.exists())
        {
            this->filename = file.fileName();
            this->type = FILENAME;

            file.open(QIODevice::ReadOnly);
            this->metainfo = file.readAll();
            file.close();
        }
    }
    else if (auto const raw = QByteArray::fromBase64(key.toUtf8()); !raw.isEmpty())
    {
        this->metainfo.append(raw);
        this->type = METAINFO;
    }
    else
    {
        this->type = NONE;
    }

    return this->type;
}

std::optional<AddData> AddData::fromWireMetainfo(std::string_view const metainfo)
{
    // The sending end classified with is_metainfo_link() too,
    // so the same argument cannot be a link there and a torrent here.
    if (tr::interop::is_metainfo_link(metainfo))
    {
        return create(Utils::toQString(metainfo));
    }

    auto const decoded = tr::interop::decode_metainfo(metainfo);
    if (!decoded)
    {
        return {};
    }

    auto ret = AddData{};

    // Adding by filename lets the add dialog show the file it came from, the same way
    // dropping that file on the window does. The file may have gone since the sender
    // read it, and older senders never named it: then the contents are all we have.
    if (decoded->source && QFile::exists(Utils::toQString(*decoded->source)))
    {
        ret.type = FILENAME;
        ret.filename = Utils::toQString(*decoded->source);
        return ret;
    }

    ret.type = METAINFO;
    ret.metainfo = QByteArray{ std::data(decoded->contents), static_cast<int>(std::size(decoded->contents)) };
    return ret;
}

QByteArray AddData::toBase64() const
{
    return metainfo.toBase64();
}

QString AddData::readableName() const
{
    switch (type)
    {
    case FILENAME:
        return filename;

    case MAGNET:
        return getNameFromMagnet(magnet);

    case URL:
        return url.toString();

    case METAINFO:
        return getNameFromMetainfo(metainfo);

    default: // NONE
        return {};
    }
}

QString AddData::readableShortName() const
{
    switch (type)
    {
    case FILENAME:
        return QFileInfo{ filename }.baseName();

    case URL:
        return url.path().split(QLatin1Char('/')).last();

    default:
        return readableName();
    }
}

void AddData::disposeSourceFile() const
{
    auto file = QFile{ filename };
    if (!disposal_ || !file.exists())
    {
        return;
    }

    switch (*disposal_)
    {
    case FilenameDisposal::Delete:
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        file.remove();
        break;

    case FilenameDisposal::Rename:
        file.rename(QStringLiteral("%1.added").arg(filename));
        break;

    default:
        // no action
        break;
    }
}
