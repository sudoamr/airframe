# Mocks

Everything here stands in for something Chrome gets from hardware, the OS,
an Apple/Google account, or a service tewaza can't use. Each mock:

- does the real job (a page can use it end to end; nothing answers "yes"
  and then fails),
- behaves like the Chrome part it replaces, as far as a page can see,
- says at the top of its file what it replaces and when to drop it.

Other substitutions that live outside this folder are listed too, so this is
the one list to check.

| Mock | Replaces (in Chrome) | Why | What pages see | Drop it when |
|---|---|---|---|---|
| `platform_authenticator.*` — software platform authenticator (Chromium's `VirtualCtap2Device`), passkeys stored in the profile | Chrome's Touch ID authenticator (`device/fido/mac`, ChromeWebAuthenticationDelegate) | Touch ID needs the app signed with a keychain group (Apple developer profile) and a Mac with Touch ID; servers have neither | `isUserVerifyingPlatformAuthenticatorAvailable()` true; passkeys can be created and used; the "Touch ID" moment is a tab dialog (`passkey`) a person answers | the build is signed for a team (`tewaza_mac_team_id`, `script/sign`) — then Chrome's real authenticator is used automatically |
| `../google_voices_mac.*` — Chrome's Google voices spoken by macOS voices | Google's network speech service (the "Google …" voices of Chrome's speech component extension) | the service needs Google's private API key | the same 19 voices, same names and order; speech events; the sound is macOS's | never (by design) |
| `../widevine.*` — Widevine CDM copied from another Chromium browser | Widevine from Google's component updater | no component updater yet | Widevine works | the component updater is wired (#25) |

## Notes per mock

### platform_authenticator

- Credential private keys are kept in `<profile>/Tewaza Passkeys.json`
  (PKCS#8, base64), like a keychain only this profile reads. Temporary
  profiles keep them in memory. Treat the file as a secret.
- The AAGUID is zero ("none" attestation); Chrome's Touch ID authenticator
  sends its own AAGUID. Only the website's server can see this.
- Backup eligibility is off, as with Touch ID passkeys (not synced).
