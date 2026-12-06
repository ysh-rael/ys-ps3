#include "hid/usb_device.h"

#include <cfgmgr32.h>
#include <objbase.h>
#include <setupapi.h>

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <memory>
#include <utility>

namespace ps3translator::hid
{
    namespace
    {
        constexpr ULONG kReadTimeoutMs = 100;  // permite checar o pedido de parada

        std::wstring GetProperty(HDEVINFO set, SP_DEVINFO_DATA& data, DWORD property)
        {
            wchar_t buffer[512]{};
            SetupDiGetDeviceRegistryPropertyW(set, &data, property, nullptr, reinterpret_cast<PBYTE>(buffer),
                                              sizeof(buffer) - sizeof(wchar_t), nullptr);
            return buffer;
        }

        unsigned long ParseHexAfter(const std::wstring& text, const wchar_t* tag)
        {
            const size_t pos = text.find(tag);
            return pos == std::wstring::npos ? 0 : wcstoul(text.c_str() + pos + wcslen(tag), nullptr, 16);
        }

        // Zadig/INF do WinUSB registram o GUID da interface em "DeviceInterfaceGUIDs".
        std::wstring FindInterfacePath(HDEVINFO set, SP_DEVINFO_DATA& data)
        {
            const HKEY key = SetupDiOpenDevRegKey(set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
            if (key == INVALID_HANDLE_VALUE)
            {
                return {};
            }

            wchar_t guids[1024]{};
            DWORD size = sizeof(guids) - sizeof(wchar_t);
            DWORD type = 0;
            const LONG status = RegQueryValueExW(key, L"DeviceInterfaceGUIDs", nullptr, &type,
                                                 reinterpret_cast<LPBYTE>(guids), &size);
            RegCloseKey(key);
            if (status != ERROR_SUCCESS || (type != REG_MULTI_SZ && type != REG_SZ))
            {
                return {};
            }

            for (const wchar_t* text = guids; *text != L'\0'; text += wcslen(text) + 1)
            {
                GUID guid{};
                if (CLSIDFromString(text, &guid) != S_OK)
                {
                    continue;
                }
                SP_DEVICE_INTERFACE_DATA interfaceData{ sizeof(SP_DEVICE_INTERFACE_DATA) };
                if (!SetupDiEnumDeviceInterfaces(set, &data, &guid, 0, &interfaceData))
                {
                    continue;
                }

                DWORD required = 0;
                SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, nullptr, 0, &required, nullptr);
                if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
                {
                    continue;
                }
                auto raw = std::make_unique<std::byte[]>(required);
                auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(raw.get());
                detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                if (SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, detail, required, nullptr, nullptr))
                {
                    return detail->DevicePath;
                }
            }
            return {};
        }

        bool EqualsNoCase(const std::wstring& a, const wchar_t* b)
        {
            return _wcsicmp(a.c_str(), b) == 0;
        }
    }

    std::vector<DeviceInfo> EnumerateUsbDevices()
    {
        const HDEVINFO set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
        if (set == INVALID_HANDLE_VALUE)
        {
            return {};
        }

        std::vector<DeviceInfo> devices;
        for (DWORD index = 0;; ++index)
        {
            SP_DEVINFO_DATA data{ sizeof(SP_DEVINFO_DATA) };
            if (!SetupDiEnumDeviceInfo(set, index, &data))
            {
                break;
            }

            wchar_t instanceId[MAX_DEVICE_ID_LEN]{};
            SetupDiGetDeviceInstanceIdW(set, &data, instanceId, MAX_DEVICE_ID_LEN, nullptr);
            const std::wstring id = instanceId;

            const std::wstring service = GetProperty(set, data, SPDRP_SERVICE);
            // Hubs e controladores não interessam.
            if (id.find(L"VID_") == std::wstring::npos || _wcsnicmp(service.c_str(), L"usbhub", 6) == 0)
            {
                continue;
            }

            DeviceInfo info{};
            info.transport = Transport::WinUsb;
            info.attributes.VendorID = static_cast<USHORT>(ParseHexAfter(id, L"VID_"));
            info.attributes.ProductID = static_cast<USHORT>(ParseHexAfter(id, L"PID_"));
            info.driver = service;
            info.location = GetProperty(set, data, SPDRP_LOCATION_INFORMATION);
            info.product = GetProperty(set, data, SPDRP_FRIENDLYNAME);
            if (info.product.empty())
            {
                info.product = GetProperty(set, data, SPDRP_DEVICEDESC);
            }
            if (info.product.empty())
            {
                info.product = L"Dispositivo USB";
            }
            // Interfaces de composto (MI_xx) ficam visíveis no nome para distinguir as do mesmo aparelho.
            const size_t mi = id.find(L"MI_");
            if (mi != std::wstring::npos)
            {
                info.product += L" [interface " + id.substr(mi + 3, 2) + L"]";
            }

            if (EqualsNoCase(service, L"WinUSB"))
            {
                info.path = FindInterfacePath(set, data);
                info.canOpen = !info.path.empty();
            }
            devices.push_back(std::move(info));
        }

        SetupDiDestroyDeviceInfoList(set);
        return devices;
    }

    bool UsbReader::Start(const DeviceInfo& device, ReportHandler onReport, ClosedHandler onClosed, std::wstring& error)
    {
        Stop();

        if (device.path.empty())
        {
            error = L"Este dispositivo não usa o driver WinUSB (driver atual: "
                + (device.driver.empty() ? std::wstring(L"nenhum") : device.driver)
                + L"). Instale o WinUSB nele com o Zadig e clique em Atualizar.";
            return false;
        }

        file_ = UniqueHandle(CreateFileW(device.path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file_.valid())
        {
            error = L"Não foi possível abrir o dispositivo USB: " + FormatWindowsError(GetLastError());
            return false;
        }
        if (!WinUsb_Initialize(file_.get(), &usb_))
        {
            error = L"WinUsb_Initialize falhou: " + FormatWindowsError(GetLastError());
            file_.reset();
            return false;
        }

        USB_INTERFACE_DESCRIPTOR descriptor{};
        if (!WinUsb_QueryInterfaceSettings(usb_, 0, &descriptor))
        {
            error = L"Não foi possível ler a interface USB: " + FormatWindowsError(GetLastError());
            Stop();
            return false;
        }

        // Prefere endpoint de interrupção; aceita bulk como alternativa.
        UCHAR pipeId = 0;
        USHORT packetSize = 0;
        for (UCHAR i = 0; i < descriptor.bNumEndpoints; ++i)
        {
            WINUSB_PIPE_INFORMATION pipe{};
            if (!WinUsb_QueryPipe(usb_, 0, i, &pipe) || !USB_ENDPOINT_DIRECTION_IN(pipe.PipeId))
            {
                continue;
            }
            if (pipe.PipeType == UsbdPipeTypeInterrupt || (pipe.PipeType == UsbdPipeTypeBulk && pipeId == 0))
            {
                pipeId = pipe.PipeId;
                packetSize = pipe.MaximumPacketSize;
                if (pipe.PipeType == UsbdPipeTypeInterrupt)
                {
                    break;
                }
            }
        }
        if (pipeId == 0)
        {
            error = L"A interface USB não tem endpoint de entrada (interrupt/bulk).";
            Stop();
            return false;
        }

        ULONG timeout = kReadTimeoutMs;
        WinUsb_SetPipePolicy(usb_, pipeId, PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout);

        if (device.enableDs3)
        {
            // SET_REPORT (Feature 0xF4): o DualShock 3 só envia dados depois disso.
            WINUSB_SETUP_PACKET setup{ 0x21, 0x09, 0x03F4, descriptor.bInterfaceNumber, 4 };
            UCHAR payload[4] = { 0x42, 0x0C, 0x00, 0x00 };
            ULONG sent = 0;
            WinUsb_ControlTransfer(usb_, setup, payload, sizeof(payload), &sent, nullptr);
        }

        stopRequested_ = false;
        thread_ = std::thread(&UsbReader::Run, this, std::move(onReport), std::move(onClosed), pipeId,
                              std::max<size_t>(packetSize, 64));
        return true;
    }

    void UsbReader::Stop()
    {
        if (thread_.joinable())
        {
            stopRequested_ = true;
            thread_.join();
        }
        if (usb_ != nullptr)
        {
            WinUsb_Free(usb_);
            usb_ = nullptr;
        }
        file_.reset();
    }

    void UsbReader::Run(ReportHandler onReport, ClosedHandler onClosed, UCHAR pipeId, size_t packetSize)
    {
        ReportBytes buffer(packetSize);
        while (!stopRequested_)
        {
            ULONG bytesRead = 0;
            if (!WinUsb_ReadPipe(usb_, pipeId, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(buffer.size()),
                                 &bytesRead, nullptr))
            {
                if (GetLastError() == ERROR_SEM_TIMEOUT)
                {
                    continue;
                }
                break;
            }
            if (bytesRead > 0 && onReport)
            {
                onReport(ReportBytes(buffer.begin(), buffer.begin() + bytesRead));
            }
        }

        if (!stopRequested_ && onClosed)
        {
            onClosed();
        }
    }
}
