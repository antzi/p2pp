import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "../qml/pages"
import "../qml/dialogs"

ApplicationWindow {
    id: harness
    width: 1040
    height: 760
    visible: true
    color: "#0D1117"

    MessagesPage {
        anchors.fill: parent
        objectName: "testMessagesPage"
    }

    AiDraftDialog {
        id: harnessDraftDialog
        objectName: "testAiDraftDialog"
    }

    AiThreadDialog {
        id: harnessThreadDialog
        objectName: "testAiThreadDialog"
    }
}
