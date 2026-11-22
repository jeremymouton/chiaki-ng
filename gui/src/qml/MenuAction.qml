import QtQuick
import QtQuick.Controls

Button {
    id: action
    property real textSize: 20
    signal navigate(int direction)
    property bool primary: false
    implicitHeight: Math.max(50, textSize * 2.65)
    focusPolicy: Qt.StrongFocus
    hoverEnabled: true
    leftPadding: textSize
    rightPadding: textSize
    font.pixelSize: textSize
    Accessible.name: text
    contentItem: Label {
        text: action.text
        color: action.primary ? "#102e35" : "#f8faff"
        font: action.font
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
    background: Rectangle {
        radius: 10
        color: action.primary ? (action.down ? "#94d4c0" : "#cbfbeb")
                              : action.down || action.hovered ? "#30445c" : "#1c2a40"
        border.width: action.activeFocus ? 4 : 1
        border.color: action.activeFocus ? "#fff2a3" : "#61718a"
        Rectangle {
            anchors.fill: parent
            anchors.margins: 4
            color: "transparent"
            radius: 6
            border.width: action.activeFocus && action.primary ? 2 : 0
            border.color: "#203540"
        }
    }
    Keys.onUpPressed: navigate(-1)
    Keys.onDownPressed: navigate(1)
    Keys.onTabPressed: navigate(1)
    Keys.onBacktabPressed: navigate(-1)
    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
    Keys.onSelectPressed: event => { if (!event.isAutoRepeat) clicked() }
    Keys.onReleased: event => {
        if ([Qt.Key_Return, Qt.Key_Enter, Qt.Key_Select].includes(event.key))
            event.accepted = true;
    }
}
