// edgeline: small QSettings-backed persistence for DDC values.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMap>
#include <QString>


namespace xen::settings {

// Call once, before any other settings use, and before QSettings is touched.
// Sets the organisation and application names, and carries a pre-rename
// xeneon-ctl config across to ~/.config/edgeline/ the first time.
// Returns true when a migration actually happened.
bool init();

// Absolute path of the config file in use. Shown on the Settings page.
QString configPath();

// DDC/CI VCP values keyed by VCP code, so they can be restored at login.
void saveVcp(int code, int value);
QMap<int, int> loadVcps();

} // namespace xen::settings

