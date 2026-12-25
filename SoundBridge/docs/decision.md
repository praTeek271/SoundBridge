# SoundBridge v1.6.0 — Architecture & Implementation Decisions

This document records key technical decisions made during `v1.6.0` development (see [new update.md](new%20update.md) for the release scope).

---

## 1. General & Release Decisions
- **Target version:** `v1.6.0` (upgrading from `v1.5.0` via the existing WiX `UpgradeCode` `{A870E76B-B5F2-4312-B2A7-12600BDD8DD6}` and `MajorUpgrade`).
- **Phased rollout of Auto-Reconnect:** Implement and verify **safe stream removal** (Phase 1) before adding `IMMNotificationClient` and off-thread reconnection (Phase 2), so stream lifecycle bugs are isolated from device-notification bugs.

---

## 2. Auto-Reconnect Decisions
- **Key streams by endpoint ID, not display name:** `MultiRenderer` previously keyed `m_streams` by friendly `name`. All stream lookup, removal, volume updates, and reconnection now use the Windows WASAPI endpoint ID (`deviceId`), which is unique and stable across identical devices.
- **Thread-safe `MultiRenderer`:** Protect `m_streams` with a `std::mutex` so `PushAudio`, `AddDevice` / `AddPreparedStream`, `RemoveDevice`, `SetGain`, `HasDevice`, and `PruneFailedStreams` are safe under concurrent access.
- **Detect and prune dead streams first:** `RenderStream::RenderLoop()` sets `m_failed = true` and `m_running = false` whenever WASAPI calls (`GetCurrentPadding`, `GetBuffer`, `ReleaseBuffer`) fail (e.g., `AUDCLNT_E_DEVICE_INVALIDATED` or format change). `RoutingLoop` calls `PruneFailedStreams()` at the top of every iteration *before* processing device notifications, preventing a returning device from being skipped because a stale stream is still registered.
- **Off-thread stream preparation (no WASAPI init in `RoutingLoop`):** Slow devices (especially Bluetooth) can block `IMMDevice::Activate` / `IAudioClient::Initialize` for hundreds of milliseconds or seconds. Preparing new `RenderStream`s in `RoutingLoop` would stutter all other active outputs. Reconnect attempts will prepare `RenderStream` on a separate thread and hand the ready stream to `MultiRenderer`.
- **Retry on any failed stream (not only `DeviceAvailable`):** Windows format changes can invalidate a stream without an unplug/replug notification. Any pruned stream whose `deviceId` is still in the active template will be queued for retry.
- **Cancel pending retries on `DeviceLost`:** If `IMMNotificationClient` reports `DeviceLost` for an endpoint, remove it from both `MultiRenderer` and `pendingReconnects`.
- **Bitmask state checks in `IMMNotificationClient`:** `OnDeviceStateChanged` must test `dwNewState & (DEVICE_STATE_UNPLUGGED | DEVICE_STATE_NOTPRESENT | DEVICE_STATE_DISABLED)` rather than `==`.
- **Ignore `OnDefaultDeviceChanged`:** Changing the Windows default playback device must not trigger stream creation or duplication.
- **Stay alive when all outputs disconnect mid-playback:** `RoutingLoop` continues running with 0 active streams so any returning output can reconnect; only loss of the *source* device stops routing with an error.

---

## 3. Update Alert Decisions (Planned)
- **Offline-first preserved:** Update checks are optional (toggleable in `AppSettings`), throttled to at most once every 24 hours, non-blocking, and fail silently when offline.
- **Source of truth:** GitHub Releases (`prateek271/SoundBridge`), opening the release page in the user's browser on Download.
