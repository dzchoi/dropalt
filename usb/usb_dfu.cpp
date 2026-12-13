// Custom dfu.c that replaces riot/sys/usb/usbus/dfu/dfu.c

#define USB_H_USER_IS_RIOT_INTERNAL

#include "board.h"              // for system_reset()
#include "log.h"
#include "log_reader.h"         // for log_reader_*()
#include "seeprom.h"            // for seeprom_bkswrst()
#include "usbus_ext.h"
#include "usb/dfu.h"
#include "usb/descriptor.h"
#include "usb/usbus.h"
#include "usb/usbus/control.h"
#include "riotboot/slot.h"
#include "riotboot/usb_dfu.h"
#include "ztimer.h"

#include <algorithm>            // for std::min<>
#include "main_thread.hpp"      // for main_thread::signal_mode_toggle(), ...
#include "matrix_thread.hpp"    // for matrix_thread::enable/disable()
#include "usb_dfu.hpp"



static int _control_handler(usbus_t* usbus, usbus_handler_t* handler,
                            usbus_control_request_state_t state,
                            usb_setup_t* setup);
static void _init(usbus_t* usbus, usbus_handler_t* handler);

// Represents wTransferSize: the maximum number of bytes the device can accept per
// Control transfer. This value directly impacts download and upload speeds. Any positive
// number is valid. It is also used for allocating the text buffer for expanding binary
// log records in dfu_upload_handler().
#define DEFAULT_XFER_SIZE 512

// Upload and download share the buffer and its valid byte count.
static uint8_t transfer_buffer[DEFAULT_XFER_SIZE];
static size_t transfer_size;



static size_t _gen_dfu_descriptor(usbus_t* usbus, void* arg)
{
    (void)arg;
    usb_desc_if_dfu_t if_desc;

    // functional dfu descriptor
    if_desc.length = sizeof(usb_desc_if_dfu_t);
    if_desc.type = USB_IF_DESCRIPTOR_DFU;
    // Configures as manifestation tolerant device to not reboot after manifesting.
    if_desc.attribute = USB_DFU_WILL_DETACH | USB_DFU_MANIFEST_TOLERANT
                      | USB_DFU_CAN_DOWNLOAD | USB_DFU_CAN_UPLOAD;
    if_desc.detach_timeout = USB_DFU_DETACH_TIMEOUT_MS;
    if_desc.xfer_size = DEFAULT_XFER_SIZE;
    if_desc.bcd_dfu = USB_DFU_VERSION_BCD;

    usbus_control_slicer_put_bytes(usbus, (uint8_t*)&if_desc, sizeof(if_desc));
    return sizeof(usb_desc_if_dfu_t);
}

static const usbus_handler_driver_t dfu_driver = {
    .init = _init,
    .event_handler = nullptr,
    .transfer_handler = nullptr,
    .control_handler = _control_handler,
};

// Descriptors
static const usbus_descr_gen_funcs_t _dfu_descriptor = {
    .fmt_pre_descriptor = NULL,
    .fmt_post_descriptor = _gen_dfu_descriptor,
    .len = {
        .fixed_len = sizeof(usb_desc_if_dfu_t),
    },
    .len_type = USBUS_DESCR_LEN_FIXED,
};

// Note: Only USB_DFU_PROTOCOL_DFU_MODE is supported.
void usbus_dfu_init(usbus_t* usbus, usbus_dfu_device_t* dfu)
{
    // LOG_DEBUG("DFU: initialization");
    static_assert( FLASHPAGE_SIZE > 0 );
    static_assert( (SLOT0_OFFSET % FLASHPAGE_SIZE) == 0,
                   "SLOT0_OFFSET has to be a multiple of FLASHPAGE_SIZE" );

    __builtin_memset(dfu, 0, sizeof(usbus_dfu_device_t));
    dfu->usbus = usbus;
    dfu->handler_ctrl.driver = &dfu_driver;
    dfu->mode = USB_DFU_PROTOCOL_DFU_MODE;
    dfu->dfu_state = USB_DFU_STATE_DFU_IDLE;
    dfu->selected_slot = 0;  // slot 0 by default
    // -1 for undetermined format, 0 for headerless firmware, 1 for Lua ROM image
    dfu->skip_signature = -1;

    usbus_register_event_handler(usbus, (usbus_handler_t*)dfu);
}

static void _init(usbus_t* usbus, usbus_handler_t* handler)
{
    usbus_dfu_device_t* dfu = container_of(handler, usbus_dfu_device_t, handler_ctrl);
    // Set up descriptor generators
    dfu->dfu_descr.next = NULL;
    dfu->dfu_descr.funcs = &_dfu_descriptor;
    dfu->dfu_descr.arg = dfu;

    // Configure Interface 0 as control interface
    dfu->iface._class = USB_DFU_INTERFACE;
    dfu->iface.subclass = USB_DFU_SUBCLASS_DFU;

    dfu->iface.protocol = dfu->mode;

    dfu->iface.descr_gen = &dfu->dfu_descr;
    dfu->iface.handler = handler;

    // Create needed string descriptor for the interface and its alternate settings
    usbus_add_string_descriptor(usbus, &dfu->slot0_str, USB_DFU_MODE_SLOT0_NAME);

    // Add string descriptor to the interface
    dfu->iface.descr = &dfu->slot0_str;

#if NUM_SLOTS == 2
    // DFU Runtime mode does not allow multiple slots.
    // Create needed string descriptor for the alternate settings
    usbus_add_string_descriptor(usbus, &dfu->slot1_str, USB_DFU_MODE_SLOT1_NAME);

    // Add string descriptor to the alternate settings
    dfu->iface_alt_slot1.descr = &dfu->slot1_str;

    // attached alternate settings to their interface
    usbus_add_interface_alt(&dfu->iface, &dfu->iface_alt_slot1);
#endif

    // Add interface to the stack
    usbus_add_interface(usbus, &dfu->iface);

    // Since USB_DFU_WILL_DETACH is advertised, DFU_DETACH is used to trigger a reboot
    // instead of using a USB reset event.
    // usbus_handler_set_flag(handler, USBUS_HANDLER_FLAG_RESET);
}

// According to _recv_setup() in riot/sys/usb/usbus/usbus_control.c, _control_handler()
// should return 1 on success or -1 on error. Each request sub-handler should also follow
// the same convention.

static int dfu_detach_handler(usbus_t*, usbus_dfu_device_t* dfu, usb_setup_t*)
{
    LOG_DEBUG("DFU: Detach event");
    // Trigger a system reset for `dfu-util -R`.
    // Note: using DFU_DETACH in DFU mode is not compliant with the DFU 1.1 standard, but
    // `dfu-util -R` does send it anyway. See
    // https://github.com/Stefan-Schmidt/dfu-util/blob/master/src/main.c#L1159.

    static ztimer_t timer = {
        .callback = [](void* arg) {
            usbus_dfu_device_t* dfu = (usbus_dfu_device_t*)arg;
            if ( dfu->skip_signature )  // skip_signature == 1 or -1.
                system_reset();
            else  // skip_signature == 0.
                seeprom_bkswrst();
        },
        .arg = nullptr
    };

    timer.arg = dfu;
    ztimer_set(ZTIMER_MSEC, &timer, DFU_RESET_DELAY_MS);
    return 1;
}

static int dfu_dnload_handler(usbus_t* usbus, usbus_dfu_device_t* dfu, usb_setup_t* pkt)
{
    // If the host indicates the end of the download, we finalize the flash and
    // transition to DFU_MANIFEST_SYNC.
    if ( pkt->length == 0 ) {
        if ( dfu->dfu_state != USB_DFU_STATE_DFU_DL_IDLE )
            return -1;
        riotboot_flashwrite_flush(&dfu->writer);

        // skip_signature should be either 0 or 1 here.
        if ( dfu->skip_signature ) {
            riotboot_flashwrite_finish(&dfu->writer);
            // The main_thread can now bind the ROM image and return to normal mode.
            main_thread::signal_mode_toggle();
        }

        LOG_DEBUG("DFU: DFU_DNLOAD end (%d bytes)", dfu->writer.offset);
        dfu->dfu_state = USB_DFU_STATE_DFU_MANIFEST_SYNC;
        return 1;
    }

    if ( pkt->length > sizeof(transfer_buffer) )
        return -1;

    switch ( dfu->dfu_state ) {
    // At the Setup stage, the first transfer moves DFU_IDLE -> DFU_DL_BUSY. Each
    // subsequent transfer moves DFU_DL_IDLE -> DFU_DL_SYNC.

        case USB_DFU_STATE_DFU_IDLE:
            LOG_DEBUG("DFU: DFU_DNLOAD start");
            // Disable matrix_thread to prevent key events.
            matrix_thread::disable();
            if ( !main_thread::is_dfu_mode() )
                main_thread::signal_mode_toggle();
            transfer_size = 0;
            dfu->skip_signature = -1;
            dfu->dfu_state = USB_DFU_STATE_DFU_DL_BUSY;
            break;

        case USB_DFU_STATE_DFU_DL_IDLE:
            dfu->dfu_state = USB_DFU_STATE_DFU_DL_SYNC;
            break;

    // During the Data stage, buffer the first transfer and stream later transfers.

        case USB_DFU_STATE_DFU_DL_SYNC:
        case USB_DFU_STATE_DFU_DL_BUSY: {
            size_t data_size = 0;
            const uint8_t* data = usbus_control_get_out_data(usbus, &data_size);

            // For the first transfer, we buffer the data in transfer_buffer. Then
            // dfu_getstatus_handler() writes it to flash once main_thread has shut down
            // Lua and entered DFU mode. Later transfers are immediately written to flash.
            if ( dfu->dfu_state == USB_DFU_STATE_DFU_DL_BUSY ) {
                if ( likely(data_size <= sizeof(transfer_buffer) - transfer_size) ) {
                    __builtin_memcpy(transfer_buffer + transfer_size, data, data_size);
                    transfer_size += data_size;
                    break;
                }
            }
            else {
                if ( likely(data_size <= SLOT0_LEN - dfu->writer.offset) ) {
                    riotboot_flashwrite_putbytes(&dfu->writer, data, data_size, true);
                    break;
                }
            }
        }
        [[fallthrough]];

        default:
            // Error occurred, stall the current transfer.
            dfu->dfu_state = USB_DFU_STATE_DFU_ERROR;
            return -1;
    }

    return 1;
}

static int dfu_upload_handler(usbus_t* usbus, usbus_dfu_device_t* dfu, usb_setup_t* pkt)
{
    static size_t read_offset;
    static int last_block;
    static reader_state_t reader;
    if (dfu->dfu_state != USB_DFU_STATE_DFU_IDLE
      && dfu->dfu_state != USB_DFU_STATE_DFU_UP_IDLE)
        return -1;

    // Initialization when transitioning from DFU_IDLE to DFU_UP_IDLE.
    if ( dfu->dfu_state == USB_DFU_STATE_DFU_IDLE ) {
        LOG_DEBUG("DFU: DFU_UPLOAD start");
        dfu->dfu_state = USB_DFU_STATE_DFU_UP_IDLE;
        log_reader_prep(&reader);
        read_offset = 0;
        last_block = -1;
    }

    // Initialization during each Setup stage. Subsequent calls during the Data stage
    // will have the same block number (pkt->value).
    if ( last_block != pkt->value ) {
        last_block = pkt->value;
        // Note that pkt->length is the total data size requested from the host in a
        // transfer. It will be usually the same as wTransferSize.
        transfer_size = log_reader_read(&reader, (char *)transfer_buffer,
            std::min<size_t>(pkt->length, sizeof(transfer_buffer)));
    }

    // Note that usbus_control_slicer_put_bytes() must be called with the same buffer and
    // buffer size throughout the transfer (Setup stage and Data stage).
    size_t packet_size = usbus_control_slicer_put_bytes(
        usbus, transfer_buffer, transfer_size);
    // If the last packet's size is a multiple of the endpoint (EP) size, packet_size can
    // be 0 subsequently.
    read_offset += packet_size;

    // A short packet (smaller than the EP size) completes the transfer.
    if ( packet_size < ((usbus_control_handler_t *)usbus->control)->in->len ) {
        LOG_DEBUG("DFU: DFU_UPLOAD end (%d bytes)", read_offset);
        dfu->dfu_state = USB_DFU_STATE_DFU_IDLE;
    }

    return 1;
}

static int dfu_clrstatus_handler(usbus_t*, usbus_dfu_device_t* dfu, usb_setup_t*)
{
    if ( dfu->dfu_state == USB_DFU_STATE_DFU_ERROR ) {
        matrix_thread::enable();
        dfu->dfu_state = USB_DFU_STATE_DFU_IDLE;
    }
    // else
    //     LOG_ERROR("CLRSTATUS: unhandled case");

    return 1;
}

static int dfu_abort_handler(usbus_t*, usbus_dfu_device_t* dfu, usb_setup_t*)
{
    matrix_thread::enable();
    dfu->dfu_state = USB_DFU_STATE_DFU_IDLE;
    return 1;
}

static int dfu_getstatus_handler(usbus_t* usbus, usbus_dfu_device_t* dfu, usb_setup_t*)
{
    switch ( dfu->dfu_state ) {
        case USB_DFU_STATE_DFU_DL_BUSY: {
            // Only the first download transfer enters DFU_DL_BUSY here. Wait for Lua to
            // release its references to the previous ROM image before erasing the
            // first flash block.
            if ( !main_thread::is_dfu_mode() ) {
                LOG_DEBUG("DFU: Waiting for entering DFU mode");
                break;
            }
            if ( unlikely(transfer_size < RIOTBOOT_FLASHWRITE_SKIPLEN) )
                goto error;

            riotboot_hdr_t header;
            __builtin_memcpy(
                &header, transfer_buffer, std::min(transfer_size, sizeof(header)));
            // Determine skip_signature from the RIOT magic in the first buffered
            // transfer.
            dfu->skip_signature = (header.magic_number == RIOTBOOT_MAGIC);
            size_t skip = 0;
            if ( dfu->skip_signature ) {
                // ROM start_addr stores payload size. Validate it before erasing flash.
                if ( transfer_size < sizeof(header)
                  || header.start_addr > SLOT0_LEN - RIOTBOOT_HDR_LEN )
                    goto error;
                // Skip RIOT magic so the slot stays invalid until finalization.
                riotboot_flashwrite_init(&dfu->writer, dfu->selected_slot);
                skip = RIOTBOOT_FLASHWRITE_SKIPLEN;
            }
            else {
                // Headerless firmware is written from offset zero.
                riotboot_flashwrite_init_raw(&dfu->writer, dfu->selected_slot, 0);
            }

            // The writer offset includes the skipped signature in ROM downloads.
            const size_t size = transfer_size - skip;
            if ( unlikely(size > SLOT0_LEN - dfu->writer.offset) )
                goto error;

            riotboot_flashwrite_putbytes(&dfu->writer, transfer_buffer + skip, size, true);
        }
        [[fallthrough]];

        case USB_DFU_STATE_DFU_DL_SYNC:
            // The first transfer was handled above. Later transfers are now streamed.
            dfu->dfu_state = USB_DFU_STATE_DFU_DL_IDLE;
            break;

        case USB_DFU_STATE_DFU_MANIFEST_SYNC:
            // Download is finished. As a manifestation tolerant device, we do not
            // reboot, but stay in DFU mode.
            matrix_thread::enable();
            dfu->dfu_state = USB_DFU_STATE_DFU_IDLE;
            break;

        error:
            dfu->dfu_state = USB_DFU_STATE_DFU_ERROR;
        default:
            break;
    }

    // Send the response back to the host.
    dfu_get_status_pkt_t buf = {
        .status = 0,
        .timeout = bwPollTimeout,
        .state = dfu->dfu_state,
        .string = 0
    };
    usbus_control_slicer_put_bytes(usbus, (uint8_t*)&buf, sizeof(buf));
    // LOG_DEBUG("DFU: respond to DFU_GETSTATUS (state=%d)", dfu->dfu_state);

    return 1;
}

static int _control_handler(usbus_t* usbus, usbus_handler_t* handler,
    usbus_control_request_state_t state, usb_setup_t* setup)
{
    (void)state;
    usbus_dfu_device_t* dfu = container_of(handler, usbus_dfu_device_t, handler_ctrl);
    // LOG_DEBUG("DFU: Control request: req_state=0x%x block=%d request=0x%x",
    //     state, setup->value, setup->request);

    // Process DFU Class requests.
    if ( setup->type & USB_SETUP_REQUEST_TYPE_CLASS ) {
        switch ( setup->request ) {
            case DFU_DETACH:
                return dfu_detach_handler(usbus, dfu, setup);

            case DFU_DOWNLOAD:
                return dfu_dnload_handler(usbus, dfu, setup);

            case DFU_UPLOAD:
                return dfu_upload_handler(usbus, dfu, setup);

            case DFU_CLR_STATUS:
                return dfu_clrstatus_handler(usbus, dfu, setup);

            case DFU_ABORT:
                return dfu_abort_handler(usbus, dfu, setup);

            case DFU_GET_STATUS:
                return dfu_getstatus_handler(usbus, dfu, setup);

            default:
                LOG_ERROR("Unhandled DFU control request:%d", setup->request);
                // return -1;
        }
    }

    // Process Standard requests.
    else {
        if ( setup->request == USB_SETUP_REQ_SET_INTERFACE ) {
            if ( setup->value >= NUM_SLOTS )
                return -1;
            LOG_DEBUG("DFU: Select alt interface %d", setup->value);
            dfu->selected_slot = setup->value;
            return 1;
        }
    }

    return -1;
}
