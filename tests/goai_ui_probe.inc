// Compiled in the existing CLI probe harness; uses the real MainWindow.
if (argc >= 3 && QString::fromLocal8Bit(argv[1]) == QLatin1String("--goai-ui-probe")) {
    const QString evidenceDir = QString::fromLocal8Bit(argv[2]);
    if (!QDir().mkpath(evidenceDir)) return 1;
    MainWindow window;
    window.resize(1280, 800);
    // Render the real widgets without creating a GL backing store on offscreen.
    window.ensurePolished();
    auto pump = [] {
        QEventLoop loop;
        QTimer::singleShot(200, &loop, &QEventLoop::quit);
        loop.exec();
    };
    pump();
    const QRegularExpression forbidden(QStringLiteral(
        "\\b(AI|MCP|Gemini|ChatGPT|OpenAI|Claude|OpenRouter|Groq|Ollama)\\b|Connect your AI|API.?key|Bon Agent"),
        QRegularExpression::CaseInsensitiveOption);
    QJsonArray bad, actions, tabs;
    for (auto* action : window.findChildren<QAction*>()) {
        const QString label = action->text().remove(QLatin1Char('&'));
        actions.append(label);
        if (forbidden.match(label + QLatin1Char(' ') + action->toolTip()).hasMatch()) bad.append(label);
    }
    for (auto* bar : window.findChildren<QTabBar*>())
        for (int i = 0; i < bar->count(); ++i) {
            const QString label = bar->tabText(i);
            tabs.append(label);
            if (forbidden.match(label).hasMatch()) bad.append(label);
        }
    for (auto* input : window.findChildren<QLineEdit*>())
        if (forbidden.match(input->objectName() + input->placeholderText()).hasMatch())
            bad.append(input->objectName());
    bool screenshots = true;
    for (int theme = 0; theme < 3; ++theme) {
        window.probeSetThemeMode(theme);
        pump();
        screenshots &= window.grab().save(evidenceDir + QStringLiteral("/window-%1.png").arg(theme));
    }
    window.probeSetThemeMode(0);
    pump();
    for (auto* menu : window.findChildren<QMenu*>()) {
        const QString title = menu->title().remove(QLatin1Char('&'));
        if (title != QLatin1String("Tools") && title != QLatin1String("View")) continue;
        menu->popup(window.mapToGlobal(QPoint(20, 40)));
        pump();
        screenshots &= menu->grab().save(evidenceDir + "/menu-" + title.toLower() + ".png");
        menu->hide();
    }
    QString ocrError;
    const bool ocr = OcrEngine::available(&ocrError);
    const bool pass = bad.isEmpty() && screenshots && ocr;
    const QJsonObject result{{"platform", QGuiApplication::platformName()},
        {"actions_checked", actions.size()}, {"tabs_checked", tabs.size()},
        {"forbidden_controls", bad}, {"actions", actions}, {"tabs", tabs},
        {"screenshots_saved", screenshots}, {"ocr_available", ocr}, {"ocr_error", ocrError}, {"pass", pass}};
    QFile json(evidenceDir + "/ui-check.json");
    if (!json.open(QIODevice::WriteOnly)) return 1;
    json.write(QJsonDocument(result).toJson(QJsonDocument::Indented));
    json.close();
    QTextStream(stdout) << "GOAI_UI actions=" << actions.size() << " tabs=" << tabs.size()
                       << " forbidden=" << bad.size() << " screenshots=" << screenshots
                       << " ocr=" << ocr << " pass=" << pass << '\n';
    return pass ? 0 : 1;
}
