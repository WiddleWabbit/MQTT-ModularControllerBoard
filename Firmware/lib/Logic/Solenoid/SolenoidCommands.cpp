#include "SolenoidCommands.h"

#include "ModuleProtocol.h"

namespace
{
/**
 * Maps a bus exchange onto the solenoid result status.
 *
 * @param status Exchange status.
 * @return Solenoid query status.
 */
SolenoidQueryStatus solenoidStatus(ModuleExchangeStatus status)
{
  switch (status)
  {
    case ModuleExchangeStatus::Ok:
      return SolenoidQueryStatus::Ok;
    case ModuleExchangeStatus::Busy:
      return SolenoidQueryStatus::Busy;
    case ModuleExchangeStatus::Rejected:
      return SolenoidQueryStatus::Rejected;
    default:
      return SolenoidQueryStatus::Failed;
  }
}

/**
 * Decodes a solenoid state byte.
 *
 * @param wire State byte from the module.
 * @param state Decoded state, unchanged when the byte is invalid.
 * @return True when wire is off, on, disconnected, or fault.
 */
bool decodeSolenoidState(uint8_t wire, SolenoidOutputState* state)
{
  if (wire == module_protocol::kSolenoidStateOff)
  {
    *state = SolenoidOutputState::Off;
    return true;
  }
  if (wire == module_protocol::kSolenoidStateOn)
  {
    *state = SolenoidOutputState::On;
    return true;
  }
  if (wire == module_protocol::kSolenoidStateDisconnected)
  {
    *state = SolenoidOutputState::Disconnected;
    return true;
  }
  if (wire == module_protocol::kSolenoidStateFault)
  {
    *state = SolenoidOutputState::Fault;
    return true;
  }
  return false;
}

/**
 * Copies a decoded state exchange into a result.
 *
 * @param exchange Bus exchange.
 * @param solenoidIndex Index the reply must echo.
 * @param result Destination. Status is set from the exchange.
 * @return Nothing.
 */
void applySolenoidState(const ModuleExchange& exchange, uint8_t solenoidIndex,
                        SolenoidStateResult* result)
{
  result->status = solenoidStatus(exchange.status);
  if (result->status != SolenoidQueryStatus::Ok)
  {
    return;
  }
  if (exchange.payloadLen != module_protocol::kSolenoidStatePayloadLen ||
      exchange.payload[0] != solenoidIndex ||
      !decodeSolenoidState(exchange.payload[1], &result->state))
  {
    result->status = SolenoidQueryStatus::Failed;
  }
}

/**
 * Reads a big-endian uint16.
 *
 * @param bytes Two bytes, high byte first.
 * @return The value.
 */
uint16_t readU16(const uint8_t* bytes)
{
  return static_cast<uint16_t>((static_cast<uint16_t>(bytes[0]) << 8) |
                               bytes[1]);
}

/**
 * Reads a big-endian uint32.
 *
 * @param bytes Four bytes, high byte first.
 * @return The value.
 */
uint32_t readU32(const uint8_t* bytes)
{
  return (static_cast<uint32_t>(bytes[0]) << 24) |
         (static_cast<uint32_t>(bytes[1]) << 16) |
         (static_cast<uint32_t>(bytes[2]) << 8) |
         static_cast<uint32_t>(bytes[3]);
}

/**
 * Decodes a GET_FAULT list. Records must match expectedCount, and
 * each index byte must be that record's position.
 *
 * @param exchange Bus exchange.
 * @param expectedCount Records required. 0 accepts an empty payload.
 * @param result Destination. Status is set from the exchange.
 * @return Nothing.
 */
void applySolenoidFault(const ModuleExchange& exchange, uint8_t expectedCount,
                        SolenoidFaultResult* result)
{
  result->status = solenoidStatus(exchange.status);
  result->report.count = 0;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    result->report.reason[index] = module_protocol::kFaultNone;
  }
  if (result->status != SolenoidQueryStatus::Ok)
  {
    return;
  }
  const uint16_t needed = static_cast<uint16_t>(
      expectedCount * module_protocol::kFaultRecordLen);
  if (needed > module_protocol::kMaxPayload ||
      exchange.payloadLen != needed)
  {
    result->status = SolenoidQueryStatus::Failed;
    return;
  }
  for (uint8_t index = 0; index < expectedCount; ++index)
  {
    const uint8_t offset = static_cast<uint8_t>(
        index * module_protocol::kFaultRecordLen);
    if (exchange.payload[offset + 1] != index)
    {
      result->status = SolenoidQueryStatus::Failed;
      result->report.count = 0;
      return;
    }
    result->report.reason[index] = exchange.payload[offset];
  }
  result->report.count = expectedCount;
}
}


// ========== Solenoid commands ==========

/**
 * Reads how many solenoid outputs a Solenoid module reports.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @return Ok and a count, or Busy, Failed, or Rejected.
 */
SolenoidCountResult querySolenoidCount(ModuleHost& host, uint8_t slotIndex)
{
  SolenoidCountResult result;
  result.status = SolenoidQueryStatus::Failed;
  result.count = 0;
  const ModuleExchange exchange = host.exchange(
      slotIndex, module_protocol::kTypeSolenoidModule,
      module_protocol::kCmdGetSolenoidCount, nullptr, 0);
  result.status = solenoidStatus(exchange.status);
  if (result.status != SolenoidQueryStatus::Ok)
  {
    return result;
  }
  if (exchange.payloadLen != module_protocol::kSolenoidCountPayloadLen ||
      exchange.payload[0] > module_protocol::kMaxSolenoidsPerModule)
  {
    result.status = SolenoidQueryStatus::Failed;
    return result;
  }
  result.count = exchange.payload[0];
  return result;
}

/**
 * Reads one solenoid output.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the output state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult querySolenoidState(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t solenoidIndex)
{
  SolenoidStateResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.state = SolenoidOutputState::Off;
  if (solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  const uint8_t request[1] = {solenoidIndex};
  applySolenoidState(host.exchange(slotIndex,
                                  module_protocol::kTypeSolenoidModule,
                                  module_protocol::kCmdGetSolenoidState,
                                  request, sizeof(request)),
                     solenoidIndex, &result);
  return result;
}

/**
 * Turns one solenoid output on or off.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @param on True to command on, false to command off.
 * @return Ok and the resulting state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult setSolenoid(ModuleHost& host, uint8_t slotIndex,
                                uint8_t solenoidIndex, bool on)
{
  SolenoidStateResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.state = SolenoidOutputState::Off;
  if (solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  const uint8_t request[module_protocol::kSolenoidSetPayloadLen] = {
    solenoidIndex,
    static_cast<uint8_t>(on ? module_protocol::kSolenoidStateOn
                            : module_protocol::kSolenoidStateOff),
  };
  applySolenoidState(host.exchange(slotIndex,
                                  module_protocol::kTypeSolenoidModule,
                                  module_protocol::kCmdSetSolenoid, request,
                                  sizeof(request)),
                     solenoidIndex, &result);
  return result;
}

/**
 * Clears one output's latched fault.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the resulting state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult resetSolenoid(ModuleHost& host, uint8_t slotIndex,
                                  uint8_t solenoidIndex)
{
  SolenoidStateResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.state = SolenoidOutputState::Off;
  if (solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  const uint8_t request[module_protocol::kSolenoidResetPayloadLen] = {
    solenoidIndex,
  };
  applySolenoidState(host.exchange(slotIndex,
                                  module_protocol::kTypeSolenoidModule,
                                  module_protocol::kCmdResetSolenoid, request,
                                  sizeof(request)),
                     solenoidIndex, &result);
  return result;
}

/**
 * Reads one output's hold record.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the cycle, or Busy, Failed, or Rejected.
 */
SolenoidCycleResult querySolenoidCycle(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t solenoidIndex)
{
  SolenoidCycleResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.sample.phase = module_protocol::kSolenoidCycleNone;
  result.sample.averageHoldMilliamps = 0;
  result.sample.averageRippleMilliamps = 0;
  result.sample.falls = 0;
  result.sample.minimumMilliamps = 0;
  result.sample.maximumMilliamps = 0;
  result.sample.averageDropMilliamps = 0;
  result.sample.seconds = 0;
  if (solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  const uint8_t request[1] = {solenoidIndex};
  const ModuleExchange exchange = host.exchange(
      slotIndex, module_protocol::kTypeSolenoidModule,
      module_protocol::kCmdGetSolenoidCycle, request, sizeof(request));
  result.status = solenoidStatus(exchange.status);
  if (result.status != SolenoidQueryStatus::Ok)
  {
    return result;
  }
  if (exchange.payloadLen != module_protocol::kSolenoidCyclePayloadLen ||
      exchange.payload[0] != solenoidIndex ||
      exchange.payload[1] > module_protocol::kSolenoidCycleClosed)
  {
    result.status = SolenoidQueryStatus::Failed;
    return result;
  }
  result.sample.phase = exchange.payload[1];
  result.sample.averageHoldMilliamps = readU16(exchange.payload + 2);
  result.sample.averageRippleMilliamps = readU16(exchange.payload + 4);
  result.sample.falls = readU16(exchange.payload + 6);
  result.sample.minimumMilliamps = readU16(exchange.payload + 8);
  result.sample.maximumMilliamps = readU16(exchange.payload + 10);
  result.sample.averageDropMilliamps = readU16(exchange.payload + 12);
  result.sample.seconds = readU16(exchange.payload + 14);
  return result;
}

/**
 * Reads one output's lifetime totals.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the totals, or Busy, Failed, or Rejected.
 */
SolenoidTotalsResult querySolenoidTotals(ModuleHost& host, uint8_t slotIndex,
                                         uint8_t solenoidIndex)
{
  SolenoidTotalsResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.sample.holds = 0;
  result.sample.seconds = 0;
  result.sample.falls = 0;
  result.sample.averageDropMilliamps = 0;
  result.sample.averageHoldMilliamps = 0;
  if (solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  const uint8_t request[1] = {solenoidIndex};
  const ModuleExchange exchange = host.exchange(
      slotIndex, module_protocol::kTypeSolenoidModule,
      module_protocol::kCmdGetSolenoidTotals, request, sizeof(request));
  result.status = solenoidStatus(exchange.status);
  if (result.status != SolenoidQueryStatus::Ok)
  {
    return result;
  }
  if (exchange.payloadLen != module_protocol::kSolenoidTotalsPayloadLen ||
      exchange.payload[0] != solenoidIndex || exchange.payload[1] != 0)
  {
    result.status = SolenoidQueryStatus::Failed;
    return result;
  }
  result.sample.holds = readU32(exchange.payload + 2);
  result.sample.seconds = readU32(exchange.payload + 6);
  result.sample.falls = readU16(exchange.payload + 10);
  result.sample.averageDropMilliamps = readU16(exchange.payload + 12);
  result.sample.averageHoldMilliamps = readU16(exchange.payload + 14);
  return result;
}

/**
 * Reads the fault list.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param expectedCount Records the reply must contain, 0..16.
 * @return Ok and one reason per output, or Busy, Failed, or Rejected.
 */
SolenoidFaultResult querySolenoidFault(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t expectedCount)
{
  SolenoidFaultResult result;
  result.status = SolenoidQueryStatus::Rejected;
  result.report.count = 0;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    result.report.reason[index] = module_protocol::kFaultNone;
  }
  if (expectedCount > module_protocol::kMaxSolenoidsPerModule)
  {
    return result;
  }
  applySolenoidFault(host.exchange(slotIndex,
                                  module_protocol::kTypeSolenoidModule,
                                  module_protocol::kCmdGetFault, nullptr, 0),
                     expectedCount, &result);
  return result;
}
