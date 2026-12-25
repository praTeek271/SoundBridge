#include "DeviceNotificationClient.h"

std::vector<DeviceEvent> DeviceNotificationClient::DrainEvents() {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<DeviceEvent> out;
    out.swap(m_events);
    return out;
}

void DeviceNotificationClient::Enqueue(DeviceEventType type, LPCWSTR pwstrDeviceId) {
    if (!pwstrDeviceId || pwstrDeviceId[0] == L'\0') return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_events.push_back(DeviceEvent{ type, pwstrDeviceId });
}

ULONG STDMETHODCALLTYPE DeviceNotificationClient::AddRef() {
    return m_refCount.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG STDMETHODCALLTYPE DeviceNotificationClient::Release() {
    ULONG ref = m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (ref == 0) {
        delete this;
    }
    return ref;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
        *ppvObject = static_cast<IMMNotificationClient*>(this);
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::OnDeviceStateChanged(
    LPCWSTR pwstrDeviceId,
    DWORD   dwNewState)
{
    if (dwNewState & DEVICE_STATE_ACTIVE) {
        Enqueue(DeviceEventType::Available, pwstrDeviceId);
    } else if (dwNewState & (DEVICE_STATE_UNPLUGGED | DEVICE_STATE_NOTPRESENT | DEVICE_STATE_DISABLED)) {
        Enqueue(DeviceEventType::Lost, pwstrDeviceId);
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::OnDeviceAdded(LPCWSTR pwstrDeviceId) {
    Enqueue(DeviceEventType::Available, pwstrDeviceId);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::OnDeviceRemoved(LPCWSTR pwstrDeviceId) {
    Enqueue(DeviceEventType::Lost, pwstrDeviceId);
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::OnDefaultDeviceChanged(
    EDataFlow /*flow*/,
    ERole     /*role*/,
    LPCWSTR   /*pwstrDefaultDeviceId*/)
{
    // Intentionally ignored so Windows default-device changes never trigger duplicate playback.
    return S_OK;
}

HRESULT STDMETHODCALLTYPE DeviceNotificationClient::OnPropertyValueChanged(
    LPCWSTR           /*pwstrDeviceId*/,
    const PROPERTYKEY /*key*/)
{
    return S_OK;
}
