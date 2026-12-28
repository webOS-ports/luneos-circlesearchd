// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "circlesearch_service.h"

#include "base64.h"
#include "image_search.h"
#include "known_words.h"
#include "text_search.h"
#include "translate_client.h"
#include "vision_client.h"

#include <cstdio>

#include <glib.h>
#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>

using json = nlohmann::json;

namespace
{
// How long the image search page is left for the browser to read
constexpr guint kPageSeconds = 60;

std::string errorReply(const char *text)
{
    return json{{"returnValue", false}, {"errorText", text}}.dump();
}

// Pull an optional {x,y,w,h} rect out of a request. Absent -> empty rect, which
// OcrEngine reads as "the whole image".
cv::Rect parseRect(const json &j)
{
    if (!j.contains("rect") || !j["rect"].is_object())
        return cv::Rect();
    const json &r = j["rect"];
    return cv::Rect(r.value("x", 0), r.value("y", 0), r.value("w", 0), r.value("h", 0));
}

std::string translateReply(const TranslateResult &r)
{
    if (!r.ok)
        return errorReply(r.errorText.c_str());
    return json{{"returnValue", true},
                {"translatedText", r.translatedText},
                {"detectedSource", r.detectedSource}}
        .dump();
}

struct ReplyJob
{
    LSHandle *handle;
    LSMessage *msg;
    std::string payload;
};

gboolean replyIdle(gpointer data)
{
    std::unique_ptr<ReplyJob> r(static_cast<ReplyJob *>(data));
    LSError err;
    LSErrorInit(&err);
    if (!LSMessageReply(r->handle, r->msg, r->payload.c_str(), &err))
    {
        g_warning("LSMessageReply: %s", err.message);
        LSErrorFree(&err);
    }
    LSMessageUnref(r->msg);
    return G_SOURCE_REMOVE;
}
} // namespace

CircleSearchService::CircleSearchService(LSHandle *handle, std::string tessDir,
                                         std::string configPath)
    : handle_(handle), tessDir_(std::move(tessDir)), configPath_(std::move(configPath)),
      browserTranslator_(handle), context_(g_main_context_default())
{
    // vision.json lives beside translate.json (same /etc/circlesearch dir).
    const size_t slash = configPath_.find_last_of('/');
    visionConfigPath_  = (slash == std::string::npos ? std::string() : configPath_.substr(0, slash + 1)) +
                        "vision.json";
}

CircleSearchService::~CircleSearchService()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
    }
    cv_.notify_all();
    if (worker_.joinable())
        worker_.join();
    if (pageTimer_)
    {
        g_source_destroy(pageTimer_);
        g_source_unref(pageTimer_);
    }
    removeImageSearchPage();

    // Release any requests still queued; they never got a reply.
    for (Job &job : queue_)
        if (job.msg)
            LSMessageUnref(job.msg);
}

bool CircleSearchService::start()
{
    const char *langsEnv  = g_getenv("CIRCLESEARCH_LANGUAGES");
    const std::string lang = langsEnv ? langsEnv : "eng";
    if (!ocr_.init(tessDir_, lang))
        g_warning("OCR engine unavailable (missing traineddata in %s?); recognizeText "
                  "will report an error until it is installed",
                  tessDir_.c_str());

    static LSMethod methods[] = {
        {"getStatus", &CircleSearchService::cbGetStatus, LUNA_METHOD_FLAGS_NONE},
        {"recognizeText", &CircleSearchService::cbRecognizeText, LUNA_METHOD_FLAGS_NONE},
        {"translate", &CircleSearchService::cbTranslate, LUNA_METHOD_FLAGS_NONE},
        {"translated", &CircleSearchService::cbTranslated, LUNA_METHOD_FLAGS_NONE},
        {"visualSearch", &CircleSearchService::cbVisualSearch, LUNA_METHOD_FLAGS_NONE},
        {"imageSearch", &CircleSearchService::cbImageSearch, LUNA_METHOD_FLAGS_NONE},
        {"knownWords", &CircleSearchService::cbKnownWords, LUNA_METHOD_FLAGS_NONE},
        {"discardFrame", &CircleSearchService::cbDiscardFrame, LUNA_METHOD_FLAGS_NONE},
        {nullptr, nullptr, LUNA_METHOD_FLAGS_NONE},
    };

    LSError err;
    LSErrorInit(&err);
    if (!LSRegisterCategory(handle_, "/", methods, nullptr, nullptr, &err))
    {
        g_critical("LSRegisterCategory: %s", err.message);
        LSErrorFree(&err);
        return false;
    }
    if (!LSCategorySetData(handle_, "/", this, &err))
    {
        g_critical("LSCategorySetData: %s", err.message);
        LSErrorFree(&err);
        return false;
    }

    running_ = true;
    worker_  = std::thread(&CircleSearchService::workerLoop, this);
    return true;
}

std::string CircleSearchService::statusPayload()
{
    const TranslateConfig cfg  = loadTranslateConfig(configPath_);
    const VisionConfig visionCfg = loadVisionConfig(visionConfigPath_);
    json engines = json::array();
    for (const ImageSearchEngine &e : imageSearchEngines())
        engines.push_back(json{{"id", e.id}, {"name", e.name}, {"takesTerms", e.terms != nullptr}});
    json textEngines = json::array();
    for (const TextSearchEngine &e : textSearchEngines())
        textEngines.push_back(json{{"id", e.id}, {"name", e.name}, {"url", e.url}});
    json j{
        {"returnValue", true},
        {"ocrAvailable", ocr_.ready()},
        {"languages", ocr_.ready() ? ocr_.languages() : ""},
        {"translateConfigured", cfg.configured || browserTranslator_.available()},
        {"visionConfigured", visionCfg.configured},
        {"imageSearchEngines", engines},
        {"textSearchEngines", textEngines},
    };
    return j.dump();
}

bool CircleSearchService::cbGetStatus(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    bool subscribed = false;
    if (LSMessageIsSubscription(msg))
    {
        LSError err;
        LSErrorInit(&err);
        if (!LSSubscriptionProcess(sh, msg, &subscribed, &err))
        {
            g_warning("LSSubscriptionProcess: %s", err.message);
            LSErrorFree(&err);
        }
    }

    LSError err;
    LSErrorInit(&err);
    const std::string payload = self->statusPayload();
    if (!LSMessageReply(sh, msg, payload.c_str(), &err))
    {
        g_warning("getStatus reply: %s", err.message);
        LSErrorFree(&err);
    }
    return true;
}

bool CircleSearchService::fillImageJob(LSHandle *sh, LSMessage *msg, const json &j, JobKind kind,
                                      Job &job)
{
    job.kind = kind;
    job.roi  = parseRect(j);

    const std::string inlineImage = j.value("image", "");
    const std::string path        = j.value("path", "");
    if (!inlineImage.empty())
    {
        if (!b64::decode(inlineImage, job.imageBytes) || job.imageBytes.empty())
        {
            LSError err;
            LSErrorInit(&err);
            const std::string reply = errorReply("invalid base64 image");
            LSMessageReply(sh, msg, reply.c_str(), &err);
            LSErrorFree(&err);
            return false;
        }
    }
    else if (!path.empty())
    {
        job.imagePath   = path;
        job.deleteAfter = j.value("deleteAfter", false);
    }
    else
    {
        LSError err;
        LSErrorInit(&err);
        const std::string reply = errorReply("need 'image' (base64) or 'path'");
        LSMessageReply(sh, msg, reply.c_str(), &err);
        LSErrorFree(&err);
        return false;
    }
    return true;
}

// Parse a payload, reply "invalid JSON" and return false on failure.
namespace
{
bool parsePayload(LSHandle *sh, LSMessage *msg, json &out)
{
    const char *payload = LSMessageGetPayload(msg);
    try
    {
        out = payload ? json::parse(payload) : json::object();
    }
    catch (const std::exception &)
    {
        LSError err;
        LSErrorInit(&err);
        const std::string reply = errorReply("invalid JSON");
        LSMessageReply(sh, msg, reply.c_str(), &err);
        LSErrorFree(&err);
        return false;
    }
    return true;
}
} // namespace

bool CircleSearchService::cbRecognizeText(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    if (!fillImageJob(sh, msg, j, JobKind::Ocr, job))
        return true;
    job.languages = j.value("languages", "");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbVisualSearch(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    if (!fillImageJob(sh, msg, j, JobKind::VisualSearch, job))
        return true;

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbImageSearch(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    if (!fillImageJob(sh, msg, j, JobKind::ImageSearch, job))
        return true;
    job.engine = j.value("engine", "");
    job.text   = j.value("terms", "");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbKnownWords(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    job.kind   = JobKind::KnownWords;
    job.text   = j.value("text", "");
    job.target = j.value("language", "");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbDiscardFrame(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    job.kind      = JobKind::DiscardFrame;
    job.imagePath = j.value("path", "");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbTranslate(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    const char *payload = LSMessageGetPayload(msg);
    json j;
    try
    {
        j = payload ? json::parse(payload) : json::object();
    }
    catch (const std::exception &)
    {
        LSError err;
        LSErrorInit(&err);
        const std::string reply = errorReply("invalid JSON");
        LSMessageReply(sh, msg, reply.c_str(), &err);
        LSErrorFree(&err);
        return true;
    }

    const std::string text = j.value("text", "");
    if (text.empty())
    {
        LSError err;
        LSErrorInit(&err);
        const std::string reply = errorReply("'text' is required");
        LSMessageReply(sh, msg, reply.c_str(), &err);
        LSErrorFree(&err);
        return true;
    }

    Job job;
    job.kind   = JobKind::Translate;
    job.text   = text;
    job.source = j.value("source", "auto");
    job.target = j.value("target", "en");

    LSMessageRef(msg);
    job.msg = msg;
    if (self->browserTranslator_.available() && !loadTranslateConfig(self->configPath_).configured)
        self->browserTranslator_.translate(job.text, job.source, job.target,
                                           [self, msg](const TranslateResult &r)
                                           { self->replyOnMainLoop(msg, translateReply(r)); });
    else
        self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbTranslated(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    TranslateResult r;
    std::string id;
    try
    {
        id               = j.value("id", "");
        r.errorText      = j.value("errorText", "");
        r.translatedText = j.value("translatedText", "");
        r.detectedSource = j.value("detectedSource", "");
    }
    catch (const std::exception &)
    {
        r.errorText = "bad answer from the translator";
    }
    if (r.errorText.empty() && r.translatedText.empty())
        r.errorText = "There is no translation for that.";
    r.ok = r.errorText.empty();

    const bool known = self->browserTranslator_.answered(id, r);
    LSMessageRef(msg);
    self->replyOnMainLoop(msg, known ? "{\"returnValue\":true}" : errorReply("no such request"));
    return true;
}

void CircleSearchService::enqueue(Job &&job)
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(job));
    }
    cv_.notify_one();
}

void CircleSearchService::workerLoop()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return !running_ || !queue_.empty(); });
            if (!running_ && queue_.empty())
                return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }

        switch (job.kind)
        {
        case JobKind::Ocr:
            runOcr(job);
            break;
        case JobKind::Translate:
            runTranslate(job);
            break;
        case JobKind::VisualSearch:
            runVisualSearch(job);
            break;
        case JobKind::ImageSearch:
            runImageSearch(job);
            break;
        case JobKind::KnownWords:
            replyOnMainLoop(job.msg, json{{"returnValue", true},
                                          {"known", knownWords(job.text, job.target)}}.dump());
            break;
        case JobKind::DiscardFrame:
            runDiscard(job);
            break;
        }
    }
}

void CircleSearchService::runOcr(Job &job)
{
    if (!ocr_.ready())
    {
        replyOnMainLoop(job.msg, errorReply("OCR engine unavailable (traineddata missing)"));
        return;
    }
    if (!job.languages.empty() && job.languages != ocr_.languages())
    {
        replyOnMainLoop(job.msg,
                        errorReply("requested language set is not loaded; configure "
                                   "CIRCLESEARCH_LANGUAGES and restart"));
        return;
    }

    cv::Mat image;
    std::string loadErr;
    if (!loadJobImage(job, image, loadErr))
    {
        replyOnMainLoop(job.msg, errorReply(loadErr.c_str()));
        return;
    }

    const OcrResult r = ocr_.recognise(image, job.roi);
    if (!r.ok)
    {
        replyOnMainLoop(job.msg, errorReply(r.errorText.c_str()));
        return;
    }

    json words = json::array();
    for (const OcrWord &w : r.words)
    {
        json word{{"text", w.text},
                  {"confidence", w.confidence},
                  {"box", {{"x", w.x}, {"y", w.y}, {"w", w.w}, {"h", w.h}}}};
        if (w.angle != 0)
        {
            word["angle"]  = w.angle;
            word["turned"] = {{"x", w.turned.x}, {"y", w.turned.y}, {"w", w.turned.width}, {"h", w.turned.height}};
        }
        words.push_back(std::move(word));
    }

    const json reply{{"returnValue", true},
                     {"text", r.text},
                     {"language", r.language},
                     {"words", words}};
    replyOnMainLoop(job.msg, reply.dump());
}

void CircleSearchService::runTranslate(Job &job)
{
    const TranslateConfig cfg = loadTranslateConfig(configPath_);
    const TranslateResult r   = translateText(cfg, job.text, job.source, job.target);
    replyOnMainLoop(job.msg, translateReply(r));
}

bool CircleSearchService::loadJobImage(Job &job, cv::Mat &out, std::string &errorText)
{
    if (!job.imageBytes.empty())
        out = cv::imdecode(job.imageBytes, cv::IMREAD_COLOR);
    else if (!job.imagePath.empty())
    {
        out = cv::imread(job.imagePath, cv::IMREAD_COLOR);
        // A frozen screen may hold sensitive content; drop it as soon as it is
        // read, before the (slower) analysis even runs.
        if (job.deleteAfter && std::remove(job.imagePath.c_str()) != 0)
            g_warning("could not remove frame %s", job.imagePath.c_str());
    }

    if (out.empty())
    {
        errorText = "could not decode image";
        return false;
    }
    return true;
}

bool CircleSearchService::encodeRegion(Job &job, std::vector<uint8_t> &jpeg)
{
    cv::Mat image;
    std::string loadErr;
    if (!loadJobImage(job, image, loadErr))
    {
        replyOnMainLoop(job.msg, errorReply(loadErr.c_str()));
        return false;
    }

    // Crop the circled region (empty roi -> the whole frame), clamped to the image.
    cv::Rect area(0, 0, image.cols, image.rows);
    if (job.roi.width > 0 && job.roi.height > 0)
        area &= job.roi;
    if (area.width <= 0 || area.height <= 0)
    {
        replyOnMainLoop(job.msg, errorReply("region is outside the image"));
        return false;
    }
    const cv::Mat region = image(area);

    const std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, 85};
    if (!cv::imencode(".jpg", region, jpeg, params) || jpeg.empty())
    {
        replyOnMainLoop(job.msg, errorReply("could not encode region"));
        return false;
    }
    return true;
}

void CircleSearchService::runVisualSearch(Job &job)
{
    const VisionConfig cfg = loadVisionConfig(visionConfigPath_);
    if (!cfg.configured)
    {
        replyOnMainLoop(job.msg, errorReply("visual search backend not configured"));
        return;
    }

    std::vector<uint8_t> jpeg;
    if (!encodeRegion(job, jpeg))
        return;

    const VisionResult r = identifyImage(cfg, jpeg);
    if (!r.ok)
    {
        replyOnMainLoop(job.msg, errorReply(r.errorText.c_str()));
        return;
    }

    json entities = json::array();
    for (const std::string &e : r.entities)
        entities.push_back(e);
    json similar = json::array();
    for (const std::string &u : r.similarImages)
        similar.push_back(u);
    json pages = json::array();
    for (const VisionMatch &p : r.pages)
        pages.push_back(json{{"title", p.title}, {"url", p.url}});

    const json reply{{"returnValue", true},
                     {"label", r.label},
                     {"entities", entities},
                     {"similarImages", similar},
                     {"pages", pages}};
    replyOnMainLoop(job.msg, reply.dump());
}

void CircleSearchService::runImageSearch(Job &job)
{
    std::vector<uint8_t> jpeg;
    if (!encodeRegion(job, jpeg))
        return;

    const ImageSearchResult r = startImageSearch(job.engine, jpeg, job.text);
    if (!r.ok)
    {
        replyOnMainLoop(job.msg, errorReply(r.errorText.c_str()));
        return;
    }
    const std::string reply = json{{"returnValue", true}, {"url", r.url}}.dump();
    if (!r.isPage)
    {
        replyOnMainLoop(job.msg, reply);
        return;
    }

    // Time for the browser to start and read it, then it goes.
    GSource *timer = g_timeout_source_new_seconds(kPageSeconds);
    g_source_set_callback(
        timer,
        [](gpointer) -> gboolean {
            removeImageSearchPage();
            return G_SOURCE_REMOVE;
        },
        nullptr, nullptr);
    if (pageTimer_)
    {
        g_source_destroy(pageTimer_);
        g_source_unref(pageTimer_);
    }
    pageTimer_ = timer;
    g_source_attach(timer, context_);
    replyOnMainLoop(job.msg, reply);
}

void CircleSearchService::runDiscard(Job &job)
{
    // Best-effort cleanup of a frozen capture. Only unlink inside the shell's
    // screencapture directory, never an arbitrary path a caller might pass.
    const std::string &p = job.imagePath;
    const bool safe = !p.empty() && p.find("/screencaptures/") != std::string::npos &&
                      p.find("..") == std::string::npos && p.size() > 4 &&
                      (p.compare(p.size() - 4, 4, ".bmp") == 0 || p.compare(p.size() - 4, 4, ".png") == 0);
    if (safe && std::remove(p.c_str()) != 0)
        g_warning("discardFrame: could not remove %s", p.c_str());

    replyOnMainLoop(job.msg, json{{"returnValue", true}}.dump());
}

void CircleSearchService::replyOnMainLoop(LSMessage *msg, const std::string &payload)
{
    auto *r    = new ReplyJob{handle_, msg, payload};
    // Runs replyIdle on the bus main-loop thread; LSMessageReply and the unref
    // then both happen there, never on the worker.
    g_main_context_invoke_full(context_, G_PRIORITY_DEFAULT, replyIdle, r, nullptr);
}
