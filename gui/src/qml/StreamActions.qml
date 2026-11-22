import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import org.streetpea.chiaking

Rectangle {
    id: panel
    color: "#101828"
    property alias firstItem: resume
    property alias moreItem: advancedButton
    property bool presetsOpen: false
    readonly property real unit: Math.max(16, Math.min(32, width / 62, height / 13))
    signal resumeRequested()
    signal advancedRequested()
    signal disconnectRequested()

    function reset() {
        presetsOpen = false;
        resume.forceActiveFocus(Qt.TabFocusReason);
    }
    function back() {
        if (presetsOpen) {
            presetsOpen = false;
            presetButton.forceActiveFocus(Qt.TabFocusReason);
        } else resumeRequested();
    }

    component StreamAction: MenuAction {
        width: actions.width
        textSize: panel.unit
        onNavigate: direction => {
            const buttons = actions.visibleChildren.filter(item => item instanceof Button);
            const next = (buttons.indexOf(this) + direction + buttons.length) % buttons.length;
            buttons[next].forceActiveFocus(Qt.TabFocusReason);
        }
        onActiveFocusChanged: if (activeFocus) {
            if (y < scroll.contentY) scroll.contentY = y;
            else if (y + height > scroll.contentY + scroll.height)
                scroll.contentY = y + height - scroll.height;
        }
        Keys.onEscapePressed: panel.back()
        Keys.onMenuPressed: panel.resumeRequested()
    }
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: panel.unit
        spacing: panel.unit * 0.5
        Label {
            Layout.alignment: Qt.AlignHCenter
            text: panel.presetsOpen ? qsTr("Render preset") : qsTr("Stream menu")
            color: "#f8faff"
            font.bold: true
            font.pixelSize: panel.unit * 1.2
        }
        Flickable {
            id: scroll
            Layout.preferredWidth: Math.min(panel.width - 2 * panel.unit, Math.max(480, panel.width * 0.46))
            Layout.fillHeight: true
            Layout.alignment: Qt.AlignHCenter
            clip: true
            contentHeight: actions.implicitHeight
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
            Column {
                id: actions
                width: scroll.width
                spacing: 6
                StreamAction {
                    id: resume
                    text: qsTr("Resume")
                    primary: true
                    visible: !panel.presetsOpen
                    onClicked: panel.resumeRequested()
                }
                StreamAction {
                    id: presetButton
                    text: qsTr("Render preset")
                    visible: !panel.presetsOpen
                    onClicked: {
                        panel.presetsOpen = true;
                        presets.itemAt(Chiaki.window.videoPreset).forceActiveFocus(Qt.TabFocusReason);
                    }
                }
                StreamAction {
                    id: advancedButton
                    text: qsTr("More stream controls")
                    visible: !panel.presetsOpen
                    onClicked: panel.advancedRequested()
                }
                StreamAction {
                    text: Chiaki.session ? qsTr("Disconnect") : qsTr("Return to consoles")
                    visible: !panel.presetsOpen
                    onClicked: panel.disconnectRequested()
                }
                Repeater {
                    id: presets
                    model: [qsTr("Fast"), qsTr("Default"), qsTr("High Quality"), qsTr("High Quality + Spatial Upscaling"), qsTr("High Quality + Advanced Spatial Upscaling"), qsTr("Custom")]
                    delegate: StreamAction {
                        required property int index
                        required property string modelData
                        text: index === Chiaki.window.videoPreset ? qsTr("%1 (selected)").arg(modelData) : modelData
                        visible: panel.presetsOpen
                        onClicked: {
                            Chiaki.settings.videoPreset = index;
                            Chiaki.window.videoPreset = index;
                            panel.back();
                        }
                    }
                }
                StreamAction {
                    visible: panel.presetsOpen
                    text: qsTr("Back")
                    onClicked: panel.back()
                }
            }
        }
    }
}
