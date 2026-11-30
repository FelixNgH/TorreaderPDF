#pragma once
#include <QElapsedTimer>
#include <QDebug>
#include <cstdio>

// Opt-in wall-clock spans for the real UI callbacks exercised by offscreen QA.
class BonUiTiming {
    const char* m_name;
    QElapsedTimer m_clock;
public:
    explicit BonUiTiming(const char* name) : m_name(name) {
        if (qEnvironmentVariableIsSet("TR_F5_TIMING")) m_clock.start();
    }
    ~BonUiTiming() {
        if (m_clock.isValid() && m_clock.elapsed() >= 40) {
            std::fprintf(stderr, "[bon-ui-span] %s %lld\n", m_name, static_cast<long long>(m_clock.elapsed()));
            std::fflush(stderr);
        }
    }
};
