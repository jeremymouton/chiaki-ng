import QtQuick
import QtQuick.Layouts
import QtQuick.Controls

import org.streetpea.chiaking

import "controls" as C

DialogView {
    property var consoleIndex
    readonly property var tvForm: ({ id:"consolePin", title:qsTr("Console login PIN"),
        text:qsTr("Use the four-digit login PIN for this console."),
        fields:[{id:"pin",label:qsTr("Login PIN"),type:"pin",pattern:"[0-9]{4}",max:4,required:true}],
        actions:[{id:"save",label:qsTr("Save PIN"),validate:true},{id:"back",label:qsTr("Cancel")}] })
    function tvSubmit(action, fields) {
        if (action === "back") { close(); return; }
        pin.text = String(fields.pin || "");
        if (action === "save" && buttonEnabled) accepted();
    }
    title: qsTr("Set console pin")
    buttonText: qsTr("Set")
    buttonEnabled: pin.acceptableInput
    onAccepted: {
        Chiaki.setConsolePin(consoleIndex, pin.text.trim());
        stack.pop();
    }
    Item {
        GridLayout {
            anchors {
                top: parent.top
                horizontalCenter: parent.horizontalCenter
                topMargin: 20
            }
            columns: 2
            rowSpacing: 10
            columnSpacing: 20
                        Label {
                            Layout.alignment: Qt.AlignRight
                            text: qsTr("Remote Play PIN (4 digits):")
                        }

                        TextField {
                            id: pin
                            validator: RegularExpressionValidator { regularExpression: /[0-9]{4}/ }
                            echoMode: Chiaki.settings.streamerMode ? TextInput.Password : TextInput.Normal
                            Layout.preferredWidth: 400
                        }
        }

    }
}