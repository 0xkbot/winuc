/* One pointer-free registry catalogue, borrowed by both generated code ABIs. */
#ifndef UC_WIN_HARDWARE_DATA_INT_H
#define UC_WIN_HARDWARE_DATA_INT_H
#include "hardware.h"

typedef enum hardware_value_kind {
    REGISTRY_WIDE, REGISTRY_LITERAL, REGISTRY_ANSI, REGISTRY_NUMBER,
    REGISTRY_CPU_ID, REGISTRY_GPU_ID, REGISTRY_DISK_ID,
} hardware_value_kind_t;
typedef struct registry_field {
    uint32_t name_offset;
    DWORD type;
    hardware_value_kind_t kind;
    uint32_t source_offset;
} registry_field_t;
struct hardware_registry_directory {
    uint32_t first, count;
};

/* Inline strings keep the shared catalogue free of native pointer relocations. */
#define HARDWARE_REGISTRY_TEXT(X) \
    X(processor_name, L"ProcessorNameString") \
    X(vendor, L"VendorIdentifier") \
    X(mhz, L"~MHz") \
    X(identifier, L"Identifier") \
    X(manufacturer, L"SystemManufacturer") \
    X(product, L"SystemProductName") \
    X(driver_description, L"DriverDesc") \
    X(adapter_string, L"HardwareInformation.AdapterString") \
    X(chip_type, L"HardwareInformation.ChipType") \
    X(provider, L"ProviderName") \
    X(driver_version, L"DriverVersion") \
    X(matching_id, L"MatchingDeviceId") \
    X(memory_qword, L"HardwareInformation.qwMemorySize") \
    X(memory_dword, L"HardwareInformation.MemorySize") \
    X(device_description, L"DeviceDesc") \
    X(friendly_name, L"FriendlyName") \
    X(mfg, L"Mfg") \
    X(hardware_id, L"HardwareID") \
    X(compatible_ids, L"CompatibleIDs") \
    X(class_guid, L"ClassGUID") \
    X(display_guid, L"{4d36e968-e325-11ce-bfc1-08002be10318}") \
    X(disk_guid, L"{4d36e967-e325-11ce-bfc1-08002be10318}")

typedef struct hardware_registry_text {
#define HARDWARE_TEXT_MEMBER(name, text) wchar_t name[sizeof(text) / sizeof(wchar_t)];
    HARDWARE_REGISTRY_TEXT(HARDWARE_TEXT_MEMBER)
#undef HARDWARE_TEXT_MEMBER
} hardware_registry_text_t;

typedef enum hardware_directory {
    HARDWARE_DIRECTORY_CPU, HARDWARE_DIRECTORY_BIOS, HARDWARE_DIRECTORY_GPU_DRIVER,
    HARDWARE_DIRECTORY_GPU_DEVICE, HARDWARE_DIRECTORY_DISK_DEVICE,
} hardware_directory_t;

/* The ordinary hardware_query object defines these once; all code borrows them
 * for the image lifetime. No run-time writer, synchronization or reclamation. */
extern const hardware_registry_text_t hardware_registry_text;
extern const registry_field_t hardware_registry_fields[];
extern const hardware_registry_directory_t hardware_registry_directories[];
#endif
