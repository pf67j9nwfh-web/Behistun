/* Behistun Panel native WKWebView transport for Dashboard Widget Restorer. SPDX-License-Identifier: MIT */
function constructError(message) { return { error: true, errorString: String(message) }; }
function twQuote(s) { return "\x27" + String(s).replace(/\x27/g, "\x27\\\x27\x27") + "\x27"; }
function twText(id, text) { var e = document.getElementById(id); if (e) e.innerText = String(text); }
(function() {
    var _twSeq = 1, _twCb = {};
    window.__bhTwDone = function(id, ok, payload) {
        var cb = _twCb[id]; delete _twCb[id];
        if (!cb) return;
        if (!ok) { cb(constructError(payload || "Service unavailable. Please retry.")); return; }
        try { cb(twJSON(payload)); } catch(e) { cb(constructError("Invalid service data: " + e)); }
    };
    window.twRequest = function(args, callback) {
        var id = _twSeq++, cancelled = false, finished = false;
        _twCb[id] = function(data) {
            if (finished) return;
            finished = true;
            if (!cancelled && callback) callback(data);
        };
        try {
            window.webkit.messageHandlers.bhWidget.postMessage({ op: "twFetch", id: id, args: Array.prototype.slice.call(args || []) });
        } catch(e) {
            delete _twCb[id];
            if (callback) callback(constructError(e));
        }
        return { abort: function() { cancelled = true; finished = true; delete _twCb[id]; } };
    };
})();
function twLink(url) { if (/^https:\/\//.test(url)) widget.openURL(url); }
