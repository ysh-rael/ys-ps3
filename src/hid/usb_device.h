#pragma once

#include "core/report_bytes.h"
#include "hid/hid_device.h"

#include <windows.h>
#include <winusb.h>

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace ps3translator::hid
{
    // Lista os dispositivos USB presentes (modo avançado). Só os que usam o driver WinUSB
    // têm path preenchido (canOpen) e podem ser lidos; os demais aparecem para diagnóstico.
    [[nodiscard]] std::vector<DeviceInfo> EnumerateUsbDevices();

    // Lê pacotes brutos do endpoint IN (interrupt/bulk) de um dispositivo WinUSB em uma thread própria.
    class UsbReader
    {
    public:
        using ReportHandler = std::function<void(const ReportBytes&)>;
        using ClosedHandler = std::function<void()>;

        UsbReader() = default;
        ~UsbReader() { Stop(); }

        UsbReader(const UsbReader&) = delete;
        UsbReader& operator=(const UsbReader&) = delete;

        [[nodiscard]] bool Start(const DeviceInfo& device, ReportHandler onReport, ClosedHandler onClosed, std::wstring& error);
        void Stop();

    private:
        void Run(ReportHandler onReport, ClosedHandler onClosed, UCHAR pipeId, size_t packetSize);

        std::thread thread_;
        UniqueHandle file_;
        WINUSB_INTERFACE_HANDLE usb_ = nullptr;
        std::atomic<bool> stopRequested_{ false };
    };
}
