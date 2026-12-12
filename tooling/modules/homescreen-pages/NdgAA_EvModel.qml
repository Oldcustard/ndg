// Android Auto page card (slot "aa"): the EV range + charging model for Google Maps. Loaded by NdgSlot with pg + hub.
import QtQuick 2.3

Item {
    id: cc
    property var pg: null
    property var hub: null
    width: pg ? pg.cw : 400
    height: pg ? pg.ch : 280
    property string evStatus: ""
    property int evSent: 0
    property string capSrc: ""              // the shim's own log: "capacity N Wh (source)", "charging curve SENT / NOT sent"
    property int capWh: 0                   // size the shim last SENT ("capacity N Wh (source)")
    property int capCfg: 0                  // size the shim loaded with ("config: capacity=N Wh")
    // what Maps gets, in the shim's order: sent value > a set EV_AA_CAPACITY_WH (config differs from the 49 kWh default) > car BMS via CAN > default
    property bool capCan: cc.hub && !isNaN(cc.hub.num("CAPWH"))
    property real capShownWh: cc.capWh > 0 ? cc.capWh : (cc.capCfg > 0 && cc.capCfg !== 49000 ? cc.capCfg : (cc.capCan ? cc.hub.num("CAPWH") : (cc.capCfg > 0 ? cc.capCfg : 49000)))
    property string capShownSrc: cc.capSrc !== "" ? cc.capSrc : (cc.capCfg > 0 && cc.capCfg !== 49000 ? "your setting EV_AA_CAPACITY_WH" : (cc.capCan ? "car BMS via CAN" : "the Inster's 49 kWh (not read from this car)"))
    property int curveSent: -1
    property bool inster: !(cc.hub && cc.hub.sup && cc.hub.sup.class && cc.hub.sup.class !== "inster")
    function refreshEv() {
        if (!cc.pg) return
        cc.pg.readFile("/tmp/ev_aa_model.log", function(t) {
            if (t === "") { cc.evStatus = ""; return }
            var n = t.split("ENERGY MODEL SENT").length - 1; cc.evSent = n
            var m = t.match(/capacity \d+ Wh \(([^)]*)\)/g); if (m) { var lm = m[m.length - 1]; cc.capSrc = lm.replace(/^capacity \d+ Wh \(/, "").replace(/\)$/, ""); cc.capWh = Number(lm.match(/\d+/)[0]) }
            // before the phone connects: the size the shim loaded with ("config: capacity=N Wh"; EV_AA_CAPACITY_WH or the default)
            var g = t.match(/config: capacity=(\d+) Wh/g); if (g) cc.capCfg = Number(g[g.length - 1].match(/\d+/)[0])
            var c = t.lastIndexOf("charging curve SENT"), d = t.lastIndexOf("charging curve NOT sent"); if (c >= 0 || d >= 0) cc.curveSent = c > d ? 1 : 0
            cc.evStatus = n > 0 ? "Sending to Maps"
                        : (t.indexOf("PHONE REQUESTED") >= 0 ? "Phone asked for it, sending"
                        : (t.indexOf("ARMED") >= 0 ? "Ready for the next phone connection"
                        : (t.indexOf("LOADED") >= 0 ? "Loaded" : "")))
        })
    }
    Timer { interval: 6000; running: true; repeat: true; triggeredOnStart: true; onTriggered: cc.refreshEv() }
    // ---------------- EV model ----------------
    NdgCard {
        width: cc.pg ? cc.pg.cw : 400; height: cc.pg.ch; title: "EV range in Google Maps"; note: "battery + charging model"
        accent: cc.evSent > 0
        help: "Sends Google Maps an energy model of the car (sensor 23): current charge, battery size and (Inster only) the charging curve, so Maps can plan charging stops and show arrival charge. The battery size comes from the car's own battery-management message when it can be read. We only have the Inster's charging curve: on other cars none is sent and Maps shows the charge time as unknown. It is offered when the phone connects."
        Text { x: 0; y: 0; width: parent.width - 100; elide: Text.ElideRight; color: "#E6E8EA"; font.family: "HKMC_FONT_R"; font.pixelSize: 21; text: "Send battery + charging model to Maps" }
        NdgToggle { x: parent.width - 86; y: -8; on: cc.pg.set.AA_EV_MODEL === 1; onToggled: cc.pg.pick("AA_EV_MODEL", on ? 0 : 1) }
        Column { x: 0; y: 52; width: parent.width; spacing: 0
            NdgRow { label: "Status"; vsize: 20; valueColor: cc.evSent > 0 ? "#5BD17A" : "#F0F1F2"
                     value: cc.pg.set.AA_EV_MODEL === 1 ? (cc.evStatus !== "" ? cc.evStatus : "Starts with the next phone connection") : "Off"
                     detail: cc.evSent > 0 ? (cc.evSent + " updates sent this session") : "" }
            NdgRow { label: "Battery"; vsize: 20
                     value: (cc.hub && !isNaN(cc.hub.num("SoC")) ? cc.hub.num("SoC").toFixed(1) + " %" : "--") + " of " + (cc.capShownWh / 1000).toFixed(1) + " kWh"
                     src: "SoC from CAN (cluster value) · size: " + cc.capShownSrc }
            NdgRow { label: "Charging curve"; vsize: 20
                     value: (cc.curveSent === 0 || (cc.curveSent < 0 && !cc.inster)) ? "not sent: none known for this car" : "EVKX Inster LR · 80 kW peak"
                     valueColor: (cc.curveSent === 0 || (cc.curveSent < 0 && !cc.inster)) ? "#D9A441" : "#F0F1F2"
                     src: cc.inster ? "10→80 % 31 min (DC) · 10.5 kW AC · 9 charger tables" : "Maps shows the charge time as unknown" } }
    }

}
