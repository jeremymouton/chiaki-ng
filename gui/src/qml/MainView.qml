import QtQuick
import QtQuick.Layouts
import QtQuick.Controls
import QtQuick.Controls.Material

import org.streetpea.chiaking

Pane {
    id: home
    padding: 0
    background: Rectangle { color: "#101828" }

    readonly property var hosts: Chiaki.hosts
    readonly property var available: {
        const indices = [];
        for (let i = 0; i < hosts.length; ++i) {
            if (hosts[i].display)
                indices.push(i);
        }
        return indices;
    }
    readonly property var consoles: {
        const seen = new Set();
        return available.filter(i => {
            const id = consoleKey(hosts[i]);
            if (!id || seen.has(id)) return false;
            seen.add(id);
            return true;
        });
    }
    readonly property var routes: host ? available.filter(i => consoleKey(hosts[i]) === consoleKey(host)) : []
    property string selectedKey: ""
    property string selectedConsole: ""
    readonly property int hostIndex: {
        for (const i of available) {
            if (keyFor(hosts[i]) === selectedKey)
                return i;
        }
        for (const i of consoles) {
            if (consoleKey(hosts[i]) === selectedConsole)
                return i;
        }
        return consoles.length ? consoles[0] : -1;
    }
    readonly property var host: hostIndex >= 0 ? hosts[hostIndex] : null
    property string section: "home"
    property Item lastAction: null
    property bool openedBefore: false
    readonly property bool narrow: width < 720
    readonly property real unit: Math.max(16, Math.min(36, width / 57, height / 26))
    readonly property int marginSize: Math.round(Math.min(width * 0.05, 80))

    function keyFor(entry) {
        // A manual address and a PSN route may refer to the same registered console.
        if (!entry) return "";
        return JSON.stringify([entry.discovered ? "lan" : entry.manual ? "manual" : "psn",
                               entry.mac || entry.duid || "", entry.address || ""]);
    }
    function consoleKey(entry) {
        return entry ? (entry.mac || keyFor(entry)) : "";
    }
    function routeLabel(entry) {
        if (entry.discovered) return qsTr("Local network");
        if (entry.duid) return qsTr("Remote connection via PSN");
        return Chiaki.settings.streamerMode ? qsTr("Manual connection") : qsTr("Manual · %1").arg(entry.address);
    }
    function connectionLabel() {
        if (!host) return qsTr("Add console");
        if (!host.registered) return qsTr("Register console");
        return host.state === "standby" ? qsTr("Wake and connect") : qsTr("Connect");
    }
    function connectSelected() {
        if (!host) root.showManualHostDialog();
        else if (host.discovered) Chiaki.connectToHost(hostIndex, host.name);
        else Chiaki.connectToHost(hostIndex);
    }
    function focusItem(item) {
        if (item && item.visible && item.enabled)
            item.forceActiveFocus(Qt.TabFocusReason);
        else
            connectButton.forceActiveFocus(Qt.TabFocusReason);
    }
    function changeSection(target, first) {
        section = target;
        scroll.contentY = 0;
        focusItem(first);
    }
    function back() {
        if (section === "home")
            root.showConfirmDialog(qsTr("Quit"), qsTr("Are you sure you want to quit?"), () => Qt.quit());
        else {
            if (section === "details" || section === "routes") {
                changeSection("more", section === "details" ? detailsButton : routeButton);
                return;
            }
            const origin = section === "switch" ? switchButton : section === "controls" ? controlsButton : moreButton;
            changeSection("home", origin);
        }
    }
    function deleteSelected() {
        if (!host) return;
        const key = keyFor(host);
        if (host.manual) {
            root.showConfirmDialog(qsTr("Delete Console"), qsTr("Are you sure you want to delete this console?"), () => {
                const index = available.find(i => keyFor(hosts[i]) === key);
                if (index !== undefined) Chiaki.deleteHost(index);
            });
        } else if (host.discovered && !host.registered) {
            const mac = host.mac, name = host.name;
            root.showConfirmDialog(qsTr("Hide Console"), qsTr("Hide this console? You can unhide it under Settings → Consoles."),
                                   () => Chiaki.hideHost(mac, name));
        }
    }
    function moveFocus(from, direction) {
        const buttons = actions.visibleChildren.filter(item => item instanceof Button && item.enabled);
        if (!buttons.length) return;
        const i = buttons.indexOf(from);
        focusItem(buttons[(i + direction + buttons.length) % buttons.length]);
    }
    function keepInView(item) {
        if (!item || !scroll.height) return;
        const top = item.mapToItem(actions, 0, 0).y;
        if (top < scroll.contentY)
            scroll.contentY = Math.max(0, top);
        else if (top + item.height > scroll.contentY + scroll.height)
            scroll.contentY = top + item.height - scroll.height;
    }
    onAvailableChanged: Qt.callLater(function() {
        if ((section === "switch" && consoles.length < 2) || (section === "routes" && routes.length < 2))
            changeSection("home", connectButton);
        else if (StackView.status === StackView.Active && activeFocus && (!lastAction || !lastAction.visible))
            focusItem(section === "switch" ? backButton : section === "more" ? allSettings : connectButton);
    })

    StackView.onActivated: {
        focusItem(openedBefore ? lastAction : connectButton);
        openedBefore = true;
        if(!Chiaki.autoConnect && !root.initialAsk && !Chiaki.window.directStream)
        {
            root.initialAsk = true;
            if(Chiaki.settings.addSteamShortcutAsk && (typeof Chiaki.createSteamShortcut === "function"))
                root.showRemindDialog(qsTr("Official Steam artwork + controller layout"), qsTr("Would you like to either create a new non-Steam game for chiaki-ng\nor update an existing non-Steam game with the official artwork and controller layout?") + "\n\n" + qsTr("(Note: If you select no now and want to do this later, click the button or press R3 from the main menu.)"), false, () => root.showSteamShortcutDialog(true));
            else if(Chiaki.settings.remotePlayAsk)
            {
                if(!Chiaki.settings.psnRefreshToken || !Chiaki.settings.psnAuthToken || !Chiaki.settings.psnAuthTokenExpiry || !Chiaki.settings.psnAccountId)
                    root.showRemindDialog(qsTr("Remote Play via PSN"), qsTr("Would you like to connect to PSN?\nThis enables:\n- Automatic registration\n- Playing outside of your home network without port forwarding?") + "\n\n" + qsTr("(Note: If you select no now and want to do this later, go to the Config section of the settings.)"), true, () => root.showPSNTokenDialog(false));
                else
                    Chiaki.settings.remotePlayAsk = false;
            }
        }
    }
    Keys.onEscapePressed: back()
    Keys.onBackPressed: back()
    Keys.onMenuPressed: root.showSettingsDialog()
    Keys.onYesPressed: if (wakeButton.visible || (host && host.registered && !host.duid && !host.discovered)) Chiaki.wakeUpHost(hostIndex)
    Keys.onNoPressed: deleteSelected()
    Keys.onPressed: event => {
        if (event.modifiers) return;
        switch (event.key) {
        case Qt.Key_PageUp: if (host && host.registered) root.showConsolePinDialog(hostIndex); break;
        case Qt.Key_PageDown: if (Chiaki.settings.psnAuthToken) Chiaki.refreshPsnToken(); break;
        case Qt.Key_F1: if (typeof Chiaki.createSteamShortcut === "function") root.showSteamShortcutDialog(false); break;
        case Qt.Key_F2: root.showManualHostDialog(); break;
        default: return;
        }
        event.accepted = true;
    }

    component ActionButton: MenuAction {
        width: actions.width
        textSize: home.unit
        onNavigate: direction => home.moveFocus(this, direction)
        onActiveFocusChanged: if (activeFocus) {
            home.lastAction = this;
            home.keepInView(this);
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: home.marginSize
        anchors.rightMargin: home.marginSize
        anchors.topMargin: Math.min(22, home.height * 0.025)
        anchors.bottomMargin: Math.min(22, home.height * 0.025)
        spacing: home.unit * 0.55

        Image {
            source: "qrc:/icons/chiaking-logo-white.svg"
            Layout.preferredWidth: home.unit * 3.4
            Layout.preferredHeight: home.unit * 2.05
            sourceSize: Qt.size(width * Screen.devicePixelRatio, height * Screen.devicePixelRatio)
            fillMode: Image.PreserveAspectFit
            Accessible.role: Accessible.Graphic
            Accessible.name: "Chiaki-ng"
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: "#455670" }

        GridLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            columns: home.narrow ? 1 : 2
            columnSpacing: home.marginSize
            rowSpacing: home.unit * 0.5

            ColumnLayout {
                Layout.preferredWidth: home.narrow ? 0 : home.width * 0.36
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignVCenter
                spacing: home.unit * 0.35
                Image {
                    visible: !!home.host && home.host.ps5 !== undefined && !home.narrow
                    Layout.preferredWidth: parent.width * 0.83
                    Layout.preferredHeight: home.unit * 4.2
                    Layout.bottomMargin: home.unit * 0.6
                    fillMode: Image.PreserveAspectFit
                    sourceSize: Qt.size(width * Screen.devicePixelRatio, height * Screen.devicePixelRatio)
                    source: visible ? "image://svg/console-ps" + (home.host.ps5 ? "5" : "4") + (home.host.state === "standby" ? "#light_standby" : "#light_on") : ""
                    rotation: -7
                }
                Label {
                    visible: !!home.host && home.host.ps5 !== undefined
                    text: visible ? (home.host.ps5 ? qsTr("PlayStation 5") : qsTr("PlayStation 4")) : ""
                    color: "#c0cde0"
                    font.pixelSize: home.unit
                }
                Label {
                    Layout.fillWidth: true
                    text: home.host ? (Chiaki.settings.streamerMode && home.host.name === home.host.address ? qsTr("Console") : home.host.name) : qsTr("No consoles found")
                    color: "#f8faff"
                    font.pixelSize: home.unit * (home.narrow ? 1.5 : 2.35)
                    font.bold: true
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Label {
                    Layout.fillWidth: true
                    text: {
                        if (!home.host) return Chiaki.discoveryEnabled ? qsTr("Searching your local network…") : qsTr("Discovery is off");
                        if (home.host.state === "standby") return qsTr("Rest mode");
                        if (home.host.state === "ready") return qsTr("Ready to play");
                        if (home.host.duid) return qsTr("Remote connection via PSN");
                        return qsTr("Manual connection");
                    }
                    wrapMode: Text.Wrap
                    color: "#cbfbeb"
                    font.pixelSize: home.unit
                }
            }

            Flickable {
                id: scroll
                Layout.fillWidth: true
                Layout.fillHeight: home.narrow
                Layout.preferredWidth: home.narrow ? 0 : home.width * 0.4
                Layout.preferredHeight: Math.min(actions.implicitHeight, Math.max(100, home.height - 8 * home.unit))
                Layout.alignment: Qt.AlignVCenter
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                contentHeight: actions.implicitHeight
                contentWidth: width
                ScrollBar.vertical: ScrollBar { policy: scroll.contentHeight > scroll.height ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }
                Column {
                    id: actions
                    width: scroll.width
                    spacing: Math.max(6, home.unit * 0.38)
                    ActionButton {
                        id: connectButton
                        objectName: "connectAction"
                        visible: home.section === "home"
                        text: home.connectionLabel()
                        primary: true
                        onClicked: home.connectSelected()
                    }
                    ActionButton {
                        id: switchButton
                        visible: home.section === "home" && home.consoles.length > 1
                        text: qsTr("Switch console")
                        onClicked: {
                            home.changeSection("switch", backButton);
                            home.focusItem(consoleChoices.itemAt(home.consoles.findIndex(i => home.consoleKey(home.hosts[i]) === home.consoleKey(home.host))));
                        }
                    }
                    ActionButton {
                        visible: home.section === "home"
                        text: qsTr("Video settings")
                        onClicked: root.showSettingsDialog("video")
                    }
                    ActionButton {
                        id: controlsButton
                        visible: home.section === "home"
                        text: qsTr("Controls")
                        onClicked: home.changeSection("controls", controllerSettings)
                    }
                    ActionButton {
                        id: moreButton
                        visible: home.section === "home"
                        text: qsTr("More options")
                        onClicked: home.changeSection("more", allSettings)
                    }
                    Repeater {
                        id: consoleChoices
                        model: home.section === "switch" ? home.consoles : home.section === "routes" ? home.routes : []
                        delegate: ActionButton {
                            required property int modelData
                            readonly property var entry: home.hosts[modelData]
                            text: !entry ? "" : home.section === "routes" ? home.routeLabel(entry) : (Chiaki.settings.streamerMode && entry.name === entry.address ? qsTr("Console") : entry.name)
                                  + (entry.duid && !entry.discovered ? qsTr(" · PSN") : "")
                            onClicked: {
                                if (!entry) return;
                                home.selectedConsole = home.consoleKey(entry);
                                home.selectedKey = home.keyFor(entry);
                                home.changeSection("home", connectButton);
                            }
                        }
                    }
                    ActionButton {
                        id: controllerSettings
                        visible: home.section === "controls"
                        text: qsTr("Controller settings")
                        onClicked: root.showSettingsDialog("controllers")
                    }
                    ActionButton {
                        visible: home.section === "controls"
                        text: qsTr("Keyboard and mouse")
                        onClicked: root.showSettingsDialog("keys")
                    }
                    ActionButton {
                        id: allSettings
                        visible: home.section === "more"
                        text: qsTr("All settings")
                        onClicked: root.showSettingsDialog()
                    }
                    ActionButton {
                        visible: home.section === "more"
                        text: qsTr("Add manual host")
                        onClicked: root.showManualHostDialog()
                    }
                    ActionButton {
                        visible: home.section === "more"
                        text: Chiaki.discoveryEnabled ? qsTr("Turn discovery off") : qsTr("Turn discovery on")
                        onClicked: Chiaki.discoveryEnabled = !Chiaki.discoveryEnabled
                    }
                    ActionButton {
                        visible: home.section === "more" && !!home.host && home.host.registered
                        text: qsTr("Update console PIN")
                        onClicked: root.showConsolePinDialog(home.hostIndex)
                    }
                    ActionButton {
                        id: routeButton
                        visible: home.section === "more" && home.routes.length > 1
                        text: qsTr("Connection route")
                        onClicked: {
                            home.changeSection("routes", backButton);
                            home.focusItem(consoleChoices.itemAt(home.routes.indexOf(home.hostIndex)));
                        }
                    }
                    ActionButton {
                        id: detailsButton
                        visible: home.section === "more" && !!home.host
                        text: qsTr("Console details")
                        onClicked: home.changeSection("details", backButton)
                    }
                    Label {
                        width: actions.width
                        visible: home.section === "details"
                        text: {
                            const h = home.host;
                            if (!h) return qsTr("Console unavailable");
                            const lines = [h.registered ? qsTr("Registered") : qsTr("Unregistered")];
                            if (h.address) lines.push(qsTr("Address: %1").arg(Chiaki.settings.streamerMode ? qsTr("hidden") : h.address));
                            if (h.mac) lines.push(qsTr("ID: %1").arg(Chiaki.settings.streamerMode ? qsTr("hidden") : h.mac));
                            if (h.app) lines.push(qsTr("App: %1").arg(h.app));
                            if (h.titleId) lines.push(qsTr("Title ID: %1").arg(h.titleId));
                            if (h.discovered && h.duid) lines.push(qsTr("Automatic registration available"));
                            return lines.join("\n");
                        }
                        color: "#c0cde0"
                        font.pixelSize: home.unit
                        wrapMode: Text.Wrap
                    }
                    ActionButton {
                        id: wakeButton
                        visible: home.section === "more" && !!home.host && home.host.registered && !home.host.duid && !home.host.discovered
                        text: qsTr("Wake up")
                        onClicked: Chiaki.wakeUpHost(home.hostIndex)
                    }
                    ActionButton {
                        visible: home.section === "more" && !!home.host && (home.host.manual || (home.host.discovered && !home.host.registered))
                        text: home.host && home.host.manual ? qsTr("Delete console") : qsTr("Hide console")
                        onClicked: home.deleteSelected()
                    }
                    ActionButton {
                        visible: home.section === "more" && !!Chiaki.settings.psnAuthToken
                        text: qsTr("Refresh PSN hosts")
                        onClicked: Chiaki.refreshPsnToken()
                    }
                    ActionButton {
                        visible: home.section === "more" && typeof Chiaki.createSteamShortcut === "function"
                        text: qsTr("Create Steam shortcut")
                        onClicked: root.showSteamShortcutDialog(false)
                    }
                    ActionButton {
                        visible: home.section === "more"
                        text: qsTr("Quit")
                        onClicked: root.showConfirmDialog(qsTr("Quit"), qsTr("Are you sure you want to quit?"), () => Qt.quit())
                    }
                    ActionButton {
                        id: backButton
                        visible: home.section !== "home"
                        text: qsTr("Back")
                        onClicked: home.back()
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; implicitHeight: 1; color: "#455670" }
        Label {
            Layout.fillWidth: true
            text: Chiaki.controllers.length ? qsTr("D-pad  Move     ·     Cross / A  Select     ·     Circle / B  Back")
                                            : qsTr("↑ ↓  Move     ·     Enter / OK  Select     ·     Esc / Back  Return")
            wrapMode: Text.Wrap
            color: "#c0cde0"
            font.pixelSize: Math.max(14, home.unit * 0.74)
        }
    }
}
