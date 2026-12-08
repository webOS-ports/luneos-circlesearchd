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
`apiKey` is optional. Absent file means translation stays off.

Methods: `getStatus`, `recognizeText`, `translate`. See the project spec in the
`circlesearch/` workspace.

Copyright and License Information
---------------------------------
Licensed under GPL-2.0-only.
