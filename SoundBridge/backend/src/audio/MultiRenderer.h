#pragma once
#include "RenderStream.h"

#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Owns one RenderStream per active output device and fans captured audio
// out to all of them simultaneously. Streams are keyed by device endpoint ID
// so volumes, delays, and reconnects can be addressed individually.
class MultiRenderer {
public:
    // Attempts to add one output device. On failure, logs a warning to stderr
    // and returns false — the failure is isolated; other devices continue.
    // deviceId — WASAPI endpoint ID (unique key)
    // name     — friendly display name (for logging)
    // gain     — initial volume multiplier [0.0, 1.0]
    // delayMs  — latency compensation silence pre-fill (0–2000ms)
    bool AddDevice(
        Microsoft::WRL::ComPtr<IMMDevice> device,
        const std::wstring&               deviceId,
        const std::wstring&               name,
        const WAVEFORMATEX*               format,
        float                             gain    = 1.0f,
        int                               delayMs = 0);

    // Attach an already-initialized RenderStream (e.g., prepared off-thread).
    // Replaces any existing stream for deviceId.
    void AddPreparedStream(
        const std::wstring&           deviceId,
        std::unique_ptr<RenderStream> stream);

    // Stop and remove the stream for deviceId. Returns true if it existed.
    bool RemoveDevice(const std::wstring& deviceId);

    // Returns true if an active (non-failed) stream exists for deviceId.
    bool HasDevice(const std::wstring& deviceId) const;

    // Remove all streams whose RenderLoop exited due to WASAPI error.
    // Returns the endpoint IDs of the removed streams.
    std::vector<std::wstring> PruneFailedStreams();

    // Fan audio out to every active stream.
    void PushAudio(const BYTE* data, size_t numBytes);

    // Live gain update on a keyed stream (no-op if device not found).
    void SetGain(const std::wstring& deviceId, float gain);

    size_t DeviceCount() const;

private:
    // vector of (endpointId, stream) pairs.
    // Linear search is fine for the 2–8 devices typical of this use case.
    mutable std::mutex m_streamsMutex;
    std::vector<std::pair<std::wstring, std::unique_ptr<RenderStream>>> m_streams;
};
