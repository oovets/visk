#pragma once

#include <QString>

namespace MessageLinks {

QString styledText(const QString &plain);
bool isOpenable(const QString &url);
// Opens the href emitted by the Text.StyledText item.
bool open(const QString &href);

} // namespace MessageLinks
