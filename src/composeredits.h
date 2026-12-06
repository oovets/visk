#pragma once

#include <QQuickTextDocument>

class ComposerEdits : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    Q_INVOKABLE int substituteEmoticon(QQuickTextDocument *document, int position, const QString &typed) const;
};
