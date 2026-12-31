/*
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "bitoscope_driver.h"
#include "bitoscope_plugin_common_cpp.h"

namespace bitoscope::plugin {

// IMPLEMENT: How your device's bytes hold its samples: the layout (bitoscope_driver.h).
enum class Layout : int {
  sampleMajor = BITOSCOPE_SAMPLE_MAJOR,
  channelMajor = BITOSCOPE_CHANNEL_MAJOR,
  packedSamples = BITOSCOPE_PACKED_SAMPLES,
};

// IMPLEMENT: The bytes your device sends: bitoscope_device_bytes's fields of the same names (bitoscope_driver.h).
struct DeviceBytes {
  Layout layout = Layout::sampleMajor;
  uint32_t channelMask = 0;
  uint32_t strideBytes = 0;
};

// IMPLEMENT: What a value measures: only the quantity, never milli or mega.
enum class Unit : int {
  none = BITOSCOPE_UNIT_NONE,
  volt = BITOSCOPE_UNIT_VOLT,
  second = BITOSCOPE_UNIT_SECOND,
  hertz = BITOSCOPE_UNIT_HERTZ,
  percent = BITOSCOPE_UNIT_PERCENT,
  samples = BITOSCOPE_UNIT_SAMPLES,
};

enum class BooleanStyle : int {
  onOff = BITOSCOPE_BOOLEAN_ON_OFF,
  enableDisable = BITOSCOPE_BOOLEAN_ENABLE_DISABLE,
};

// IMPLEMENT: The four types; limits are inclusive, nullopt is no limit. A default outside the limits becomes the
// nearest limit.
struct IntegerType {
  std::optional<int64_t> minimum;
  std::optional<int64_t> maximum;
  int64_t defaultValue = 0;
};
// IMPLEMENT: Fixed point: an int64 with `digits` decimals (1.60 V with 2 digits is 160); limits and default too.
struct DecimalType {
  uint32_t digits = 0;
  std::optional<int64_t> minimum;
  std::optional<int64_t> maximum;
  int64_t defaultValue = 0;
};
struct BooleanType {
  bool defaultValue = false;
  BooleanStyle style = BooleanStyle::onOff;
};
// IMPLEMENT: Items are names, OR numbers in the property's unit with `digits`: fill one of the two.
struct EnumerationType {
  std::vector<std::string> names;
  std::vector<int64_t> numbers;
  uint32_t digits = 0;
  uint32_t defaultIndex = 0;  // IMPLEMENT: past the end: the first item
};
using PropertyType = std::variant<IntegerType, DecimalType, BooleanType, EnumerationType>;

struct Property {
  std::string id;    // IMPLEMENT: never shown; unique in the facet
  std::string name;  // IMPLEMENT: shown
  PropertyType type;
  Unit unit = Unit::none;
  bool changeableDuringCapture = false;
  std::string help;  // IMPLEMENT: a tooltip
};

struct PropertyNode;

// IMPLEMENT: A named group (e.g. "PWM output 0"). Its name may not contain '/'. A group with no property in it
// is not listed.
struct PropertyGroup {
  std::string name;
  std::vector<PropertyNode> nodes;
};

struct PropertyNode {
  std::variant<Property, PropertyGroup> node;
};

// IMPLEMENT: One property's value. Which field counts is its type: `integer` for an integer and a decimal (fixed
// point), `boolean`, or `enumIndex` (the chosen item's index).
struct PropertyValue {
  std::string id;
  int64_t integer = 0;
  bool boolean = false;
  uint32_t enumIndex = 0;
};

// IMPLEMENT: Why an applyProperties() or applyDuringCapture() refused a request, and which property it is about (empty: the request's
// first value).
struct PropertyRefusal {
  std::string propertyId;
  std::string reason;
};

// IMPLEMENT: A preset for one channel in the host's waveform view: bitoscope_channel_preset's fields.
struct ChannelPreset {
  uint32_t channel = 0;
  std::string name;
  std::string colorId;
};

// IMPLEMENT: A group of channels and the highest rate of a capture within it: bitoscope_rate_group's fields.
struct RateGroup {
  uint32_t channelMask = 0;
  uint64_t rateCeilingMilliHz = 0;
};

// IMPLEMENT: What the host asked for: bitoscope_capture's fields. Read a property's value by its id with integer(),
// boolean() or enumIndex(); an id your analyzer does not have reads as 0, and the SDK logs an error naming it.
struct Capture {
  uint64_t sampleRateMilliHz = 0;
  uint32_t channelMask = 0;
  uint32_t numCapturedChannels = 0;
  uint64_t sampleLimit = 0;
  bool buffered = false;
  std::map<std::string, PropertyValue, std::less<>> properties;

  int64_t integer(std::string_view id) const;
  bool boolean(std::string_view id) const;
  uint32_t enumIndex(std::string_view id) const;
};

struct RingFill {
  uint64_t highWaterSlots = 0;
  uint64_t slotCount = 0;
};

class Sink {
 public:
  explicit Sink(bitoscope_sink* sink) : sink_(sink) {}

  bool write(std::span<const uint8_t> samples, uint64_t numSamples);
  bool writeNow(std::span<const uint8_t> samples, uint64_t numSamples);
  bool writeRuns(std::span<const uint8_t> payload, uint64_t numSamples);
  std::span<uint8_t> begin(uint64_t maxSamples, bool wait);
  bool commit(uint64_t numSamples);
  uint64_t maxChunkSamples() const;
  uint64_t sampleBytes(uint64_t numSamples) const;
  uint64_t slotBytes() const;
  bool stopping() const;
  bool failed() const;
  void fail(std::string_view reason);
  void deviceGone(std::string_view reason);
  bool setDeviceBytes(const DeviceBytes& bytes);
  std::optional<RingFill> ringFill() const;

  bitoscope_sink* get() const { return sink_; }

 private:
  bitoscope_sink* sink_;
};

// IMPLEMENT: What a logic analyzer has, as identify describes it: bitoscope_logic_analyzer's fields of the same
// names (bitoscope_driver.h), the functions gone (they are LogicAnalyzer's) and the properties a tree.
struct LogicAnalyzerInfo {
  uint32_t numChannels = 0;
  std::vector<uint64_t> sampleRatesMilliHz;
  DeviceBytes deviceBytes;
  std::vector<PropertyNode> properties;
  std::vector<uint64_t> rateCeilingsMilliHz;
  uint64_t defaultSampleRateMilliHz = 0;
  std::vector<ChannelPreset> channelPresets;
  std::string rateCeilingReason;
  uint32_t silenceLimitMs = 0;
  std::vector<RateGroup> rateGroups;
};

class LogicAnalyzer {
 public:
  virtual ~LogicAnalyzer() = default;

  // IMPLEMENT: Values the host set WHILE A CAPTURE RUNS, of properties changeable during a capture, on the SDK's
  // main thread, within BITOSCOPE_ANSWER_LIMIT_MS: they take effect at once (bitoscope_apply_during_capture_fn).
  // Between captures the SDK takes the values itself; they reach prepare() and capture() in Capture. An error refuses the whole request and
  // the previous values stay. The default takes them.
  virtual std::expected<void, PropertyRefusal> applyDuringCapture(std::span<const PropertyValue> values);

  // IMPLEMENT: Prepares a START, on the SDK's main thread, within BITOSCOPE_ANSWER_LIMIT_MS, after the SDK's own
  // checks and before capture(): an error refuses the START with the error as its reason, and capture()
  // is not called. It may describe the capture's bytes (sink.setDeviceBytes()) and read sink.maxChunkSamples(); it does not write. The
  // default starts every capture.
  virtual std::expected<void, std::string> prepare(const Capture& capture, Sink& sink);

  // IMPLEMENT: The capture, on the SDK's capture thread: writes samples until a write answers false (the capture
  // is over), then returns {}. When the device fails, it returns the reason as its error (or calls
  // sink.fail(), or sink.deviceGone() when it is unplugged); an exception is such a failure, with its
  // what() as the reason. Returning before a write answered false fails the capture too, and the SDK
  // says so. Before its first write it may describe the capture's bytes (sink.setDeviceBytes()).
  virtual std::expected<void, std::string> capture(const Capture& capture, Sink& sink) = 0;
};

// IMPLEMENT: What the generator offers, as identify describes it: bitoscope_signal_generator's fields of the same
// names (bitoscope_driver.h), the functions gone (they are SignalGenerator's) and the properties a tree.
struct SignalGeneratorInfo {
  uint32_t numChannels = 0;
  std::vector<std::string> supportedWaveforms;
  uint64_t minFrequencyMilliHz = 0;
  uint64_t maxFrequencyMilliHz = 0;
  bool supportsSynchronizedStart = false;
  std::vector<PropertyNode> properties;
  bool lockedDuringCapture = false;
};

// IMPLEMENT: A waveform in a command: its name and its parameters exactly as the host sent them (a serialized
// <Name>WaveParams; decodeSquareWave() reads a square wave's).
struct Waveform {
  std::string name;  // IMPLEMENT: "square", "sine", ...; empty in a START: what the last CONFIGURE set
  std::vector<uint8_t> params;
};

struct SquareWave {
  uint64_t frequencyMilliHz = 0;
  uint32_t dutyPercent = 0;  // IMPLEMENT: 0 to 100
};

std::expected<SquareWave, std::string> decodeSquareWave(std::span<const uint8_t> params);

class SignalGenerator {
 public:
  virtual ~SignalGenerator() = default;

  // IMPLEMENT: Turns the outputs in `channelMask` on with `waveform` (an empty name: what CONFIGURE set), as all
  // functions of a generator within BITOSCOPE_ANSWER_LIMIT_MS.
  virtual std::expected<std::string, std::string> start(uint32_t channelMask, const Waveform& waveform) = 0;
  // IMPLEMENT: Turns the outputs in `channelMask` off.
  virtual std::expected<std::string, std::string> stop(uint32_t channelMask) = 0;
  // IMPLEMENT: Sets the outputs' waveform without turning them on.
  virtual std::expected<std::string, std::string> configure(uint32_t channelMask, const Waveform& waveform) = 0;

  // IMPLEMENT: Values the host set, checked by the SDK, on the SDK's main thread: they take effect at once.
  // `capturing`: the device's logic analyzer captures. An error refuses the whole request and the
  // previous values stay. The default takes them.
  virtual std::expected<void, PropertyRefusal> applyProperties(std::span<const PropertyValue> values, bool capturing);
};

// IMPLEMENT: A facet of your own, as identify describes it: bitoscope_facet's fields of the same names
// (bitoscope_driver.h), the command function gone: Session::command() answers its commands.
struct FacetInfo {
  std::string name;  // IMPLEMENT: e.g. "vendor.power_supply"
  uint32_t versionMajor = 1;
  uint32_t versionMinor = 0;
  std::vector<std::string> capabilities;
  std::vector<uint8_t> info;  // IMPLEMENT: a description in your facet's own format, sent to the host as is
};

// IMPLEMENT: What Session::command() answers, within BITOSCOPE_ANSWER_LIMIT_MS: ok false fails the command with the
// message; the payload is in your facet's own format.
struct CommandAnswer {
  bool ok = true;
  std::string message;
  std::vector<uint8_t> payload;
};

std::expected<void, std::string> sendEvent(std::string_view facet, std::span<const uint8_t> payload);

// IMPLEMENT: The device as identify describes it: the SDK made it with the found device's id. Open may set its name
// and serial number again; its facets are identify's. add() answers the SDK's reason when it refuses a facet.
class Device {
 public:
  explicit Device(bitoscope_device* device) : device_(device) {}

  bool setName(std::string_view name);
  bool setSerialNumber(std::string_view serialNumber);
  std::expected<void, std::string> add(const LogicAnalyzerInfo& analyzer);
  std::expected<void, std::string> add(const SignalGeneratorInfo& generator);
  std::expected<void, std::string> add(const FacetInfo& facet);

  bitoscope_device* get() const { return device_; }

 private:
  bitoscope_device* device_;
};

// IMPLEMENT: What open returns: the objects that run the device's facets for the session, and whatever they share
// (the opened device). The SDK destroys it when the session ends. Each facet identify described needs its object;
// the same object for the whole session.
class Session {
 public:
  virtual ~Session() = default;

  virtual LogicAnalyzer* logicAnalyzer();
  virtual SignalGenerator* signalGenerator();

  // IMPLEMENT: Answers a command to one of your own facets (FacetInfo), on the SDK's main thread: `facet` names it,
  // `payload` is the command as the host sent it. An error refuses the command as unknown, with the error as the
  // reason. The default refuses every command.
  virtual std::expected<CommandAnswer, std::string> command(std::string_view facet, std::span<const uint8_t> payload);
};

// IMPLEMENT: The transport a device connects through (bitoscope_transport): what DriverDescription declares,
// and what a found device was found on (FoundDevice::transport()).
enum class Transport : int {
  none = BITOSCOPE_TRANSPORT_NONE,
  usb = BITOSCOPE_TRANSPORT_USB,
  serial = BITOSCOPE_TRANSPORT_SERIAL,
  network = BITOSCOPE_TRANSPORT_NETWORK,
};

// IMPLEMENT: The connection the host gave a serial or network driver (bitoscope_connection); nullopt: not given.
struct Connection {
  std::optional<std::string> networkAddress;
  std::optional<uint16_t> networkPort;
  std::optional<std::string> serialPort;
};

// IMPLEMENT: Where a serial device was found: bitoscope_serial_location's field.
struct SerialLocation {
  std::string port;
  bool operator==(const SerialLocation&) const = default;
};

// IMPLEMENT: Where a network device was found: bitoscope_network_location's fields.
struct NetworkLocation {
  std::string address;
  uint16_t port = 0;
  bool operator==(const NetworkLocation&) const = default;
};

// IMPLEMENT: Where a device was found (bitoscope_found_device's transport and place): its place in that transport's
// own form, made with toLocation() and read with usbLocationOf(), serialLocationOf() or networkLocationOf().
struct Location {
  Transport transport = Transport::none;
  std::vector<uint8_t> place;
  bool operator==(const Location&) const = default;
};

Location toLocation(const SerialLocation& location);
Location toLocation(const NetworkLocation& location);

std::optional<SerialLocation> serialLocationOf(const Location& location);
std::optional<NetworkLocation> networkLocationOf(const Location& location);

// IMPLEMENT: The device an identify, open or held check is about: bitoscope_found_device's fields.
struct FoundDevice {
  std::string id;
  Location location;
  std::string appearanceKey;
  Connection connection;

  Transport transport() const { return location.transport; }
};

// IMPLEMENT: One device your enumerate found: its id, and optionally where it is and its appearance key (a new
// value makes the SDK identify it again). Identify and open get them back in FoundDevice.
struct EnumeratedDevice {
  std::string id;
  Location location;
  std::string appearanceKey;
};

// IMPLEMENT: Why identify or open cannot use the device now (bitoscope_driver.h, BITOSCOPE_BUSY and the rest).
enum class DeviceProblem { busy, noPermission, firmwareLoading, notSupported, other };

// IMPLEMENT: What identify or open returns when it cannot use the device: the reason, and a text for other.
struct DeviceFailure {
  DeviceProblem problem = DeviceProblem::other;
  std::string detail;
};

// IMPLEMENT: What open reports while it works (BITOSCOPE_PROGRESS_...).
enum class ProgressCode : int {
  other = BITOSCOPE_PROGRESS_OTHER,
  firmwareLoading = BITOSCOPE_PROGRESS_FIRMWARE_LOADING,
  waitingForDevice = BITOSCOPE_PROGRESS_WAITING_FOR_DEVICE,
};

class Progress {
 public:
  explicit Progress(bitoscope_progress* progress) : progress_(progress) {}

  bool report(ProgressCode code, std::string_view detail);

 private:
  bitoscope_progress* progress_;
};

class CoreKeeper {
 public:
  CoreKeeper();
  CoreKeeper(CoreKeeper&&) noexcept = default;
  ~CoreKeeper();

 private:
  std::jthread thread_;
};

class Finder {
 public:
  Finder() = default;
  explicit Finder(bitoscope_finder* finder);

  const bitoscope_finder* get() const { return finder_.get(); }
  explicit operator bool() const { return finder_ != nullptr; }

 private:
  std::shared_ptr<bitoscope_finder> finder_;
};

// IMPLEMENT: Not USB: every device present (bitoscope_enumerate_fn); an error: devices could not be looked for.
using EnumerateFunction = std::function<std::expected<std::vector<EnumeratedDevice>, std::string>(const Connection&)>;
// IMPLEMENT: Describes the found device in `device`: its name, optionally its serial number, and its facets, within
// BITOSCOPE_START_LIMIT_MS.
using IdentifyFunction = std::function<std::expected<void, DeviceFailure>(const FoundDevice& found, Device& device)>;
// IMPLEMENT: Opens the device for the session, after identify described it, and returns the session that runs its
// facets; may set `device`'s name and serial number again and report progress meanwhile, which starts
// BITOSCOPE_START_LIMIT_MS anew.
using OpenFunction = std::function<std::expected<std::unique_ptr<Session>, DeviceFailure>(
    const FoundDevice& found, Device& device, Progress& progress)>;
// IMPLEMENT: True when another program holds the device; asked without using it.
using HeldCheckFunction = std::function<bool(const FoundDevice& device)>;

// IMPLEMENT: Your driver (bitoscope_driver): what is required, and the optional pieces left empty for the SDK's defaults.
struct DriverDescription {
  std::string displayName;  // IMPLEMENT: required: your driver's name, as users see it
  // IMPLEMENT: required: your driver's version as X.Y.Z with an optional suffix: "1.0.0", "1.2.3-beta", "2.0.3-alpha01"
  std::string version;
  Transport transport = Transport::none;  // IMPLEMENT: required: the transport your finder needs, if you give one
  Finder finder;  // IMPLEMENT: required, or enumerate: how your devices are found, e.g. usbFinder({...})
  EnumerateFunction enumerate;
  IdentifyFunction identify;  // IMPLEMENT: required
  OpenFunction open;          // IMPLEMENT: required
  HeldCheckFunction heldCheck;  // IMPLEMENT: optional: empty: devices your finder finds get its check, others are free
};

class Driver {
 public:
  explicit Driver(DriverDescription description);
  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;

  int run(int argc, char** argv);

  const bitoscope_driver* get() const { return &driver_; }

 private:
  static int enumerate(void* user, const bitoscope_connection* connection, bitoscope_found_devices* found);
  static int identify(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                      bitoscope_reply* reply);
  static int open(void* user, const bitoscope_found_device* found, bitoscope_device* device,
                  bitoscope_progress* progress, void** session, bitoscope_reply* reply);
  static void close(void* user, void* session);
  static int heldCheck(void* user, const bitoscope_found_device* device);

  DriverDescription description_;
  bitoscope_driver driver_{};
};

int runDriver(int argc, char** argv, DriverDescription description);

}
