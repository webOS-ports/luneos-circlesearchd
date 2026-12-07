// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include <cstdlib>
#include <glib.h>
#include <glib-unix.h>
#include <luna-service2/lunaservice.h>

#include "circlesearch_service.h"

namespace
{
constexpr const char *kServiceName = "com.webos.service.circlesearch";

// Tesseract traineddata. The tesseract recipe installs under
// ${datadir}/tessdata; TESSDATA_PREFIX, if set, wins so a test run can point
// elsewhere.
constexpr const char *kTessDataDir = "/usr/share/tessdata";

// Optional translate-backend config (url + apiKey). Absent means translate is
// unconfigured and the method reports so rather than reaching the network.
constexpr const char *kConfigPath = "/etc/circlesearch/translate.json";

GMainLoop *g_loop = nullptr;

gboolean onSignal(gpointer)
{
    if (g_loop)
        g_main_loop_quit(g_loop);
    return G_SOURCE_REMOVE;
}
} // namespace

int main(int, char **)
{
    LSError err;
    LSErrorInit(&err);

    g_loop = g_main_loop_new(nullptr, FALSE);

    LSHandle *handle = nullptr;
    if (!LSRegister(kServiceName, &handle, &err))
    {
        g_critical("LSRegister(%s): %s", kServiceName, err.message);
        LSErrorFree(&err);
        return EXIT_FAILURE;
    }

    if (!LSGmainAttach(handle, g_loop, &err))
    {
        g_critical("LSGmainAttach: %s", err.message);
        LSErrorFree(&err);
        return EXIT_FAILURE;
    }

    const char *tessDir   = g_getenv("TESSDATA_PREFIX");
    const char *configEnv = g_getenv("CIRCLESEARCH_TRANSLATE_CONFIG");
    CircleSearchService service(handle, tessDir ? tessDir : kTessDataDir,
                                configEnv ? configEnv : kConfigPath);
    if (!service.start())
        return EXIT_FAILURE;

    g_unix_signal_add(SIGTERM, onSignal, nullptr);
    g_unix_signal_add(SIGINT, onSignal, nullptr);

    g_message("%s ready", kServiceName);
    g_main_loop_run(g_loop);

    LSUnregister(handle, &err);
    g_main_loop_unref(g_loop);
    return EXIT_SUCCESS;
}
