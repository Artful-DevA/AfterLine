// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Keeps the computer from going to sleep on its own while AfterLine records
// or works on a meeting, the way a video player does while playing. The
// screen may still turn off and lock. Closing the lid or choosing Sleep still
// sleeps: that is the person's choice, and the work carries on after waking.
//
//   Linux:   the desktop portal's Inhibit (works in Flatpak), else logind
//   Windows: SetThreadExecutionState
//   macOS:   an IOKit power assertion
#pragma once

#include <QObject>
#include <QString>

#include <memory>

namespace afterline {

class SleepBlocker : public QObject {
    Q_OBJECT
public:
    explicit SleepBlocker(QObject *parent = nullptr);
    ~SleepBlocker() override;

    // `reason` is shown by systems that list what is keeping them awake.
    void setBlocked(bool blocked, const QString &reason = {});
    bool blocked() const { return m_blocked; }

private:
    void acquire(const QString &reason);
    void release();

    struct Impl;
    std::unique_ptr<Impl> d;
    bool m_blocked = false;
    QString m_reason;
};

}  // namespace afterline
