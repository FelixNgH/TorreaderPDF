#pragma once

#include <QByteArray>

namespace tr::core {

// T15.1 (DE 18/12 uu tien 1): quyet dinh bat/tat TR_HEAVY_WORKER tu gia tri bien moi truong.
// Unset/rong ⇒ TAT (mac dinh). Chi gia tri khac 0 (toInt) ⇒ BAT.
inline bool heavyWorkerFromEnvValue(const QByteArray& v) {
    return !v.isEmpty() && v.toInt() != 0;
}

} // namespace tr::core
