/* Custom Network Services — v21 (rows are created with real text: the engine never draws a gtextbox created empty;
 * repaint still nudges colours): Media Library (USB + NAS) + YouTube/Netflix.
 * Built on v16's verified skeleton (stage symbol home_screen, gbox/gtextbox/container, key_hook, KEY_DOWN only).
 * Listing comes from the media web remote on this unit: http://127.0.0.1:8822/cgi-bin/media?ls=r | ?ls=R.i.j
 * (plain text: "T\ttitle" then "d|f\tname" lines; index paths only, no names in requests). OK on a file =
 * ?pp=R.i.j (starts our native player; it takes over the screen). RETURN = up one level; at the top = exit.
 * Keys verified live (v13): UP=4097 DOWN=4098 OK=4101 RETURN=4104 EXIT=4102. LEFT/RIGHT (page) use the named
 * constants when present; unknown keys are reported to /tmp/admin_dbg as K<code> so they can be mapped.
 */

var sym = {};
var lang = 0;
if (system.language.indexOf("en-US") == 0) { lang = 0; }
else if (system.language.indexOf("en-GB") == 0) { lang = 3; }
var losd_type = "QHD";
if (bd_extension.__get_losd_resolution().indexOf("QHD") == -1) { losd_type = "FHD"; }
onopen = function() {};

var K_UP = (typeof TXK_UP    != "undefined") ? TXK_UP    : 4097;
var K_DN = (typeof TXK_DOWN  != "undefined") ? TXK_DOWN  : 4098;
var K_OK = (typeof TXK_ENTER != "undefined") ? TXK_ENTER : 4101;
var K_RET = (typeof TXK_RETURN != "undefined") ? TXK_RETURN : 4104;
var K_EXIT = (typeof TXK_EXIT != "undefined") ? TXK_EXIT : 4102;
var K_LEFT = (typeof TXK_LEFT != "undefined") ? TXK_LEFT : -1;
var K_RIGHT = (typeof TXK_RIGHT != "undefined") ? TXK_RIGHT : -1;

var MEDIA = "http://127.0.0.1:8822/cgi-bin/media";
var NROWS = 11, MAXCH = 72;

var C_BG = [16, 24, 40, 255], C_TITLE = [255, 255, 255, 255], C_PATH = [150, 170, 200, 255];
var C_ROW = [200, 205, 215, 255], C_DIR = [160, 200, 255, 255], C_SEL = [255, 210, 90, 255];
var C_ST_A = [120, 200, 255, 255], C_ST_B = [90, 170, 230, 255];

function tr(x, y, w, h) { return [w / 2 + x, -h / 2 - y, 0.0]; }
function report(tag) {
    try { if (typeof http_request == "function") {
        http_request({ url: "http://127.0.0.1:8820/cgi-bin/admin?action=dbg&v=" + tag, method: "GET", sync: true, onload: function () {} });
    } } catch (e) {}
}
function fetchText(url) {
    var out = null;
    try {
        http_request({ url: url, method: "GET", sync: true,
            onload: function (status, header, body) { if (status == 200) { out = "" + body; } } });
    } catch (e) { out = null; }
    return out;
}

/* ---- screen ---- */
var TEXT = function (x, y, w, h, size, color, text) {
    return new gtextbox({ "translate": tr(x, y, w, h), "visible_p": true, "align": LEFT, "valign": MIDDLE,
        "text": text, "font_size": size, "width": w, "height": h, "color": color,
        "font_name": "F015T-regular", "word_break": BREAK_ALL });
};
sym.bg = new gbox({ "translate": tr(0, 0, 1920, 1080), "visible_p": true, "width": 1920, "height": 1080, "color": C_BG });
sym.title = TEXT(160, 70, 1600, 70, 48, C_TITLE, "Media Library");
sym.path = TEXT(160, 140, 1600, 44, 26, C_PATH, "USB stick and NAS shares");
var ROOT0 = null;   /* root level, loaded before the rows are built (load() is defined below; function decls hoist) */
try { ROOT0 = load(""); } catch (e) { ROOT0 = null; }
var ROW_X = 160, ROW_Y0 = 210, ROW_DY = 58, ROW_W = 1600, ROW_H = 54;
sym.rows = [];
var comps = [sym.bg, sym.title, sym.path];
for (var i = 0; i < NROWS; i++) {
    var it0 = ROOT0 && i < ROOT0.items.length ? ROOT0.items[i] : null;
    sym.rows[i] = TEXT(ROW_X, ROW_Y0 + i * ROW_DY, ROW_W, ROW_H, 34, it0 ? (i == 0 ? C_SEL : C_DIR) : C_BG,
        it0 ? ((i == 0 ? "> " : "   ") + it0.name) : ".");
    comps.push(sym.rows[i]);
}
sym.hint = TEXT(160, 870, 1600, 44, 24, [150, 155, 165, 255], "UP/DOWN Move     OK Open/Play     RETURN Back");
sym.status = TEXT(160, 925, 1600, 44, 26, C_BG, ".");
comps.push(sym.hint); comps.push(sym.status);
sym.panel = new container({ "translate": [0.0, 0.0, 0.0], "components": comps });

/* the engine repaints a text box only when its colour changes: alternate every colour by one shade on each paint */
var flip = 0;
function shade(c) { return [c[0], c[1], c[2] - (flip ? 1 : 0), c[3]]; }
var stToggle = 0;
function setStatus(s) { stToggle ^= 1; sym.status.text = s == "" ? "." : s; sym.status.color = s == "" ? shade(C_BG) : (stToggle ? C_ST_A : C_ST_B); try { force_redraw(); } catch (e) {} }

/* ---- model: a level = { path: "" (root) | "R.i.j", title, items: [{k: "d"|"f"|"app", name, act}], sel, top } ---- */
var stack = [];
function load(path) {
    var lv = { path: path, title: "Media Library", items: [], sel: 0, top: 0 };
    var body = fetchText(MEDIA + "?ls=" + (path == "" ? "r" : path));
    if (body == null) { lv.items.push({ k: "x", name: "(media library not reachable)" }); }
    else {
        var lines = body.split("\n");
        for (var i = 0; i < lines.length; i++) {
            var t = lines[i].indexOf("\t"); if (t < 1) { continue; }
            var k = lines[i].substring(0, t), name = lines[i].substring(t + 1);
            if (k == "T") { lv.title = name; }
            else if (k == "d" || k == "f") { lv.items.push({ k: k, name: name }); }
        }
        if (lv.items.length == 0) { lv.items.push({ k: "x", name: path == "" ? "(no USB stick or NAS share connected)" : "(no folders or video files here)" }); }
    }
    if (path == "") { lv.items.push({ k: "app", name: "YouTube", act: "youtube" }); lv.items.push({ k: "app", name: "Netflix", act: "netflix" }); }
    return lv;
}
function cur() { return stack[stack.length - 1]; }
function clip(s) { return s.length > MAXCH ? s.substring(0, MAXCH - 3) + "..." : s; }
function paint() {
    var lv = cur(), n = lv.items.length;
    flip ^= 1;
    if (lv.sel < lv.top) { lv.top = lv.sel; }
    if (lv.sel >= lv.top + NROWS) { lv.top = lv.sel - NROWS + 1; }
    sym.title.text = stack.length == 1 ? "Media Library" : clip(lv.title.substring(lv.title.lastIndexOf(" / ") + 3 > 2 ? lv.title.lastIndexOf(" / ") + 3 : 0));
    sym.path.text = stack.length == 1 ? "USB stick and NAS shares" : clip(lv.title);
    for (var r = 0; r < NROWS; r++) {
        var i = lv.top + r, row = sym.rows[r];
        if (i >= n) { row.text = "."; row.color = shade(C_BG); continue; }
        var it = lv.items[i], label = (it.k == "d" ? clip(it.name) + "  /" : clip(it.name));
        row.text = (i == lv.sel ? "> " : "   ") + label;
        row.color = shade((i == lv.sel) ? C_SEL : (it.k == "d" || it.k == "app" ? C_DIR : C_ROW));
    }
    sym.title.color = shade(C_TITLE); sym.path.color = shade(C_PATH); sym.hint.color = shade([150, 155, 165, 255]);
    sym.hint.text = (lv.sel + 1) + " / " + n + "      UP/DOWN Move     OK Open/Play     RETURN Back" + (K_LEFT != -1 ? "     LEFT/RIGHT Page" : "");
    try { force_redraw(); } catch (e) {}
}

function doLaunch(act) {
    report("LAUNCH_" + act);
    if (act == "youtube") {
        setStatus("Opening YouTube ...");
        try { if (typeof bd_extension.__launch_appli == "function") { bd_extension.__launch_appli(3073); } else { setStatus("YouTube unavailable"); } }
        catch (e) { setStatus("YouTube launch error"); }
        return;
    }
    setStatus("Opening " + act + " ...");
    try { http_request({ url: "http://127.0.0.1:8820/cgi-bin/admin?action=launch&app=" + act, method: "GET", sync: true, onload: function () {} }); }
    catch (e) { setStatus("launch error"); }
}
function idxPath(lv, i) { return lv.path == "" ? ("" + i) : (lv.path + "." + i); }
function openSel() {
    var lv = cur(), it = lv.items[lv.sel]; if (!it) { return; }
    if (it.k == "app") { doLaunch(it.act); return; }
    if (it.k == "d") { setStatus("Opening ..."); stack.push(load(idxPath(lv, lv.sel))); setStatus(""); paint(); return; }
    if (it.k == "f") {
        setStatus("Starting " + clip(it.name) + " ...");
        report("PLAY_" + idxPath(lv, lv.sel));
        fetchText(MEDIA + "?pp=" + idxPath(lv, lv.sel));
        return;
    }
}

var menuStage = new stage({
    "symbol": "home_screen", "keep_me": true,
    "in": [ { "from": ["default"], "hook": function (obj) {
                obj.visible_p = true; obj.translate = [-960.0, 540.0, 0.0]; complete_on_stage(obj);
                if (stack.length == 0) { stack.push(ROOT0 ? ROOT0 : load("")); }
                paint(); report("VC_STAGE_IN_v21_items" + cur().items.length + "_" + cur().items[0].k);
            } } ],
    "out": [ { "to": ["default"], "hook": function (obj) { obj.visible_p = false; complete_off_stage(obj); } } ],
    "initial_cursor": [],
    "key_hook": function (type, keyVal) {
        if (type != KEY_DOWN) { return true; }
        var lv = cur(); if (!lv) { return true; }
        var n = lv.items.length;
        if (keyVal == K_UP) { lv.sel = (lv.sel + n - 1) % n; paint(); return true; }
        if (keyVal == K_DN) { lv.sel = (lv.sel + 1) % n; paint(); return true; }
        if (keyVal == K_LEFT) { lv.sel = lv.sel - NROWS < 0 ? 0 : lv.sel - NROWS; paint(); return true; }
        if (keyVal == K_RIGHT) { lv.sel = lv.sel + NROWS >= n ? n - 1 : lv.sel + NROWS; paint(); return true; }
        if (keyVal == K_OK) { openSel(); return true; }
        if (keyVal == K_RET) { if (stack.length > 1) { stack.pop(); setStatus(""); paint(); } else { bd_extension.__tv_start(); } return true; }
        if (keyVal == K_EXIT) { bd_extension.__tv_start(); return true; }
        report("K" + keyVal);
        return true;
    },
    "components": [ sym.panel ]
});
