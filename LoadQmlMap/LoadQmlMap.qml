import QtQuick 2.15
import QtQuick.Window 2.15
import MyItem 1.0

Window {
    id: mainWindow
    visible: true
    width: 1280
    height: 720
    title: "VMap LoadQmlMap"
    property var app: AppGlobal {}

    OsgItem {
        id: showOsg
        type: OsgItem.Item_3DMAP
        anchors.fill: parent
        focus: true
    }

    Component.onCompleted: {
        app.setOsgItem(showOsg)
        mainWindow.showMaximized()
    }
}
