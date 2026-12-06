#include "tapbacks.h"

#include <QMap>
#include <QTextBoundaryFinder>

#include <algorithm>

namespace {

constexpr int slotLimit = 1024;
constexpr int eventLimit = 4096;

const QStringList tapbackTypes{"love", "like", "dislike", "laugh", "emphasize", "question", "emoji"};
const QStringList tapbackEmoji{"❤️", "👍", "👎", "😂", "‼️", "❓"};

QString wireString(const QJsonValue &value) {
    if (value.isDouble())
        return QString::number(value.toInteger(-1));
    return value.toString().trimmed();
}

qint64 wireInteger(const QJsonValue &value) {
    return value.isDouble() ? value.toInteger() : value.toString().toLongLong();
}

QString safeEmoji(const QString &value) {
    if (value.isEmpty() || value.size() > 32 || !value.isValidUtf16())
        return {};
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, value);
    if (finder.toNextBoundary() != value.size())
        return {};

    const auto points = value.toUcs4();
    const auto first = points.first();
    const bool keycap = points.last() == 0x20e3 && (first == '#' || first == '*' || (first >= '0' && first <= '9'));
    bool hasEmoji = keycap;
    for (const auto point : points) {
        const auto category = QChar::category(point);
        if (category == QChar::Symbol_Other) {
            hasEmoji = true;
        } else if (category != QChar::Symbol_Modifier && category != QChar::Mark_NonSpacing
                   && category != QChar::Mark_Enclosing && point != 0x200d
                   && !(point >= 0xe0020 && point <= 0xe007f)
                   && !(keycap && (point == '#' || point == '*' || (point >= '0' && point <= '9')))) {
            return {};
        }
    }
    return hasEmoji ? value : QString{};
}

QString actorFor(const QJsonObject &message) {
    if (message.value("isFromMe").toBool())
        return QStringLiteral("self");
    const auto handle = message.value("handle").toObject();
    const auto address = handle.value("address").toString().trimmed().toCaseFolded();
    if (!address.isEmpty())
        return QStringLiteral("address:") + address;
    const auto handleId = wireInteger(message.value("handleId"));
    const auto row = handleId > 0 ? handleId : wireInteger(handle.value("originalROWID"));
    return row > 0 ? QStringLiteral("handle:") + QString::number(row) : QStringLiteral("peer");
}

} // namespace

bool Tapbacks::apply(const QJsonObject &message, quint64 revision, bool live) {
    const auto guid = message.value("guid").toString().trimmed().toCaseFolded();
    if (guid.isEmpty() || guid.size() > 512 || wireInteger(message.value("error")) > 0)
        return false;

    auto associated = message.value("associatedMessageGuid").toString().trimmed();
    if (associated.size() > 544)
        return false;
    const auto slash = associated.lastIndexOf('/');
    const auto prefix = associated.left(slash);
    associated = associated.mid(slash + 1);
    if (associated.startsWith("bp:"))
        associated.remove(0, 3);
    const auto target = associated.trimmed().toCaseFolded();
    if (target.isEmpty() || target.size() > 512)
        return false;

    const auto explicitPart = message.value("associatedMessagePart");
    const auto part = explicitPart.isNull() || explicitPart.isUndefined()
        ? (slash >= 0 && prefix.startsWith("p:") ? prefix.mid(2).toLongLong() : 0)
        : wireInteger(explicitPart);
    const auto actor = actorFor(message) + QChar::Null + QString::number(part);
    if (actor.size() > 512)
        return false;

    auto type = wireString(message.value("associatedMessageType")).toLower();
    bool removed = type.startsWith('-');
    if (removed)
        type.remove(0, 1);
    bool numeric = false;
    const auto code = type.toInt(&numeric);
    qsizetype index = -1;
    if (numeric && code >= 2000 && code <= 2007) {
        index = code - 2000;
    } else if (numeric && code >= 3000 && code <= 3007) {
        index = code - 3000;
        removed = true;
    } else {
        index = tapbackTypes.indexOf(type);
    }
    if (index < 0)
        return false;

    QString emoji;
    if (!removed && index != 7) {
        emoji = safeEmoji(message.value("associatedMessageEmoji").toString());
        if (emoji.isEmpty() && index < tapbackEmoji.size())
            emoji = tapbackEmoji[index];
    }

    const auto created = wireInteger(message.value("dateCreated"));
    const auto delivered = wireInteger(message.value("dateDelivered"));
    const auto time = created && delivered ? std::min(created, delivered) : std::max(created, delivered);
    const auto row = wireInteger(message.value("originalROWID"));
    Event event{guid, emoji, time, row, live ? revision : 0, removed};
    const Event *current = nullptr;
    if (const auto targetEntries = m_targets.constFind(target); targetEntries != m_targets.cend()) {
        const auto match = targetEntries->constFind(actor);
        if (match != targetEntries->cend())
            current = &*match;
    }

    const bool sameEvent = current && current->guid == guid;
    const bool seen = m_seen.contains(guid);
    if (!sameEvent && seen)
        return false;
    if (current) {
        if (!live && current->liveRevision > revision)
            return false;
        if (!sameEvent) {
            // Several operations can share one timestamp. Use the Mac's row
            // order when available, and never let an undated poll undo live state.
            if (time && current->time && time != current->time) {
                if (time < current->time)
                    return false;
            } else if (row && current->row && row != current->row) {
                if (row < current->row)
                    return false;
            } else if (!live && current->liveRevision) {
                return false;
            }
        } else {
            if (!live && current->liveRevision && current->removed != removed)
                return false;
            if (!removed && event.emoji.isEmpty())
                event.emoji = current->emoji;
            if (!event.time)
                event.time = current->time;
            if (!event.row)
                event.row = current->row;
            event.liveRevision = std::max(event.liveRevision, current->liveRevision);
        }
    }

    const bool changed = current ? current->emoji != event.emoji : !event.emoji.isEmpty();
    bool evicted = false;
    if (!current) {
        if (m_slots.size() == slotLimit) {
            const auto [oldTarget, oldActor] = m_slots.dequeue();
            auto oldSlots = m_targets.find(oldTarget);
            evicted = !oldSlots->take(oldActor).emoji.isEmpty();
            if (oldSlots->isEmpty())
                m_targets.erase(oldSlots);
        }
        m_slots.enqueue({target, actor});
    }
    m_targets[target].insert(actor, event);
    if (!seen) {
        m_seen.insert(guid);
        m_seenOrder.enqueue(guid);
        if (m_seenOrder.size() > eventLimit)
            m_seen.remove(m_seenOrder.dequeue());
    }
    return changed || evicted;
}

QVariantList Tapbacks::forMessage(const QString &guid) const {
    const auto target = m_targets.constFind(guid.trimmed().toCaseFolded());
    if (target == m_targets.cend())
        return {};
    QMap<QString, int> counts;
    for (const auto &event : *target)
        if (!event.emoji.isEmpty())
            ++counts[event.emoji];
    QVariantList result;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        result.append(QVariantMap{{"emoji", it.key()}, {"count", it.value()}});
    return result;
}

void Tapbacks::clear() {
    m_targets.clear();
    m_slots.clear();
    m_seen.clear();
    m_seenOrder.clear();
}
