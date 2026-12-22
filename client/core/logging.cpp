#include "logging.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QStandardPaths>

#include <cstdio>

namespace chronicle {
namespace {

constexpr qint64 maxLogBytes = 1 << 20;
int minimumLevel = 1;

int rank(QtMsgType type)
{
    return type == QtDebugMsg ? 0 : type == QtInfoMsg ? 1 : 2;
}

void handler(QtMsgType type, const QMessageLogContext &, const QString &message)
{
    if (rank(type) < minimumLevel)
        return;
    static const char *names[] = {"debug", "info", "warning"};
    const QByteArray line = (QDateTime::currentDateTime().toString(Qt::ISODate) + ' ' + names[rank(type)] + ' '
                             + message + '\n').toUtf8();
    static QMutex mutex;
    const QMutexLocker lock(&mutex);
    fputs(line.constData(), stderr);
    QFile file(logPath());
    if (file.size() > maxLogBytes) {
        QFile::remove(file.fileName() + ".1");
        QFile::rename(file.fileName(), file.fileName() + ".1");
    }
    if (file.open(QIODevice::Append))
        file.write(line);
}

} // namespace

QString logPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
        .filePath("chronicle/agent.log");
}

void installLogging(const QString &level)
{
    minimumLevel = level == "debug" ? 0 : level == "warning" ? 2 : 1;
    QDir().mkpath(QFileInfo(logPath()).absolutePath());
    qInstallMessageHandler(handler);
}

} // namespace chronicle
