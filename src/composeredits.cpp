#include "composeredits.h"

#include <QHash>
#include <QTextCursor>
#include <QTextDocument>

#include <algorithm>

int ComposerEdits::substituteEmoticon(QQuickTextDocument *quickDocument, int position, const QString &typed) const {
    static const QHash<QString, QString> emoticons{
        {":)", "🙂"}, {":-)", "🙂"},
        {":(", "🙁"}, {":-(", "🙁"},
        {";)", "😉"}, {";-)", "😉"},
        {":D", "😃"}, {":-D", "😃"},
        {":P", "😛"}, {":-P", "😛"}, {":p", "😛"}, {":-p", "😛"},
        {":O", "😮"}, {":-O", "😮"},
        {":'(", "😢"}, {"<3", "❤️"},
    };
    constexpr int longestPrefix = 2;
    if (!quickDocument || typed.size() != 1 || typed.front().isSpace())
        return -1;
    auto *document = quickDocument->textDocument();
    if (!document || position <= 0 || position >= document->characterCount())
        return -1;
    if (position + 1 < document->characterCount() && !document->characterAt(position).isSpace())
        return -1;

    const int limit = std::max(0, position - longestPrefix);
    int start = position;
    while (start > limit && !document->characterAt(start - 1).isSpace())
        --start;
    if (start == position || (start > 0 && !document->characterAt(start - 1).isSpace()))
        return -1;

    QTextCursor cursor(document);
    cursor.setPosition(start);
    cursor.setPosition(position, QTextCursor::KeepAnchor);
    const auto emoji = emoticons.constFind(cursor.selectedText() + typed);
    if (emoji == emoticons.cend())
        return -1;

    // Keep the complete text emoticon available as a single Undo step.
    cursor.clearSelection();
    cursor.insertText(typed);
    cursor.beginEditBlock();
    cursor.setPosition(start, QTextCursor::KeepAnchor);
    cursor.insertText(emoji.value());
    cursor.endEditBlock();
    return cursor.position();
}
