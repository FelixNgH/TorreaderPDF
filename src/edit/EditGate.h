#pragma once
#include "core/ExtFeatures.h"

namespace tr::edit {
// Header-only boundary: checking a disabled gate does not link the engine.
class EditGate {
public:
    static bool enabled() {
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA
        return true;
#else
        return extfeat::flag(extfeat::kEditDev);
#endif
    }
    template<class Factory> static auto openIfEnabled(Factory&& factory)
        -> decltype(factory()) {
        return enabled() ? factory() : decltype(factory()){};
    }
};
} // namespace tr::edit
