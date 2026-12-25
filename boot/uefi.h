/* Minimal UEFI definitions written for Tushi OS NEXT from the UEFI
 * specification (no gnu-efi, no third-party headers — ADR-004).
 * Only the protocols the bootloader actually uses are declared.
 * All functions use the Microsoft x64 calling convention, which is the
 * native convention when compiling with -target x86_64-pc-win32-coff. */
#ifndef TUSHI_BOOT_UEFI_H
#define TUSHI_BOOT_UEFI_H

#include <stdint.h>
#include <stddef.h>

typedef uint64_t efi_status;
typedef void *efi_handle;
typedef uint16_t efi_char16;
typedef uint64_t efi_physical_address;

#define EFI_SUCCESS 0ULL
#define EFI_ERROR(s) ((int64_t)(s) < 0)
#define EFI_BUFFER_TOO_SMALL 0x8000000000000005ULL
#define EFI_NOT_FOUND 0x800000000000000eULL

typedef struct {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t data4[8];
} efi_guid;

typedef struct {
    uint64_t signature;
    uint32_t revision;
    uint32_t header_size;
    uint32_t crc32;
    uint32_t reserved;
} efi_table_header;

typedef struct efi_simple_text_output efi_simple_text_output;
struct efi_simple_text_output {
    void *reset;
    efi_status (*output_string)(efi_simple_text_output *, const efi_char16 *);
    void *test_string;
    void *query_mode;
    void *set_mode;
    void *set_attribute;
    efi_status (*clear_screen)(efi_simple_text_output *);
    void *set_cursor_position;
    void *enable_cursor;
    void *mode;
};

typedef struct {
    efi_table_header hdr;
    void *raise_tpl;
    void *restore_tpl;
    efi_status (*allocate_pages)(int alloc_type, int memory_type,
                                 uint64_t pages, efi_physical_address *addr);
    efi_status (*free_pages)(efi_physical_address addr, uint64_t pages);
    efi_status (*get_memory_map)(uint64_t *map_size, void *map,
                                 uint64_t *map_key, uint64_t *desc_size,
                                 uint32_t *desc_version);
    efi_status (*allocate_pool)(int memory_type, uint64_t size, void **buf);
    efi_status (*free_pool)(void *buf);
    void *create_event;
    void *set_timer;
    void *wait_for_event;
    void *signal_event;
    void *close_event;
    void *check_event;
    void *install_protocol_interface;
    void *reinstall_protocol_interface;
    void *uninstall_protocol_interface;
    efi_status (*handle_protocol)(efi_handle handle, const efi_guid *guid,
                                  void **interface);
    void *reserved;
    void *register_protocol_notify;
    void *locate_handle;
    void *locate_device_path;
    void *install_configuration_table;
    void *load_image;
    void *start_image;
    void *exit;
    void *unload_image;
    efi_status (*exit_boot_services)(efi_handle image, uint64_t map_key);
    void *get_next_monotonic_count;
    efi_status (*stall)(uint64_t microseconds);
    void *set_watchdog_timer;
    efi_status (*connect_controller)(efi_handle controller, void *driver_image,
                                     void *remaining_device_path,
                                     int recursive);
    void *disconnect_controller;
    void *open_protocol;
    void *close_protocol;
    void *open_protocol_information;
    void *protocols_per_handle;
    efi_status (*locate_handle_buffer)(int search_type, const efi_guid *guid,
                                       void *search_key, uint64_t *no_handles,
                                       efi_handle **buffer);
    efi_status (*locate_protocol)(const efi_guid *guid, void *registration,
                                  void **interface);
    void *install_multiple_protocol_interfaces;
    void *uninstall_multiple_protocol_interfaces;
    void *calculate_crc32;
    void *copy_mem;
    void *set_mem;
    void *create_event_ex;
} efi_boot_services;

typedef struct {
    efi_guid vendor_guid;
    void *vendor_table;
} efi_configuration_table;

typedef struct {
    efi_table_header hdr;
    const efi_char16 *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle console_in_handle;
    void *con_in;
    efi_handle console_out_handle;
    efi_simple_text_output *con_out;
    efi_handle standard_error_handle;
    efi_simple_text_output *std_err;
    void *runtime_services;
    efi_boot_services *boot_services;
    uint64_t number_of_table_entries;
    efi_configuration_table *configuration_table;
} efi_system_table;

/* Memory allocation enums. */
enum { EFI_BY_PROTOCOL = 2 };
enum { EFI_ALLOCATE_ANY_PAGES = 0, EFI_ALLOCATE_MAX_ADDRESS = 1,
       EFI_ALLOCATE_ADDRESS = 2 };
enum { EFI_RESERVED_MEMORY_TYPE = 0, EFI_LOADER_CODE = 1, EFI_LOADER_DATA = 2,
       EFI_BOOT_SERVICES_CODE = 3, EFI_BOOT_SERVICES_DATA = 4,
       EFI_RUNTIME_SERVICES_CODE = 5, EFI_RUNTIME_SERVICES_DATA = 6,
       EFI_CONVENTIONAL_MEMORY = 7 };

/* Loaded Image protocol. */
typedef struct {
    uint32_t revision;
    efi_handle parent_handle;
    efi_system_table *system_table;
    efi_handle device_handle;
    void *file_path;
    void *reserved;
    uint32_t load_options_size;
    void *load_options;
    void *image_base;
    uint64_t image_size;
    int image_code_type;
    int image_data_type;
    void *unload;
} efi_loaded_image;

/* Simple File System + File protocols. */
typedef struct efi_file efi_file;
struct efi_file {
    uint64_t revision;
    efi_status (*open)(efi_file *self, efi_file **new_handle,
                       const efi_char16 *file_name, uint64_t open_mode,
                       uint64_t attributes);
    efi_status (*close)(efi_file *self);
    efi_status (*delete_)(efi_file *self);
    efi_status (*read)(efi_file *self, uint64_t *buffer_size, void *buffer);
    efi_status (*write)(efi_file *self, uint64_t *buffer_size,
                        const void *buffer);
    void *get_position;
    efi_status (*set_position)(efi_file *self, uint64_t position);
    efi_status (*get_info)(efi_file *self, const efi_guid *info_type,
                           uint64_t *buffer_size, void *buffer);
    void *set_info;
    efi_status (*flush)(efi_file *self);
};

typedef struct {
    uint64_t revision;
    efi_status (*open_volume)(void *self, efi_file **root);
} efi_simple_file_system;

typedef struct {
    uint64_t size;
    uint64_t file_size;
    uint64_t physical_size;
    uint8_t create_time[16];
    uint8_t last_access_time[16];
    uint8_t modification_time[16];
    uint64_t attribute;
    efi_char16 file_name[1];
} efi_file_info;

#define EFI_FILE_MODE_READ 0x1ULL
#define EFI_FILE_MODE_WRITE 0x2ULL
#define EFI_FILE_MODE_CREATE 0x8000000000000000ULL

/* Graphics Output Protocol. */
typedef struct {
    uint32_t version;
    uint32_t horizontal_resolution;
    uint32_t vertical_resolution;
    uint32_t pixel_format;
    uint32_t pixel_information[4];
    uint32_t pixels_per_scan_line;
} efi_gop_mode_info;

typedef struct {
    uint32_t max_mode;
    uint32_t mode;
    efi_gop_mode_info *info;
    uint64_t size_of_info;
    efi_physical_address frame_buffer_base;
    uint64_t frame_buffer_size;
} efi_gop_mode;

typedef struct {
    void *query_mode;
    void *set_mode;
    void *blt;
    efi_gop_mode *mode;
} efi_gop;

static const efi_guid EFI_LOADED_IMAGE_GUID =
    {0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid EFI_SIMPLE_FS_GUID =
    {0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid EFI_FILE_INFO_GUID =
    {0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};
static const efi_guid EFI_GOP_GUID =
    {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
static const efi_guid EFI_ACPI20_TABLE_GUID =
    {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
static const efi_guid EFI_ACPI10_TABLE_GUID =
    {0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

static inline int efi_guid_equal(const efi_guid *a, const efi_guid *b)
{
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (int i = 0; i < 16; i++)
        if (x[i] != y[i]) return 0;
    return 1;
}

#endif
