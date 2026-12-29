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
  uint8_t interface_number;
  uint8_t bus;
  uint8_t address;
  const uint8_t* ports;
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

#define BITOSCOPE_USB_STRING_BYTES 384

typedef struct bitoscope_usb_names {
  char manufacturer[BITOSCOPE_USB_STRING_BYTES];
  char product[BITOSCOPE_USB_STRING_BYTES];
} bitoscope_usb_names;

int bitoscope_usb_names_of(const bitoscope_found_device* device, bitoscope_usb_names* names, bitoscope_reply* reply);

#define BITOSCOPE_USB_TRANSFERS_PROPERTY "usb_transfers"
#define BITOSCOPE_USB_TRANSFER_KIB_PROPERTY "usb_transfer_kib"

const bitoscope_property* bitoscope_usb_stream_properties(size_t* count);

typedef struct bitoscope_usb_device bitoscope_usb_device;

#define BITOSCOPE_DEVICE_GONE (-130)
#define BITOSCOPE_USB_TIMEOUT (-131)
#define BITOSCOPE_USB_HALTED (-133)

#define BITOSCOPE_USB_SPEED_UNKNOWN 0
#define BITOSCOPE_USB_SPEED_LOW 1
#define BITOSCOPE_USB_SPEED_FULL 2
#define BITOSCOPE_USB_SPEED_HIGH 3
#define BITOSCOPE_USB_SPEED_SUPER 4
#define BITOSCOPE_USB_SPEED_SUPER_PLUS 5

int bitoscope_usb_open(const bitoscope_found_device* device, bitoscope_usb_device** usb, bitoscope_reply* reply);

void bitoscope_usb_close(bitoscope_usb_device* usb);

int bitoscope_usb_speed(const bitoscope_usb_device* usb);

#define BITOSCOPE_USB_STRING_MANUFACTURER 1
#define BITOSCOPE_USB_STRING_PRODUCT 2
#define BITOSCOPE_USB_STRING_SERIAL_NUMBER 3

int bitoscope_usb_string(bitoscope_usb_device* usb, int string, char* text, size_t text_size);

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
 * ended and no transfer is in flight any more (with stop_while_reading: while every transfer still is), unless your
 * device is gone. With drain set it is also called once before the first drain read, with no transfer queued, so a
 * device left sending by an earlier run stops before it is read: your device may get it while idle, and it must be
 * harmless then. Anything but BITOSCOPE_OK is logged as a warning; the capture's outcome stays as it is. */
typedef int (*bitoscope_usb_stop_fn)(void* user);

/* IMPLEMENT: Optional: for a device that packs its stream (no fixed bytes per sample). Called on the capture thread
 * with every byte the endpoint gives, in order, instead of the SDK writing samples; it writes them itself
 * (bitoscope_write_runs). With resend set it gets whole blocks that passed your check instead, in block order, each
 * block once. Returns 0 to go on, nonzero when the capture is over or has failed. */
typedef int (*bitoscope_usb_deliver_fn)(void* user, const uint8_t* bytes, uint64_t count);

/* IMPLEMENT: Optional: called on the capture thread when the stream is about to fail because no transfer completed
 * for the silence limit (with resend set: never, a silence is mended like any break). Write why your device stopped
 * sending, if it knows (a fault it reports), as text into why (why_size bytes, ending with 0) and return
 * BITOSCOPE_OK: the failure reason is then that text first, then "(no USB transfer for N ms)" (the reason has room
 * for about 90 characters; the log keeps the SDK's full line). An empty text or any other return leaves the SDK's
 * own reason. */
typedef int (*bitoscope_usb_stalled_fn)(void* user, char* why, size_t why_size);

/* IMPLEMENT: Returned by your resume function: your device no longer holds the block asked for; the capture fails. */
#define BITOSCOPE_USB_RESUME_REFUSED (-132)

/* IMPLEMENT: Required with resend: is `block` (block_bytes bytes, as the endpoint gave them) whole and right, and is
 * it block `number` of the stream (0 at its start, one up per block)? Check its framing, number and checksum: the
 * USB stream can lose or add bytes anywhere, at the start of a transfer too. BITOSCOPE_OK: yes; anything else: no. */
typedef int (*bitoscope_usb_block_check_fn)(void* user, const uint8_t* block, uint64_t number);

/* IMPLEMENT: Required with resend: ask your device to send again from block `block` on (numbered as in check), on the
 * capture thread, with no transfer in flight and the halts of the sample endpoint and of clear_endpoints cleared.
 * BITOSCOPE_OK: the next byte the endpoint gives starts that block. BITOSCOPE_USB_RESUME_REFUSED: your device no
 * longer holds it; the capture fails there. Anything else: the request did not get through; the stream mends again,
 * for as long as memory_bytes last at the capture's rate, less the sent bytes your device keeps, but at most 4 s
 * without a new block, and then fails the capture. Either failure: write why into why (why_size bytes, ending with 0),
 * or leave it empty. */
typedef int (*bitoscope_usb_resume_fn)(void* user, uint64_t block, char* why, size_t why_size);

/* IMPLEMENT: Required with resend: how many of the last bytes it sent will your device keep, so that it can send them
 * again? Called once, on the capture thread, before the stream touches the device. posted_bytes is the size of all
 * USB transfers in flight together: a break can lose everything they were to carry, one block cut in two, and what
 * your device has already taken out of its memory to send. Put the sum of the three into *kept_bytes, in bytes of
 * whole blocks, and tell your device in `started`. It must be at least posted_bytes and less than memory_bytes; the
 * rest of the memory is what lasts while the stream is down. Return BITOSCOPE_OK. Anything else fails the capture:
 * say why with bitoscope_fail_capture() first, when your device cannot keep that much. */
typedef int (*bitoscope_usb_keep_sent_fn)(void* user, uint64_t posted_bytes, uint64_t* kept_bytes);

/* IMPLEMENT: Optional with resend: your device left USB during the capture (unplugged, or the system enumerated it
 * again) and goes on capturing into its memory. Find the same device (by its serial number) and open it, on the
 * capture thread: put its handle into *device and return BITOSCOPE_OK. The stream has then let go of the handle it
 * had; close that one yourself. BITOSCOPE_DEVICE_GONE: not back yet; the stream asks again every 100 ms for as long
 * as memory_bytes last at the capture's rate, less the sent bytes it keeps, but at most 4 s, and then fails the
 * capture as disconnected. Anything else fails the capture. NULL: a device that leaves USB fails the capture as
 * disconnected. With reopen, a device that leaves USB before `started` returned fails the capture without a disconnect:
 * the program starts it again at once, so your prepare function must find and open the device again itself. */
typedef int (*bitoscope_usb_reopen_fn)(void* user, bitoscope_usb_device** device);

/* IMPLEMENT: Optional with resend: called on the capture thread once your device accepted resume, once per mend:
 * cause is why the USB stream broke, the transfer error, failed check or silence that started the mend, also when
 * resumes failed after it (valid during the call only); down_ms how long no transfer had brought data, from the last
 * one that did to the accepted resume (resumes that failed in between included). Your device's memory filled in that
 * time: name it when the device later says it lost blocks. */
typedef void (*bitoscope_usb_mended_fn)(void* user, const char* cause, uint64_t down_ms);

/* IMPLEMENT: Optional, for a device that keeps the last blocks it sent (keep_sent), and sends again from any block it
 * still holds (a device with memory of its own). With it every break of the USB stream is mended:
 * a transfer that ends with an error of any kind, a block that fails your check, no transfer for the silence limit,
 * the device leaving USB and coming back (with reopen). The stream then cancels every transfer, keeps the whole
 * blocks they hold in order up to the first one that fails your check, clears the halts, asks your device to send
 * again from the first block it does not hold, and queues every transfer again. Nothing is lost and nothing is
 * delivered twice. Requires deliver. Fill it in (start from all zeros); it is read during the call only. */
typedef struct bitoscope_usb_resend {
  uint32_t block_bytes;  /* IMPLEMENT: required: bytes of one block on the endpoint */
  uint64_t memory_bytes; /* IMPLEMENT: required: bytes of blocks your device holds before it must stop capturing */
  bitoscope_usb_block_check_fn check; /* IMPLEMENT: required */
  bitoscope_usb_resume_fn resume;     /* IMPLEMENT: required */
  bitoscope_usb_keep_sent_fn keep_sent; /* IMPLEMENT: required */
  bitoscope_usb_reopen_fn reopen;     /* IMPLEMENT: optional */
  bitoscope_usb_mended_fn mended;     /* IMPLEMENT: optional */
  /* IMPLEMENT: Optional: further endpoints whose halt every mend clears before resume, your command endpoints say: a
   * break can halt them too. Clear halts and resume run on the capture thread; send nothing on these endpoints from
   * another thread during a capture. NULL with 0: only the sample endpoint. */
  const uint8_t* clear_endpoints;
  size_t num_clear_endpoints;
} bitoscope_usb_resend;

/* IMPLEMENT: How bitoscope_stream_usb() streams your device's bulk IN endpoint into the sink. Fill it in (start
 * from all zeros); it is read during the call only. The SDK sizes the USB transfers itself: each holds about 0.1 s
 * of your device's data, rounded up to whole KiB, at most 2 MiB, so the first data arrives within about 0.2 s at any
 * rate, and about 0.5 s of it is in flight, about 0.13 s with resend set, 8 to 64 transfers: your device's memory
 * keeps what is in flight, so less of it leaves more memory for a break. Where Linux limits USB memory, automatic
 * transfers take at most three quarters of the limit (6 of 2 MiB at the usual 16 MiB). List
 * bitoscope_usb_stream_properties() after your logic analyzer's own properties (in "Diagnostics") to let the user set
 * size and count instead. */
typedef struct bitoscope_usb_stream {
  bitoscope_usb_device* device; /* IMPLEMENT: required: your device, as bitoscope_usb_open() gave it */
  uint8_t endpoint;              /* IMPLEMENT: required: the bulk IN endpoint your device sends samples on, 0x81 say */
  /* IMPLEMENT: Optional from here on: leave them 0. */
  void* user;                       /* IMPLEMENT: passed to every function below */
  bitoscope_usb_started_fn started; /* IMPLEMENT: NULL: you started your device before the call */
  /* IMPLEMENT: 1: what the endpoint holds is read and thrown away before any transfer is queued; bytes still
   * arriving after about 1 s of that fail the capture at sample 0, and the host retries it as start-up loss. That
   * second is enough for a buffer of 268 MB at 400 MB/s. With `stop` set, it is called first (see
   * bitoscope_usb_stop_fn). Use drain only when your device starts in `started`: the bytes of a device already started
   * would go too. */
  int drain;
  /* IMPLEMENT: 1: on Windows the sample endpoint gets WinUSB's RAW_IO policy while the stream runs, so the USB stack
   * keeps queued reads going back to back; without it a streaming device with a small FIFO (the FX2) overflows
   * between two reads at 4 MHz and above. Every transfer is then a multiple of the endpoint's packet size (this
   * SDK's sizes are multiples of 1024) and the driver makes no other transfer on the endpoint during the stream.
   * Ignored where there is no RAW_IO. 0: not asked for. */
  int raw_io;
  /* IMPLEMENT: Samples thrown away at the start of the stream (a settling time, say), rounded up to whole
   * units: 1 sample in BITOSCOPE_SAMPLE_MAJOR and a round of 8 in the other layouts. */
  uint64_t preroll_samples;
  /* IMPLEMENT: For a device that drops samples when its buffer is full and has no way to say so. What it must have
   * sampled by now, of what the capture wants, less all that has arrived lies in its buffer: this many bytes there
   * fail the capture. Set it a little below the size of that buffer: 2 MiB (one USB transfer) and what your device
   * samples in 10 ms below. A pause of the computer that the transfers in flight and the buffer bridge does not fail
   * it. The time counts from the call of `started`: start your device there. 0: not checked; never in a buffered
   * capture. */
  uint64_t lag_limit_bytes;
  const char* device_name; /* IMPLEMENT: names your device in messages ("DLA was disconnected"); NULL: "USB device" */
  bitoscope_usb_stop_fn stop; /* IMPLEMENT: NULL: nothing is called */
  /* IMPLEMENT: NULL: the SDK writes samples. Set: preroll_samples and lag_limit_bytes stay 0. */
  bitoscope_usb_deliver_fn deliver;
  bitoscope_usb_stalled_fn stalled; /* IMPLEMENT: NULL: a stall's reason is the SDK's alone */
  /* IMPLEMENT: 1: when the host's ring is full, the stream waits for room instead of failing the capture; it reads no
   * transfer meanwhile, so use it only when your device holds its data back while the host does not read (a device
   * with a large buffer of its own). If it drops samples once that buffer is full, set lag_limit_bytes too: it finds a
   * loss during the wait. 0: a full ring fails the capture where it filled. */
  int wait_for_room;
  /* IMPLEMENT: NULL: your device cannot send again, and a break of the stream (a transfer that ends with an error, the
   * device leaving USB, no transfer for the silence limit) fails the capture where it happened. */
  const bitoscope_usb_resend* resend;
  /* IMPLEMENT: 1: while the stream runs, a thread of lowest priority keeps one processor core out of its sleep states.
   * Some computers read USB too late when every core sleeps between two transfers, and a device with a small FIFO (the
   * FX2, say) then loses samples. It takes power, and no time from other programs. 0: no such thread. */
  int keep_core_awake;
  /* IMPLEMENT: 1: for a device that must be read from until it has stopped: at the end of the stream `stop` is called
   * while every transfer is in flight, and they are cancelled once it has returned. What still arrives is thrown away;
   * a transfer that it fills goes out again while `stop` waits for a USB request, for 3 s at most. `stop` then leaves
   * your device open and the sample endpoint alone. The call before a drain stays without transfers. 0: `stop` is
   * called once the last transfer came back. */
  uint64_t stop_while_reading;
} bitoscope_usb_stream;

#define bitoscope_stream_usb(sink, stream) bitoscope_stream_usb_sized((sink), (stream), sizeof(*(stream)))

void bitoscope_stream_usb_sized(bitoscope_sink* sink, const bitoscope_usb_stream* stream, size_t stream_size);

#ifdef __cplusplus
}
#endif

#endif
