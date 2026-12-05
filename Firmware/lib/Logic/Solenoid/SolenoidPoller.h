#pragma once

#include <cstdint>

#include "IClock.h"
#include "ModuleHost.h"
#include "ModuleProtocol.h"
#include "SolenoidCommands.h"

/**
 * Schedules Solenoid-module commands. Queries the output count when a
 * module comes online or is identified again, then reads each output
 * at pollIntervalMs. An accepted desired-state command sends
 * SET_SOLENOID for every on and every off, including when the known
 * state already matches. A disconnected or faulted output is left
 * alone. While the absence window is open, an output that is on is
 * sent SET on again at pollIntervalMs, and that reply is its state
 * sample. When no command is accepted for commandTimeoutMs, every
 * output that is on is turned off. A fault is not reset by that
 * window. GET_FAULT runs once per fault episode. Cycle and totals
 * follow the on and idle report intervals. At most one I2C query
 * per update(). Does not publish MQTT.
 */
class SolenoidPoller
{
public:
  static const uint8_t kSolenoidQueryAttempts = 3;
  static const uint32_t kDefaultPollIntervalMs = 60000;
  static const uint32_t kDefaultCommandTimeoutMs = 15UL * 60UL * 1000UL;
  static const uint32_t kDefaultInfoIntervalMs = 15UL * 1000UL;
  static const uint32_t kDefaultIdleInfoIntervalMs = 15UL * 60UL * 1000UL;

  /**
   * Creates a poller for the four firmware slots.
   *
   * @param moduleHost Host that issues solenoid queries.
   * @param clock Monotonic clock for the poll interval and the
   *        command-absence timeout.
   * @param pollIntervalMs Period between state polls, and between
   *        repeated on commands while an output should stay on.
   *        Zero selects kDefaultPollIntervalMs.
   * @param commandTimeoutMs Silence after which every output that
   *        is on is commanded off. Zero selects
   *        kDefaultCommandTimeoutMs. The window starts when update()
   *        first runs, and restarts when a desired-state command
   *        is accepted. A reset does not restart it.
   * @param infoIntervalMs Period between cycle and totals while an
   *        output is on, and the wait after a hold ends. Zero
   *        selects kDefaultInfoIntervalMs. The first sample of each
   *        is due once the state is known on.
   * @param idleInfoIntervalMs Period between cycle and totals while
   *        an output stays off. Zero selects
   *        kDefaultIdleInfoIntervalMs. The set that follows a hold
   *        waits infoIntervalMs first. An output first seen off
   *        does not.
   */
  SolenoidPoller(ModuleHost& moduleHost, IClock& clock,
                 uint32_t pollIntervalMs = kDefaultPollIntervalMs,
                 uint32_t commandTimeoutMs = kDefaultCommandTimeoutMs,
                 uint32_t infoIntervalMs = kDefaultInfoIntervalMs,
                 uint32_t idleInfoIntervalMs = kDefaultIdleInfoIntervalMs);

  /**
   * Issues at most one solenoid query. No-op when nothing is due.
   * Call after ModuleHost::update() returns.
   *
   * @return Nothing.
   */
  void update();

  /**
   * Records desired on/off states for one module. Does not touch I2C.
   * Restarts the command-absence timer. A later command for the same
   * slot replaces this one. Each on and each off is sent again, even
   * when the known state already matches. The poller applies it only
   * when that module's reported count matches count.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param desiredOn True commands on. One entry per output.
   * @param count Number of entries, 1..kMaxSolenoidsPerModule.
   * @return False when the slot, pointer, or count is out of range.
   */
  bool commandStates(uint8_t moduleSlot, const bool* desiredOn, uint8_t count);

  /**
   * Records a reset for one output. Does not touch I2C and does not
   * restart the absence window. The poller sends RESET_SOLENOID
   * once the count is known and the index is inside that count.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return False when the slot or index is out of range.
   */
  bool commandReset(uint8_t moduleSlot, uint8_t solenoidIndex);

  /**
   * Reports whether the output count for a slot is known.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True after a successful count query for the current identity.
   */
  bool countKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached output count.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Count, or 0 when it is not known.
   */
  uint8_t solenoidCount(uint8_t moduleSlot) const;

  /**
   * Reads the cached state of one output.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param state Set when a state has been stored.
   * @return False when the count is unknown, the index is outside
   *         that count, or no state has been stored.
   */
  bool solenoidState(uint8_t moduleSlot, uint8_t solenoidIndex,
                     SolenoidOutputState* state) const;

  /**
   * Reads how many states have been stored for one output.
   * The value increases each time a state is stored, including when
   * the state is unchanged. Zero means no state is stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return State generation, or 0 when none has been stored.
   */
  uint32_t stateRevision(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reads the poll interval in use.
   *
   * @return Poll interval in milliseconds.
   */
  uint32_t pollIntervalMs() const;

  /**
   * Reads the command-absence timeout in use.
   *
   * @return Timeout in milliseconds.
   */
  uint32_t commandTimeoutMs() const;

  /**
   * Reads the cycle and totals interval used while an output is on.
   *
   * @return Interval in milliseconds.
   */
  uint32_t infoIntervalMs() const;

  /**
   * Reads the cycle and totals interval used while an output is off.
   *
   * @return Interval in milliseconds.
   */
  uint32_t idleInfoIntervalMs() const;

  /**
   * Reports whether a cycle sample is stored for the current identity.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return True when a sample can be published.
   */
  bool cycleKnown(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reads the cached cycle sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param sample Set when a sample is stored.
   * @return False when no sample is stored.
   */
  bool solenoidCycle(uint8_t moduleSlot, uint8_t solenoidIndex,
                     SolenoidCycle* sample) const;

  /**
   * Reads how many cycle samples have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t cycleRevision(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reports whether a totals sample is stored for the current identity.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return True when a sample can be published.
   */
  bool totalsKnown(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reads the cached totals sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param sample Set when a sample is stored.
   * @return False when no sample is stored.
   */
  bool solenoidTotals(uint8_t moduleSlot, uint8_t solenoidIndex,
                      SolenoidTotals* sample) const;

  /**
   * Reads how many totals samples have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t totalsRevision(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reports whether the fault list can be published.
   * False until a list has been stored, and while a faulted output
   * still has no stored reason.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when every current fault has a stored reason.
   */
  bool faultReportKnown(uint8_t moduleSlot) const;

  /**
   * Reads the fault-list generation. Zero means nothing is ready.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Generation, or 0 when the list has not been stored.
   */
  uint32_t faultRevision(uint8_t moduleSlot) const;

  /**
   * Reads one stored fault reason.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param reason Set when the list has been stored.
   * @return False when the list is not stored or the index is
   *         outside the count.
   */
  bool faultReason(uint8_t moduleSlot, uint8_t solenoidIndex,
                   uint8_t* reason) const;

private:
  enum class IntentKind : uint8_t
  {
    None,
    States,
    AllOff
  };

  /**
   * Which report reads are still scheduled. Idle has finished a
   * fault set. Periodic repeats while the output is on. Off repeats
   * while the output is off. Closing owes one cycle and one totals
   * for a fault, then returns to idle.
   */
  enum class InfoMode : uint8_t
  {
    Idle,
    Periodic,
    Off,
    Closing
  };

  struct Output
  {
    bool known;
    SolenoidOutputState state;
    uint32_t revision;
    bool faultKnown;
    InfoMode infoMode;
    bool cycleOwed;
    bool totalsOwed;
    bool cycleKnown;
    SolenoidCycle cycle;
    uint32_t cycleRevision;
    uint8_t cycleAttempts;
    uint32_t nextCycleAt;
    bool totalsKnown;
    SolenoidTotals totals;
    uint32_t totalsRevision;
    uint8_t totalsAttempts;
    uint32_t nextTotalsAt;
  };

  struct SlotRuntime
  {
    uint32_t epoch;
    bool countKnown;
    uint8_t count;
    uint8_t countAttempts;
    uint32_t countRetryAt;
    bool inCycle;
    uint8_t index;
    uint8_t stepAttempts;
    uint32_t nextPollAt;
    bool faultRefresh;
    uint8_t faultReason[module_protocol::kMaxSolenoidsPerModule];
    uint32_t faultRevision;
    uint8_t faultAttempts;
    uint32_t faultRetryAt;
    Output outputs[module_protocol::kMaxSolenoidsPerModule];
  };

  struct Intent
  {
    IntentKind kind;
    uint8_t tokenCount;
    bool desiredOn[module_protocol::kMaxSolenoidsPerModule];
    bool pending;
    bool applying;
    uint8_t index;
    uint8_t attempts;
    bool deliver[module_protocol::kMaxSolenoidsPerModule];
    bool resetPending[module_protocol::kMaxSolenoidsPerModule];
    uint8_t resetAttempts;
  };

  ModuleHost& _moduleHost;
  IClock& _clock;
  uint32_t _intervalMs;
  uint32_t _commandTimeoutMs;
  uint32_t _infoIntervalMs;
  uint32_t _idleInfoIntervalMs;
  bool _silenceStarted;
  uint32_t _silenceAnchor;
  bool _failsafeActive;
  SlotRuntime _runtime[module_protocol::kSlotCount];
  Intent _intent[module_protocol::kSlotCount];

  /**
   * Forgets cached outputs when a slot is not an Online Solenoid,
   * and when its identity epoch changes. Drops a desired-state
   * command when the slot can never be a Solenoid module.
   *
   * @return Nothing.
   */
  void _syncSessions();

  /**
   * Clears one slot's cached count, cycle, and outputs.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _clearCache(uint8_t moduleSlot);

  /**
   * Forgets a desired-state command for one slot.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _clearIntent(uint8_t moduleSlot);

  /**
   * Starts the silence window on the first pass, and commands every
   * output off once the window elapses.
   *
   * @return Nothing.
   */
  void _armSilence();

  /**
   * Marks one slot to be driven off. Does not restart the silence window.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _armAllOff(uint8_t moduleSlot);

  /**
   * Reports whether a slot is an Online Solenoid module.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when solenoid queries are allowed.
   */
  bool _isActiveSolenoid(uint8_t moduleSlot) const;

  /**
   * Reports whether a slot can never host a Solenoid module.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True for Empty, Fault, Unsupported, or a different type.
   */
  bool _intentTargetIsTerminal(uint8_t moduleSlot) const;

  /**
   * Queries the output count for one module that still needs it.
   *
   * @return True when a count query was issued.
   */
  bool _serviceCount();

  /**
   * Drives one output of the accepted command. An unknown output is
   * read first. On and off are then sent even when the known state
   * already matches. A disconnected or faulted output is skipped.
   *
   * @return True when a query was issued.
   */
  bool _serviceApply();

  /**
   * Sends GET_FAULT when a faulted output has no stored reason, or
   * when a reset asked for a fresh list. A retry wait does not
   * block reset or set, because this runs only while the read is due.
   *
   * @return True when a fault read was issued.
   */
  bool _serviceFault();

  /**
   * Sends RESET_SOLENOID for one accepted reset.
   *
   * @return True when a reset was issued.
   */
  bool _serviceReset();

  /**
   * Continues a state cycle that has already started. A new cycle
   * waits behind a due report.
   *
   * @return True when a state step was issued.
   */
  bool _continueCycle();

  /**
   * Reads one due cycle or totals sample. Cycle is first, then
   * totals. An earlier slot and an earlier index are served first.
   *
   * @return True when a report read was issued.
   */
  bool _serviceInfo();

  /**
   * Reads the next due output, or sends SET on when that output is
   * already on and the accepted command still wants it on.
   *
   * @return True when a periodic query was issued.
   */
  bool _servicePeriodic();

  /**
   * Issues the periodic step for one slot.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when a query was issued.
   */
  bool _stepPeriodic(uint8_t moduleSlot);

  /**
   * Forgets the forced send for the current output and steps to the
   * next one.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _advanceApply(uint8_t moduleSlot);

  /**
   * Holds the periodic cycle off for one poll interval. A cycle that
   * is already running is left to finish.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _postponePoll(uint8_t moduleSlot);

  /**
   * Finds a slot whose count query is due, preferring a commanded slot.
   *
   * @return Slot index, or -1.
   */
  int8_t _slotNeedingCount() const;

  /**
   * Finds a slot with a desired state still to apply.
   *
   * @return Slot index, or -1.
   */
  int8_t _applySlot() const;

  /**
   * Finds the slot whose periodic cycle should run.
   *
   * @return Slot index, or -1.
   */
  int8_t _periodicSlot() const;

  /**
   * Reports whether an absolute due time has been reached.
   * A due time of 0 is always due.
   *
   * @param due Absolute monotonic time, or 0.
   * @return True when the time is due.
   */
  bool _isDue(uint32_t due) const;

  /**
   * Reports the desired energised state of one output.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return True when the output should be on.
   */
  bool _desiredOn(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reports whether a known state already satisfies the desired state.
   * Disconnected outputs match, because the host cannot energise them.
   * Fault does not match. A fresh command still sends on and off once.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return True when the known state already matches.
   */
  bool _matches(uint8_t moduleSlot, uint8_t solenoidIndex) const;

  /**
   * Reports whether a status should spend one of the three tries.
   * Busy does not. The charge and the pulse answer Busy, and the
   * same output is tried again on a later pass.
   *
   * @param status Query status.
   * @return True when the status is a failed attempt.
   */
  bool _failed(SolenoidQueryStatus status) const;

  /**
   * Increases a sample generation. Zero is reserved for "none stored".
   *
   * @param revision Current generation.
   * @return The next generation.
   */
  uint32_t _bump(uint32_t revision) const;

  /**
   * Notes a transition into or out of fault before the state is stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param state State about to be stored.
   * @return Nothing.
   */
  void _noteFault(uint8_t moduleSlot, uint8_t solenoidIndex,
                  SolenoidOutputState state);

  /**
   * Stores reason 0 for one output. Does not send GET_FAULT.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @return Nothing.
   */
  void _storeFaultNone(uint8_t moduleSlot, uint8_t solenoidIndex);

  /**
   * Reports whether this slot should send GET_FAULT now.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when a fault read is due.
   */
  bool _needsFaultRead(uint8_t moduleSlot) const;

  /**
   * Moves the report period from a stored state.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param state State just stored.
   * @param wasKnown True when a state was already stored.
   * @return Nothing.
   */
  void _followInfo(uint8_t moduleSlot, uint8_t solenoidIndex,
                   SolenoidOutputState state, bool wasKnown);

  /**
   * Starts the repeating on period. A period that is already
   * running keeps its due times.
   *
   * @param output Output cache.
   * @return Nothing.
   */
  void _startPeriodic(Output& output);

  /**
   * Owes one cycle and one totals. delay waits out the on interval
   * before the first read.
   *
   * @param output Output cache.
   * @param delay True to wait the on interval. False is due now.
   * @return Nothing.
   */
  void _startClosing(Output& output, bool delay);

  /**
   * Repeats cycle and totals while the output is off. A period that
   * is already running keeps its due times.
   *
   * @param output Output cache.
   * @param delay True to wait the on interval. False is due now.
   * @return Nothing.
   */
  void _startOff(Output& output, bool delay);

  /**
   * Reads cycle once.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param once True when this read belongs to the fault set.
   * @param repeatMs Gap after success, and after three failures,
   *        when once is false.
   * @return Nothing.
   */
  void _queryCycle(uint8_t moduleSlot, uint8_t solenoidIndex, bool once,
                   uint32_t repeatMs);

  /**
   * Reads totals once.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param once True when this read belongs to the fault set.
   * @param repeatMs Gap after success, and after three failures,
   *        when once is false.
   * @return Nothing.
   */
  void _queryTotals(uint8_t moduleSlot, uint8_t solenoidIndex, bool once,
                    uint32_t repeatMs);

  /**
   * Counts a failed repeating report read. Three failures wait out
   * intervalMs.
   *
   * @param attempts Attempt counter. Reset when the wait starts.
   * @param nextAt Due time. Moved out by intervalMs after three
   *        failures.
   * @param intervalMs Wait after the third failure.
   * @return Nothing.
   */
  void _failInfo(uint8_t* attempts, uint32_t* nextAt, uint32_t intervalMs);

  /**
   * Counts a failed read in the closing set. Three failures drop
   * that record.
   *
   * @param attempts Attempt counter. Reset when the record is dropped.
   * @param owed Cleared after three failures.
   * @return Nothing.
   */
  void _failClosing(uint8_t* attempts, bool* owed);

  /**
   * Clears one output's cached state and report schedule.
   *
   * @param output Output cache.
   * @return Nothing.
   */
  void _blankOutput(Output& output);

  /**
   * Stores a state result.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param state State reported by the module.
   * @return Nothing.
   */
  void _rememberState(uint8_t moduleSlot, uint8_t solenoidIndex,
                      SolenoidOutputState state);

  /**
   * Advances the periodic cursor after a finished step.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _advancePeriodic(uint8_t moduleSlot);
};
