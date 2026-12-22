#pragma once

#include <QString>

namespace chronicle {

QString logPath();
// Sends Qt log messages to stderr and to logPath(), keeping one rotated copy.
void installLogging(const QString &level);

} // namespace chronicle
