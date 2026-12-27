# Lighting Features integration

Active features in the current firmware (`lighting/lighting_runtime.h` + `lighting/lighting_web.h`):

- **AP Forced High Beam** — saved permission (not a saved running state). A valid BODY `0x249` outward PUSH while AP is fresh (DAS 3/4/5/6, max age 3000 ms) starts the run; a second PUSH stops it. No PUSH replay is available for a stalkless profile. Active runs compose BODY `0x3E9` `DAS_highLowBeamDecision = 2` (d1 bits3..4) and clear `DAS_ahlbOverride` (d3 bit0).
- **High-Beam Strobe Gesture (3 Pulls + Long Pull)** — 3 left-stalk pulls within 3 s, release, then one separate long pull (~0.8 s) arms the 70 ms high-beam strobe (`0x249`); one pull stops it; auto-stop after 30 s.
- **High-Beam Strobe (Immediate)** — manual session-only toggle of the 70 ms strobe.
- **Horn-to-High-Beam Flash** — reads the physical horn switch (`0x3C2` MUX0 bit 2) to distinguish real horn presses from walk-away/sentry honks: tap = 2 quick flashes, hold = continuous strobe until release (600 ms stale-input safety timeout).
- **Dynamic Brake Light** — Off / Light press / Hard press; uses CHASSIS `0x145` (DLC8) and `0x39D` (DLC5) pedal decoders, fresh gear D and speed > 8 km/h, raises only BODY `0x3E9` d2 bit6 and restores the original brake bit on release. Body templates expire after 1500 ms; stalk templates after 200 ms; both require valid checksums.
- **Rear Fog Pilot Mode** — `0x273` rear fog bit: Off / Gesture & 20× burst / 1 Hz pilot pulse / steady pilot.
- **Reverse Gear Rear Fog Assist** — gear R (`0x118`) automatically illuminates rear fog (`0x273`) while reversing.
- **Rear Fog Burst trigger** — one-shot 20-flash burst (`LIGHTING_REAR_FOG_FLASHES = 20`, 100 ms half-period).

AP Forced High Beam and the strobe/gesture functions require the stalk turn-signal variant (`TURN_SIGNAL_STALK`); horn/rear-fog/brake-light functions require BODY TX support. Unsupported requests return `409 stalk-required` / `body-tx-unsupported`.

All sends use the final TX barrier and physical BODY bus, respect administrative hold / passive USB mode / controller availability / recovery epochs / applicable non-Summon admission, never mutate a received buffer, and yield to TLSSC `0x331` anti-reboot priority. Settings are stored in the existing `features` namespace under key `lighting` and cleared by existing reset operations. The extra task runs every 5 ms; all three physical RX routes feed the observer.

## HTTP API

- `GET /api/lighting/stats` — settings, AP/run state, template readiness and TX counters.
- `POST /api/lighting/update` — accepts `apForcedHighBeam=0|1`, `dynamicBrakeMode=0|1|2`, `strobeGesture=0|1`, `strobeActive=0|1`, `hornFlash=0|1`, `pilotMode=0|1|2|3`, `reverseRearFog=0|1`, `rearFogBurst=1`.

## Source & verification

`SOURCE.json` records the reference file hashes and the list of active/excluded items. The reference comments mark the pedal mapping as requiring vehicle verification; local tests prove code behavior, not vehicle acceptance or physical lamp operation. Hardware behavior must be confirmed on a bench / closed course before road use.
