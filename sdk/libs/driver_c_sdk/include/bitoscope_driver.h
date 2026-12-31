/*
 * SPDX-License-Identifier: MIT
 */

#ifndef BITOSCOPE_DRIVER_H
#define BITOSCOPE_DRIVER_H

#include <stddef.h>
#include <stdint.h>

#include "bitoscope_plugin_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* IMPLEMENT: Returned by a facet's command function: "I do not know this command". The host gets a refusal. */
#define BITOSCOPE_UNKNOWN_COMMAND (-110)

typedef struct bitoscope_device bitoscope_device;

int bitoscope_set_name(bitoscope_device* device, const char* name);

int bitoscope_set_serial_number(bitoscope_device* device, const char* serial_number);

/* IMPLEMENT: What an identify or open function returns when it cannot use the device now. The host shows the same
 * words for every driver and knows when waiting helps. Any other value but BITOSCOPE_OK (BITOSCOPE_ERROR, say)
 * is "other": give its text with bitoscope_reply_message(). */
#define BITOSCOPE_BUSY (-100)             /* IMPLEMENT: another program holds the device; the SDK tries once more */
#define BITOSCOPE_NO_PERMISSION (-101)    /* IMPLEMENT: the system denies your driver access to the device */
#define BITOSCOPE_FIRMWARE_LOADING (-102) /* IMPLEMENT: the device loads its firmware and will enumerate again; SDK waits */
#define BITOSCOPE_NOT_SUPPORTED (-103)    /* IMPLEMENT: your driver knows the device but does not serve it */

/* IMPLEMENT: What an open function reports while it works (bitoscope_report_progress()). */
#define BITOSCOPE_PROGRESS_OTHER 0              /* IMPLEMENT: say what in the detail */
#define BITOSCOPE_PROGRESS_FIRMWARE_LOADING 1   /* IMPLEMENT: the device's firmware is being loaded */
#define BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE 2 /* IMPLEMENT: the device left USB and will enumerate again */

/* IMPLEMENT: Each function the SDK calls on its main thread for a device in use returns within this many ms:
 * prepare, apply_properties, apply_during_capture, a generator's start, stop and configure, and command. The host
 * waits no longer for the answer and ends a driver that gives none. Work that takes longer belongs on a thread of
 * yours: answer at once and tell the outcome with an event. */
#define BITOSCOPE_ANSWER_LIMIT_MS 5000

/* IMPLEMENT: Your driver has listed its devices, or has identified and opened the one it was started for, within
 * this many ms; the host ends a driver that takes longer. Each progress report of open starts the limit anew. */
#define BITOSCOPE_START_LIMIT_MS 30000

typedef struct bitoscope_progress bitoscope_progress;
typedef struct bitoscope_found_devices bitoscope_found_devices;
typedef struct bitoscope_finder bitoscope_finder;

/* IMPLEMENT: The transport a device connects through: what your driver description declares (`transport`), and
 * what each device was found on (bitoscope_found_device's `transport`). One value per transport, the same
 * everywhere; a new transport is a new value.
 *   BITOSCOPE_TRANSPORT_NONE     no connection at all (a simulation); a found device: no place given.
 *   BITOSCOPE_TRANSPORT_USB      USB: give bitoscope_usb_finder(); the SDK finds the devices, no connection.
 *   BITOSCOPE_TRANSPORT_SERIAL   a serial port: the host gives its name (bitoscope_connection's serial_port).
 *   BITOSCOPE_TRANSPORT_NETWORK  a network address and usually a port (bitoscope_connection's network_). */
typedef enum bitoscope_transport {
  BITOSCOPE_TRANSPORT_NONE = 0,
  BITOSCOPE_TRANSPORT_USB = 1,
  BITOSCOPE_TRANSPORT_SERIAL = 2,
  BITOSCOPE_TRANSPORT_NETWORK = 3
} bitoscope_transport;

/* IMPLEMENT: The connection the host gave a SERIAL or NETWORK driver (--serial-port, --network-address,
 * --network-port): NULL and 0 where none was given. */
typedef struct bitoscope_connection {
  const char* network_address;
  uint16_t network_port;
  const char* serial_port;
} bitoscope_connection;

typedef struct bitoscope_serial_location {
  const char* port; /* IMPLEMENT: the name you open the port by: "/dev/ttyACM0", "COM3" */
} bitoscope_serial_location;

typedef struct bitoscope_network_location {
  const char* address; /* IMPLEMENT: a host name or an IP address */
  uint16_t port;       /* IMPLEMENT: 0: none */
} bitoscope_network_location;

/* IMPLEMENT: The device an identify, open or held check is about, as the SDK found it, valid during the
 * call. The SDK copies a device your enumerate function adds, and gives it back to the other functions as it was
 * given. */
typedef struct bitoscope_found_device {
  const char* id;                         /* IMPLEMENT: the device's id: the user selects the device by it */
  const bitoscope_connection* connection; /* IMPLEMENT: never NULL; ignored when you add a device */
  /* IMPLEMENT: What the device was found on, and where: its place in its transport's own form, read with that
   * transport's function (bitoscope_usb_location_of(), bitoscope_serial_location_of(),
   * bitoscope_network_location_of()). NONE: no place given. */
  bitoscope_transport transport;
  const uint8_t* place;
  size_t place_size;
  /* IMPLEMENT: Optional: changes each time the device appears anew (it enumerated again, restarted, was plugged
   * in again), and the SDK then identifies it again. NULL or "": it keeps its appearance while present. */
  const char* appearance_key;
} bitoscope_found_device;

/* IMPLEMENT: Required unless your driver gives a finder: adds every device present, by its id with
 * bitoscope_add_found_device(), or with its place and appearance key with bitoscope_add_serial_device() and the
 * like, and returns BITOSCOPE_OK (none at all is fine). Any other value: your driver could not look for devices.
 * Identify gives each device its name and facets. */
typedef int (*bitoscope_enumerate_fn)(void* user, const bitoscope_connection* connection,
                                      bitoscope_found_devices* found);

/* IMPLEMENT: Required: describes the device the SDK found (`found`) in `device`, which the SDK made with its id:
 * its name with bitoscope_set_name() (none: its generic name), optionally its serial number, and its facets with
 * bitoscope_add_logic_analyzer(device, &analyzer, reply) and the rest; returns BITOSCOPE_OK. A facet the SDK
 * refuses gives the SDK's reason in `reply`, so returning BITOSCOPE_ERROR then shows it. It may open the device
 * briefly to ask it.
 * When it cannot, it returns BITOSCOPE_BUSY, BITOSCOPE_NO_PERMISSION, BITOSCOPE_FIRMWARE_LOADING or
 * BITOSCOPE_NOT_SUPPORTED, or another value with its text given by bitoscope_reply_message(reply, ...); what it
 * described is then dropped. The SDK calls it each time the device appears, and before every session. It may take its
 * time over a device that does not answer, within BITOSCOPE_START_LIMIT_MS: each device is asked on a thread of its
 * own, so several calls run at once, never two for one appearance of a device. Guard what these calls share with a
 * lock. */
typedef int (*bitoscope_identify_fn)(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                                     bitoscope_reply* reply);

/* IMPLEMENT: Optional: opens the device for the session, after identify described it in `device`, and keeps it
 * until close. It may set `device`'s name and serial number again (read from the opened device); its facets are
 * identify's. `*session` starts as your driver's `user`: set it to what the functions of the device's facets
 * (capture, prepare, apply_during_capture, the generator's) get as their first argument, and close frees. Returns
 * BITOSCOPE_OK, or a value as identify does. While it works it may report progress with
 * bitoscope_report_progress(progress, ...) (valid during the call): the host shows each report and waits on, for
 * BITOSCOPE_START_LIMIT_MS from the last one.
 * A device that leaves USB while it is opened and comes back (your function restarts it, say) needs a report of
 * BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE each time, before it is back: without it the program takes the device for one
 * that was pulled out and plugged in again, and opens it once more, each time.
 * NULL: those functions get your driver's `user`, and your capture opens the device. */
typedef int (*bitoscope_open_fn)(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                                 bitoscope_progress* progress, void** session, bitoscope_reply* reply);

/* IMPLEMENT: Optional, with open: releases what open kept, and frees `session`. Called once, when the session
 * ends, after an open that returned BITOSCOPE_OK, also when the host's handshake was refused. NULL: nothing is
 * called. */
typedef void (*bitoscope_close_fn)(void* user, void* session);

/* IMPLEMENT: Optional: says, without using the device, whether another program holds it: BITOSCOPE_BUSY for
 * held, BITOSCOPE_OK for free. It decides for every device of your driver. NULL: devices your finder finds get
 * its own check; those your enumerate function adds count as free. The SDK calls neither identify nor
 * open for a device whose check finds it held or without permission. */
typedef int (*bitoscope_held_check_fn)(void* user, const bitoscope_found_device* device);

/* IMPLEMENT: Your driver. Fill this in (start from all zeros) and pass it to bitoscope_run_driver() from main();
 * the SDK copies it, so it can live on the stack, and the arrays it points to must live while it runs. */
typedef struct bitoscope_driver {
  const char* display_name;                /* IMPLEMENT: required: your driver's name, as users see it */
  /* IMPLEMENT: Required: your driver's version as X.Y.Z with an optional suffix: "1.0.0", "1.2.3-beta",
   * "2.0.3-alpha01". Three numbers without leading zeros; then "-" and letters, digits and dots (at most 32
   * characters in all). */
  const char* version;
  bitoscope_transport transport; /* IMPLEMENT: required: the transport your finder needs, if you give one */
  /* IMPLEMENT: Required: how your devices are found, ONE of these: a finder the SDK made (bitoscope_usb_finder()
   * for USB products; it must live while the driver runs), or your own enumerate function. */
  const bitoscope_finder* finder;
  bitoscope_enumerate_fn enumerate;
  bitoscope_identify_fn identify; /* IMPLEMENT: required */
  /* IMPLEMENT: Optional from here on: leave them 0. */
  void* user; /* IMPLEMENT: passed to every function of this struct; without open, the session of every device */
  bitoscope_open_fn open;
  bitoscope_close_fn close;
  bitoscope_held_check_fn held_check;
} bitoscope_driver;

#define bitoscope_run_driver(argc, argv, driver) \
  bitoscope_run_driver_sized((argc), (argv), (driver), sizeof(*(driver)))

int bitoscope_run_driver_sized(int argc, char** argv, const bitoscope_driver* driver, size_t driver_size);

void bitoscope_free_finder(bitoscope_finder* finder);

int bitoscope_add_found_device(bitoscope_found_devices* found, const char* id);

int bitoscope_add_serial_device(bitoscope_found_devices* found, const char* id,
                                const bitoscope_serial_location* location, const char* appearance_key);

int bitoscope_add_network_device(bitoscope_found_devices* found, const char* id,
                                 const bitoscope_network_location* location, const char* appearance_key);

int bitoscope_serial_location_of(const bitoscope_found_device* device, bitoscope_serial_location* location);

int bitoscope_network_location_of(const bitoscope_found_device* device, bitoscope_network_location* location);

#define bitoscope_add_located_device(found, device) \
  bitoscope_add_located_device_sized((found), (device), sizeof(*(device)))

int bitoscope_add_located_device_sized(bitoscope_found_devices* found, const bitoscope_found_device* device,
                                       size_t device_size);

int bitoscope_report_progress(bitoscope_progress* progress, int code, const char* detail);

typedef struct bitoscope_sink bitoscope_sink;

/* IMPLEMENT: How your device's bytes hold its samples: the layout.
 *   BITOSCOPE_SAMPLE_MAJOR   (the default) one sample after another; in each, the channels your bytes carry in
 *                            mask order, the lowest at bit 0 of the first byte, the next at bit 1, and so on;
 *                            bits and bytes after them are not read.
 *   BITOSCOPE_CHANNEL_MAJOR  rounds of 8 samples; in each, one byte for each channel your bytes carry, in mask
 *                            order, holding 8 consecutive samples of that channel, the first in bit 0; bytes
 *                            after them are not read.
 *   BITOSCOPE_PACKED_SAMPLES 4 channels, two samples in one byte, the earlier one in bits 0 to 3; in each, the
 *                            channels your bytes carry in mask order, the lowest first. 8 samples are a round of 4
 *                            bytes.
 * A write takes whole rounds: the samples after its last one in the same round are not read, and the next write
 * begins a new round. */
#define BITOSCOPE_SAMPLE_MAJOR 0
#define BITOSCOPE_CHANNEL_MAJOR 1
#define BITOSCOPE_PACKED_SAMPLES 2

/* IMPLEMENT: The bytes your device sends: write them as they come, and the SDK keeps the capture's channels, in
 * mask order (the lowest captured channel becomes channel 0). Start from all zeros: sample-major, every channel,
 * as few bytes as they take. */
typedef struct bitoscope_device_bytes {
  int layout; /* IMPLEMENT: BITOSCOPE_SAMPLE_MAJOR, BITOSCOPE_CHANNEL_MAJOR or BITOSCOPE_PACKED_SAMPLES */
  /* IMPLEMENT: The channels the bytes carry: those of the capture's channel_mask and any others. 0: every channel
   * of your logic analyzer. */
  uint32_t channel_mask;
  /* IMPLEMENT: Bytes from one sample to the next (sample-major) or from one round to the next (channel-major).
   * 0: as few as the channels take, (n + 7) / 8 a sample or n a round for n channels. Packed samples have no gap: 0. */
  uint32_t stride_bytes;
} bitoscope_device_bytes;

/* IMPLEMENT: A property's type. */
#define BITOSCOPE_PROPERTY_INTEGER 0     /* IMPLEMENT: an int64 */
#define BITOSCOPE_PROPERTY_DECIMAL 1     /* IMPLEMENT: fixed point: an int64 with `digits` decimals (1.60 V is 160) */
#define BITOSCOPE_PROPERTY_BOOLEAN 2     /* IMPLEMENT: on or off */
#define BITOSCOPE_PROPERTY_ENUMERATION 3 /* IMPLEMENT: one of a list of items: names, or numbers in the unit */

/* IMPLEMENT: What a value measures: only the quantity, never milli or mega - the host chooses the prefix. */
#define BITOSCOPE_UNIT_NONE 0
#define BITOSCOPE_UNIT_VOLT 1
#define BITOSCOPE_UNIT_SECOND 2 /* IMPLEMENT: a time or a period */
#define BITOSCOPE_UNIT_HERTZ 3
#define BITOSCOPE_UNIT_PERCENT 4
#define BITOSCOPE_UNIT_SAMPLES 5

/* IMPLEMENT: How a boolean is shown. */
#define BITOSCOPE_BOOLEAN_ON_OFF 0
#define BITOSCOPE_BOOLEAN_ENABLE_DISABLE 1

/* IMPLEMENT: One property of a facet: fill in an array of them (each from all zeros) and point your facet's
 * properties at it. The SDK copies them and every text and array they point to. This struct never grows: the SDK
 * reads your arrays of it as they are. */
typedef struct bitoscope_property {
  const char* id;   /* IMPLEMENT: never shown; unique in the facet: how a value names its property */
  const char* name; /* IMPLEMENT: shown to the user */
  int type;         /* IMPLEMENT: BITOSCOPE_PROPERTY_... */
  /* IMPLEMENT: Optional from here on: leave them 0. */
  const char* help;  /* IMPLEMENT: a tooltip */
  const char* group; // IMPLEMENT: the named group it sits in, e.g. "Outputs/PWM output 0" (groups nest with '/'); NULL or "": at the top
  int unit;          /* IMPLEMENT: BITOSCOPE_UNIT_... */
  int changeable_during_capture; /* IMPLEMENT: 1: the host may set it while the logic analyzer captures */
  uint32_t digits;   /* IMPLEMENT: a decimal's decimals, or a number enumeration's; at most 18 */
  /* IMPLEMENT: An integer's or a decimal's limits, inclusive, in its own encoding (fixed point for a decimal). */
  int has_minimum;
  int64_t minimum;
  int has_maximum;
  int64_t maximum;
  int64_t default_value; // IMPLEMENT: an integer's, decimal's (fixed point) or boolean's (0 or 1) default; outside the limits: nearest limit
  int boolean_style;     /* IMPLEMENT: BITOSCOPE_BOOLEAN_ON_OFF or BITOSCOPE_BOOLEAN_ENABLE_DISABLE */
  /* IMPLEMENT: An enumeration's items: names, OR numbers in the unit with `digits` (500 MHz in hertz with 0
   * digits: 500000000). Set one of the two arrays. */
  const char* const* item_names;
  const int64_t* item_numbers;
  size_t num_items;
  uint32_t default_index; /* IMPLEMENT: an enumeration's default item; past the end: the first */
} bitoscope_property;

/* IMPLEMENT: One property's value: what a capture and an apply function receive. Which of
 * the three value fields counts is the property's type; the other two are 0. This struct never grows:
 * the SDK hands out arrays of it. */
typedef struct bitoscope_property_value {
  const char* id;      /* IMPLEMENT: the property's id, as you gave it */
  int64_t integer;     // IMPLEMENT: BITOSCOPE_PROPERTY_INTEGER, and BITOSCOPE_PROPERTY_DECIMAL in fixed point: 1.60 with 2 digits is 160
  int boolean;         /* IMPLEMENT: BITOSCOPE_PROPERTY_BOOLEAN: 0 or 1 */
  uint32_t enum_index; /* IMPLEMENT: BITOSCOPE_PROPERTY_ENUMERATION: the index of the chosen item */
} bitoscope_property_value;

/* IMPLEMENT: What the host asked for. The SDK has checked it against your bitoscope_logic_analyzer: the mask
 * has no channel above your logic analyzer's num_channels - 1, the rate is one you listed, and it is not
 * above your rate ceiling for this many channels or for these channels. */
typedef struct bitoscope_capture {
  uint64_t sample_rate_milli_hz; /* IMPLEMENT: 1 MHz is 1000000000 */
  uint32_t channel_mask;         /* IMPLEMENT: bit c set: channel c is captured */
  uint32_t num_captured_channels; /* IMPLEMENT: how many bits channel_mask has set: the channels in a sample */
  uint64_t sample_limit;         /* IMPLEMENT: how many samples to capture; 0: until the host says STOP */
  int buffered;                  // IMPLEMENT: 0: stream samples as they come. 1: device captures into its own memory; write it out at STOP or the limit
  /* IMPLEMENT: The current value of EVERY property of the logic analyzer (its properties), in the order the
   * host lists them (depth first through the groups): a property the host never set has its default. None:
   * NULL and 0. Valid until the capture function returns; read one by its id with bitoscope_property_integer(),
   * bitoscope_property_boolean() or bitoscope_property_enum_index(). An id your analyzer does not have reads
   * as 0, and the SDK logs an error naming it. */
  const bitoscope_property_value* properties;
  size_t num_properties;
} bitoscope_capture;

int64_t bitoscope_property_integer(const bitoscope_capture* capture, const char* id);
int bitoscope_property_boolean(const bitoscope_capture* capture, const char* id);
uint32_t bitoscope_property_enum_index(const bitoscope_capture* capture, const char* id);

/* IMPLEMENT: Captures: writes samples until a write answers BITOSCOPE_CAPTURE_OVER, then returns. When the device
 * fails, it says why with bitoscope_fail_capture() (or bitoscope_device_gone() when it is unplugged) and returns:
 * that is the only way to fail a capture. Returning before a write answered BITOSCOPE_CAPTURE_OVER fails the
 * capture too, and the SDK says so. Before its first write it may describe this capture's bytes with
 * bitoscope_set_device_bytes(), when only the device's first data tells them. Runs on a capture thread of the
 * SDK's, one capture at a time. Use `sink` from one thread at a time, this one or one that this function joins; only
 * bitoscope_stopping() may be asked from any thread. `session` is what open gave. */
typedef void (*bitoscope_capture_fn)(void* session, const bitoscope_capture* capture, bitoscope_sink* sink);

/* IMPLEMENT: Optional: prepares a START before the capture begins, on the SDK's main thread, within
 * BITOSCOPE_ANSWER_LIMIT_MS, after the SDK's own checks of the mask, the rate and the ring. BITOSCOPE_OK starts
 * the capture; anything else refuses the START - the capture function is not called - with the reason you give
 * with bitoscope_reply_message(reply, ...). Here bitoscope_set_device_bytes() may describe this capture's bytes in
 * place of your analyzer's device_bytes; bitoscope_max_chunk_samples(), bitoscope_sample_bytes() and
 * bitoscope_ring_fill() work too. Writing samples does not: that is the capture function's. After it the
 * SDK refuses a START whose ring slot cannot hold one sample of the captured channels, or one round where the
 * layout has rounds. */
typedef int (*bitoscope_prepare_fn)(void* session, const bitoscope_capture* capture, bitoscope_sink* sink,
                                    bitoscope_reply* reply);

/* IMPLEMENT: Optional: values the host set (setProperties) for a signal generator's or a custom facet's
 * properties, on the SDK's main thread, within BITOSCOPE_ANSWER_LIMIT_MS, for every request the SDK accepted: they
 * take effect at once. The SDK
 * has checked every value against the facet's properties already - its type, its limits, an enumeration's
 * items, and "cannot change during a capture" - and takes a request whole or not at all. `capturing` is 1
 * while this device's logic analyzer captures (from an accepted START to the STOP after it). BITOSCOPE_OK:
 * the values become current. Anything else refuses the whole request, and the previous values stay; give
 * the reason with bitoscope_reply_message() and the property it is about with
 * bitoscope_reply_refused_property() (without one, the request's first value is named). */
typedef int (*bitoscope_apply_properties_fn)(void* session, const bitoscope_property_value* values,
                                             size_t num_values, int capturing, bitoscope_reply* reply);

/* IMPLEMENT: Optional: values the host set for a logic analyzer's properties WHILE it captures, on the SDK's main
 * thread, within BITOSCOPE_ANSWER_LIMIT_MS, only for properties that may change during a capture: they take effect
 * at once. Checked and taken as by an apply function (bitoscope_apply_properties_fn). Between captures the SDK takes the values itself,
 * and they reach you at the next START, in bitoscope_capture's properties. */
typedef int (*bitoscope_apply_during_capture_fn)(void* session, const bitoscope_property_value* values,
                                                 size_t num_values, bitoscope_reply* reply);

// IMPLEMENT: A preset for one channel in the host's waveform view: the name on the lead and its colour. Passed as arrays.
typedef struct bitoscope_channel_preset {
  uint32_t channel;     /* IMPLEMENT: 0 to num_channels - 1, each channel at most once */
  const char* name;     /* IMPLEMENT: NULL or "": none */
  const char* color_id; /* IMPLEMENT: one of the host's 32 channel colours, "color-1" to "color-32"; NULL or "": none */
} bitoscope_channel_preset;

/* IMPLEMENT: A group of channels and the highest rate of a capture that stays within it. Passed as arrays. */
typedef struct bitoscope_rate_group {
  uint32_t channel_mask;          /* IMPLEMENT: bit c set: channel c is in the group */
  uint64_t rate_ceiling_milli_hz; /* IMPLEMENT: at least your lowest listed rate */
} bitoscope_rate_group;

/* IMPLEMENT: Fill this in (start from all zeros) and pass it to bitoscope_add_logic_analyzer(). The SDK copies
 * it, so it can live on the stack. */
typedef struct bitoscope_logic_analyzer {
  uint32_t num_channels;                /* IMPLEMENT: channels the device has, 1 to 32 */
  const uint64_t* sample_rates_milli_hz; /* IMPLEMENT: the rates it can capture at */
  size_t num_sample_rates;
  bitoscope_capture_fn capture;
  /* IMPLEMENT: Optional from here on: leave them 0. */
  bitoscope_device_bytes device_bytes; /* IMPLEMENT: every capture's bytes, unless prepare describes others */
  bitoscope_prepare_fn prepare; /* IMPLEMENT: NULL: every START that passes the SDK's checks is captured */
  /* IMPLEMENT: The highest rate for each number of selected channels: entry i is the ceiling for i + 1
   * channels - exactly num_channels entries, each at least your lowest listed rate, so every number
   * of channels has a rate. A START above the ceiling for its number of channels is refused before
   * your prepare function. NULL and 0: every rate works with every number of channels. */
  const uint64_t* rate_ceilings_milli_hz;
  size_t num_rate_ceilings;
  uint64_t default_sample_rate_milli_hz; // IMPLEMENT: the rate a user interface starts with; 0, or one you did not list: your first listed rate
  const bitoscope_channel_preset* channel_presets; /* IMPLEMENT: for the host's waveform view; NULL: none */
  size_t num_channel_presets;
  bitoscope_apply_during_capture_fn apply_during_capture; /* IMPLEMENT: NULL: every checked request is taken */
  /* IMPLEMENT: Why your device has its rate ceilings, shown after the SDK's refusal of a rate above one ("above
   * 2 Gbit/s it loses samples"). NULL: the refusal names the ceiling only. */
  const char* rate_ceiling_reason;
  /* IMPLEMENT: The logic analyzer's settings (bitoscope_property), for the host's setProperties and in each
   * capture's properties. NULL and 0: none. */
  const bitoscope_property* properties;
  size_t num_properties;
  /* IMPLEMENT: No sample written for this long, after the first one, fails a streaming capture as stalled: the SDK
   * makes bitoscope_stopping() and bitoscope_capture_failed() answer 1, and the capture ends as failed where its
   * samples end. Not before the first write (the host retries a start that delivers nothing), not while waiting for
   * room in the ring, not after STOP, never in a buffered capture. While bitoscope_stream_usb() streams it is the limit for no transfer completing,
   * from the stream's start. 0: none, and while bitoscope_stream_usb() streams 3 transfer periods, at least 1 s;
   * BITOSCOPE_NO_SILENCE_LIMIT: never. */
  uint32_t silence_limit_ms;
  /* IMPLEMENT: For a device whose highest rate depends on WHICH channels are captured, not only on how many, such as
   * 1.4 GHz on channels 0 to 3, 800 MHz on 0 to 7 and 200 MHz on 0 to 31. The ceiling of a capture is the highest one
   * among the groups that hold all its channels; with rate_ceilings_milli_hz too, the lower of both counts. A START
   * above it is refused before your prepare function. One group holds every channel, and no two hold the same
   * channels. NULL and 0: it does not matter which channels are captured. */
  const bitoscope_rate_group* rate_groups;
  size_t num_rate_groups;
} bitoscope_logic_analyzer;

/* IMPLEMENT: A silence_limit_ms that is never reached. */
#define BITOSCOPE_NO_SILENCE_LIMIT 0xFFFFFFFFu

/* IMPLEMENT: Your capture function returns within this many ms of STOP. When it does not, the SDK answers STOP as
 * failed and refuses every START until it returns; when the host has gone, the SDK ends your program after it. */
#define BITOSCOPE_STOP_LIMIT_MS 4500

#define bitoscope_add_logic_analyzer(device, analyzer, reply) \
  bitoscope_add_logic_analyzer_sized((device), (analyzer), sizeof(*(analyzer)), (reply))

#define BITOSCOPE_CAPTURE_OVER (-120)

int bitoscope_write_samples(bitoscope_sink* sink, const void* samples, uint64_t num_samples);

int bitoscope_write_samples_now(bitoscope_sink* sink, const void* samples, uint64_t num_samples);

int bitoscope_write_runs(bitoscope_sink* sink, const void* payload, uint64_t payload_bytes, uint64_t num_samples);

void* bitoscope_begin_samples(bitoscope_sink* sink, uint64_t max_samples, int wait);
int bitoscope_commit_samples(bitoscope_sink* sink, uint64_t num_samples);

uint64_t bitoscope_max_chunk_samples(const bitoscope_sink* sink);

uint64_t bitoscope_slot_bytes(const bitoscope_sink* sink);

uint64_t bitoscope_sample_bytes(const bitoscope_sink* sink, uint64_t num_samples);

int bitoscope_stopping(const bitoscope_sink* sink);

int bitoscope_capture_failed(const bitoscope_sink* sink);

void bitoscope_fail_capture(bitoscope_sink* sink, const char* reason);

void bitoscope_device_gone(bitoscope_sink* sink, const char* reason);

int bitoscope_set_device_bytes(bitoscope_sink* sink, const bitoscope_device_bytes* bytes);

int bitoscope_ring_fill(const bitoscope_sink* sink, uint64_t* high_water_slots, uint64_t* slot_count);

/* IMPLEMENT: A waveform in a command: its name and its parameters exactly as the host sent them. Valid during
 * the call it is passed to. */
typedef struct bitoscope_waveform {
  const char* name;   /* IMPLEMENT: "square", "sine", ...; never NULL. "" in a start: what the last configure set */
  const void* params; /* IMPLEMENT: read a square wave's with bitoscope_read_square_wave(); NULL: none */
  size_t params_size;
} bitoscope_waveform;

typedef struct bitoscope_square_wave {
  uint64_t frequency_milli_hz; /* IMPLEMENT: never 0 */
  uint32_t duty_percent;       /* IMPLEMENT: 0 to 100 */
} bitoscope_square_wave;

int bitoscope_read_square_wave(const bitoscope_waveform* waveform, bitoscope_square_wave* square,
                               bitoscope_reply* reply);

/* IMPLEMENT: Start: turns the outputs in `channel_mask` on with `waveform` (an empty name: what configure set).
 * Configure: sets their waveform without turning them on. BITOSCOPE_OK: done; anything else: failed.
 * Either way bitoscope_reply_message(reply, ...) gives the host a message: what was done, or why not. It returns
 * within BITOSCOPE_ANSWER_LIMIT_MS. */
typedef int (*bitoscope_generator_output_fn)(void* session, uint32_t channel_mask,
                                             const bitoscope_waveform* waveform, bitoscope_reply* reply);

/* IMPLEMENT: Stop: turns the outputs in `channel_mask` off. The status, the reply and the limit are as above. */
typedef int (*bitoscope_generator_stop_fn)(void* session, uint32_t channel_mask, bitoscope_reply* reply);

/* IMPLEMENT: Fill this in (start from all zeros) and pass it to bitoscope_add_signal_generator(). The SDK copies
 * it and the waveform names, so it can live on the stack. */
typedef struct bitoscope_signal_generator {
  uint32_t num_channels; /* IMPLEMENT: outputs the device has, 1 to 32 */
  bitoscope_generator_output_fn start;
  bitoscope_generator_stop_fn stop;
  bitoscope_generator_output_fn configure;
  /* IMPLEMENT: Optional from here on: leave them 0. */
  const char* const* waveforms;    /* IMPLEMENT: the waveform names the outputs can make, e.g. "square" */
  size_t num_waveforms;
  uint64_t min_frequency_milli_hz; /* IMPLEMENT: advisory bounds, for a user interface */
  uint64_t max_frequency_milli_hz;
  int supports_synchronized_start; /* IMPLEMENT: 1: several outputs in one start begin as one atomic operation */
  bitoscope_apply_properties_fn apply_properties; /* IMPLEMENT: NULL: every checked request is taken */
  const bitoscope_property* properties; /* IMPLEMENT: the outputs' settings (frequency, on or off); NULL and 0: none */
  size_t num_properties;
  /* IMPLEMENT: 1: the outputs cannot change while the logic analyzer captures, because the device does one thing at a
   * time. The SDK then answers every command to the generator with a refusal until the capture is over, and your
   * functions are not called; none of `properties` may be changeable_during_capture. */
  uint64_t locked_during_capture;
} bitoscope_signal_generator;

#define bitoscope_add_signal_generator(device, generator, reply) \
  bitoscope_add_signal_generator_sized((device), (generator), sizeof(*(generator)), (reply))

/* IMPLEMENT: Handles one command to your facet: `payload` is the command as the host sent it (your facet's own
 * format). Return BITOSCOPE_OK (done), BITOSCOPE_UNKNOWN_COMMAND (the host gets a refusal), or
 * anything else (failed), within BITOSCOPE_ANSWER_LIMIT_MS. Add a message or a payload to the answer with
 * bitoscope_reply_*(). */
typedef int (*bitoscope_command_fn)(void* session, const void* payload, size_t payload_size,
                                    bitoscope_reply* reply);

typedef struct bitoscope_facet {
  const char* name; /* IMPLEMENT: e.g. "vendor.power_supply" */
  bitoscope_command_fn command;
  /* IMPLEMENT: Optional from here on: leave them 0. */
  uint32_t version_major; /* IMPLEMENT: the facet's own version; 0 counts as 1 */
  uint32_t version_minor;
  const char* const* capabilities; /* IMPLEMENT: names of optional features, for the host */
  size_t num_capabilities;
  const void* info; /* IMPLEMENT: a description in your facet's own format, sent to the host as is */
  size_t info_size;
  /* IMPLEMENT: 0: the facet is the same in every protocol version. N: this registration is used only when the
   * host and the driver agree on protocol major version N, and there it replaces a registration of
   * the same name and facet version made with 0. Registering one makes the driver offer protocol
   * version N. Leave it 0 unless a new protocol version changed this facet. */
  uint32_t protocol_major;
  bitoscope_apply_properties_fn apply_properties; /* IMPLEMENT: NULL: every checked request is taken */
  const bitoscope_property* properties; /* IMPLEMENT: the facet's settings; NULL and 0: none */
  size_t num_properties;
} bitoscope_facet;

#define bitoscope_add_facet(device, facet, reply) bitoscope_add_facet_sized((device), (facet), sizeof(*(facet)), (reply))

int bitoscope_reply_payload(bitoscope_reply* reply, const void* payload, size_t payload_size);

int bitoscope_reply_refused_property(bitoscope_reply* reply, const char* id);

int bitoscope_send_event(const char* facet, const void* payload, size_t payload_size);


int bitoscope_add_logic_analyzer_sized(bitoscope_device* device, const bitoscope_logic_analyzer* analyzer,
                                       size_t analyzer_size, bitoscope_reply* reply);
int bitoscope_add_signal_generator_sized(bitoscope_device* device, const bitoscope_signal_generator* generator,
                                         size_t generator_size, bitoscope_reply* reply);
int bitoscope_add_facet_sized(bitoscope_device* device, const bitoscope_facet* facet, size_t facet_size,
                              bitoscope_reply* reply);

#ifdef __cplusplus
}
#endif

#endif
