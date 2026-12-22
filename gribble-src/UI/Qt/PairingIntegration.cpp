/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "Application.h"
#include "PairingClient.h"
#include "PairingDownloads.h"
#include "PairingTabs.h"
#include <QApplication>
#include <QPointer>

namespace Ladybird {

// One profile per UI process. Only normal windows start the client.
PairingClient& Application::pairing_client()
{
    static QPointer<PairingClient> client;
    if (!client) {
        auto* tabs = new PairingTabs;
        auto* downloads = new PairingDownloads(*tabs);
        tabs->set_downloads_enabled(true);
        auto capabilities = tabs->capabilities() + downloads->capabilities();
        client = new PairingClient(qApp, QString::fromUtf8(m_data_directory.characters(), m_data_directory.length()), capabilities,
            [tabs, downloads](QJsonObject const& command, PairingClient::MayAct may_act, PairingClient::Done done) {
                if (command.value("method").toString().startsWith("downloads."))
                    downloads->dispatch(command, std::move(may_act), std::move(done));
                else
                    tabs->dispatch(command, std::move(may_act), std::move(done));
            }, [tabs] { tabs->clear_cursor(); });
        tabs->setParent(client);
        downloads->setParent(client);
    }
    return *client;
}

}
