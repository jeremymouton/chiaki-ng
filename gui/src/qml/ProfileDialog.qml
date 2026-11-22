import QtQuick
import QtQuick.Layouts
import QtQuick.Controls

import org.streetpea.chiaking

import "controls" as C

DialogView {

    readonly property var tvForm: ({
        id:"profiles",title:qsTr("Profiles"),text:qsTr("Switch to saved preferences or create a separate profile."),
        fields:[{id:"profile",label:qsTr("Profile"),type:"choice",
          value:Chiaki.settings.currentProfile || "default",
          options:profileComboBox.model.map(name=>({value:name,label:name === "default" ? qsTr("Default") : name === "create new profile" ? qsTr("New profile") : name}))},
          {id:"name",label:qsTr("New profile name"),when:{profile:"create new profile"},required:true}],
        actions:[{id:"save",label:qsTr("Use profile"),validate:true},{id:"back",label:qsTr("Back")}, {id:"manage",label:qsTr("Delete a profile")}]
    })
    function tvSubmit(action, fields) {
        if (action === "back") { close(); return; }
        if (action === "manage") {
            const selected = fields.profile;
            if (!profileComboBox.model.includes(selected) || selected === "default" || selected === "create new profile" || selected === Chiaki.settings.currentProfile) {
                root.showInfoDialog(qsTr("Choose a saved profile"), qsTr("Select an inactive, named profile to delete."));
                return;
            }
            root.showConfirmDialog(qsTr("Delete profile?"), selected, () => Chiaki.settings.deleteProfile(selected));
            return;
        }
        const index = profileComboBox.model.indexOf(fields.profile);
        if (action !== "save" || index < 0) return;
        profileComboBox.currentIndex = index;
        profileName.text = String(fields.name || "").trim();
        if (buttonEnabled) accepted(); else close();
    }
    buttonText: {
        if(deleteBox.visible && deleteBox.checked)
            qsTr("Delete Profile")
        else if(profileName.visible)
            qsTr("Create Profile")
        else
            qsTr("Switch Profile")
    }
    buttonEnabled: {
        if(deleteBox.visible && deleteBox.checked)
            true
        else if(profileName.visible)
            profileName.text.trim();
        else
            !(profileComboBox.model[profileComboBox.currentIndex] == "default" && Chiaki.settings.currentProfile == "") && profileComboBox.model[profileComboBox.currentIndex] != Chiaki.settings.currentProfile
    }
    onAccepted: {
        if(deleteBox.visible && deleteBox.checked)
            Chiaki.settings.deleteProfile(profileComboBox.model[profileComboBox.currentIndex])
        else if(profileName.visible)
            Chiaki.settings.currentProfile = profileName.text.trim()
        else
            Chiaki.settings.currentProfile = profileComboBox.model[profileComboBox.currentIndex] == "default" ? "" : profileComboBox.model[profileComboBox.currentIndex]
        stack.pop()
        
    }

    Item {
        GridLayout {
            anchors {
                top: parent.top
                horizontalCenter: parent.horizontalCenter
                topMargin: 50
            }
            columns: 2
            rowSpacing: 10
            columnSpacing: 20

            Label {
                Layout.alignment: Qt.AlignRight
                text: qsTr("User Profile:")
            }

            C.ComboBox {
                id: profileComboBox
                Layout.preferredWidth: 400
                firstInFocusChain: true
                model: Chiaki.settings.profiles
                currentIndex: Math.max(0, model.indexOf(Chiaki.settings.currentProfile))
                lastInFocusChain: model[currentIndex] == "default" || model[currentIndex] == Chiaki.settings.currentProfile
            }

            Label {
                text: qsTr("New Profile Name")
                visible: profileComboBox.currentIndex == profileComboBox.model.indexOf("create new profile")
            }

            C.TextField {
                id: profileName
                visible: profileComboBox.currentIndex == profileComboBox.model.indexOf("create new profile")
                Layout.preferredWidth: 400
                lastInFocusChain: true
            }

            Label {
                text: qsTr("Delete selected profile")
                visible: profileComboBox.model[profileComboBox.currentIndex] != "default" && profileComboBox.model[profileComboBox.currentIndex] != "create new profile" && profileComboBox.model[profileComboBox.currentIndex] != Chiaki.settings.currentProfile
            }

            C.CheckBox {
                id: deleteBox
                visible: profileComboBox.model[profileComboBox.currentIndex] != "default" && profileComboBox.model[profileComboBox.currentIndex] != "create new profile" && profileComboBox.model[profileComboBox.currentIndex] != Chiaki.settings.currentProfile
                lastInFocusChain: true
            }
        }
    }
}