// edgeline agent: the RPC surface.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// One object owns the panel's control channels: DDC/CI (through ddcutil) and
// the Bragi HID interface (brightness). Clients such as the CLI, touchveil or a
// shell with socat ask for a snapshot and then follow events, so two of them
// cannot fight over the same panel.
#pragma once

#include "core/DdcCapabilities.h"
#include "core/DdcClient.h"
#include "core/EdgeDevice.h"
#include "ipc/RpcServer.h"
#include "proto/Commands.h"

#include <QMap>
#include <QObject>
#include <QStringList>

#include <optional>

namespace xen {

class Api : public QObject {
    Q_OBJECT
public:
    explicit Api(RpcServer* rpc, QObject* parent = nullptr);

    // Kick off device discovery. Safe to call with nothing connected.
    void start();

private:
    void registerMethods();

    // Snapshots, shared by the *.state methods and by the events that follow.
    [[nodiscard]] QJsonObject ddcSnapshot() const;
    [[nodiscard]] QJsonObject deviceSnapshot() const;
    [[nodiscard]] QJsonObject systemSnapshot() const;
    [[nodiscard]] QJsonObject screenSnapshot() const;
    [[nodiscard]] QJsonObject captureProfile() const;
    [[nodiscard]] QString profileSummary(const QJsonObject& body) const;
    [[nodiscard]] QStringList missingPictureValues() const;
    [[nodiscard]] bool isUserPreset(int presetCode) const;

    void wireSignals();
    void appendDdcLog(const QString& line);
    // Panel picture parameters over HID (see proto/Commands.h, screen::).
    bool readScreenParams(QString& error);
    bool setScreenParam(const QString& field, int value, QString& error);
    bool applyProfile(const QString& name, QJsonObject& result, QString& error);

    static QString toolVersion(const QString& exe, const QStringList& args);
    static QString toolPath(const QString& exe);

    RpcServer* m_rpc = nullptr;
    DdcClient* m_ddc = nullptr;
    EdgeDevice* m_device = nullptr;

    // DDC cache, so a client connecting later has values without asking for
    // each one.
    struct VcpState {
        int current = -1;
        int max = 0;
    };
    QMap<int, VcpState> m_vcp;
    DdcCapabilities m_caps;
    bool m_capsFetched = false;
    bool m_ddcReady = false;
    QString m_ddcMessage;

    // HID-side picture parameters. Brightness lives only here; the panel
    // exposes it on no DDC/CI code.
    std::optional<screen::Params> m_screen;
    QString m_screenError;

    QStringList m_ddcLog;      // most recent lines, newest last
};

} // namespace xen
