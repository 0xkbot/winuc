/* Fixed hardware identities shared by both code ABIs, with no CRT formatting. */
#include "hardware.h"
#include "hardware_identity_int.h"
#include "hardware_text_int.h"

static wchar_t *identity_hex(wchar_t *out, unsigned value, unsigned width)
{
    wchar_t digits[8];
    unsigned length = 0;
    do {
        digits[length++] = L"0123456789ABCDEF"[value & 15];
        value >>= 4;
    } while (value);
    while (length < width) digits[length++] = L'0';
    while (length) *out++ = digits[--length];
    *out = 0;
    return out;
}

static wchar_t *identity_decimal(wchar_t *out, unsigned value)
{
    wchar_t digits[10];
    unsigned length = 0;
    do {
        digits[length++] = (wchar_t)(L'0' + value % 10);
        value /= 10;
    } while (value);
    while (length) *out++ = digits[--length];
    *out = 0;
    return out;
}

void hardware_gpu_id(wchar_t id[128])
{
    wchar_t *out = hardware_wide_append(id, L"PCI\\VEN_");
    out = identity_hex(out, g_hardware_profile.gpu_vendor_id, 4);
    out = hardware_wide_append(out, L"&DEV_");
    out = identity_hex(out, g_hardware_profile.gpu_device_id, 4);
    out = hardware_wide_append(out, L"&SUBSYS_");
    out = identity_hex(out, g_hardware_profile.gpu_subsystem_id, 8);
    out = hardware_wide_append(out, L"&REV_");
    identity_hex(out, g_hardware_profile.gpu_revision, 2);
}

void hardware_disk_id(wchar_t id[128])
{
    hardware_wide_append(hardware_wide_append(id, L"SCSI\\Disk"), g_hardware_profile.disk_model);
}

void hardware_disk_instance_id(wchar_t id[128])
{
    hardware_disk_id(id);
    wchar_t *out = id + hardware_wide_length(id);
    hardware_wide_append(hardware_wide_append(out, L"\\"), g_hardware_profile.disk_serial);
}

void hardware_cpu_id(wchar_t id[256])
{
    unsigned signature = g_hardware_profile.cpu_signature;
    wchar_t *out = hardware_wide_append(id, L"Intel64 Family ");
    out = identity_decimal(out, (signature >> 8) & 15);
    out = hardware_wide_append(out, L" Model ");
    out = identity_decimal(out, ((signature >> 4) & 15) | ((signature >> 12) & 240));
    out = hardware_wide_append(out, L" Stepping ");
    identity_decimal(out, signature & 15);
}
