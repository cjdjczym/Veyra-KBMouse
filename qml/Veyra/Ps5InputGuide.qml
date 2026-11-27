pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts

Rectangle {
    id: guide
    objectName: "ps5-input-mode-badge"
    readonly property bool videoCover: true
    readonly property bool passiveVideoCover: (armed || connectionHint.length > 0) && !captured
    readonly property real coverRadius: radius
    property bool fullscreen: false
    property bool armed: false
    property string connectionHint: ""
    property bool captured: false
    property bool driving: false
    property var buttons: ({})
    readonly property string schemeLabel: buttons.defaultScheme ? qsTr("默认（1/3）") : qsTr("经典（2/3）")
    property int throttleGear: 3
    property string calibrationHint: ""
    property bool expanded: false
    property bool entryHintShown: false
    property bool trackingMode: false
    readonly property bool eligible: captured && availableWidth > 0
    readonly property string modeLabel: driving ? qsTr("驾驶") : qsTr("徒步")
    readonly property color modeColor: driving ? Theme.accent : Theme.ok
    readonly property int paddingY: expanded ? 10 : 7
    property real availableWidth: parent ? Math.max(0, parent.width - 32) : Infinity

    visible: eligible || passiveVideoCover && availableWidth > 0
    width: Math.min(availableWidth, expanded ? (fullscreen && driving ? 474 : 320) : Math.max(96, header.implicitWidth + 24))
    height: content.implicitHeight + paddingY * 2
    radius: expanded ? 11 : height / 2
    color: Theme.card
    border.width: 1
    border.color: Theme.stroke2

    function showEntryHint() {
        if (!eligible || entryHintShown) return
        entryHintShown = true
        entryHint.start()
    }
    function toggleHelp() {
        if (!eligible) return
        entryHint.stop()
        expanded = !expanded
    }
    function beginModeTracking() {
        // Capture and its restored mode can arrive in either binding order.
        trackingMode = eligible
    }
    function syncEligibility() {
        if (eligible) {
            showEntryHint()
            Qt.callLater(beginModeTracking)
        } else {
            trackingMode = false
            entryHint.stop()
            switchHint.stop()
            expanded = false
        }
    }
    onCapturedChanged: if (!captured) entryHintShown = false
    onDrivingChanged: if (eligible && trackingMode) switchHint.restart()
    onEligibleChanged: syncEligibility()
    Component.onCompleted: syncEligibility()

    Timer {
        id: entryHint
        interval: 3000
    }
    Timer {
        id: switchHint
        interval: 1400
    }

    Rectangle {
        objectName: "ps5-input-mode-toast"
        readonly property bool videoCover: true
        readonly property real coverRadius: radius
        visible: switchHint.running
        anchors.top: parent.bottom
        anchors.right: parent.right
        anchors.topMargin: 6
        width: Math.min(guide.availableWidth, switchText.implicitWidth + 22)
        height: switchText.implicitHeight + 12
        radius: height / 2
        color: Theme.card
        border.width: 1
        border.color: Theme.stroke2

        Text {
            id: switchText
            objectName: "ps5-input-mode-toast-text"
            anchors.centerIn: parent
            width: Math.min(implicitWidth, Math.max(0, parent.width - 16))
            elide: Text.ElideRight
            text: guide.driving ? qsTr("已切换到驾驶") : qsTr("已切换到徒步")
            color: guide.modeColor
            font.family: Theme.fontUi
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }
    }

    component KeyGroup: Column {
        id: group
        property string heading: ""
        required property var entries
        Layout.preferredWidth: 160
        spacing: 6

        Text {
            visible: group.heading.length > 0
            text: group.heading
            color: Theme.accent
            font.family: Theme.fontUi
            font.pixelSize: 12
            font.weight: Font.DemiBold
        }
        Repeater {
            model: group.entries
            delegate: Item {
                id: entry
                required property var modelData
                width: group.width
                height: Math.max(action.height, keys.height)
                Text {
                    id: action
                    width: Math.max(0, entry.width - keys.width - 10)
                    text: entry.modelData[0]
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: Theme.t2
                    font.family: Theme.fontUi
                    font.pixelSize: 12
                }
                Text {
                    id: keys
                    anchors.right: parent.right
                    width: Math.min(implicitWidth, entry.width * 0.76)
                    text: entry.modelData[2] ? entry.modelData[1] + " → " + entry.modelData[2] : entry.modelData[1]
                    horizontalAlignment: Text.AlignRight
                    wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                    color: Theme.t1
                    font.family: Theme.fontMono
                    font.pixelSize: 12
                }
            }
        }
    }

    ColumnLayout {
        id: content
        x: 12
        y: guide.paddingY
        width: guide.width - 24
        spacing: 10

        RowLayout {
            id: header
            Layout.fillWidth: true
            spacing: 8

            Rectangle {
                Layout.preferredWidth: 6
                Layout.preferredHeight: 6
                radius: 3
                color: guide.calibrationHint || guide.connectionHint ? Theme.warn : guide.modeColor
            }
            Text {
                id: mode
                objectName: "ps5-input-guide-mode"
                Layout.fillWidth: true
                text: guide.connectionHint || (guide.armed ? qsTr("点击画面接管键鼠") : guide.calibrationHint ||
                      (guide.expanded ? guide.modeLabel + " · " + guide.schemeLabel : guide.modeLabel))
                color: Theme.t1
                font.family: Theme.fontUi
                font.pixelSize: 13
                font.weight: Font.DemiBold
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            }
            Rectangle {
                visible: guide.captured && guide.driving
                implicitWidth: gearText.implicitWidth + 12
                implicitHeight: gearText.implicitHeight + 6
                radius: 4
                color: Theme.accentSoft
                Text {
                    id: gearText
                    objectName: "ps5-input-throttle-gear"
                    anchors.centerIn: parent
                    text: qsTr("%1 挡").arg(guide.throttleGear)
                    color: Theme.t1
                    font.family: Theme.fontUi
                    font.pixelSize: 11
                    font.weight: Font.DemiBold
                }
            }
            Rectangle {
                visible: guide.captured
                implicitWidth: f1.implicitWidth + 12
                implicitHeight: f1.implicitHeight + 6
                radius: 4
                color: guide.expanded ? Theme.accentSoft : Theme.card3
                Text {
                    id: f1
                    anchors.centerIn: parent
                    text: "F1"
                    color: Theme.t1
                    font.family: Theme.fontMono
                    font.pixelSize: 11
                }
            }
            Text {
                visible: guide.captured && (guide.expanded || entryHint.running)
                text: guide.expanded ? qsTr("收起") : qsTr("键位")
                color: Theme.t2
                font.family: Theme.fontUi
                font.pixelSize: 11
            }
        }

        Rectangle {
            visible: guide.expanded
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.stroke2
        }
        KeyGroup {
            visible: guide.expanded && !guide.driving
            Layout.fillWidth: true
            entries: [
                [qsTr("移动 / 环顾"), qsTr("WASD / 鼠标"), "L / R"],
                [qsTr("奔跑"), "Shift", guide.buttons.run],
                [qsTr("蹲下"), "Ctrl", guide.buttons.crouch],
                [qsTr("跳跃攀爬 / 近战格挡闪避"), qsTr("空格"), guide.buttons.jump],
                [qsTr("瞄准 / 开火"), qsTr("鼠标右键 / 左键"), "L2 / R2"],
                [qsTr("掩护 / 互动"), qsTr("Q / F 或 E"), "R1 / △"],
                [qsTr("换弹 / 近战"), "R / G", guide.buttons.melee],
                [qsTr("武器轮盘"), qsTr("长按 Tab + 鼠标"), "L1 + R"]
            ].concat(guide.fullscreen ? [
                [qsTr("瞄准时调倍率 / 换肩"), "滚轮 / ←"],
                [qsTr("转速 / 低速校准"), "F2 / F3"]
            ] : [])
        }
        GridLayout {
            visible: guide.expanded && guide.driving
            Layout.fillWidth: true
            columns: guide.width >= 390 ? 2 : 1
            columnSpacing: 16
            rowSpacing: 10

            KeyGroup {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignTop
                heading: guide.fullscreen ? qsTr("地面与水上") : ""
                entries: [
                    [qsTr("油门 / 刹车"), "W / S", "R2 / L2"],
                    [qsTr("油门换挡"), "B"],
                    [qsTr("转向"), "A/D", "L"],
                    [qsTr("手刹"), qsTr("空格"), guide.buttons.handbrake],
                    [qsTr("车灯（长按低头）"), guide.buttons.vehicleCtrl ? "Ctrl / X" : "X", guide.buttons.vehicleX],
                    [qsTr("离开载具"), "F", "△"],
                    [qsTr("前倾 / 后仰"), guide.buttons.vehicleCtrl ? qsTr("左 Shift / K") : qsTr("左 Shift / 左 Ctrl")]
                ].concat(guide.fullscreen ? [
                    [qsTr("喇叭"), "E / G", "L3"],
                    [qsTr("左灯 / 右灯"), "1 / 3"],
                    [qsTr("电台 / 载具菜单"), qsTr("长按 Q · 滚轮切台")],
                    [qsTr("拔／收枪 · 开火"), qsTr("点按 Tab · 左键")],
                    [qsTr("车内互动"), qsTr("长按鼠标右键")]
                ] : [])
            }
            KeyGroup {
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignTop
                heading: qsTr("飞行")
                entries: [
                    [qsTr("横滚"), qsTr("小键盘 4/6 · A/D · J/L")],
                    [qsTr("偏航"), qsTr("小键盘 7/9 · U/O"), "□ / ○"]
                ].concat(guide.fullscreen ? [
                    [qsTr("俯仰"), qsTr("小键盘 8/5 · I/K")],
                    [qsTr("起落架"), "G", "L3"]
                ] : [])
            }
        }
        KeyGroup {
            visible: guide.expanded && guide.fullscreen
            Layout.fillWidth: true
            heading: qsTr("通用")
            entries: [
                [qsTr("确认（×） / 返回（○）"), "T/Enter · Backspace"],
                [qsTr("鼠标侧键 4 / 5"), "○ / □"],
                [qsTr("十字键"), qsTr("方向键 · 滚轮上下")],
                [qsTr("十字键下 / 右"), qsTr("Z / 长按左 Alt")],
                [qsTr("暂停 / 触摸板"), "Esc / V"],
                [qsTr("按下右摇杆"), "C", "R3"],
                [qsTr("双摇杆按下"), "Caps Lock"],
                [qsTr("接线"), qsTr("长按 H")]
            ]
        }
        Rectangle {
            visible: guide.expanded
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.stroke
        }
        Text {
            visible: guide.expanded
            Layout.fillWidth: true
            text: qsTr("中键 / F6 切换模式  ·  F10 释放键鼠")
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            color: Theme.t2
            font.family: Theme.fontUi
            font.pixelSize: 11
        }
    }
}
