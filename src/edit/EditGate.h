#pragma once
#include "EditLicense.h"

namespace tr::edit {
// Checking a disabled gate never links or loads the editing engine.
class EditGate {
public:
    static bool enabled() {
#if defined(TR_EDIT_BETA) && TR_EDIT_BETA
        return true;
#else
        return EditLicense::installed().valid;
#endif
    }
    template<class Factory> static auto openIfEnabled(Factory&& factory)
        -> decltype(factory()) {
        return enabled() ? factory() : decltype(factory()){};
    }
};
} // namespace tr::edit
