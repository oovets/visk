#include "smarttext.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimeZone>
#include <QUrl>
#include <QUuid>

namespace {

constexpr auto patternOptions = QRegularExpression::CaseInsensitiveOption
                              | QRegularExpression::UseUnicodePropertiesOption;

// Weekday names in Visk's languages that use the Latin script, Monday first.
int weekdayNumber(const QString &word) {
    static const QHash<QString, int> days{
        {"monday", 1}, {"tuesday", 2}, {"wednesday", 3}, {"thursday", 4}, {"friday", 5}, {"saturday", 6}, {"sunday", 7},
        {"måndag", 1}, {"tisdag", 2}, {"onsdag", 3}, {"torsdag", 4}, {"fredag", 5}, {"lördag", 6}, {"söndag", 7},
        {"mandag", 1}, {"tirsdag", 2}, {"lørdag", 6}, {"søndag", 7},
    };
    return days.value(word.toLower(), 0);
}

QString icsText(QString text) {
    text.replace('\\', "\\\\").replace(';', "\\;").replace(',', "\\,");
    text.replace("\r\n", "\\n").replace('\n', "\\n").replace('\r', "\\n");
    return text;
}

QString icsTime(const QDateTime &time) {
    return time.toUTC().toString("yyyyMMdd'T'HHmmss'Z'");
}

} // namespace

SmartText::SmartText(QObject *parent, const QString &eventDirectory, bool openEvents)
    : QObject(parent),
      m_eventDirectory(eventDirectory.isEmpty()
                           ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/events"
                           : eventDirectory),
      m_openEvents(openEvents) {}

QVariantMap SmartText::findTime(const QString &text, const QDateTime &sent, const QDateTime &now) const {
    if (text.isEmpty() || !sent.isValid())
        return {};

    // "kl. 10", "klockan 10.30", "at 7pm", "um 9", "18:30", "8 pm".
    static const QRegularExpression clock(
        R"((?:\b(kl\.?|klockan|at|um)\s*(\d{1,2})(?:[:.](\d{2}))?(?:\s*(am|pm)\b)?)"
        R"(|\b(\d{1,2}):(\d{2})\b(?:\s*(am|pm)\b)?)"
        R"(|\b(\d{1,2})\s*(am|pm)\b))",
        patternOptions);
    static const QRegularExpression day(
        R"(\b(today|idag|i dag|tonight|ikväll|i kväll|i aften|tomorrow|imorgon|i morgon|imorgen|i morgen)"
        R"(|monday|tuesday|wednesday|thursday|friday|saturday|sunday)"
        R"(|måndag|tisdag|onsdag|torsdag|fredag|lördag|söndag|mandag|tirsdag|lørdag|søndag)\b)",
        patternOptions);

    const auto time = clock.match(text);
    if (!time.hasMatch())
        return {};
    const bool spoken = !time.captured(1).isEmpty();
    const int hourGroup = spoken ? 2 : !time.captured(5).isEmpty() ? 5 : 8;
    int hour = time.captured(hourGroup).toInt();
    const int minute = spoken ? time.captured(3).toInt() : hourGroup == 5 ? time.captured(6).toInt() : 0;
    const QString meridiem = (spoken ? time.captured(4) : hourGroup == 5 ? time.captured(7) : time.captured(9)).toLower();
    if (minute > 59 || hour > 23 || (!meridiem.isEmpty() && (hour < 1 || hour > 12)))
        return {};
    if (meridiem == "pm" && hour < 12)
        hour += 12;
    else if (meridiem == "am" && hour == 12)
        hour = 0;

    const auto named = day.match(text);
    const QString dayWord = named.captured(1).toLower().remove(' ');
    const bool evening = dayWord == "tonight" || dayWord == "ikväll" || dayWord == "iaften";
    // "at 5" or "tonight at 8" with no am/pm means the afternoon or evening.
    if (meridiem.isEmpty() && hour >= 1 && hour < 12
        && (evening || (time.captured(1).toLower() == "at" && hour <= 6)))
        hour += 12;

    const QDate sentDay = sent.toLocalTime().date();
    QDate date = sentDay;
    if (dayWord == "tomorrow" || dayWord == "imorgon" || dayWord == "imorgen") {
        date = sentDay.addDays(1);
    } else if (const int weekday = weekdayNumber(dayWord); weekday > 0) {
        date = sentDay.addDays((weekday - sentDay.dayOfWeek() + 7) % 7);
    }
    QDateTime when(date, QTime(hour, minute), QTimeZone::LocalTime);
    // No day named, or this weekday's time already passed when it was sent: the next one.
    if (when <= sent && dayWord.isEmpty())
        when = when.addDays(1);
    else if (when <= sent && weekdayNumber(dayWord) > 0)
        when = when.addDays(7);
    if (!when.isValid() || when <= now)
        return {};

    QString phrase = time.captured(0).trimmed();
    if (named.hasMatch())
        phrase = named.capturedStart() < time.capturedStart() ? named.captured(0) + " " + phrase
                                                              : phrase + " " + named.captured(0);
    return {{"when", when}, {"phrase", phrase}};
}

bool SmartText::addToCalendar(const QString &title, const QDateTime &when, const QString &note) {
    if (!when.isValid() || !QDir().mkpath(m_eventDirectory))
        return false;
    const QString uid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString path = m_eventDirectory + "/" + uid + ".ics";
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const QString event = QStringList{
        "BEGIN:VCALENDAR", "VERSION:2.0", "PRODID:-//Visk//Visk//EN", "BEGIN:VEVENT",
        "UID:" + uid + "@visk", "DTSTAMP:" + icsTime(QDateTime::currentDateTimeUtc()),
        "DTSTART:" + icsTime(when), "DTEND:" + icsTime(when.addSecs(3600)),
        "SUMMARY:" + icsText(title.simplified().left(200)),
        "DESCRIPTION:" + icsText(note.left(2000)),
        "END:VEVENT", "END:VCALENDAR", "",
    }.join("\r\n");
    if (file.write(event.toUtf8()) < 0 || !file.flush())
        return false;
    file.close();
    m_lastEventFile = path;
    return !m_openEvents || QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

QStringList SmartText::quickReplies(const QString &text) const {
    if (!text.trimmed().endsWith('?') && !text.trimmed().endsWith(QChar(0x061F)))
        return {};
    return {tr("Sounds good!"), tr("Let me check"), tr("Sorry, I can't")};
}
