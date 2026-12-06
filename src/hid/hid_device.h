#pragma once

#include "hid/unique_handle.h"

#include <hidsdi.h>
#include <hidpi.h>

#include <string>
#include <vector>

namespace ps3translator::hid
{
    enum class Transport
    {
        Hid,
        WinUsb  // modo avançado: leitura USB bruta via WinUSB
    };

    // Informações de uma interface HID (ou dispositivo USB, no modo avançado) encontrada no sistema.
    struct DeviceInfo
    {
        Transport transport = Transport::Hid;
        std::wstring location;  // porta física, ex.: "Port_#0003.Hub_#0001" (só USB)
        std::wstring driver;    // serviço/driver associado (só USB)
        bool enableDs3 = false; // envia o comando de ativação do DualShock 3 ao abrir (só USB)
        std::wstring path;
        HIDD_ATTRIBUTES attributes{ sizeof(HIDD_ATTRIBUTES) };
        HIDP_CAPS caps{};
        std::wstring manufacturer;
        std::wstring product;
        bool canOpen = false;
    };

    // Converte um código de erro do Windows em texto legível.
    [[nodiscard]] std::wstring FormatWindowsError(DWORD error);

    // Abre um dispositivo HID (leitura/escrita, com fallback para somente leitura).
    [[nodiscard]] UniqueHandle OpenHidDevice(const std::wstring& path, DWORD flags = 0);

    // Lista todas as interfaces HID presentes.
    [[nodiscard]] std::vector<DeviceInfo> EnumerateHidDevices();

    // True para joysticks/gamepads (Usage Page 0x01, Usage 0x04/0x05).
    [[nodiscard]] bool IsGameController(const DeviceInfo& device);

    // Nome amigável para exibir em listas, ex.: "Controle (054C:0268)".
    [[nodiscard]] std::wstring DisplayName(const DeviceInfo& device);
}
