#pragma once

#include <cstddef>
#include <cstdint>

namespace module_protocol
{
// ---------- Addressing (7-bit) ----------
constexpr uint8_t kUnconfiguredAddress = 0x0A;
constexpr uint8_t kSlotAddressBase = 0x10;
constexpr uint8_t kSlotCount = 4;
constexpr uint8_t kMinAssignedAddress = 0x10;
constexpr uint8_t kMaxAssignedAddress = 0x6F;
constexpr uint8_t kGeneralCallAddress = 0x00;

// ---------- Frame ----------
// byte0 length = bytes after byte0 including CRC (= 2 + payloadLen)
// byte1 command (request) or status (response)
// bytes 2..length-1 payload (big-endian)
// byte length = CRC-8
constexpr uint8_t kMaxPayload = 16;
constexpr uint8_t kMaxFrameBytes = 19;
constexpr uint8_t kMinFrameBytes = 3;
constexpr uint8_t kProtocolVersion = 1;

// Host always writeReads kMaxFrameBytes. Module clocks the real frame
// then 0xFF pad (SDA released). Let len = rx[0]. CRC-8/SMBus over
// rx[0 .. len-1], compare to rx[len]; ignore rx[len+1 .. 18].
// Host inspects only the first len+1 bytes of the 19-byte buffer.

// ---------- CRC-8/SMBus (PEC) ----------
// width=8 poly=0x07 init=0x00 refin=false refout=false xorout=0x00
constexpr uint8_t kCrc8Poly = 0x07;
constexpr uint8_t kCrc8Init = 0x00;

/**
 * Computes CRC-8/SMBus over a byte span.
 *
 * @param data Bytes to hash.
 * @param length Number of bytes in data.
 * @return CRC-8 value.
 */
inline uint8_t crc8Smbus(const uint8_t* data, size_t length)
{
  uint8_t crc = kCrc8Init;
  for (size_t i = 0; i < length; ++i)
  {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit)
    {
      if ((crc & 0x80) != 0)
      {
        crc = static_cast<uint8_t>((crc << 1) ^ kCrc8Poly);
      }
      else
      {
        crc = static_cast<uint8_t>(crc << 1);
      }
    }
  }
  return crc;
}

// ---------- Commands ----------
constexpr uint8_t kCmdPing = 0x01;
constexpr uint8_t kCmdGetIdentity = 0x02;
constexpr uint8_t kCmdSetAddress = 0x03;
// Empty request. Reply is one record per input, in index order.
// Each record is the reason byte, then the 0-based index.
// kFaultRecordLen is one record. kFaultPayloadLen is the one-record
// reply the pump sends. Reason 0 is no fault on every module type.
// A module defines its own non-zero reasons. A list longer than
// kMaxPayload does not fit.
constexpr uint8_t kCmdGetFault = 0x04;
constexpr uint8_t kFaultRecordLen = 2;
constexpr uint8_t kFaultPayloadLen = 2;
constexpr uint8_t kFaultNone = 0;
constexpr uint8_t kCmdEcho = 0x40;

// Sensor module (type 0x0200) commands. Other types are not required
// to implement these. Requests for one sensor carry a 0-based index.
// Responses are big-endian. State bytes are kSensorStateOff,
// kSensorStateOn, kSensorStateFault, and kSensorStateDisconnected.
// SET_SENSOR accepts only off or on. RESET_SENSOR is a separate
// command and leaves that sensor off.
constexpr uint8_t kCmdGetSensorCount = 0x41;
constexpr uint8_t kCmdGetSensorConnected = 0x42;
constexpr uint8_t kCmdGetSensorReading = 0x43;
constexpr uint8_t kCmdGetSensorState = 0x44;
constexpr uint8_t kCmdSetSensor = 0x45;
constexpr uint8_t kCmdResetSensor = 0x46;
constexpr uint8_t kMaxSensorsPerModule = 16;
constexpr uint8_t kSensorCountPayloadLen = 1;
constexpr uint8_t kSensorConnectedPayloadLen = 2;
constexpr uint8_t kSensorReadingPayloadLen = 6;
constexpr uint8_t kSensorStatePayloadLen = 2;
constexpr uint8_t kSensorSetPayloadLen = 2;
constexpr uint8_t kSensorStateOff = 0;
constexpr uint8_t kSensorStateOn = 1;
constexpr uint8_t kSensorStateFault = 2;
constexpr uint8_t kSensorStateDisconnected = 3;
// GET_FAULT reason for type 0x0200. Two trip samples latch this.
constexpr uint8_t kSensorFaultOvercurrent = 1;

// Solenoid module (type 0x0100) commands. Other types are not required
// to implement these. Indexes are 0-based. State bytes are
// kSolenoidStateOff, kSolenoidStateOn, kSolenoidStateDisconnected,
// and kSolenoidStateFault. SET_SOLENOID accepts only off or on.
// RESET_SOLENOID carries one index and clears that channel's fault.
// GET_FAULT reasons are kSolenoidFaultDropout, kSolenoidFaultShort,
// kSolenoidFaultUndercurrent, kSolenoidFaultNoPower, and
// kSolenoidFaultPowerLost. Reason 0 is no fault.
// CHECK_SOLENOIDS is an empty request. The reply is Busy while the
// presence sweep runs, then Ok with an empty payload.
// GET_SOLENOID_CYCLE and GET_SOLENOID_TOTALS carry one index.
// Both replies are 16 bytes, big-endian. Cycle phase bytes are
// kSolenoidCycleNone, kSolenoidCycleLive, and kSolenoidCycleClosed.
constexpr uint8_t kCmdGetSolenoidCount = 0x50;
constexpr uint8_t kCmdGetSolenoidState = 0x51;
constexpr uint8_t kCmdSetSolenoid = 0x52;
constexpr uint8_t kCmdResetSolenoid = 0x53;
constexpr uint8_t kCmdGetSolenoidCycle = 0x54;
constexpr uint8_t kCmdGetSolenoidTotals = 0x55;
constexpr uint8_t kCmdCheckSolenoids = 0x56;
constexpr uint8_t kMaxSolenoidsPerModule = 16;
constexpr uint8_t kSolenoidCountPayloadLen = 1;
constexpr uint8_t kSolenoidStatePayloadLen = 2;
constexpr uint8_t kSolenoidSetPayloadLen = 2;
constexpr uint8_t kSolenoidResetPayloadLen = 1;
constexpr uint8_t kSolenoidCyclePayloadLen = 16;
constexpr uint8_t kSolenoidTotalsPayloadLen = 16;
constexpr uint8_t kSolenoidStateOff = 0;
constexpr uint8_t kSolenoidStateOn = 1;
constexpr uint8_t kSolenoidStateDisconnected = 2;
constexpr uint8_t kSolenoidStateFault = 3;
constexpr uint8_t kSolenoidFaultDropout = 1;
constexpr uint8_t kSolenoidFaultShort = 2;
constexpr uint8_t kSolenoidFaultUndercurrent = 3;
constexpr uint8_t kSolenoidFaultNoPower = 4;
constexpr uint8_t kSolenoidFaultPowerLost = 5;
constexpr uint8_t kSolenoidCycleNone = 0;
constexpr uint8_t kSolenoidCycleLive = 1;
constexpr uint8_t kSolenoidCycleClosed = 2;

static_assert(kSolenoidCyclePayloadLen <= kMaxPayload,
              "A cycle reply fits in one frame.");
static_assert(kSolenoidTotalsPayloadLen <= kMaxPayload,
              "A totals reply fits in one frame.");

// Pump module (type 0x0300) commands. Other types are not required to
// implement these. One pump per module. State bytes are
// kPumpStateOff, kPumpStateOn, and kPumpStateFault.
// SET_PUMP accepts only off or on. RESET_PUMP is a separate command.
// GET_PUMP_NOW, GET_PUMP_CYCLE, and GET_PUMP_TOTALS are empty
// requests. Payloads are big-endian. Phase bytes are the kPumpPhase
// values. NOW flags are kPumpFlagNpgdLow, kPumpFlagEnableHigh, and
// kPumpFlagCycled.
constexpr uint8_t kCmdGetPumpState = 0x60;
constexpr uint8_t kCmdSetPump = 0x61;
constexpr uint8_t kCmdResetPump = 0x62;
constexpr uint8_t kCmdGetPumpNow = 0x63;
constexpr uint8_t kCmdGetPumpCycle = 0x64;
constexpr uint8_t kCmdGetPumpTotals = 0x65;
constexpr uint8_t kPumpStatePayloadLen = 1;
constexpr uint8_t kPumpSetPayloadLen = 1;
constexpr uint8_t kPumpNowPayloadLen = 8;
constexpr uint8_t kPumpCyclePayloadLen = 16;
constexpr uint8_t kPumpTotalsPayloadLen = 16;
constexpr uint8_t kPumpStateOff = 0;
constexpr uint8_t kPumpStateOn = 1;
constexpr uint8_t kPumpStateFault = 2;
constexpr uint8_t kPumpPhaseOff = 0;
constexpr uint8_t kPumpPhaseHeld = 1;
constexpr uint8_t kPumpPhaseRunning = 2;
constexpr uint8_t kPumpPhaseFault = 3;
constexpr uint8_t kPumpFlagNpgdLow = 0x01;
constexpr uint8_t kPumpFlagEnableHigh = 0x02;
constexpr uint8_t kPumpFlagCycled = 0x04;
constexpr uint8_t kPumpFaultSlowStart = 1;
constexpr uint8_t kPumpFaultOvercurrent = 2;
constexpr uint8_t kPumpFaultUndercurrent = 3;
constexpr uint8_t kPumpFaultStuckOn = 4;

// SET_ADDRESS on-wire size. length field = 3 (2 + 1-byte payload);
// total frame = 4. Do not count the I2C 7-bit address as a frame byte.
constexpr uint8_t kSetAddressPayloadLen = 1;
constexpr uint8_t kSetAddressLengthField = 3;
constexpr uint8_t kSetAddressFrameBytes = 4;

// GET_IDENTITY Ok body. length field = 7; total frame = 8 inside the
// 19-byte padded read. Status Ok with any other length is BadFrame.
constexpr uint8_t kIdentityPayloadLen = 5;
constexpr uint8_t kIdentityLengthField = 7;

// ---------- Status (response byte 1) ----------
constexpr uint8_t kStatusOk = 0x00;
constexpr uint8_t kStatusBadCrc = 0x01;
constexpr uint8_t kStatusUnknownCmd = 0x02;
constexpr uint8_t kStatusBadLength = 0x03;
constexpr uint8_t kStatusBusy = 0x04;
constexpr uint8_t kStatusUnsupported = 0x05;

// ---------- Types ----------
constexpr uint16_t kTypeIdentityEcho = 0x0001;
constexpr uint16_t kTypeSolenoidModule = 0x0100;
constexpr uint16_t kTypeSensorModule = 0x0200;
constexpr uint16_t kTypePumpModule = 0x0300;

// ---------- Packed payloads (wire order = struct order, big-endian) ----------
struct IdentityPayload
{
  uint8_t typeIdHi;
  uint8_t typeIdLo;
  uint8_t protocolVersion;
  uint8_t firmwareVersionHi;
  uint8_t firmwareVersionLo;
};

/**
 * Reads the 16-bit type id from an identity payload.
 *
 * @param p Identity payload.
 * @return Type id.
 */
inline uint16_t identityTypeId(const IdentityPayload& p)
{
  return static_cast<uint16_t>((p.typeIdHi << 8) | p.typeIdLo);
}

/**
 * Reads the 16-bit firmware version from an identity payload.
 *
 * @param p Identity payload.
 * @return Firmware version.
 */
inline uint16_t identityFirmwareVersion(const IdentityPayload& p)
{
  return static_cast<uint16_t>((p.firmwareVersionHi << 8) |
                               p.firmwareVersionLo);
}

struct SetAddressPayload
{
  uint8_t newAddress7bit;
};

/**
 * Writes a signed 32-bit value in big-endian wire order.
 *
 * @param dest Four-byte destination.
 * @param value Value to write.
 * @return Nothing.
 */
inline void writeInt32Be(uint8_t* dest, int32_t value)
{
  const uint32_t bits = static_cast<uint32_t>(value);
  dest[0] = static_cast<uint8_t>((bits >> 24) & 0xFF);
  dest[1] = static_cast<uint8_t>((bits >> 16) & 0xFF);
  dest[2] = static_cast<uint8_t>((bits >> 8) & 0xFF);
  dest[3] = static_cast<uint8_t>(bits & 0xFF);
}

/**
 * Reads a signed 32-bit value from big-endian wire order.
 *
 * @param data Four-byte source.
 * @return Decoded value.
 */
inline int32_t readInt32Be(const uint8_t* data)
{
  const uint32_t bits = (static_cast<uint32_t>(data[0]) << 24) |
                        (static_cast<uint32_t>(data[1]) << 16) |
                        (static_cast<uint32_t>(data[2]) << 8) |
                        static_cast<uint32_t>(data[3]);
  return static_cast<int32_t>(bits);
}

// SET_ADDRESS request layout (host write, no read):
//   tx[0] = kSetAddressLengthField  (0x03)
//   tx[1] = kCmdSetAddress
//   tx[2] = newAddress7bit
//   tx[3] = crc8Smbus(tx, 3)
//   write(0x0A, tx, kSetAddressFrameBytes) + STOP
// Not 5 bytes. The I2C address is not part of the frame.

constexpr uint32_t kModGateMaxMs = 5;
constexpr uint32_t kClockStretchMaxMs = 40;

/**
 * Returns the slot-derived 7-bit address for a firmware slot index.
 *
 * @param slotIndex Firmware slot 0..3.
 * @return Address 0x10..0x13.
 */
inline uint8_t slotAddress(uint8_t slotIndex)
{
  return static_cast<uint8_t>(kSlotAddressBase + slotIndex);
}

/**
 * Reports whether a 7-bit address is a legal assigned module address.
 *
 * @param address Candidate 7-bit address.
 * @return True when the address is in 0x10..0x6F and not 0x0A.
 */
inline bool isAssignableAddress(uint8_t address)
{
  return address >= kMinAssignedAddress && address <= kMaxAssignedAddress &&
         address != kUnconfiguredAddress;
}
}
