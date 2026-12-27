import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../components"

Dialog {
    id: root
    objectName: "disclaimerDialog"
    readonly property string disclaimerText: "Peeria is free and open-source software distributed under the GNU General Public License, version 3.0 or later (see LICENSE). By downloading, installing, accessing, or using Peeria — including the desktop application, Android application, Peeria Node (p2ppd), Web UI, scripts, documentation, websites, and related components (collectively, the \"Software\") — you acknowledge and agree to this disclaimer to the maximum extent permitted by applicable law.\n\nNO WARRANTY\n\nTHE SOFTWARE IS PROVIDED \"AS IS\" AND \"AS AVAILABLE\", WITHOUT WARRANTY OF ANY KIND, WHETHER EXPRESS, IMPLIED, STATUTORY, OR OTHERWISE, INCLUDING WITHOUT LIMITATION ANY IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, TITLE, NON-INFRINGEMENT, SECURITY, ACCURACY, AVAILABILITY, QUIET ENJOYMENT, OR UNINTERRUPTED OR ERROR-FREE OPERATION. The project developers, maintainers, contributors, and distributors (collectively, the \"Project Authors\") do not warrant that the Software will be secure, bug-free, lawful in your jurisdiction, suitable for any particular purpose, or that any data, identity keys, messages, contacts, media, or backups will be preserved or recoverable.\n\nLIMITATION OF LIABILITY\n\nTO THE MAXIMUM EXTENT PERMITTED BY APPLICABLE LAW, THE PROJECT AUTHORS WILL NOT BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, CONSEQUENTIAL, EXEMPLARY, OR PUNITIVE DAMAGES, OR FOR ANY LOSS OF PROFITS, DATA, IDENTITY KEYS, MESSAGES, MEDIA, CONTACTS, BACKUPS, GOODWILL, OR OTHER INTANGIBLE LOSSES, ARISING OUT OF OR IN CONNECTION WITH YOUR ACCESS TO, USE OF, OR INABILITY TO USE THE SOFTWARE, EVEN IF THE PROJECT AUTHORS HAVE BEEN ADVISED OF THE POSSIBILITY OF SUCH DAMAGES.\n\nThis limitation applies without limitation to claims arising from:\n\n• content you publish, receive, share, or encounter through the Software;\n\n• actions or omissions of peers, contacts, relays, nodes, operators, or third parties;\n\n• loss, corruption, disclosure, or unavailability of data, identity keys, messages, media, contacts, or backups;\n\n• security incidents, malware, interception, or network attacks;\n\n• links, previews, external services, or third-party software; and\n\n• your violation of any law, regulation, or third-party right.\n\nYOUR RESPONSIBILITY\n\nYou are solely responsible for how you use the Software, for all content you publish or share, for the people, peers, and nodes you choose to connect to, and for complying with all laws and regulations applicable to you. Peeria is peer-to-peer software: there is no central operator that controls, moderates, or can remove content from peers, and the Project Authors do not review or endorse user content. You are responsible for safeguarding your devices, identity keys, passwords, recovery bundles, and backups; loss of keys or data may be irreversible. Do not use Peeria for unlawful, infringing, harmful, abusive, or fraudulent activity.\n\nTHIRD-PARTY SERVICES AND CONTENT\n\nThe Software may display links, previews, metadata, or embedded references to third-party websites, social networks, media, or services. Those services and content are not controlled by the Project Authors, and the Project Authors are not responsible for their availability, accuracy, security, privacy practices, legality, or content. Any link or preview is provided for convenience only and does not imply endorsement.\n\nINDEMNITY\n\nTo the maximum extent permitted by applicable law, you agree to indemnify, defend, and hold harmless the Project Authors from and against any claims, liabilities, damages, losses, costs, and expenses (including reasonable legal fees) arising out of or relating to your use or misuse of the Software, your content, or your violation of any law or third-party right.\n\nSCOPE, SEVERABILITY, AND MANDATORY LAW\n\nThis disclaimer applies to the fullest extent permitted by law. If any part is held unenforceable or invalid, the remaining parts remain in effect, and the unenforceable part will be enforced to the maximum extent permitted. Nothing in this disclaimer excludes or limits liability that cannot lawfully be excluded or limited under applicable law (including, where applicable, liability for fraud, willful misconduct, or non-waivable consumer rights). This disclaimer supplements the warranty and liability provisions of the GNU GPLv3; if there is any conflict, the GPLv3 governs the Software license. This document is provided for transparency and is not legal advice; consult qualified legal counsel for your jurisdiction.\n\nLast updated: 2026-12-27"

    width: Math.min(680, Overlay.overlay ? Overlay.overlay.width - 28 : 680)
    height: Math.min(660, Overlay.overlay ? Overlay.overlay.height - 48 : 660)
    modal: true
    anchors.centerIn: Overlay.overlay
    padding: 22
    closePolicy: Popup.CloseOnEscape
    Overlay.modal: Rectangle { color: "#99000000" }
    background: Rectangle {
        color: theme.surface
        radius: 14
        border.width: 1
        border.color: theme.border
    }

    contentItem: ColumnLayout {
        spacing: 12

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Text {
                Layout.fillWidth: true
                text: "Legal disclaimer & limitation of liability"
                color: theme.text
                font.pixelSize: 18
                font.weight: Font.Bold
                wrapMode: Text.Wrap
                Accessible.role: Accessible.Heading
                Accessible.name: text
            }
            AppButton {
                text: "Close"
                variant: "ghost"
                small: true
                accessibleName: "Close legal disclaimer"
                onClicked: root.close()
            }
        }

        ScrollView {
            id: disclaimerScroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            ScrollBar.vertical.policy: ScrollBar.AsNeeded

            Text {
                width: disclaimerScroll.availableWidth
                text: root.disclaimerText
                textFormat: Text.PlainText
                color: theme.textMuted
                font.pixelSize: 12
                lineHeight: 1.25
                wrapMode: Text.Wrap
                Accessible.role: Accessible.StaticText
                Accessible.name: "Combined legal disclaimer and limitation of liability text"
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            AppButton {
                text: "Open online"
                variant: "secondary"
                small: true
                accessibleName: "Open Peeria legal disclaimer online"
                onClicked: app.openExternalUrl("https://peeria.social/disclaimer")
            }
            Item { Layout.fillWidth: true }
            AppButton {
                text: "Close"
                variant: "primary"
                small: true
                accessibleName: "Close legal disclaimer"
                onClicked: root.close()
            }
        }
    }
}
