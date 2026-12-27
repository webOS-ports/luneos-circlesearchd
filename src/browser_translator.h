// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford
//
// Translation without an account, for when translate.json names no backend.
// Google's web translator answers a browser but not this service's own HTTP
// client, so a small web app without a window (translate-app/) does the asking
// in the system's browser engine: it is launched with the text and gives the
// answer back over the bus, with the method "translated".
//
// Main loop only.

#pragma once

#include <functional>
#include <map>
#include <string>

#include <glib.h>
#include <luna-service2/lunaservice.h>

#include "translate_client.h"

class BrowserTranslator
{
public:
    using Done = std::function<void(const TranslateResult &)>;

    explicit BrowserTranslator(LSHandle *handle);
    ~BrowserTranslator();

    BrowserTranslator(const BrowserTranslator &)            = delete;
    BrowserTranslator &operator=(const BrowserTranslator &) = delete;

    // Whether the web app is installed
    bool available() const;
    // done is called once: with the answer, or with an error in due time
    void translate(const std::string &text, const std::string &source, const std::string &target,
                   Done done);
    // The web app's answer to the launch that had this id. False: there is none.
    bool answered(const std::string &id, const TranslateResult &result);

private:
    struct Request
    {
        BrowserTranslator *owner;
        std::string id;
        Done done;
        guint timer = 0;
    };

    static gboolean onTimeout(gpointer data);
    static bool onLaunched(LSHandle *sh, LSMessage *msg, void *ctx);
    void fail(const char *why);

    LSHandle *handle_;
    std::string appId_;
    std::map<std::string, Request> requests_;
};
