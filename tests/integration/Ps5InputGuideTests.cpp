// SPDX-License-Identifier: GPL-3.0-only
#include "veyra/engine/EngineController.h"
#include "veyra/ui/QmlPlayerBridge.h"

#include <QApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QSet>
#include <QTemporaryDir>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
void collectText(QQuickItem* item, QSet<QString>& text) {
    if (!item->isVisible()) return;
    const auto label = item->property("text");
    if (label.isValid()) text.insert(label.toString());
    for (auto* child : item->childItems()) collectText(child, text);
}

void expect(const QSet<QString>& rows, const QString& label, bool visible = true) {
    if (rows.contains(label) != visible)
        throw std::runtime_error((visible ? "Missing: " : "Unexpected: ") + label.toStdString());
}
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        QTemporaryDir profile;
        if (!profile.isValid()) throw std::runtime_error("Could not create temporary preferences");
        auto player = std::make_unique<veyra::engine::EngineController>();
        veyra::ui::QmlPlayerBridge bridge(*player, std::filesystem::path(profile.path().toStdWString()));
        QQmlEngine qml;
        qml.addImportPath(QStringLiteral(VEYRA_QML_DIR));
        qml.rootContext()->setContextProperty("veyra", &bridge);
        QQmlComponent component(&qml);
        component.setData(R"(
            import QtQuick
            import Veyra 1.0
            Ps5InputGuide {
                id: guide
                availableWidth: 800
                captured: true
                buttons: veyra.ps5GuideButtons
                Connections {
                    target: veyra
                    function onPs5KeyboardMouseHelpRequested() { guide.toggleHelp() }
                }
            })", QUrl("qrc:/GuideTest.qml"));
        std::unique_ptr<QObject> root(component.create());
        auto* guide = qobject_cast<QQuickItem*>(root.get());
        if (!guide) throw std::runtime_error(component.errorString().toStdString());
        // F1's capture signal opens the panel. Both scene and settings changes
        // below must update its visible rows without closing and reopening it.
        bridge.ps5KeyboardMouseHelpRequested();
        for (bool fullscreen : {false, true}) {
            guide->setProperty("fullscreen", fullscreen);
            for (bool driving : {false, true}) {
                guide->setProperty("driving", driving);
                for (bool standard : {false, true}) {
                    bridge.setPreference("ps5ControlScheme", standard ? "default" : "classic");
                    QCoreApplication::processEvents();
                    QSet<QString> rows;
                    collectText(guide, rows);
                    expect(rows, QString(driving ? "驾驶 · " : "徒步 · ") + (standard ? "默认（1/3）" : "经典（2/3）"));
                    expect(rows, "空格 → ×", driving || standard);
                    expect(rows, "空格 → □", !driving && !standard);
                    expect(rows, "Ctrl → ○", !driving && standard);
                    expect(rows, "Ctrl → L3", !driving && !standard);
                    expect(rows, "Shift → L3", !driving && standard);
                    expect(rows, "Shift → ×", !driving && !standard);
                    expect(rows, "R / G → □", !driving && standard);
                    expect(rows, "R / G → ○", !driving && !standard);
                    expect(rows, "Ctrl / X → ○", driving && standard);
                    expect(rows, "X → □", driving && !standard);
                    expect(rows, "左 Shift / K", driving && standard);
                    expect(rows, "左 Shift / 左 Ctrl", driving && !standard);
                }
            }
        }
        bridge.ps5KeyboardMouseHelpRequested();
        QSet<QString> closed;
        collectText(guide, closed);
        expect(closed, "空格 → ×", false);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "PS5 guide passed in both schemes, modes and layouts\n";
}
