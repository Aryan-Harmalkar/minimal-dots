// niri-dots login screen for SDDM (Qt 6). Looks like nlock: blurred wallpaper, clock, date, password dots,
// power buttons bottom right. Colours, font and scale come from theme.conf, which nsddm writes from the niri-dots theme.
import QtQuick
import QtQuick.Effects

Rectangle {
    id: root
    width: 1920; height: 1080

    // ── texts ──
    readonly property string clockFmt: "HH:mm"
    readonly property string dateFmt: "dddd, d MMMM"
    readonly property string placeholder: "Password for %1"
    readonly property string checkingText: "Checking…"
    readonly property string wrongText: "Wrong password"
    readonly property string capsText: "Caps Lock is on"
    readonly property string confirmReboot: "Click again to restart"
    readonly property string confirmPoweroff: "Click again to shut down"
    readonly property var powerIcons: ["󰤄", "󰜉", "󰐥"]  // suspend, restart, shut down
    readonly property string sessionIcon: "󰍹"

    // ── sizes, in nlock's design units (pt for text, px for the rest) ──
    readonly property real clockPt: 64
    readonly property real datePt: 14
    readonly property real textPt: 11
    readonly property real iconPt: 13
    readonly property real fieldW: 300
    readonly property real fieldH: 44
    readonly property real dot: 8
    readonly property real dotGap: 8
    readonly property real gap: 16
    readonly property real fieldOffset: 80   // field centre below the screen centre
    readonly property real lineW: 1
    readonly property real corner: 24        // power buttons and session: inset from the screen corners
    readonly property real powerBtn: 40
    readonly property real powerGap: 10
    readonly property int confirmMs: 4000    // a restart / shut-down click stays armed this long
    readonly property real dim: 0.55         // surface-colour overlay on the wallpaper
    readonly property real blurMax: 64

    // ── from theme.conf ──
    readonly property color cSurface: config.surface || "#1a1a1d"
    readonly property color cBorder: config.border || "#2a2a2e"
    readonly property color cText: config.text || "#d4d4d8"
    readonly property color cMuted: config.muted || "#5a5a60"
    readonly property color cAccent: config.accent || "#7aa2f7"
    readonly property color cWarn: config.warn || "#f7768e"
    readonly property color cBackground: config.background || "#0e0e10"
    readonly property string fontFamily: config.font || "monospace"
    readonly property real fontScale: Number(config.fontScale) || 1
    readonly property real uiScale: Number(config.scale) || 1
    readonly property int fontWeight: ({light: Font.Light, medium: Font.Medium, bold: Font.Bold})[config.fontWeight] || Font.Normal

    function px(pt) { return pt * 4 / 3 * fontScale * uiScale }  // pango's 96 dpi points, like the C++ programs

    property bool checking: false
    property bool failed: false
    property int armed: -1                   // power button waiting for its confirming click
    property int session: sessionModel.lastIndex
    readonly property string user: userModel.lastUser || (users.count ? users.itemAt(0).name : "")

    color: cBackground

    Repeater { id: users; model: userModel; Item { property string name: model.name } }
    Repeater { id: sessions; model: sessionModel; Item { property string name: model.name } }

    Image {
        id: wall
        anchors.fill: parent
        source: config.wallpaper || ""
        fillMode: Image.PreserveAspectCrop
        sourceSize: Qt.size(root.width, root.height)
        visible: false
    }
    MultiEffect {
        anchors.fill: parent
        source: wall
        visible: wall.status === Image.Ready
        blurEnabled: true
        blur: 1
        blurMax: root.blurMax
        autoPaddingEnabled: false
    }
    Rectangle { anchors.fill: parent; color: root.cSurface; opacity: root.dim }

    component Label: Text {
        color: root.cText
        font.family: root.fontFamily
        font.weight: root.fontWeight
        font.pixelSize: root.px(root.textPt)
    }

    Column {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: field.top
        anchors.bottomMargin: root.gap * 2 * root.uiScale
        Label { id: clock; anchors.horizontalCenter: parent.horizontalCenter; font.pixelSize: root.px(root.clockPt); font.weight: Font.Bold }
        Label { id: date; anchors.horizontalCenter: parent.horizontalCenter; font.pixelSize: root.px(root.datePt) }
    }
    Timer {
        interval: 1000; running: true; repeat: true; triggeredOnStart: true
        onTriggered: { const d = new Date(); clock.text = Qt.formatTime(d, root.clockFmt); date.text = Qt.formatDate(d, root.dateFmt) }
    }

    Rectangle {
        id: field
        // grows with big text, like the C++ programs (a fixed height would cut the placeholder)
        width: Math.max(root.fieldW * root.uiScale, root.px(root.textPt) * 16)
        height: Math.max(root.fieldH * root.uiScale, root.px(root.textPt) * 2.2); radius: height / 2
        anchors.horizontalCenter: parent.horizontalCenter
        y: parent.height / 2 + root.fieldOffset * root.uiScale - height / 2
        color: root.cSurface
        border.width: root.lineW * root.uiScale
        border.color: root.failed ? root.cWarn : root.checking ? root.cAccent : root.cBorder

        TextInput {
            id: password
            anchors.fill: parent
            focus: true
            echoMode: TextInput.Password
            color: "transparent"; selectionColor: "transparent"; selectedTextColor: "transparent"
            cursorDelegate: Item {}
            readOnly: root.checking
            onTextEdited: root.failed = false
            Keys.onReturnPressed: root.login()
            Keys.onEnterPressed: root.login()
            Keys.onEscapePressed: text = ""
        }
        Label {
            anchors.centerIn: parent
            visible: password.text.length === 0
            color: root.cMuted
            text: root.checking ? root.checkingText : root.placeholder.arg(root.user)
        }
        Row {
            anchors.centerIn: parent
            spacing: root.dotGap * root.uiScale
            Repeater {
                model: Math.min(password.text.length, Math.floor((root.fieldW - root.fieldH) / (root.dot + root.dotGap)))
                Rectangle { width: root.dot * root.uiScale; height: width; radius: width / 2; color: root.cText }
            }
        }
    }
    Column {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: field.bottom
        anchors.topMargin: root.gap * root.uiScale
        Label { anchors.horizontalCenter: parent.horizontalCenter; visible: root.failed; color: root.cWarn; text: root.wrongText }
        Label { anchors.horizontalCenter: parent.horizontalCenter; visible: keyboard.capsLock; color: root.cAccent; text: root.capsText }
    }

    function login() {
        if (root.checking || password.text.length === 0) return
        root.checking = true
        sddm.login(root.user, password.text, root.session)
    }
    Connections {
        target: sddm
        function onLoginFailed() { root.checking = false; root.failed = true; password.text = "" }
    }

    // session, bottom left: click cycles through the installed sessions
    Label {
        x: root.corner * root.uiScale
        anchors.bottom: parent.bottom; anchors.bottomMargin: root.corner * root.uiScale
        color: sessionArea.containsMouse ? root.cText : root.cMuted
        text: root.sessionIcon + "  " + (sessions.count > root.session ? sessions.itemAt(root.session).name : "")
        MouseArea {
            id: sessionArea
            anchors.fill: parent; hoverEnabled: true
            onClicked: root.session = (root.session + 1) % sessions.count
        }
    }

    // power buttons, bottom right; restart and shut down need a second click
    Row {
        id: power
        anchors.right: parent.right; anchors.bottom: parent.bottom
        anchors.margins: root.corner * root.uiScale
        spacing: root.powerGap * root.uiScale
        Repeater {
            model: 3
            Rectangle {
                required property int index
                visible: [sddm.canSuspend, sddm.canReboot, sddm.canPowerOff][index]
                width: root.powerBtn * root.uiScale; height: width; radius: width / 2
                color: root.armed === index ? root.cWarn : hover.containsMouse ? root.cBorder : root.cSurface
                Label {
                    anchors.centerIn: parent
                    font.pixelSize: root.px(root.iconPt)
                    color: root.armed === index ? root.cSurface : root.cText
                    text: root.powerIcons[index]
                }
                MouseArea {
                    id: hover
                    anchors.fill: parent; hoverEnabled: true
                    onClicked: {
                        if (index === 0) { sddm.suspend(); return }
                        if (root.armed !== index) { root.armed = index; disarm.restart(); return }
                        if (index === 1) sddm.reboot(); else sddm.powerOff()
                    }
                }
            }
        }
    }
    Timer { id: disarm; interval: root.confirmMs; onTriggered: root.armed = -1 }
    Label {
        anchors.right: power.right
        anchors.bottom: power.top; anchors.bottomMargin: root.powerGap * root.uiScale
        visible: root.armed > 0
        color: root.cWarn
        text: root.armed === 1 ? root.confirmReboot : root.confirmPoweroff
    }
}
