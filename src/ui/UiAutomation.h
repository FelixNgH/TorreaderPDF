#pragma once
#include <QStringList>

class QApplication;

namespace UiAutomation {

bool requested(const QStringList& args);
int  run(QApplication& app);

}  // namespace UiAutomation
