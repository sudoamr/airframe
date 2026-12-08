# Mocks

Everything here stands in for something Chrome gets from hardware, the OS,
an Apple/Google account, or a service Airframe can't use. Each mock:

- does the real job (a page can use it end to end; nothing answers "yes"
  and then fails),
- behaves like the Chrome part it replaces, as far as a page can see,
- says at the top of its file what it replaces and when to drop it.

Other substitutions that live outside this folder are listed too, so this is
the one list to check.

| Mock | Replaces (in Chrome) | Why | What pages see | Drop it when |
|---|---|---|---|---|
| `platform_authenticator.*` — software platform authenticator (Chromium's `VirtualCtap2Device`), passkeys stored in the profile | Chrome's Touch ID authenticator (`device/fido/mac`, ChromeWebAuthenticationDelegate) | Touch ID needs the app signed with a keychain group (Apple developer profile) and a Mac with Touch ID; servers have neither | `isUserVerifyingPlatformAuthenticatorAvailable()` true; passkeys can be created and used; the "Touch ID" moment is a tab dialog (`passkey`) a person answers | the build is signed for a team (`airside_mac_team_id`, `script/sign`) — then Chrome's real authenticator is used automatically |
| `ai_models.*` — Chrome's AI APIs with no model downloaded yet | Chrome's AIManager (Gemini Nano), on-device translation (TranslateKit), the language detection model, on-device speech recognition (SODA), all from Google's component updater | the models are gigabytes from Google; most users never download them | LanguageModel, Summarizer, Translator, LanguageDetector, `SpeechRecognition` with `processLocally` answer as in Chrome before the download (Chrome's language checks, "downloadable"; "downloading" once a page started it); `create()` after a gesture waits on a download at 0% | Airframe ships the models |
| `media_router.*` — a Media Router that finds no Cast devices, under Chrome's own Presentation API delegate | Chrome's Media Router (Cast/DIAL discovery, Cast sessions, the Cast dialog) | Cast needs local-network discovery and Google's Cast stack; a server has no TV nearby | the Presentation API as in a Chrome on a network without Cast devices: availability false, "Route not found", `start()` opens the Cast dialog (`cast` dialog) that fails with "No screens found." when closed | Airframe does Cast discovery |
| `../google_voices_mac.*` — Chrome's Google voices spoken by macOS voices | Google's network speech service (the "Google …" voices of Chrome's speech component extension) | the service needs Google's private API key | the same 19 voices, same names and order; speech events; the sound is macOS's | never (by design) |
| `../widevine.*` — Widevine CDM copied from another Chromium browser | Widevine from Google's component updater | no component updater yet | Widevine works | the component updater is wired (#25) |

## Notes per mock

### platform_authenticator

- Credential private keys are kept in `<profile>/Airframe Passkeys.json`
  (PKCS#8, base64), like a keychain only this profile reads. Temporary
  profiles keep them in memory. Treat the file as a secret.
- The AAGUID is zero ("none" attestation); Chrome's Touch ID authenticator
  sends its own AAGUID. Only the website's server can see this.
- Backup eligibility is off, as with Touch ID passkeys (not synced).

### ai_models

- Measured in Chrome 158 on this Mac (fresh profile): LanguageModel,
  Summarizer and Translator "downloadable"; unsupported languages
  "unavailable"; `create()` without a gesture throws NotAllowedError (Blink's
  check). LanguageDetector is "available" in a Chrome that has been running a
  while (it downloads that small model by itself) and "downloadable" in its
  first minute; the mock stays at "downloadable".
- In a Chrome that was just started, LanguageModel/Summarizer answer only
  after ~20 s (component registration). The server is long-running, so the
  mock answers at once, like a Chrome that has been open a while.
