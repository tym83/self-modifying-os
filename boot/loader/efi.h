/* The few UEFI 2.x definitions the selfos loader uses (UEFI specification
   2.10, sections 4, 7, 8, 10, 13). Calling convention: Microsoft x64, which
   the loader gets from its x86_64-unknown-windows target. */
#ifndef SELFOS_EFI_H
#define SELFOS_EFI_H
#include <stdint.h>
#include <stddef.h>

typedef uint64_t efi_status;
typedef void *efi_handle;
typedef uint16_t char16;
#define EFI_SUCCESS 0
#define EFI_ERR(n) (0x8000000000000000ull | (n))
#define EFI_BUFFER_TOO_SMALL EFI_ERR(5)
#define EFI_NOT_FOUND EFI_ERR(14)

struct efi_guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

struct efi_table_header {
    uint64_t signature;
    uint32_t revision, header_size, crc32, reserved;
};

struct efi_memory_descriptor {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start, virtual_start, pages, attribute;
};

enum { ALLOCATE_ANY_PAGES, ALLOCATE_MAX_ADDRESS, ALLOCATE_ADDRESS };
enum { EFI_LOADER_CODE = 1, EFI_LOADER_DATA = 2 };
enum { BY_PROTOCOL = 2 };

struct efi_boot_services {
    struct efi_table_header hdr;
    void *raise_tpl, *restore_tpl;
    efi_status (*allocate_pages)(int type, int memory_type, uint64_t pages, uint64_t *address);
    efi_status (*free_pages)(uint64_t address, uint64_t pages);
    efi_status (*get_memory_map)(uint64_t *size, struct efi_memory_descriptor *map, uint64_t *key,
                                 uint64_t *descriptor_size, uint32_t *descriptor_version);
    efi_status (*allocate_pool)(int type, uint64_t size, void **buffer);
    efi_status (*free_pool)(void *buffer);
    void *create_event, *set_timer, *wait_for_event, *signal_event, *close_event, *check_event;
    void *install_protocol_interface, *reinstall_protocol_interface, *uninstall_protocol_interface;
    efi_status (*handle_protocol)(efi_handle handle, const struct efi_guid *protocol, void **interface);
    void *reserved, *register_protocol_notify, *locate_handle, *locate_device_path;
    void *install_configuration_table, *load_image, *start_image, *exit, *unload_image;
    efi_status (*exit_boot_services)(efi_handle image, uint64_t key);
    void *get_next_monotonic_count, *stall;
    efi_status (*set_watchdog_timer)(uint64_t timeout, uint64_t code, uint64_t size, char16 *data);
    void *connect_controller, *disconnect_controller, *open_protocol, *close_protocol;
    void *open_protocol_information, *protocols_per_handle;
    efi_status (*locate_handle_buffer)(int search, const struct efi_guid *protocol, void *key, uint64_t *count,
                                       efi_handle **buffer);
};

struct efi_runtime_services {
    struct efi_table_header hdr;
    void *get_time, *set_time, *get_wakeup_time, *set_wakeup_time, *set_virtual_address_map, *convert_pointer;
    efi_status (*get_variable)(const char16 *name, const struct efi_guid *vendor, uint32_t *attributes,
                               uint64_t *size, void *data);
    void *get_next_variable_name;
    efi_status (*set_variable)(const char16 *name, const struct efi_guid *vendor, uint32_t attributes,
                               uint64_t size, const void *data);
};

struct efi_configuration_table {
    struct efi_guid guid;
    void *table;
};

struct efi_system_table {
    struct efi_table_header hdr;
    char16 *firmware_vendor;
    uint32_t firmware_revision;
    efi_handle console_in_handle;
    void *con_in;
    efi_handle console_out_handle;
    void *con_out;
    efi_handle standard_error_handle;
    void *std_err;
    struct efi_runtime_services *runtime;
    struct efi_boot_services *boot;
    uint64_t table_entries;
    struct efi_configuration_table *tables;
};

struct efi_loaded_image {
    uint32_t revision;
    efi_handle parent;
    struct efi_system_table *system;
    efi_handle device;
    void *file_path;
    void *reserved;
    uint32_t load_options_size;
    void *load_options;
    void *image_base;
    uint64_t image_size;
};

struct efi_block_io_media {
    uint32_t media_id;
    uint8_t removable, present, logical_partition, read_only, write_caching;
    uint32_t block_size, io_align;
    uint64_t last_block;
};

struct efi_block_io {
    uint64_t revision;
    struct efi_block_io_media *media;
    void *reset;
    efi_status (*read_blocks)(struct efi_block_io *self, uint32_t media_id, uint64_t lba, uint64_t size,
                              void *buffer);
    void *write_blocks, *flush_blocks;
};

struct efi_device_path {
    uint8_t type, subtype;
    uint8_t length[2];
};

#define EFI_VARIABLE_NON_VOLATILE 1
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 2
#define EFI_VARIABLE_RUNTIME_ACCESS 4
#endif
