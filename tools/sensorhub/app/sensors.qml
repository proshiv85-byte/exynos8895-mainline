// Sensor test: shows every IIO sensor of the phone, refreshed 5x a second.
// Run: QML_XHR_ALLOW_FILE_READ=1 qml6 sensors.qml
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: win
    visible: true
    width: 420; height: 860
    title: "Sensor test"

    property var devs: ({})     // iio name -> sysfs dir
    property var vals: ({})     // "dev/attr" -> string read last
    property bool running: true
    property var pending: ({})  // reads of this round, published together

    function readFile(path, cb) {
        var x = new XMLHttpRequest()
        x.onreadystatechange = function() {
            if (x.readyState === XMLHttpRequest.DONE)
                cb(x.status === 0 || x.status === 200 ? x.responseText.trim() : "")
        }
        x.open("GET", "file://" + path)
        x.send()
    }

    // map device names (ssp-accel, ...) to iio:deviceN once
    function scan() {
        for (var i = 0; i < 24; i++) {
            (function(dir) {
                readFile(dir + "/name", function(n) {
                    if (n === "") return
                    var d = Object.assign({}, devs); d[n] = dir; devs = d
                })
            })("/sys/bus/iio/devices/iio:device" + i)
        }
    }

    readonly property var wanted: ({
        "ssp-accel": ["in_accel_x_raw", "in_accel_y_raw", "in_accel_z_raw", "in_accel_scale"],
        "ssp-gyro": ["in_anglvel_x_raw", "in_anglvel_y_raw", "in_anglvel_z_raw", "in_anglvel_scale"],
        "ssp-magn": ["in_magn_x_raw", "in_magn_y_raw", "in_magn_z_raw", "in_magn_scale"],
        "ssp-pressure": ["in_pressure_raw", "in_pressure_scale"],
        "ssp-light": ["in_illuminance_input", "in_cct_input", "in_intensity_red_raw",
                      "in_intensity_green_raw", "in_intensity_blue_raw", "in_intensity_clear_raw"],
        "ssp-proximity": ["in_proximity_raw", "in_proximity_nearlevel"],
        "thermal-sensor-battery": ["in_temp_input"],
        "thermal-sensor-charger": ["in_temp_input"],
        "thermal-sensor-usb": ["in_temp_input"]
    })

    function poll() {
        for (var n in wanted) {
            if (!devs[n]) continue
            wanted[n].forEach(function(a) {
                var key = n + "/" + a
                readFile(devs[n] + "/" + a, function(t) {
                    pending[key] = t
                })
            })
        }
    }

    function num(n, a) { var s = vals[n + "/" + a]; return s === undefined || s === "" ? NaN : Number(s) }
    function f(x, d) { return isNaN(x) ? "–" : x.toFixed(d) }
    function vec(n, axis, mul) { return num(n, axis + "_raw") * num(n, axis.replace(/_[xyz]$/, "") + "_scale") * mul }

    readonly property var acc: ["in_accel_x", "in_accel_y", "in_accel_z"].map(function(c) { return vec("ssp-accel", c, 1) })
    readonly property var gyr: ["in_anglvel_x", "in_anglvel_y", "in_anglvel_z"].map(function(c) { return vec("ssp-gyro", c, 180 / Math.PI) })
    readonly property var mag: ["in_magn_x", "in_magn_y", "in_magn_z"].map(function(c) { return vec("ssp-magn", c, 100) })
    readonly property real press: num("ssp-pressure", "in_pressure_raw") * num("ssp-pressure", "in_pressure_scale") * 10
    readonly property real proxRaw: num("ssp-proximity", "in_proximity_raw")
    readonly property real proxNear: num("ssp-proximity", "in_proximity_nearlevel")
    readonly property bool isNear: !isNaN(proxRaw) && proxRaw >= proxNear

    Timer { interval: 200; repeat: true; running: win.running; triggeredOnStart: true; onTriggered: { vals = Object.assign({}, vals, pending); pending = {}; if (Object.keys(devs).length === 0) scan(); poll() } }
    Timer { interval: 3000; repeat: true; running: true; onTriggered: scan() }  // hub came up later

    component Card: Frame {
        default property alias content: col.data
        property string heading
        Layout.fillWidth: true
        ColumnLayout {
            id: col
            anchors.left: parent.left; anchors.right: parent.right
            Label { text: heading; font.bold: true; font.pointSize: 13 }
        }
    }
    component Row3: GridLayout {
        property var v: [NaN, NaN, NaN]
        property string unit
        property int dec: 2
        columns: 4
        Label { text: "X " + f(v[0], dec); Layout.preferredWidth: 100; font.family: "monospace" }
        Label { text: "Y " + f(v[1], dec); Layout.preferredWidth: 100; font.family: "monospace" }
        Label { text: "Z " + f(v[2], dec); Layout.preferredWidth: 100; font.family: "monospace" }
        Label { text: unit; opacity: 0.7 }
    }
    component Line: Label { font.family: "monospace" }

    header: ToolBar {
        RowLayout {
            anchors.fill: parent
            Label { text: "  Sensor test"; font.bold: true; Layout.fillWidth: true }
            Button { text: win.running ? "Pause" : "Resume"; onClicked: win.running = !win.running }
        }
    }

    ScrollView {
        anchors.fill: parent
        contentWidth: availableWidth
        ColumnLayout {
            width: parent.width - 16
            x: 8
            spacing: 8

            Label {
                visible: !devs["ssp-accel"]
                text: "No sensor hub devices yet. Is the shub service running?\n(rc-service shub status)"
                color: "red"; wrapMode: Text.Wrap; Layout.fillWidth: true
            }

            Card {
                heading: "Accelerometer"
                Row3 { v: win.acc; unit: "m/s²" }
                Line { property var a: win.acc
                       text: "|a| " + f(Math.hypot(a[0], a[1], a[2]), 2) + " m/s²  (1 g = 9.81)" }
                Line { property var a: win.acc
                       text: "tilt: " + (isNaN(a[0]) ? "–" :
                             Math.abs(a[2]) > 7 ? (a[2] > 0 ? "face up" : "face down") :
                             Math.abs(a[1]) >= Math.abs(a[0]) ? (a[1] > 0 ? "upright" : "upside down") :
                             (a[0] > 0 ? "left side down" : "right side down")) }
            }

            Card {
                heading: "Gyroscope"
                Row3 { v: win.gyr; unit: "°/s"; dec: 1 }
            }

            Card {
                heading: "Magnetometer"
                Row3 { v: win.mag; unit: "µT"; dec: 1 }
                Line { property var m: win.mag
                       text: "|B| " + f(Math.hypot(m[0], m[1], m[2]), 1) + " µT  (earth 25–65)" }
                Line { property var m: win.mag
                       text: "heading (flat) " + f((Math.atan2(-m[0], m[1]) * 180 / Math.PI + 360) % 360, 0) + "°" }
            }

            Card {
                heading: "Barometer"
                Line { text: f(win.press, 2) + " hPa" }
                Line { text: "altitude ≈ " + f(44330 * (1 - Math.pow(win.press / 1013.25, 0.1903)), 0) + " m (std. atmosphere)" }
            }

            Card {
                heading: "Light"
                Line { text: f(num("ssp-light", "in_illuminance_input"), 0) + " lux   " + f(num("ssp-light", "in_cct_input"), 0) + " K" }
                Line { text: "R " + f(num("ssp-light", "in_intensity_red_raw"), 0) +
                             "  G " + f(num("ssp-light", "in_intensity_green_raw"), 0) +
                             "  B " + f(num("ssp-light", "in_intensity_blue_raw"), 0) +
                             "  C " + f(num("ssp-light", "in_intensity_clear_raw"), 0) }
            }

            Card {
                heading: "Proximity"
                RowLayout {
                    Rectangle {
                        width: 90; height: 36; radius: 6
                        color: isNaN(win.proxRaw) ? "gray" : win.isNear ? "#d33" : "#3a3"
                        Label { anchors.centerIn: parent; color: "white"; font.bold: true
                                text: isNaN(win.proxRaw) ? "–" : win.isNear ? "NEAR" : "FAR" }
                    }
                    Line { text: "  raw " + f(win.proxRaw, 0) + " (near ≥ " + f(win.proxNear, 0) + ")" }
                }
            }

            Card {
                heading: "Temperatures (PMIC ADC)"
                Line { text: "battery " + f(num("thermal-sensor-battery", "in_temp_input") / 1000, 1) + " °C" }
                Line { text: "charger " + f(num("thermal-sensor-charger", "in_temp_input") / 1000, 1) + " °C" }
                Line { text: "usb     " + f(num("thermal-sensor-usb", "in_temp_input") / 1000, 1) + " °C" }
            }

            Label {
                text: "Flip cover (hall) is an input switch, not IIO: check it with\n  evtest /dev/input/event0  (SW_LID)"
                opacity: 0.7; wrapMode: Text.Wrap; Layout.fillWidth: true
            }
        }
    }
}
