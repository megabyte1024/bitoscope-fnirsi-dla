/*
 * SPDX-License-Identifier: MIT
 */

#ifndef BITOSCOPE_DRIVER_USB_H
#define BITOSCOPE_DRIVER_USB_H

#include "bitoscope_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bitoscope_usb_location {
  uint16_t vendor_id;
  uint16_t product_id;
  uint8_t interface_number; /* IMPLEMENT: the interface your bitoscope_usb_id entry claims */
  uint8_t bus;
  uint8_t address;      /* IMPLEMENT: changes each time the device enumerates */
  const uint8_t* ports; /* IMPLEMENT: the port path from the root hub: 4, 2 for id "usb-1-4.2" */
  size_t num_ports;
} bitoscope_usb_location;

/* IMPLEMENT: One USB product your driver drives: the SDK finds these devices itself. */
typedef struct bitoscope_usb_id {
  uint16_t vendor_id;
  uint16_t product_id;
  uint8_t interface_number; /* IMPLEMENT: the interface your driver claims */
  const char* generic_name; /* IMPLEMENT: optional: names a busy device never identified; NULL: display_name */
  /* IMPLEMENT: Optional, for a USB id other products use too: the device's manufacturer and product strings, matched
   * exactly (a trailing space counts). A device whose strings differ is not yours and is never listed; one whose
   * strings cannot be read, or that reports none, is listed, and its availability check says why. NULL or "": any. */
  const char* manufacturer;
  const char* product;
} bitoscope_usb_id;

bitoscope_finder* bitoscope_usb_finder(const bitoscope_usb_id* ids, size_t num_ids);

int bitoscope_usb_location_of(const bitoscope_found_device* device, bitoscope_usb_location* location);

int bitoscope_add_usb_device(bitoscope_found_devices* found, const char* id, const bitoscope_usb_location* location,
                             const char* appearance_key);

#define BITOSCOPE_USB_TRANSFERS_PROPERTY "usb_transfers"
#define BITOSCOPE_USB_TRANSFER_KIB_PROPERTY "usb_transfer_kib"

const bitoscope_property* bitoscope_usb_stream_properties(size_t* count);

typedef struct bitoscope_usb_device bitoscope_usb_device;

#define BITOSCOPE_DEVICE_GONE (-130)
#define BITOSCOPE_USB_TIMEOUT (-131)

#define BITOSCOPE_USB_SPEED_UNKNOWN 0
#define BITOSCOPE_USB_SPEED_LOW 1
#define BITOSCOPE_USB_SPEED_FULL 2
#define BITOSCOPE_USB_SPEED_HIGH 3
#define BITOSCOPE_USB_SPEED_SUPER 4
#define BITOSCOPE_USB_SPEED_SUPER_PLUS 5

int bitoscope_usb_open(const bitoscope_found_device* device, bitoscope_usb_device** usb, bitoscope_reply* reply);

void bitoscope_usb_close(bitoscope_usb_device* usb);

int bitoscope_usb_speed(const bitoscope_usb_device* usb);

int bitoscope_usb_bulk_out(bitoscope_usb_device* usb, uint8_t endpoint, const void* data, size_t size,
                           uint32_t timeout_ms, size_t* transferred);

int bitoscope_usb_bulk_in(bitoscope_usb_device* usb, uint8_t endpoint, void* data, size_t size, uint32_t timeout_ms,
                          size_t* transferred);

int bitoscope_usb_control(bitoscope_usb_device* usb, uint8_t request_type, uint8_t request, uint16_t value,
                          uint16_t index, void* data, uint16_t size, uint32_t timeout_ms, size_t* transferred);

int bitoscope_usb_clear_halt(bitoscope_usb_device* usb, uint8_t endpoint);

const char* bitoscope_usb_error_text(void);

void* bitoscope_usb_libusb_context(bitoscope_usb_device* usb);

void* bitoscope_usb_libusb_handle(bitoscope_usb_device* usb);

/* IMPLEMENT: Optional: called once, on the capture thread, when every transfer is in flight: send your device's
 * start command here. BITOSCOPE_OK streams on; anything else fails the capture (say why with
 * bitoscope_fail_capture() first). */
typedef int (*bitoscope_usb_started_fn)(void* user);

/* IMPLEMENT: Optional: send your device's stop command here, on the capture thread. It is called when the stream has
 * ended and no transfer is in flight any more, unless your device is gone. With drain set it is also called once
 * before the first drain read, with no transfer queued, so a device left sending by an earlier run stops before it
 * is read: your device may get it while idle, and it must be harmless then. Anything but BITOSCOPE_OK is logged as
 * a warning; the capture's outcome stays as it is. */
typedef int (*bitoscope_usb_stop_fn)(void* user);

/* IMPLEMENT: Optional: turns `num_units` whole units of your device's bytes (unit_bytes each, back to back) into
 * num_units * unit_samples samples of your capture's device bytes (bitoscope_device_bytes),
 * bitoscope_sample_bytes(sink, unit_samples) bytes a unit, at `samples`. BITOSCOPE_OK goes on; anything else fails
 * the capture (bitoscope_fail_capture() first). */
typedef int (*bitoscope_usb_convert_fn)(void* user, const uint8_t* device_bytes, uint64_t num_units, uint8_t* samples);

/* IMPLEMENT: Optional: for a device that packs its stream (no fixed bytes per sample). Called on the capture thread
 * with every byte the endpoint gives, in order, instead of the SDK writing samples; it writes them itself
 * (bitoscope_write_runs). Returns 0 to go on, nonzero when the capture is over or has failed. */
typedef int (*bitoscope_usb_deliver_fn)(void* user, const uint8_t* bytes, uint64_t count);

/* IMPLEMENT: Optional: called on the capture thread when a transfer of the sample endpoint ends with the endpoint
 * halted after the first data arrived. received_bytes: your device's bytes delivered before that transfer. Set
 * *valid_bytes to how many bytes at the start of that transfer are good (from your device's own count) and return
 * BITOSCOPE_OK: the stream keeps them, does not clear the halt, and goes on (one log line says where). Anything else,
 * or more bytes than a transfer holds, fails the capture as without this function. */
typedef int (*bitoscope_usb_halted_fn)(void* user, uint64_t received_bytes, uint64_t* valid_bytes);

/* IMPLEMENT: Optional: called on the capture thread when the stream is about to fail because no transfer completed
 * for the silence limit. Write why your device stopped sending, if it knows (a fault it reports), as text into why
 * (why_size bytes, ending with 0) and return BITOSCOPE_OK: the failure reason is then that text first, then "(no USB
 * transfer for N ms)" (the reason has room for about 90 characters; the log keeps the SDK's full line). An
 * empty text or any other return leaves the SDK's own reason. */
typedef int (*bitoscope_usb_stalled_fn)(void* user, char* why, size_t why_size);

/* IMPLEMENT: How bitoscope_stream_usb() streams your device's bulk IN endpoint into the sink. Fill it in (start
 * from all zeros); it is read during the call only. */
typedef struct bitoscope_usb_stream {
  bitoscope_usb_device* device; /* IMPLEMENT: required: your device, as bitoscope_usb_open() gave it */
  uint8_t endpoint;              /* IMPLEMENT: required: the bulk IN endpoint your device sends samples on, 0x81 say */
  /* IMPLEMENT: Optional from here on: leave them 0. */
  void* user;                       /* IMPLEMENT: passed to started, convert and stop */
  bitoscope_usb_started_fn started; /* IMPLEMENT: NULL: you started your device before the call */
  /* IMPLEMENT: 1: what the endpoint holds is read and thrown away before any transfer is queued; bytes still
   * arriving after about 1 s of that fail the capture at sample 0, and the host retries it as start-up loss. With
   * `stop` set, it is called first (see bitoscope_usb_stop_fn). Use drain only when your device starts in
   * `started`: the bytes of a device already started would go too. */
  int drain;
  /* IMPLEMENT: 1: on Windows the sample endpoint gets WinUSB's RAW_IO policy while the stream runs, so the USB stack
   * keeps queued reads going back to back; without it a streaming device with a small FIFO (the FX2) overflows
   * between two reads at 4 MHz and above. Every transfer is then a multiple of the endpoint's packet size (this
   * SDK's sizes are multiples of 1024) and the driver makes no other transfer on the endpoint during the stream.
   * Ignored where there is no RAW_IO. 0: not asked for. */
  int raw_io;
  /* IMPLEMENT: Samples thrown away at the start of the stream (a settling time, say), rounded up to whole
   * units: unit_samples with convert, else 8 samples in BITOSCOPE_CHANNEL_MAJOR and 1 in BITOSCOPE_SAMPLE_MAJOR. */
  uint64_t preroll_samples;
  /* IMPLEMENT: Bytes of each transfer, a multiple of 1024 up to 16 MiB. 0: about 0.1 s of your device's data,
   * rounded up to whole KiB, at most 1 MiB, so the first data arrives within about 0.2 s at any rate. Leave this and
   * transfers 0 when your logic analyzer lists bitoscope_usb_stream_properties() after its own properties (in
   * "Diagnostics"): the user then sets both, and a size of 0 is the SDK's own sizing. */
  uint32_t transfer_bytes;
  uint32_t transfers; /* IMPLEMENT: transfers kept in flight, 2 to 64; 0: 8 */
  /* IMPLEMENT: Delivery that falls this many of your device's bytes behind its sample clock fails the capture:
   * about what your device can hold before it drops data. 0: not checked; never in a buffered capture. */
  uint64_t lag_limit_bytes;
  /* IMPLEMENT: For a device whose bytes no bitoscope_device_bytes describes: convert turns each unit of unit_bytes
   * device bytes into unit_samples samples (a multiple of 8 in BITOSCOPE_CHANNEL_MAJOR). NULL and 0: your device
   * sends the capture's device bytes. */
  bitoscope_usb_convert_fn convert;
  uint32_t unit_bytes;
  uint32_t unit_samples;
  const char* device_name; /* IMPLEMENT: names your device in messages ("DLA was disconnected"); NULL: "USB device" */
  bitoscope_usb_stop_fn stop; /* IMPLEMENT: NULL: nothing is called */
  bitoscope_usb_halted_fn halted; /* IMPLEMENT: NULL: an endpoint halt fails the capture */
  /* IMPLEMENT: NULL: the SDK writes samples. Set: preroll_samples, convert, unit_* and lag_limit_bytes stay 0. */
  bitoscope_usb_deliver_fn deliver;
  bitoscope_usb_stalled_fn stalled; /* IMPLEMENT: NULL: a stall's reason is the SDK's alone */
  /* IMPLEMENT: 1: when the host's ring is full, the stream waits for room instead of failing the capture; it reads no
   * transfer meanwhile, so use it only when your device holds its data back while the host does not read (a device
   * with a large buffer of its own). 0: a full ring fails the capture where it filled. */
  int wait_for_room;
  /* IMPLEMENT: with deliver, for a device that sends fewer bytes than its samples take (packed data): the most bytes
   * per second its link carries. The automatic transfer size is then about 1 ms of it, so a stream that packs
   * well fills its first transfer soon. 0: sized from the sample rate. */
  uint64_t link_bytes_per_second;
} bitoscope_usb_stream;

#define bitoscope_stream_usb(sink, stream) bitoscope_stream_usb_sized((sink), (stream), sizeof(*(stream)))

void bitoscope_stream_usb_sized(bitoscope_sink* sink, const bitoscope_usb_stream* stream, size_t stream_size);

#ifdef __cplusplus
}
#endif

#endif
