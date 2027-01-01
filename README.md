luneos-circlesearchd
====================

Summary
-------
LuneOS Circle Search service: on-device OCR and brokered translation

Description
-----------
On-device backend for LuneOS Circle Search: OCR of a circled screen region
(Tesseract + OpenCV pre-processing) and brokered translation via a
user-configured backend — LibreTranslate or Google Cloud Translation v2 — on
the `com.webos.service.circlesearch` LS2 bus. A capability provider, not a
policy owner — mirrors `com.webos.service.faceunlock` (luneos-faced).

Translation backend config lives in `/etc/circlesearch/translate.json`:
`{"url": "...", "apiKey": "...", "provider": "google"|"libretranslate"}`.
`provider` is optional and inferred from the URL when omitted (a
`googleapis.com` host means Google). Google needs `apiKey` and the v2 endpoint
`https://translation.googleapis.com/language/translate/v2`; LibreTranslate's
`apiKey` is optional.

Without that file, `translate` goes through the hidden web app in
`translate-app/` (`org.webosports.circlesearch.translate`), which asks the
endpoint Google Translate's own web clients use and hands the answer back with
`translated`. That needs no key, but Google does not document it and may change
it. It is an app because Google turned the same request down (429) when curl
made it on the device. Without the app and the file, translation stays off.

`imageSearch` cuts the selected part out of the frame and returns the address of
a results page. For Google Lens, Bing and SauceNAO that is a local page which
makes the browser upload the picture; Yandex is sent it by the service and gives
it a public address. `getStatus` lists the engines, for pictures and for text.

`readCodes` finds the QR codes in a capture, or in a part of it, and returns
what is in them and where they are. ZBar reads them on the device.

Methods: `getStatus`, `recognizeText`, `readCodes`, `translate`, `translated`, `imageSearch`,
`knownWords` (whether a text is made of words of one language),
`visualSearch`, `discardFrame`. See the project spec in the
`circlesearch/` workspace.

Reading takes three Tesseract engines. One is open from the start; the other
two are opened by the first `recognizeText` that needs them and closed again,
with the spelling dictionaries `knownWords` opened, a minute after the last
request.

A payload that is not a JSON object is refused, and a field of the wrong type
counts as not given. A request that fails inside is answered with an error and
logged; it does not end the service.

Unit tests are in `tests/`, built with `-DBUILD_TESTING=ON` and run on a
device: see `tests/README.md`.

Copyright and License Information
---------------------------------
Licensed under GPL-2.0-only.
