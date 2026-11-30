#pragma once
#include <QSettings>

namespace legacysettings {
// Delete legacy credentials without requesting their values.
inline void removeExternalAi(QSettings& settings) {
    for (const QString& key : settings.allKeys()) {
        const QString name = key.toLower();
        if (name.startsWith(QLatin1String("ai/"))
            || name.startsWith(QLatin1String("mcp/"))
            || name.startsWith(QLatin1String("bon/"))
            || name.startsWith(QLatin1String("aiproviders/"))
            || name.startsWith(QLatin1String("providers/"))
            || name.startsWith(QLatin1String("ext/mcp"))
            || name == QLatin1String("translate/geminiapikey"))
            settings.remove(key);
    }
    settings.sync();
}
}
