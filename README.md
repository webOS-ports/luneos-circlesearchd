# luneos-circlesearchd

On-device backend for LuneOS Circle Search: OCR of a circled screen region
(Tesseract + OpenCV pre-processing) and brokered translation via a
user-configured LibreTranslate endpoint, on the `com.webos.service.circlesearch`
LS2 bus. A capability provider, not a policy owner — mirrors
`com.webos.service.faceunlock` (luneos-faced).

Methods: `getStatus`, `recognizeText`, `translate`. See the project spec in the
`circlesearch/` workspace.
