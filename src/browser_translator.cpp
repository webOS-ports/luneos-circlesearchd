// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Alan Morford

#include "browser_translator.h"

#include <memory>
#include <unistd.h>

#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace
{
constexpr const char *kAppId     = "org.webosports.circlesearch.translate";
constexpr const char *kAppDirs[] = {"/usr/palm/applications/",
                                    "/media/cryptofs/apps/usr/palm/applications/",
                                    "/media/developer/apps/usr/palm/applications/"};
constexpr guint kPatience = 20; // seconds; the web app may have to start first
} // namespace

BrowserTranslator::BrowserTranslator(LSHandle *handle) : handle_(handle)
{
    const char *id = g_getenv("CIRCLESEARCH_TRANSLATE_APP");
    appId_         = id ? id : kAppId;
}

BrowserTranslator::~BrowserTranslator()
{
    for (auto &r : requests_)
        g_source_remove(r.second.timer);
}

bool BrowserTranslator::available() const
{
    for (const char *dir : kAppDirs)
        if (access((dir + appId_ + "/appinfo.json").c_str(), R_OK) == 0)
            return true;
    return false;
}

void BrowserTranslator::translate(const std::string &text, const std::string &source,
                                  const std::string &target, Done done)
{
    // Not to be guessed by another app that would answer
    std::unique_ptr<gchar, decltype(&g_free)> id(g_uuid_string_random(), g_free);
    Request &r = requests_[id.get()];
    r.owner    = this;
    r.id       = id.get();
    r.done     = std::move(done);
    r.timer    = g_timeout_add_seconds(kPatience, &BrowserTranslator::onTimeout, &r);

    const json launch{{"id", appId_},
                      {"params", {{"id", r.id}, {"text", text}, {"source", source}, {"target", target}}}};
    LSError err;
    LSErrorInit(&err);
    if (!LSCallOneReply(handle_, "luna://com.webos.applicationManager/launch", launch.dump().c_str(),
                        &BrowserTranslator::onLaunched, this, nullptr, &err))
    {
        g_warning("launching %s: %s", appId_.c_str(), err.message);
        LSErrorFree(&err);
        fail("Couldn't start the translator.");
    }
}

bool BrowserTranslator::onLaunched(LSHandle *, LSMessage *msg, void *ctx)
{
    const json reply = json::parse(LSMessageGetPayload(msg), nullptr, false);
    if (!reply.is_object() || !reply.value("returnValue", false))
    {
        g_warning("the translator did not start: %s", LSMessageGetPayload(msg));
        static_cast<BrowserTranslator *>(ctx)->fail("Couldn't start the translator.");
    }
    return true;
}

// All that wait: it is one app that did not start
void BrowserTranslator::fail(const char *why)
{
    TranslateResult result;
    result.errorText = why;
    while (!requests_.empty())
        answered(std::string(requests_.begin()->first), result);
}

gboolean BrowserTranslator::onTimeout(gpointer data)
{
    auto *r = static_cast<Request *>(data);
    TranslateResult result;
    result.errorText = "The translation took too long.";
    r->owner->answered(std::string(r->id), result);
    return G_SOURCE_CONTINUE; // answered() has removed it
}

bool BrowserTranslator::answered(const std::string &id, const TranslateResult &result)
{
    const auto it = requests_.find(id);
    if (it == requests_.end())
        return false;
    g_source_remove(it->second.timer);
    const Done done = std::move(it->second.done);
    requests_.erase(it);
    done(result);
    return true;
}
