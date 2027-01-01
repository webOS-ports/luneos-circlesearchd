// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
(function () {
    "use strict";

    var IDLE = 60000; // ms it stays for another, which is then quicker
    var PATIENCE = 12000;
    var seen = {}, idle = 0;

    function answer(id, reply) {
        reply.id = id;
        var bridge = new PalmServiceBridge();
        bridge.onservicecallback = function () { bridge = null; };
        bridge.call("luna://com.webos.service.circlesearch/translated", JSON.stringify(reply));
    }

    // [[["translated", "original", ...], ...], null, "nl", ...]
    function read(body) {
        var parts = JSON.parse(body);
        return {
            translatedText: (parts[0] || []).map(function (part) { return part[0] || ""; }).join(""),
            detectedSource: parts[2] || ""
        };
    }

    function translate(params) {
        if (!params || !params.id || !params.text || seen[params.id])
            return;
        seen[params.id] = true;
        clearTimeout(idle);
        idle = setTimeout(function () { window.close(); }, IDLE);

        var url = "https://translate.googleapis.com/translate_a/single?client=gtx&dt=t"
            + "&sl=" + encodeURIComponent(params.source || "auto") + "&tl=" + encodeURIComponent(params.target || "en");
        var asked = new XMLHttpRequest();
        asked.open("POST", url);
        asked.timeout = PATIENCE;
        asked.setRequestHeader("Content-Type", "application/x-www-form-urlencoded");
        asked.onload = function () {
            if (asked.status !== 200)
                return answer(params.id, { errorText: asked.status === 429 ? "Google won't translate this right now."
                                                                           : "Google Translate had a problem (" + asked.status + ")." });
            try {
                answer(params.id, read(asked.responseText));
            } catch (e) {
                answer(params.id, { errorText: "Google Translate's answer couldn't be read." });
            }
        };
        asked.onerror = function () { answer(params.id, { errorText: "Couldn't reach Google Translate." }); };
        asked.ontimeout = function () { answer(params.id, { errorText: "Google Translate took too long." }); };
        asked.send("q=" + encodeURIComponent(params.text));
    }

    function launched(event) {
        var params = event && event.detail;
        if (!params || !params.id) {
            var system = window.webOSSystem || window.PalmSystem;
            params = system && system.launchParams;
            try { params = typeof params === "string" ? JSON.parse(params) : params; } catch (e) { params = null; }
        }
        translate(params);
    }

    document.addEventListener("webOSLaunch", launched);
    document.addEventListener("webOSRelaunch", launched);
    launched(null);
})();
