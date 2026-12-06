#pragma once

#include <QHash>
#include <QJsonObject>
#include <QQueue>
#include <QSet>
#include <QVariantList>

class Tapbacks {
public:
    bool apply(const QJsonObject &message, quint64 revision, bool live = false);
    QVariantList forMessage(const QString &guid) const;
    void clear();

private:
    struct Event {
        QString guid;
        QString emoji;
        qint64 time;
        qint64 row;
        quint64 liveRevision;
        bool removed;
    };

    QHash<QString, QHash<QString, Event>> m_targets;
    QQueue<QPair<QString, QString>> m_slots;
    QSet<QString> m_seen;
    QQueue<QString> m_seenOrder;
};
