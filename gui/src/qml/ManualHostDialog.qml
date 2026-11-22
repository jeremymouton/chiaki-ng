import QtQuick
import QtQuick.Layouts
import QtQuick.Controls

import org.streetpea.chiaking

import "controls" as C

DialogView {
    readonly property var tvForm: ({
        id:"manual", title:qsTr("Add a console"),
        text:qsTr("Enter the local IP address or hostname shown in your PlayStation network settings."),
        fields:[{id:"address",label:qsTr("Console address"),required:true,placeholder:"192.168.1.10"},
                {id:"console",label:qsTr("Registration"),type:"choice",
                 options:consoleCombo.model.filter(o => o.index >= 0).map(o => ({label:o.name,value:String(o.index)}))}],
        actions:[{id:"save",label:qsTr("Add console"),validate:true},{id:"back",label:qsTr("Cancel")}]
    })
    function tvSubmit(action, fields) {
        if (action === "back") { close(); return; }
        if (action !== "save" || !fields.address?.trim()) return;
        const match = consoleCombo.model.findIndex(o => o.index >= 0 && String(o.index) === fields.console);
        if (match < 0) return;
        hostField.text = fields.address.trim();
        consoleCombo.currentIndex = match;
        if (buttonEnabled) accepted();
    }
    title: qsTr("Add Manual Console")
    buttonText: qsTr("Add")
    buttonEnabled: hostField.text.trim() && (consoleCombo.model[consoleCombo.currentIndex].index != -1)
    onAccepted: {
        Chiaki.addManualHost(consoleCombo.model[consoleCombo.currentIndex].index, hostField.text.trim());
        close();
    }

    Item {
        GridLayout {
            anchors {
                top: parent.top
                horizontalCenter: parent.horizontalCenter
                topMargin: 20
            }
            columns: 2
            rowSpacing: 20
            columnSpacing: 20

            Label {
                Layout.alignment: Qt.AlignRight
                text: qsTr("Host:")
            }

            C.TextField {
                id: hostField
                echoMode: Chiaki.settings.streamerMode ? TextInput.Password : TextInput.Normal
                Layout.preferredWidth: 400
                firstInFocusChain: true
            }

            Label {
                Layout.alignment: Qt.AlignRight
                text: qsTr("Registered Consoles:")
            }

            C.ComboBox {
                id: consoleCombo
                Layout.preferredWidth: 400
                lastInFocusChain: true
                textRole: "name"
                model: {
                    let m = [];
                    if(Chiaki.settings.registeredHosts.length > 0)
                    {
                        m.push({
                            name: qsTr("Select an Option"),
                            index: -1,
                        });
                    }
                    let i = 0;
                    for (; i < Chiaki.settings.registeredHosts.length; ++i) {
                        let host = Chiaki.settings.registeredHosts[i];
                        m.push({
                            name: "%1 (%2)".arg(Chiaki.settings.streamerMode ? "hidden" : host.mac).arg(host.name),
                            index: i,
                        });
                    }
                    m.push({
                        name: qsTr("Register on first Connection"),
                        index: i,
                    });
                    return m;
                }
            }
        }
    }
}
