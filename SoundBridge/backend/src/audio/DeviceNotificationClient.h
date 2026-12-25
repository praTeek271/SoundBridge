#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mmdeviceapi.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

enum class DeviceEventType {
    Available,
    Lost
};

struct DeviceEvent {
    DeviceEventType type;
    std::wstring    deviceId;
};

// Lightweight IMMNotificationClient implementation.
// COM callbacks run on Windows RPC threads and must never block or perform
// WASAPI initialization; they only enqueue events for RoutingLoop to consume.
class DeviceNotificationClient final : public IMMNotificationClient {
public:
    DeviceNotificationClient() = default;
    ~DeviceNotificationClient() = default;

    DeviceNotificationClient(const DeviceNotificationClient&)            = delete;
    DeviceNotificationClient& operator=(const DeviceNotificationClient&) = delete;

    // Drain all queued notifications since the last call.
    std::vector<DeviceEvent> DrainEvents();

    // ---- IUnknown ----------------------------------------------------------
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override;

    // ---- IMMNotificationClient ---------------------------------------------
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override;
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR pwstrDeviceId) override;
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR pwstrDeviceId) override;
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId) override;
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override;

private:
    void Enqueue(DeviceEventType type, LPCWSTR pwstrDeviceId);

    std::atomic<ULONG>       m_refCount{1};
    std::mutex               m_mutex;
    std::vector<DeviceEvent> m_events;
};
