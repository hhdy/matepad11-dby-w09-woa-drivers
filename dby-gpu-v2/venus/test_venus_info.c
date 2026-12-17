#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include "../ref/Adreno740-D3D11-DXVK/win_iris_ioctl.h"

int main(void)
{
    HANDLE h = CreateFileW(L"\\\\.\\QcomIris",
                           GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("CreateFileW(\\\\.\\QcomIris) failed: err=%lu\n", GetLastError());
        return 1;
    }

    WIN_IRIS_INFO info;
    DWORD bytes = 0;
    ZeroMemory(&info, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_IRIS_GET_INFO, NULL, 0, &info, sizeof(info), &bytes, NULL)) {
        printf("DeviceIoControl(GET_INFO) failed: err=%lu\n", GetLastError());
        CloseHandle(h);
        return 1;
    }

    printf("QcomIris GET_INFO (%lu bytes):\n", bytes);
    printf("  abi_version  = 0x%08X\n", info.abi_version);
    printf("  core_state   = 0x%08X\n", info.core_state);
    printf("  codec_mask   = 0x%08X\n", info.codec_mask);
    printf("  smmu_bank    = %u\n", info.smmu_bank);
    printf("  smmu_asid    = %u\n", info.smmu_asid);
    printf("  output_bits  = 0x%08X\n", info.output_bits);
    printf("  irq_count    = %u\n", info.irq_count);
    printf("  last_error   = 0x%08X\n", info.last_error);
    printf("  fw_load_rc   = %d\n", info.fw_load_rc);
    printf("  videocc_fail = 0x%08X\n", info.videocc_fail);
    printf("  scm_x0       = %d (0x%08X)\n", info.scm_x0, (uint32_t)info.scm_x0);
    printf("  scm_x1       = 0x%08X\n", info.scm_x1);
    printf("  init_rc      = %d\n", info.init_rc);
    printf("  fw_version   = \"%s\"\n", info.fw_version);

    CloseHandle(h);
    return 0;
}
