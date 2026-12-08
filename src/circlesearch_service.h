// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
//
// com.webos.service.circlesearch - the LS2 surface for the Circle Search
// feature. It does the on-device half (OCR of a circled region) and brokers the
// optional, user-configured network half (translation), so the shell overlay
// stays a thin UI and no network endpoint or key is ever baked into QML.
//
// Methods:
//   getStatus      -> what the service can do right now (OCR ready? languages?
//                     translate configured? vision configured?). Subscribable.
//   recognizeText  -> run OCR on a circled crop, return text + per-word boxes.
//   translate      -> translate text via the configured LibreTranslate backend.
//   visualSearch   -> identify a circled crop via the configured vision backend
//                     (best-guess label + matching images/pages).
//   discardFrame   -> delete a frozen capture the shell is done with (the shell
//                     keeps a frame alive across OCR + visualSearch, then drops
//                     it here on close instead of via recognizeText deleteAfter).
//
// OCR (Tesseract is not thread-safe) and the blocking HTTP translate call both
// run on one worker thread; replies are posted back on the bus main loop. The
// design mirrors com.webos.service.faceunlock (luneos-faced): a capability
// provider, not a policy owner.

#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <glib.h>
#include <luna-service2/lunaservice.h>
#include <nlohmann/json_fwd.hpp>

#include "ocr_engine.h"

class CircleSearchService
{
public:
    CircleSearchService(LSHandle *handle, std::string tessDir, std::string configPath);
    ~CircleSearchService();

    CircleSearchService(const CircleSearchService &)            = delete;
    CircleSearchService &operator=(const CircleSearchService &) = delete;

    bool start();

private:
    enum class JobKind
    {
        Ocr,
        Translate,
        VisualSearch,
        DiscardFrame
    };

    struct Job
    {
        JobKind kind;
        LSMessage *msg; // ref held until the reply is posted
        // OCR - decoded on the worker, not the bus thread. Exactly one of
        // imageBytes (inline, preferred) or imagePath is set.
        std::vector<uint8_t> imageBytes;
        std::string imagePath;
        bool deleteAfter = false; // unlink imagePath once read (frozen frames)
        cv::Rect roi;
        std::string languages;
        // Translate
        std::string text;
        std::string source;
        std::string target;
    };

    // LS2 entry points
    static bool cbGetStatus(LSHandle *sh, LSMessage *msg, void *ctx);
    static bool cbRecognizeText(LSHandle *sh, LSMessage *msg, void *ctx);
    static bool cbTranslate(LSHandle *sh, LSMessage *msg, void *ctx);
    static bool cbVisualSearch(LSHandle *sh, LSMessage *msg, void *ctx);
    static bool cbDiscardFrame(LSHandle *sh, LSMessage *msg, void *ctx);

    // Shared by recognizeText and visualSearch: build a Job that takes either an
    // inline base64 image or a file path, with the common validation/error replies.
    // Returns false (and replies) when neither was given; on success sets kind.
    static bool fillImageJob(LSHandle *sh, LSMessage *msg, const nlohmann::json &j, JobKind kind,
                             Job &job);

    std::string statusPayload();

    // Worker side
    void workerLoop();
    void enqueue(Job &&job);
    void runOcr(Job &job);
    void runTranslate(Job &job);
    void runVisualSearch(Job &job);
    void runDiscard(Job &job);
    // Decode job.imageBytes / read job.imagePath (honouring deleteAfter) into out.
    bool loadJobImage(Job &job, cv::Mat &out, std::string &errorText);
    // Reply to a held call message on the main loop, then release it.
    void replyOnMainLoop(LSMessage *msg, const std::string &payload);

    LSHandle *handle_;
    std::string tessDir_;
    std::string configPath_;       // translate.json
    std::string visionConfigPath_; // vision.json, beside configPath_

    OcrEngine ocr_;

    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    bool running_ = false;

    GMainContext *context_;
};
