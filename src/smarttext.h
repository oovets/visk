#pragma once

#include <QDateTime>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

// Small, local helpers that read a message and offer the next step: a time
// it mentions, ready for the calendar, and short replies to a question.
// Nothing leaves the computer.
class SmartText : public QObject {
    Q_OBJECT

public:
    // Tests pass their own folder for calendar files and skip opening them.
    explicit SmartText(QObject *parent = nullptr, const QString &eventDirectory = {}, bool openEvents = true);

    // The first future time the text names, read from when it was sent:
    // {"when": QDateTime, "phrase": the words it was read from}, or empty.
    Q_INVOKABLE QVariantMap findTime(const QString &text, const QDateTime &sent, const QDateTime &now) const;
    // Writes a one-hour event and opens it in the desktop's calendar app.
    Q_INVOKABLE bool addToCalendar(const QString &title, const QDateTime &when, const QString &note);
    // A few short answers when the text asks something, or none.
    Q_INVOKABLE QStringList quickReplies(const QString &text) const;

    QString lastEventFile() const { return m_lastEventFile; }

private:
    QString m_eventDirectory;
    QString m_lastEventFile;
    bool m_openEvents = true;
};
