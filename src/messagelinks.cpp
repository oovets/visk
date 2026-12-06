#include "messagelinks.h"

#include <QDesktopServices>
#include <QRegularExpression>
#include <QUrl>

#include <algorithm>

namespace {

bool unsafeCharacter(QChar character) {
    const auto category = character.category();
    return category == QChar::Other_Control || category == QChar::Other_Format
        || category == QChar::Separator_Line || category == QChar::Separator_Paragraph;
}

QUrl validatedUrl(const QString &raw) {
    if (std::any_of(raw.cbegin(), raw.cend(), [](QChar character) {
            return character.isSpace() || unsafeCharacter(character) || character == u'\\';
        }))
        return {};

    const QUrl url(raw, QUrl::StrictMode);
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https") || url.host().isEmpty()
        || url.authority(QUrl::FullyEncoded).contains(u'@'))
        return {};

    const auto decoded = QUrl::fromPercentEncoding(url.toEncoded());
    if (std::any_of(decoded.cbegin(), decoded.cend(), unsafeCharacter))
        return {};
    return url;
}

QStringView trimLink(QStringView span) {
    struct Delimiter {
        QChar open;
        QChar close;
        qsizetype balance = 0;
        qsizetype lastMatched = -1;
    };
    Delimiter pairs[] = {{u'(', u')'}, {u'[', u']'}, {u'{', u'}'}};
    for (qsizetype i = 0; i < span.size(); ++i) {
        for (auto &pair : pairs) {
            if (span[i] == pair.open) {
                ++pair.balance;
            } else if (span[i] == pair.close && pair.balance > 0) {
                --pair.balance;
                pair.lastMatched = i;
            }
        }
    }

    const QStringView punctuation(u".,;:!?'”’»…。，；：！？");
    while (!span.isEmpty()) {
        const auto last = span.back();
        const bool unmatched = std::any_of(std::begin(pairs), std::end(pairs), [&](const Delimiter &pair) {
            return last == pair.close && span.size() - 1 > pair.lastMatched;
        });
        if (!punctuation.contains(last) && !unmatched)
            break;
        span.chop(1);
    }
    return span;
}

void appendEscaped(QString &text, QStringView plain) {
    const auto escaped = plain.toString().toHtmlEscaped();
    // StyledText collapses raw whitespace. Numeric references preserve spaces
    // (including their wrap opportunities), and <br> preserves line breaks.
    for (qsizetype i = 0; i < escaped.size(); ++i) {
        const auto character = escaped[i];
        if (character == u'\r' || character == u'\n') {
            if (character == u'\r' && i + 1 < escaped.size() && escaped[i + 1] == u'\n')
                ++i;
            text += QStringLiteral("<br>");
        } else if (character.isSpace()) {
            text += QStringLiteral("&#") + QString::number(character.unicode()) + u';';
        } else {
            text += character.isNull() ? QChar(QChar::ReplacementCharacter) : character;
        }
    }
}

} // namespace

QString MessageLinks::styledText(const QString &plain) {
    static const QRegularExpression links(
        QStringLiteral(R"link((?:^|(?<=[\s<(\[{"'«“‘]))(?:https?://|www\.)[^\s<>"]+)link"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    QString text;
    qsizetype written = 0;
    for (auto matches = links.globalMatch(plain); matches.hasNext();) {
        const auto match = matches.next();
        const auto label = trimLink(match.capturedView());
        const auto target = label.startsWith(u"www.", Qt::CaseInsensitive)
            ? QStringLiteral("https://") + label : label.toString();
        const auto url = validatedUrl(target);
        if (url.isEmpty())
            continue;

        auto href = QString::fromLatin1(url.toEncoded()).toHtmlEscaped();
        // Qt Quick's anchor parser stops at either quote character.
        href.replace(u'\'', QStringLiteral("&#39;"));
        appendEscaped(text, QStringView(plain).mid(written, match.capturedStart() - written));
        text += QStringLiteral("<a href=\"") + href + QStringLiteral("\">");
        appendEscaped(text, label);
        text += QStringLiteral("</a>");
        written = match.capturedStart() + label.size();
    }
    appendEscaped(text, QStringView(plain).mid(written));
    return text;
}

bool MessageLinks::isOpenable(const QString &url) {
    return !validatedUrl(url).isEmpty();
}

bool MessageLinks::open(const QString &href) {
    auto target = href;
    // StyledText passes attribute entities through without decoding. Undo one
    // layer, in this order so a literal "&amp;" or "&#39;" in the URL survives.
    target.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
    target.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    const auto url = validatedUrl(target);
    return !url.isEmpty() && QDesktopServices::openUrl(url);
}
