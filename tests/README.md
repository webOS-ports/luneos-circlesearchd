# luneos-circlesearchd tests

Unit tests for the parts of the service that need no bus. They are built with
the service, for the device, and run there: that is where Tesseract, its
reading model, OpenCV and hunspell are.

| File | What it holds to |
| --- | --- |
| `unit/test_payload.cpp` | Reading what a caller sent never throws, whatever was sent. |
| `unit/test_ocr_engine.cpp` | Level and turned text is read line by line; a region of any shape is read without throwing; the two extra engines come and go. |
| `unit/test_code_reader.cpp` | QR codes are found on a screen and in a region, small and light on dark ones too; text is none. |
| `unit/test_known_words.cpp` | `knownWords` against dictionaries written for the test, one of them in Latin-1. |
| `unit/test_image_search.cpp` | The page that uploads a picture: what is in it, that search words cannot break out of it, and that one search's timer leaves the next search's page alone. |

## Building

Off by default, so that an image build needs no googletest:

    cmake -DBUILD_TESTING=ON ...
    ninja luneos-circlesearchd-tests

With bitbake, add `googletest` to `DEPENDS` and `-DBUILD_TESTING=ON` to
`EXTRA_OECMAKE` for the time being.

## Running

Copy `luneos-circlesearchd-tests` to the device and run it; `--gtest_filter`
picks tests. The tests that read need Tesseract's English model in
`/usr/share/tessdata`, or where `TESSDATA_PREFIX` says, and are skipped
without it. `test_image_search` writes `/tmp/circlesearch-image.html`, as the
service does: do not run it while a picture search is under way.

All of it takes about half a minute on a phone.

## What is not tested here

The bus callbacks themselves, the worker thread that catches what a request
throws, the translator web app, and anything that goes to the network
(`translate`, `visualSearch`, the Yandex upload). Those take a running
service: see the pull request that added these tests for how they were tried
by hand.
