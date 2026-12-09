// SPDX-License-Identifier: GPL-3.0-or-later
#include "agent/Api.h"

#include "core/AppSettings.h"
#include "core/Profiles.h"
#include "core/WriteGate.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QDir>
#include <QProcess>
#include <QRegularExpression>

#include <algorithm>

namespace xen {
namespace {

constexpr int kDdcLogLines = 40;
// The first HID exchange after the device (re)appears has been seen to take
// over 500 ms; later ones answer within a few.
constexpr int kScreenReplyMs = 1000;

// The panel's own restore-defaults features. Writing 1 triggers them.
// The picture controls a profile stores. Power (0xD6) and input source (0x60)
// are excluded on purpose; see captureProfile().
constexpr int kPictureCodes[] = { 0x10, 0x12, 0x14, 0x16, 0x18, 0x1A, 0x87 };

constexpr int kRestoreFactory = 0x04;
constexpr int kRestoreBrightness = 0x05;
constexpr int kRestoreColor = 0x08;

} // namespace

Api::Api(RpcServer* rpc, QObject* parent)
    : QObject(parent)
    , m_rpc(rpc)
    , m_ddc(new DdcClient(this))
    , m_device(new EdgeDevice(this))
{
    registerMethods();
    wireSignals();
}

void Api::start()
{
    m_ddc->start();
    m_device->startPolling(2000);
}

QString Api::toolVersion(const QString& exe, const QStringList& args)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(exe, args);
    if (!p.waitForStarted(1500) || !p.waitForFinished(3000))
        return {};
    const QString out = QString::fromUtf8(p.readAll());
    // ddcutil puts a bare dotted version somewhere in line one.
    static const QRegularExpression re(QStringLiteral("(\\d+\\.\\d+(?:\\.\\d+)?)"));
    const auto m = re.match(out);
    return m.hasMatch() ? m.captured(1) : QString();
}

void Api::wireSignals()
{
    connect(m_ddc, &DdcClient::readyChanged, this, [this](bool ready, const QString& msg) {
        m_ddcReady = ready;
        m_ddcMessage = msg;
        if (ready && !m_capsFetched) {
            m_capsFetched = true;
            m_ddc->fetchCapabilities();
            // Seed the cache so a UI connecting later has real values, not
            // placeholders, without having to ask for each one.
            for (int code : { 0x10, 0x12, 0x14, 0x16, 0x18, 0x1A, 0x87, 0x60, 0xD6 })
                m_ddc->getVcp(quint8(code));
        }
        m_rpc->broadcast(QStringLiteral("ddc"), ddcSnapshot());
    });

    connect(m_ddc, &DdcClient::capabilitiesRead, this, [this](const QString& raw) {
        m_caps = parseCapabilities(raw.toStdString());
        m_rpc->broadcast(QStringLiteral("ddc"), ddcSnapshot());
    });

    connect(m_ddc, &DdcClient::vcpRead, this, [this](quint8 code, quint16 cur, quint16 max) {
        VcpState& st = m_vcp[code];
        st.current = cur;
        if (max > 0)
            st.max = max;
        appendDdcLog(QStringLiteral("getvcp %1 -> %2").arg(code, 2, 16, QLatin1Char('0')).arg(cur));
        m_rpc->broadcast(QStringLiteral("ddc"), ddcSnapshot());
    });

    connect(m_ddc, &DdcClient::vcpWritten, this, [this](quint8 code, quint16 value) {
        VcpState& st = m_vcp[code];
        st.current = value;
        settings::saveVcp(code, value);
        appendDdcLog(QStringLiteral("setvcp %1 %2 -> ok").arg(code, 2, 16, QLatin1Char('0')).arg(value));
        m_rpc->broadcast(QStringLiteral("ddc"), ddcSnapshot());
    });

    connect(m_ddc, &DdcClient::errorOccurred, this, [this](const QString& msg) {
        appendDdcLog(msg);
    });

    connect(m_device, &EdgeDevice::stateChanged, this, [this](const EdgeDevice::State& st) {
        m_rpc->broadcast(QStringLiteral("device"), deviceSnapshot());
        // The panel's HID parameters are read once per appearance; after that
        // every change goes through setScreenParam, which re-reads them.
        m_screen.reset();
        m_screenError.clear();
        if (st.present && st.accessible) {
            QString err;
            readScreenParams(err);
        }
        m_rpc->broadcast(QStringLiteral("screen"), screenSnapshot());
    });
}

void Api::appendDdcLog(const QString& line)
{
    m_ddcLog.append(line);
    while (m_ddcLog.size() > kDdcLogLines)
        m_ddcLog.removeFirst();
    m_rpc->broadcast(QStringLiteral("ddcLog"), QJsonObject{ { QStringLiteral("line"), line } });
}

// A read is a fixed, state-free query, and a set is one of the selectors in
// proto/Commands.h that were verified against the panel. The user moving the
// slider is the approval WriteGate asks for; every exchange is still logged.
bool Api::readScreenParams(QString& error)
{
    const QString path = m_device->state().path;
    const Exchange ex = WriteGate::exchange(path, buildScreenParamsQuery(),
                                            Confirmation::approve(QStringLiteral("get screen params")),
                                            kScreenReplyMs);
    const auto params = ex.ok ? parseScreenParams(ex.rx) : std::nullopt;
    if (!params) {
        error = ex.error.isEmpty() ? QStringLiteral("the panel did not answer the parameter query")
                                   : ex.error;
        m_screenError = error;
        return false;
    }
    m_screen = params;
    m_screenError.clear();
    return true;
}

bool Api::setScreenParam(const QString& field, int value, QString& error)
{
    const EdgeDevice::State st = m_device->state();
    if (!st.present || !st.accessible) {
        error = QStringLiteral("the panel's HID interface is not available");
        return false;
    }
    if (value < 0 || value > 100) {
        error = QStringLiteral("'value' must be 0..100");
        return false;
    }
    // Backlight and contrast mirror VCP 0x10/0x12 and stay on DDC, where the
    // rest of the app already caches and profiles them.
    if (field != QLatin1String("brightness")) {
        error = QStringLiteral("'field' must be brightness");
        return false;
    }
    const Exchange ex = WriteGate::exchange(
        st.path, buildSetScreenParam(screen::kBrightness, uint8_t(value)),
        Confirmation::approve(QStringLiteral("set screen %1 %2").arg(field).arg(value)),
        kScreenReplyMs);
    if (!ex.ok) {
        error = ex.error.isEmpty() ? QStringLiteral("the panel did not acknowledge the change")
                                   : ex.error;
        return false;
    }
    // Re-read so the cache holds what the panel settled on, not what was asked.
    QString readErr;
    if (!readScreenParams(readErr) && m_screen)
        m_screen->brightness = value;
    m_rpc->broadcast(QStringLiteral("screen"), screenSnapshot());
    return true;
}

QJsonObject Api::screenSnapshot() const
{
    QJsonObject o{ { QStringLiteral("available"), m_screen.has_value() } };
    if (m_screen) {
        o.insert(QStringLiteral("brightness"), m_screen->brightness);
        o.insert(QStringLiteral("backlight"), m_screen->backlight);
        o.insert(QStringLiteral("contrast"), m_screen->contrast);
    }
    if (!m_screenError.isEmpty())
        o.insert(QStringLiteral("error"), m_screenError);
    return o;
}

QJsonObject Api::ddcSnapshot() const
{
    QJsonObject values;
    for (auto it = m_vcp.constBegin(); it != m_vcp.constEnd(); ++it) {
        values.insert(QStringLiteral("%1").arg(it.key(), 2, 16, QLatin1Char('0')),
                      QJsonObject{ { QStringLiteral("value"), it->current },
                                   { QStringLiteral("max"), it->max } });
    }

    QJsonArray features;
    for (const VcpFeature& f : m_caps.features) {
        QJsonArray vals;
        for (const VcpValue& v : f.values)
            vals.append(QJsonObject{ { QStringLiteral("code"), int(v.code) },
                                     { QStringLiteral("label"), QString::fromStdString(v.label) } });
        features.append(QJsonObject{
            { QStringLiteral("code"), int(f.code) },
            { QStringLiteral("name"), QString::fromStdString(f.name) },
            { QStringLiteral("continuous"), f.continuous() },
            { QStringLiteral("values"), vals } });
    }

    QJsonArray log;
    for (const QString& l : m_ddcLog)
        log.append(l);

    return QJsonObject{ { QStringLiteral("ready"), m_ddcReady },
                        { QStringLiteral("message"), m_ddcMessage },
                        { QStringLiteral("model"), QString::fromStdString(m_caps.model) },
                        { QStringLiteral("mccs"), QString::fromStdString(m_caps.mccs) },
                        { QStringLiteral("values"), values },
                        { QStringLiteral("features"), features },
                        { QStringLiteral("log"), log } };
}

QJsonObject Api::deviceSnapshot() const
{
    const EdgeDevice::State s = m_device->state();
    return QJsonObject{ { QStringLiteral("present"), s.present },
                        { QStringLiteral("accessible"), s.accessible },
                        { QStringLiteral("path"), s.path },
                        { QStringLiteral("product"), s.product },
                        { QStringLiteral("serial"), s.serial } };
}

QString Api::toolPath(const QString& exe)
{
    QProcess p;
    p.start(QStringLiteral("which"), { exe });
    if (!p.waitForStarted(1000) || !p.waitForFinished(2000))
        return {};
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

QJsonObject Api::systemSnapshot() const
{
    // The bus the panel was actually found on, rather than a number nothing
    // verified.
    int bus = -1;
    static const QRegularExpression busRe(QStringLiteral("bus (\\d+)"));
    if (const auto m = busRe.match(m_ddcMessage); m.hasMatch())
        bus = m.captured(1).toInt();

    return QJsonObject{
        { QStringLiteral("version"), QStringLiteral(EDGELINE_VERSION) },
        { QStringLiteral("configPath"), settings::configPath() },
        { QStringLiteral("profilesPath"), profiles::directory() },
        { QStringLiteral("ddcutilPath"), toolPath(QStringLiteral("ddcutil")) },
        { QStringLiteral("i2cBus"), bus },
        { QStringLiteral("hidLog"), QDir::homePath() + QStringLiteral("/.local/share/edgeline/hid.log") },
        { QStringLiteral("ddcutil"), toolVersion(QStringLiteral("ddcutil"), { QStringLiteral("--version") }) },
        { QStringLiteral("sessionType"), qEnvironmentVariable("XDG_SESSION_TYPE") },
        { QStringLiteral("socket"), m_rpc->socketPath() }
    };
}

// A profile is a snapshot of everything the panel is set to right now. Only
// values the panel actually reported are captured: writing back a placeholder
// would be worse than leaving the setting alone.
// The preset that makes RGB gain writable. On this panel it is "User 1"; the
// design called the same idea "Custom". Matched by label because the code
// differs between panels.
bool Api::isUserPreset(int presetCode) const
{
    if (presetCode < 0)
        return false;
    const VcpFeature* f = m_caps.find(0x14);
    if (!f)
        return false;
    for (const VcpValue& v : f->values) {
        if (v.code != presetCode)
            continue;
        std::string label = v.label;
        std::transform(label.begin(), label.end(), label.begin(),
                       [](unsigned char c) { return char(std::tolower(c)); });
        return label.rfind("user", 0) == 0;
    }
    return false;
}

QJsonObject Api::captureProfile() const
{
    QJsonObject vcp;
    for (auto it = m_vcp.constBegin(); it != m_vcp.constEnd(); ++it) {
        if (it->current < 0)
            continue;
        // Power and input source are deliberately not captured. Restoring a
        // profile should not blank the panel because it happened to be blanked
        // when you saved, and should not move the input to a socket you are no
        // longer plugged into, which would black the panel out with no obvious
        // way back. The design's own list of what a profile stores names
        // neither of them.
        if (it.key() == 0xD6 || it.key() == 0x60)
            continue;
        // Gain only means anything under the user preset. Storing it from any
        // other preset records the preset's own numbers and implies they can be
        // restored, which they cannot.
        if ((it.key() == 0x16 || it.key() == 0x18 || it.key() == 0x1A)
            && !isUserPreset(m_vcp.value(0x14).current))
            continue;
        vcp.insert(QStringLiteral("%1").arg(it.key(), 2, 16, QLatin1Char('0')), it->current);
    }
    return QJsonObject{
        { QStringLiteral("vcp"), vcp },
        { QStringLiteral("savedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate) },
    };
}

// Picture values the panel supports but the agent has not read back yet.
// Saving a profile in that window would write a file that silently restores
// only part of your settings, which is worse than refusing.
QStringList Api::missingPictureValues() const
{
    QStringList missing;
    for (int code : kPictureCodes) {
        if (!m_caps.features.empty() && !m_caps.has(uint8_t(code)))
            continue;   // this panel does not have it, so it is not missing
        const auto it = m_vcp.constFind(code);
        if (it == m_vcp.constEnd() || it->current < 0)
            missing << QStringLiteral("0x%1").arg(code, 2, 16, QLatin1Char('0'));
    }
    return missing;
}

// The one-line summary the profile list shows: backlight and preset.
QString Api::profileSummary(const QJsonObject& body) const
{
    const QJsonObject vcp = body.value(QStringLiteral("vcp")).toObject();
    QStringList bits;
    if (vcp.contains(QStringLiteral("10")))
        bits << QString::number(vcp.value(QStringLiteral("10")).toInt());
    if (vcp.contains(QStringLiteral("14"))) {
        const int code = vcp.value(QStringLiteral("14")).toInt();
        QString label = QStringLiteral("preset 0x%1").arg(code, 2, 16, QLatin1Char('0'));
        if (const VcpFeature* f = m_caps.find(0x14))
            for (const VcpValue& v : f->values)
                if (v.code == code)
                    label = QString::fromStdString(v.label);
        bits << label;
    }
    return bits.join(QStringLiteral(" · "));
}

bool Api::applyProfile(const QString& name, QJsonObject& result, QString& error)
{
    if (!profiles::exists(name)) {
        error = QStringLiteral("no profile called '%1'").arg(name);
        return false;
    }
    const QJsonObject body = profiles::load(name);

    int written = 0;
    int skipped = 0;
    const QJsonObject vcp = body.value(QStringLiteral("vcp")).toObject();
    if (m_ddcReady) {
        auto cached = [this](int code) {
            const auto it = m_vcp.constFind(code);
            return it == m_vcp.constEnd() ? -1 : it->current;
        };
        auto wanted = [&vcp](int code) {
            const QString key = QStringLiteral("%1").arg(code, 2, 16, QLatin1Char('0'));
            return vcp.contains(key) ? vcp.value(key).toInt() : -1;
        };

        // Selecting a colour preset resets this panel's RGB gain, even when the
        // preset selected is the one already active. Rewriting it unconditionally
        // destroyed the user's gain values on the first profile apply. So the
        // preset is only written when it actually differs.
        const int wantPreset = wanted(0x14);
        if (wantPreset >= 0 && m_caps.has(0x14)) {
            if (wantPreset != cached(0x14)) {
                m_ddc->setVcp(0x14, quint16(wantPreset));
                ++written;
            } else {
                ++skipped;
            }
        }

        for (int code : { 0x10, 0x12, 0x87 }) {
            const int v = wanted(code);
            if (v < 0 || (!m_caps.features.empty() && !m_caps.has(uint8_t(code))))
                continue;
            m_ddc->setVcp(quint8(code), quint16(v));
            ++written;
        }

        // Gain is only writable while the user preset is selected; under any
        // other preset the panel silently ignores the write and keeps the
        // preset's own values. Attempting it anyway would log a success that
        // did not happen.
        const bool userPreset = isUserPreset(wantPreset >= 0 ? wantPreset : cached(0x14));
        for (int code : { 0x16, 0x18, 0x1A }) {
            const int v = wanted(code);
            if (v < 0 || (!m_caps.features.empty() && !m_caps.has(uint8_t(code))))
                continue;
            if (!userPreset) { ++skipped; continue; }
            m_ddc->setVcp(quint8(code), quint16(v));
            ++written;
        }

        // Read back rather than trusting the writes. --noverify is on for speed,
        // so without this the cache would show what we asked for instead of what
        // the panel did.
        for (int code : { 0x10, 0x12, 0x14, 0x16, 0x18, 0x1A, 0x87 })
            if (m_caps.features.empty() || m_caps.has(uint8_t(code)))
                m_ddc->getVcp(quint8(code));
    }

    profiles::setActive(name);
    result = QJsonObject{ { QStringLiteral("name"), name },
                          { QStringLiteral("vcpWritten"), written },
                          { QStringLiteral("vcpSkipped"), skipped },
                          { QStringLiteral("ddcReady"), m_ddcReady } };
    m_rpc->broadcast(QStringLiteral("profiles"), QJsonObject{ { QStringLiteral("active"), name } });
    return true;
}

void Api::registerMethods()
{
    m_rpc->addMethod(QStringLiteral("system.info"), [this](const QJsonObject&, QJsonObject& r, QString&) {
        r = systemSnapshot();
        return true;
    });

    // One call a client makes on connect, so it has the whole picture without
    // a burst of round trips.
    m_rpc->addMethod(QStringLiteral("state.all"), [this](const QJsonObject&, QJsonObject& r, QString&) {
        r = QJsonObject{ { QStringLiteral("system"), systemSnapshot() },
                         { QStringLiteral("device"), deviceSnapshot() },
                         { QStringLiteral("ddc"), ddcSnapshot() },
                         { QStringLiteral("screen"), screenSnapshot() } };
        return true;
    });

    m_rpc->addMethod(QStringLiteral("device.state"), [this](const QJsonObject&, QJsonObject& r, QString&) {
        r = deviceSnapshot();
        return true;
    });

    m_rpc->addMethod(QStringLiteral("screen.state"), [this](const QJsonObject& p, QJsonObject& r, QString&) {
        // `refresh` re-queries the panel, for a change made from its own menu.
        if (p.value(QStringLiteral("refresh")).toBool() && m_device->state().accessible) {
            QString err;
            readScreenParams(err);
        }
        r = screenSnapshot();
        return true;
    });

    m_rpc->addMethod(QStringLiteral("screen.set"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        const QString field = p.value(QStringLiteral("field")).toString();
        if (!setScreenParam(field, p.value(QStringLiteral("value")).toInt(-1), e))
            return false;
        r = screenSnapshot();
        return true;
    });

    m_rpc->addMethod(QStringLiteral("ddc.state"), [this](const QJsonObject&, QJsonObject& r, QString&) {
        r = ddcSnapshot();
        return true;
    });

    m_rpc->addMethod(QStringLiteral("ddc.get"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        if (!m_ddcReady) { e = QStringLiteral("no panel on DDC yet"); return false; }
        const int code = p.value(QStringLiteral("code")).toInt(-1);
        if (code < 0 || code > 255) { e = QStringLiteral("'code' must be 0..255"); return false; }
        m_ddc->getVcp(quint8(code));
        r.insert(QStringLiteral("queued"), true);
        return true;
    });

    m_rpc->addMethod(QStringLiteral("ddc.set"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        if (!m_ddcReady) { e = QStringLiteral("no panel on DDC yet"); return false; }
        const int code = p.value(QStringLiteral("code")).toInt(-1);
        const int value = p.value(QStringLiteral("value")).toInt(-1);
        if (code < 0 || code > 255) { e = QStringLiteral("'code' must be 0..255"); return false; }
        if (value < 0 || value > 65535) { e = QStringLiteral("'value' out of range"); return false; }
        // Refuse a write the panel never advertised rather than letting ddcutil
        // fail slowly for every slider drag.
        if (!m_caps.features.empty() && !m_caps.has(uint8_t(code))) {
            e = QStringLiteral("this panel does not advertise VCP 0x%1")
                    .arg(code, 2, 16, QLatin1Char('0'));
            return false;
        }
        m_ddc->setVcp(quint8(code), quint16(value));
        r.insert(QStringLiteral("queued"), true);
        return true;
    });

    m_rpc->addMethod(QStringLiteral("ddc.restoreDefaults"),
                     [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        if (!m_ddcReady) { e = QStringLiteral("no panel on DDC yet"); return false; }
        const QString scope = p.value(QStringLiteral("scope")).toString(QStringLiteral("factory"));
        int code = kRestoreFactory;
        if (scope == QLatin1String("brightness")) code = kRestoreBrightness;
        else if (scope == QLatin1String("color")) code = kRestoreColor;
        else if (scope != QLatin1String("factory")) {
            e = QStringLiteral("scope must be factory, brightness or color");
            return false;
        }
        if (!m_caps.features.empty() && !m_caps.has(uint8_t(code))) {
            e = QStringLiteral("this panel cannot restore that group");
            return false;
        }
        m_ddc->setVcp(quint8(code), 1);
        // The panel moves several values at once, so re-read rather than
        // guessing what it landed on.
        for (int c : { 0x10, 0x12, 0x14, 0x16, 0x18, 0x1A, 0x87 })
            m_ddc->getVcp(quint8(c));
        r.insert(QStringLiteral("scope"), scope);
        return true;
    });

    // ---------------------------------------------------------------- profiles

    m_rpc->addMethod(QStringLiteral("profiles.list"), [this](const QJsonObject&, QJsonObject& r, QString&) {
        QJsonArray arr;
        for (const QString& name : profiles::list()) {
            const QJsonObject body = profiles::load(name);
            arr.append(QJsonObject{ { QStringLiteral("name"), name },
                                    { QStringLiteral("summary"), profileSummary(body) } });
        }
        r = QJsonObject{ { QStringLiteral("profiles"), arr },
                         { QStringLiteral("active"), profiles::active() },
                         { QStringLiteral("directory"), profiles::directory() } };
        return true;
    });

    m_rpc->addMethod(QStringLiteral("profiles.save"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        const QString name = p.value(QStringLiteral("name")).toString();
        if (!p.value(QStringLiteral("overwrite")).toBool(false) && profiles::exists(name)) {
            e = QStringLiteral("'%1' already exists").arg(name);
            return false;
        }
        // Refuse a partial snapshot. The reads are queued behind the capability
        // fetch, so for a second or two after the agent starts some values are
        // not known yet, and a profile saved then would restore only some of
        // your settings without ever saying so.
        if (!m_ddcReady) {
            e = QStringLiteral("no panel on DDC, so there are no picture values to save");
            return false;
        }
        if (const QStringList missing = missingPictureValues(); !missing.isEmpty()) {
            e = QStringLiteral("still reading the panel (%1), try again in a moment")
                    .arg(missing.join(QStringLiteral(", ")));
            return false;
        }
        const QJsonObject body = captureProfile();
        if (!profiles::save(name, body, &e))
            return false;
        profiles::setActive(name);
        r.insert(QStringLiteral("name"), name);
        m_rpc->broadcast(QStringLiteral("profiles"), QJsonObject{ { QStringLiteral("changed"), true } });
        return true;
    });

    m_rpc->addMethod(QStringLiteral("profiles.get"), [](const QJsonObject& p, QJsonObject& r, QString& e) {
        const QString name = p.value(QStringLiteral("name")).toString();
        if (!profiles::exists(name)) { e = QStringLiteral("no profile called '%1'").arg(name); return false; }
        r = profiles::load(name);
        return true;
    });

    m_rpc->addMethod(QStringLiteral("profiles.delete"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        if (!profiles::remove(p.value(QStringLiteral("name")).toString(), &e))
            return false;
        r.insert(QStringLiteral("deleted"), true);
        m_rpc->broadcast(QStringLiteral("profiles"), QJsonObject{ { QStringLiteral("changed"), true } });
        return true;
    });

    m_rpc->addMethod(QStringLiteral("profiles.rename"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        if (!profiles::rename(p.value(QStringLiteral("from")).toString(),
                              p.value(QStringLiteral("to")).toString(), &e))
            return false;
        r.insert(QStringLiteral("renamed"), true);
        m_rpc->broadcast(QStringLiteral("profiles"), QJsonObject{ { QStringLiteral("changed"), true } });
        return true;
    });

    m_rpc->addMethod(QStringLiteral("profiles.apply"), [this](const QJsonObject& p, QJsonObject& r, QString& e) {
        return applyProfile(p.value(QStringLiteral("name")).toString(), r, e);
    });

    // Lets a client replace an agent of another version: quitting removes the
    // socket, and the client starts one of its own.
    m_rpc->addMethod(QStringLiteral("agent.quit"), [](const QJsonObject&, QJsonObject& r, QString&) {
        r.insert(QStringLiteral("quitting"), true);
        QMetaObject::invokeMethod(QCoreApplication::instance(), &QCoreApplication::quit,
                                  Qt::QueuedConnection);
        return true;
    });
}

} // namespace xen
