// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>

#include "circlesearch_service.h"

#include "base64.h"
#include "code_reader.h"
#include "image_search.h"
#include "known_words.h"
#include "payload.h"
#include "text_search.h"
#include "translate_client.h"
#include "vision_client.h"

#include <chrono>
#include <cstdio>

#include <malloc.h>

#include <glib.h>

#include <nlohmann/json.hpp>
#include <opencv2/imgcodecs.hpp>

using json = nlohmann::json;

namespace
{
// How long the image search page is left for the browser to read
constexpr guint kPageSeconds = 60;
// How long after the last request the reading engines that are only needed
// while reading, and the spelling dictionaries, are kept: someone who circles
// one thing often circles another
constexpr int kIdleSeconds = 60;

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
    return cv::Rect(payload::number(r, "x"), payload::number(r, "y"), payload::number(r, "w"),
                    payload::number(r, "h"));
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
        {"readCodes", &CircleSearchService::cbReadCodes, LUNA_METHOD_FLAGS_NONE},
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

    const std::string inlineImage = payload::text(j, "image");
    const std::string path        = payload::text(j, "path");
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
        job.deleteAfter = payload::flag(j, "deleteAfter");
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

// Parse a payload, reply and return false if it is not a JSON object.
namespace
{
bool parsePayload(LSHandle *sh, LSMessage *msg, json &out)
{
    if (payload::parse(LSMessageGetPayload(msg), out))
        return true;

    LSError err;
    LSErrorInit(&err);
    const std::string reply = errorReply(out.is_discarded() ? "invalid JSON" : "the payload must be a JSON object");
    LSMessageReply(sh, msg, reply.c_str(), &err);
    LSErrorFree(&err);
    return false;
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
    job.languages = payload::text(j, "languages");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbReadCodes(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    Job job;
    if (!fillImageJob(sh, msg, j, JobKind::Codes, job))
        return true;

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
    job.engine = payload::text(j, "engine");
    job.text   = payload::text(j, "terms");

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
    job.text   = payload::text(j, "text");
    job.target = payload::text(j, "language");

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
    job.imagePath = payload::text(j, "path");

    LSMessageRef(msg);
    job.msg = msg;
    self->enqueue(std::move(job));
    return true;
}

bool CircleSearchService::cbTranslate(LSHandle *sh, LSMessage *msg, void *ctx)
{
    auto *self = static_cast<CircleSearchService *>(ctx);

    json j;
    if (!parsePayload(sh, msg, j))
        return true;

    const std::string text = payload::text(j, "text");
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
    job.source = payload::text(j, "source", "auto");
    job.target = payload::text(j, "target", "en");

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
    const std::string id = payload::text(j, "id");
    r.errorText          = payload::text(j, "errorText");
    r.translatedText     = payload::text(j, "translatedText");
    r.detectedSource     = payload::text(j, "detectedSource");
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
            const auto wanted = [this] { return !running_ || !queue_.empty(); };
            // Only while there is something to let go of: no waking up for
            // nothing otherwise.
            if (!ocr_.warm() && !dictionariesOpen())
                cv_.wait(lock, wanted);
            else if (!cv_.wait_for(lock, std::chrono::seconds(kIdleSeconds), wanted))
            {
                lock.unlock();
                closeDictionaries();
                ocr_.trim();
                malloc_trim(0); // or the allocator keeps most of it
                continue;
            }
            if (!running_ && queue_.empty())
                return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }

        // Nothing catches on this thread but this: OpenCV, Tesseract and JSON
        // all throw, and an exception that gets out ends the service. The
        // caller is told, once.
        try
        {
            run(job);
        }
        catch (const std::exception &e)
        {
            g_warning("request failed: %s", e.what());
            if (job.msg)
                answer(job, errorReply("the request could not be handled"));
        }
        catch (...)
        {
            g_warning("request failed");
            if (job.msg)
                answer(job, errorReply("the request could not be handled"));
        }
    }
}

void CircleSearchService::run(Job &job)
{
    switch (job.kind)
    {
    case JobKind::Ocr:
        runOcr(job);
        break;
    case JobKind::Codes:
        runCodes(job);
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
        answer(job, json{{"returnValue", true}, {"known", knownWords(job.text, job.target)}}.dump());
        break;
    case JobKind::DiscardFrame:
        runDiscard(job);
        break;
    }
}

void CircleSearchService::runOcr(Job &job)
{
    if (!ocr_.ready())
    {
        answer(job, errorReply("OCR engine unavailable (traineddata missing)"));
        return;
    }
    if (!job.languages.empty() && job.languages != ocr_.languages())
    {
        answer(job,
                        errorReply("requested language set is not loaded; configure "
                                   "CIRCLESEARCH_LANGUAGES and restart"));
        return;
    }

    cv::Mat image;
    std::string loadErr;
    if (!loadJobImage(job, image, loadErr))
    {
        answer(job, errorReply(loadErr.c_str()));
        return;
    }

    const OcrResult r = ocr_.recognise(image, job.roi);
    if (!r.ok)
    {
        answer(job, errorReply(r.errorText.c_str()));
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
    // Tesseract's text is not always UTF-8, which dump() would throw at
    answer(job, reply.dump(-1, ' ', false, json::error_handler_t::replace));
}

void CircleSearchService::runCodes(Job &job)
{
    cv::Mat image;
    std::string loadErr;
    if (!loadJobImage(job, image, loadErr))
    {
        answer(job, errorReply(loadErr.c_str()));
        return;
    }

    json codes = json::array();
    for (const FoundCode &c : readCodes(image, job.roi))
        codes.push_back(json{{"text", c.text},
                             {"box", {{"x", c.box.x}, {"y", c.box.y}, {"w", c.box.width}, {"h", c.box.height}}}});

    // A code can hold anything, which dump() would throw at
    answer(job, json{{"returnValue", true}, {"codes", codes}}.dump(-1, ' ', false, json::error_handler_t::replace));
}

void CircleSearchService::runTranslate(Job &job)
{
    const TranslateConfig cfg = loadTranslateConfig(configPath_);
    const TranslateResult r   = translateText(cfg, job.text, job.source, job.target);
    answer(job, translateReply(r));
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
        answer(job, errorReply(loadErr.c_str()));
        return false;
    }

    // Crop the circled region (empty roi -> the whole frame), clamped to the image.
    cv::Rect area(0, 0, image.cols, image.rows);
    if (job.roi.width > 0 && job.roi.height > 0)
        area &= job.roi;
    if (area.width <= 0 || area.height <= 0)
    {
        answer(job, errorReply("region is outside the image"));
        return false;
    }
    const cv::Mat region = image(area);

    const std::vector<int> params{cv::IMWRITE_JPEG_QUALITY, 85};
    if (!cv::imencode(".jpg", region, jpeg, params) || jpeg.empty())
    {
        answer(job, errorReply("could not encode region"));
        return false;
    }
    return true;
}

void CircleSearchService::runVisualSearch(Job &job)
{
    const VisionConfig cfg = loadVisionConfig(visionConfigPath_);
    if (!cfg.configured)
    {
        answer(job, errorReply("visual search backend not configured"));
        return;
    }

    std::vector<uint8_t> jpeg;
    if (!encodeRegion(job, jpeg))
        return;

    const VisionResult r = identifyImage(cfg, jpeg);
    if (!r.ok)
    {
        answer(job, errorReply(r.errorText.c_str()));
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
    answer(job, reply.dump());
}

void CircleSearchService::runImageSearch(Job &job)
{
    std::vector<uint8_t> jpeg;
    if (!encodeRegion(job, jpeg))
        return;

    const ImageSearchResult r = startImageSearch(job.engine, jpeg, job.text);
    if (!r.ok)
    {
        answer(job, errorReply(r.errorText.c_str()));
        return;
    }
    const std::string reply = json{{"returnValue", true}, {"url", r.url}}.dump();
    if (!r.isPage)
    {
        answer(job, reply);
        return;
    }

    // Time for the browser to start and read it, then it goes.
    // Only this page: by then the next search may have written its own.
    GSource *timer = g_timeout_source_new_seconds(kPageSeconds);
    g_source_set_callback(
        timer,
        [](gpointer page) -> gboolean {
            removeImageSearchPage(GPOINTER_TO_UINT(page));
            return G_SOURCE_REMOVE;
        },
        GUINT_TO_POINTER(r.page), nullptr);
    if (pageTimer_)
    {
        g_source_destroy(pageTimer_);
        g_source_unref(pageTimer_);
    }
    pageTimer_ = timer;
    g_source_attach(timer, context_);
    answer(job, reply);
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

    answer(job, json{{"returnValue", true}}.dump());
}

void CircleSearchService::answer(Job &job, const std::string &payload)
{
    replyOnMainLoop(job.msg, payload);
    job.msg = nullptr;
}

void CircleSearchService::replyOnMainLoop(LSMessage *msg, const std::string &payload)
{
    auto *r    = new ReplyJob{handle_, msg, payload};
    // Runs replyIdle on the bus main-loop thread; LSMessageReply and the unref
    // then both happen there, never on the worker.
    g_main_context_invoke_full(context_, G_PRIORITY_DEFAULT, replyIdle, r, nullptr);
}
