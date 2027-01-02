// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "app/SleepBlocker.h"

#include <QDebug>

#if defined(Q_OS_WIN)
#include <windows.h>
#elif defined(Q_OS_MACOS)
#include <IOKit/pwr_mgt/IOPMLib.h>
#elif defined(AFTERLINE_HAVE_DBUS)
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusReply>
#include <QDBusUnixFileDescriptor>
#include <QVariantMap>
#endif

namespace afterline {

struct SleepBlocker::Impl {
#if defined(Q_OS_MACOS)
    IOPMAssertionID assertion = 0;
    bool held = false;
#elif defined(AFTERLINE_HAVE_DBUS)
    QString portalRequest;          // the portal's handle, closed to release
    QDBusUnixFileDescriptor logind; // logind's lock, released when closed
#endif
};

SleepBlocker::SleepBlocker(QObject *parent) : QObject(parent), d(std::make_unique<Impl>()) {}

SleepBlocker::~SleepBlocker()
{
    if (m_blocked)
        release();
}

void SleepBlocker::setBlocked(bool blocked, const QString &reason)
{
    if (blocked == m_blocked && (!blocked || reason == m_reason))
        return;
    if (m_blocked)
        release();
    m_blocked = blocked;
    m_reason = reason;
    if (blocked)
        acquire(reason);
}

void SleepBlocker::acquire(const QString &reason)
{
#if defined(Q_OS_WIN)
    Q_UNUSED(reason);
    // Held by the main thread, which lives as long as the app.
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
#elif defined(Q_OS_MACOS)
    const QByteArray why = reason.toUtf8();
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, why.constData(), kCFStringEncodingUTF8);
    d->held = IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn, name,
                                          &d->assertion) == kIOReturnSuccess;
    CFRelease(name);
    if (!d->held)
        qWarning("sleep: could not keep the computer awake");
#elif defined(AFTERLINE_HAVE_DBUS)
    // The portal first: it is the only way from inside Flatpak. Flags: 4 =
    // suspend, 8 = idle.
    QDBusMessage call = QDBusMessage::createMethodCall(
        "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Inhibit",
        "Inhibit");
    call << QString() << uint(4 | 8) << QVariantMap{{"reason", reason}};
    const QDBusMessage answer = QDBusConnection::sessionBus().call(call, QDBus::Block, 3000);
    if (answer.type() == QDBusMessage::ReplyMessage && !answer.arguments().isEmpty()) {
        d->portalRequest = qvariant_cast<QDBusObjectPath>(answer.arguments().first()).path();
        if (!d->portalRequest.isEmpty())
            return;
    }
    QDBusMessage lock = QDBusMessage::createMethodCall("org.freedesktop.login1", "/org/freedesktop/login1",
                                                       "org.freedesktop.login1.Manager", "Inhibit");
    lock << QString("sleep:idle") << QString("AfterLine") << reason << QString("block");
    const QDBusReply<QDBusUnixFileDescriptor> fd = QDBusConnection::systemBus().call(lock, QDBus::Block, 3000);
    if (fd.isValid() && fd.value().isValid())
        d->logind = fd.value();
    else
        qWarning("sleep: could not keep the computer awake (no portal or logind)");
#else
    Q_UNUSED(reason);
#endif
}

void SleepBlocker::release()
{
#if defined(Q_OS_WIN)
    SetThreadExecutionState(ES_CONTINUOUS);
#elif defined(Q_OS_MACOS)
    if (d->held)
        IOPMAssertionRelease(d->assertion);
    d->held = false;
#elif defined(AFTERLINE_HAVE_DBUS)
    if (!d->portalRequest.isEmpty()) {
        QDBusConnection::sessionBus().asyncCall(QDBusMessage::createMethodCall(
            "org.freedesktop.portal.Desktop", d->portalRequest, "org.freedesktop.portal.Request", "Close"));
        d->portalRequest.clear();
    }
    d->logind = QDBusUnixFileDescriptor();
#endif
}

}  // namespace afterline
