#pragma once

#include <cstdint>

#include "ModuleHost.h"

/**
 * Outcome of one solenoid-module command.
 */
enum class SolenoidQueryStatus : uint8_t
{
  Ok,
  Rejected,
  Busy,
  Failed
};

/**
 * On-wire solenoid output state, as reported by the module.
 */
enum class SolenoidOutputState : uint8_t
{
  Off,
  On,
  Disconnected,
  Fault
};

/**
 * Result of GET_SOLENOID_COUNT.
 */
struct SolenoidCountResult
{
  SolenoidQueryStatus status;
  uint8_t count;
};

/**
 * Result of GET_SOLENOID_STATE, SET_SOLENOID, or RESET_SOLENOID.
 * state is valid when status is Ok.
 */
struct SolenoidStateResult
{
  SolenoidQueryStatus status;
  SolenoidOutputState state;
};

/**
 * GET_SOLENOID_CYCLE sample. phase is a kSolenoidCycle value.
 * Currents are milliamps. seconds is the hold length.
 */
struct SolenoidCycle
{
  uint8_t phase;
  uint16_t averageHoldMilliamps;
  uint16_t averageRippleMilliamps;
  uint16_t falls;
  uint16_t minimumMilliamps;
  uint16_t maximumMilliamps;
  uint16_t averageDropMilliamps;
  uint16_t seconds;
};

/**
 * Result of GET_SOLENOID_CYCLE. sample is valid when status is Ok.
 */
struct SolenoidCycleResult
{
  SolenoidQueryStatus status;
  SolenoidCycle sample;
};

/**
 * GET_SOLENOID_TOTALS sample. holds and seconds are lifetime figures.
 * Currents are milliamps.
 */
struct SolenoidTotals
{
  uint32_t holds;
  uint32_t seconds;
  uint16_t falls;
  uint16_t averageDropMilliamps;
  uint16_t averageHoldMilliamps;
};

/**
 * Result of GET_SOLENOID_TOTALS. sample is valid when status is Ok.
 */
struct SolenoidTotalsResult
{
  SolenoidQueryStatus status;
  SolenoidTotals sample;
};

/**
 * GET_FAULT list. count is the number of records. reason[i] is the
 * reason for wire index i. Reason 0 is no fault. Valid when the
 * query status is Ok.
 */
struct SolenoidFaultReport
{
  uint8_t count;
  uint8_t reason[module_protocol::kMaxSolenoidsPerModule];
};

/**
 * Result of GET_FAULT. report is valid when status is Ok.
 */
struct SolenoidFaultResult
{
  SolenoidQueryStatus status;
  SolenoidFaultReport report;
};

/**
 * Reads how many solenoid outputs a Solenoid module reports.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @return Ok and a count of 0..kMaxSolenoidsPerModule, or Busy, Failed,
 *         or Rejected.
 */
SolenoidCountResult querySolenoidCount(ModuleHost& host, uint8_t slotIndex);

/**
 * Reads one solenoid output.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the output state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult querySolenoidState(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t solenoidIndex);

/**
 * Turns one solenoid output on or off.
 * The returned state is what the module reports after the command,
 * which may still be Disconnected or Fault.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @param on True to command on, false to command off.
 * @return Ok and the resulting state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult setSolenoid(ModuleHost& host, uint8_t slotIndex,
                                uint8_t solenoidIndex, bool on);

/**
 * Clears one output's latched fault. Sent only when a caller asks
 * for a reset. The module answers off.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the resulting state, or Busy, Failed, or Rejected.
 */
SolenoidStateResult resetSolenoid(ModuleHost& host, uint8_t slotIndex,
                                  uint8_t solenoidIndex);

/**
 * Reads one output's hold record. Does not change the output.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the cycle, or Busy, Failed, or Rejected.
 */
SolenoidCycleResult querySolenoidCycle(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t solenoidIndex);

/**
 * Reads one output's lifetime totals. Does not change the output.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param solenoidIndex Zero-based output on that module.
 * @return Ok and the totals, or Busy, Failed, or Rejected.
 */
SolenoidTotalsResult querySolenoidTotals(ModuleHost& host, uint8_t slotIndex,
                                         uint8_t solenoidIndex);

/**
 * Reads the fault list. The payload is one record per output, in
 * index order. expectedCount is the count the poller already stored.
 * An empty payload is accepted only when that count is 0.
 *
 * @param host Module bus.
 * @param slotIndex Firmware slot 0..3.
 * @param expectedCount Records the reply must contain, 0..16.
 * @return Ok and one reason per output, or Busy, Failed, or Rejected.
 */
SolenoidFaultResult querySolenoidFault(ModuleHost& host, uint8_t slotIndex,
                                       uint8_t expectedCount);
