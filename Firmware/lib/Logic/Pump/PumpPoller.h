#pragma once

#include <cstdint>

#include "IClock.h"
#include "ModuleHost.h"
#include "ModuleProtocol.h"
#include "PumpCommands.h"

/**
 * Schedules Pump-module commands. Reads the pump state when a module
 * comes online or is identified again, then again at pollIntervalMs.
 * An accepted on command sends SET_PUMP on even when the pump is
 * already on, and that on is repeated at pollIntervalMs while the
 * absence window is open. Off is sent only when the known state
 * differs. A fault is left alone until an MQTT reset. After that
 * reset, the desired state is applied when the pump is no longer
 * faulted. GET_FAULT is sent once after a state result of fault.
 * Now, cycle, and totals repeat at infoIntervalMs while the pump is
 * on. An accepted on starts that period. When a run ends, the next
 * set waits infoIntervalMs. While the pump stays off, the set
 * repeats at idleInfoIntervalMs. A fault is read once and then left
 * alone. When no on/off command is accepted for commandTimeoutMs,
 * a pump that is on is turned off. At most one I2C query per
 * update(). Does not publish MQTT.
 */
class PumpPoller
{
public:
  static const uint8_t kPumpQueryAttempts = 3;
  static const uint32_t kDefaultPollIntervalMs = 60000;
  static const uint32_t kDefaultCommandTimeoutMs = 3UL * 60UL * 1000UL;
  static const uint32_t kDefaultInfoIntervalMs = 15UL * 1000UL;
  static const uint32_t kDefaultIdleInfoIntervalMs = 15UL * 60UL * 1000UL;

  /**
   * Creates a poller for the four firmware slots.
   *
   * @param moduleHost Host that issues pump queries.
   * @param clock Monotonic clock for the poll interval and the
   *        command-absence timeout.
   * @param pollIntervalMs Period between state polls, and between
   *        repeated on commands while an on command is still inside
   *        the absence window. Zero selects kDefaultPollIntervalMs.
   * @param commandTimeoutMs Silence after which a pump that is on is
   *        commanded off. Zero selects kDefaultCommandTimeoutMs.
   *        The window starts when update() first runs, and restarts
   *        when a desired on/off command is accepted. A reset does
   *        not restart it. An info read does not restart it.
   * @param infoIntervalMs Period between now, cycle, and totals
   *        reads while the pump is on, and the wait after a run
   *        ends before the next set. Zero selects
   *        kDefaultInfoIntervalMs. The first sample of each is due
   *        on the free pass after an accepted on, or after the state
   *        is observed on.
   * @param idleInfoIntervalMs Period between now, cycle, and totals
   *        reads while the pump is off. Zero selects
   *        kDefaultIdleInfoIntervalMs. The set that follows a run
   *        waits infoIntervalMs first. A pump first seen off does not.
   */
  PumpPoller(ModuleHost& moduleHost, IClock& clock,
             uint32_t pollIntervalMs = kDefaultPollIntervalMs,
             uint32_t commandTimeoutMs = kDefaultCommandTimeoutMs,
             uint32_t infoIntervalMs = kDefaultInfoIntervalMs,
             uint32_t idleInfoIntervalMs = kDefaultIdleInfoIntervalMs);

  /**
   * Issues at most one pump query. No-op when nothing is due.
   * Call after ModuleHost::update() returns.
   *
   * @return Nothing.
   */
  void update();

  /**
   * Records the desired on/off state for one module. Does not touch
   * I2C. Restarts the command-absence timer. An on command also
   * requests SET_PUMP on at the next pass, including when the pump
   * is already on, and starts the info period when it is not already
   * running. A repeated on leaves that period where it is. Off does
   * not start the closing reads. A later command for the same slot
   * replaces this one.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param on True commands on.
   * @return False when the slot is out of range.
   */
  bool commandState(uint8_t moduleSlot, bool on);

  /**
   * Records a reset for one module. Does not touch I2C and does not
   * restart the command-absence timer. The desired on/off state is
   * left as it was.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return False when the slot is out of range.
   */
  bool commandReset(uint8_t moduleSlot);

  /**
   * Reports whether the pump state for a slot is known.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True after a successful state query for the current identity.
   */
  bool stateKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached pump state.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param state Set when a state has been stored.
   * @return False when no state has been stored.
   */
  bool pumpState(uint8_t moduleSlot, PumpState* state) const;

  /**
   * Reads how many states have been stored for one pump.
   * The value increases each time a state is stored, including when
   * the state is unchanged. Zero means no state is stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return State generation, or 0 when none has been stored.
   */
  uint32_t stateRevision(uint8_t moduleSlot) const;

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
   * Reads the now, cycle, and totals interval used while the pump
   * is on, and as the wait after a run ends.
   *
   * @return Interval in milliseconds.
   */
  uint32_t infoIntervalMs() const;

  /**
   * Reads the now, cycle, and totals interval used while the pump
   * is off.
   *
   * @return Interval in milliseconds.
   */
  uint32_t idleInfoIntervalMs() const;

  /**
   * Reports whether a now sample is stored for the current identity.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True after a successful GET_PUMP_NOW.
   */
  bool nowKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached now sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param sample Set when a sample has been stored.
   * @return False when no sample has been stored.
   */
  bool pumpNow(uint8_t moduleSlot, PumpNow* sample) const;

  /**
   * Reads how many now samples have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t nowRevision(uint8_t moduleSlot) const;

  /**
   * Reports whether a cycle sample is stored for the current identity.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True after a successful GET_PUMP_CYCLE.
   */
  bool cycleKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached cycle sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param sample Set when a sample has been stored.
   * @return False when no sample has been stored.
   */
  bool pumpCycle(uint8_t moduleSlot, PumpCycle* sample) const;

  /**
   * Reads how many cycle samples have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t cycleRevision(uint8_t moduleSlot) const;

  /**
   * Reports whether a totals sample is stored for the current identity.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True after a successful GET_PUMP_TOTALS.
   */
  bool totalsKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached totals sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param sample Set when a sample has been stored.
   * @return False when no sample has been stored.
   */
  bool pumpTotals(uint8_t moduleSlot, PumpTotals* sample) const;

  /**
   * Reads how many totals samples have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t totalsRevision(uint8_t moduleSlot) const;

  /**
   * Reports whether a fault reason is stored for the current episode.
   * A cleared fault stores reason 0 without a read.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when a reason can be published.
   */
  bool faultReportKnown(uint8_t moduleSlot) const;

  /**
   * Reads the cached fault reason.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param report Set when a reason has been stored.
   * @return False when no reason has been stored.
   */
  bool pumpFaultReport(uint8_t moduleSlot, PumpFaultReport* report) const;

  /**
   * Reads how many fault reasons have been stored.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Generation, or 0 when none has been stored.
   */
  uint32_t faultRevision(uint8_t moduleSlot) const;

  /**
   * Reports whether the slot is an online pump.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when pump queries are allowed.
   */
  bool moduleOnline(uint8_t moduleSlot) const;

private:
  /**
   * Which info reads are still scheduled. Idle has finished a fault
   * set. Periodic repeats while the pump is on. Off repeats while
   * the pump is off. Closing owes one now, one cycle, and one totals
   * for a fault, then returns to idle.
   */
  enum class InfoMode : uint8_t
  {
    Idle,
    Periodic,
    Off,
    Closing,
  };

  struct SlotRuntime
  {
    uint32_t epoch;
    bool stateKnown;
    PumpState state;
    uint32_t revision;
    uint8_t readAttempts;
    uint32_t readRetryAt;
    uint32_t nextPollAt;
    InfoMode infoMode;
    bool nowOwed;
    bool cycleOwed;
    bool totalsOwed;
    bool nowKnown;
    PumpNow now;
    uint32_t nowRevision;
    uint8_t nowAttempts;
    uint32_t nextNowAt;
    bool cycleKnown;
    PumpCycle cycle;
    uint32_t cycleRevision;
    uint8_t cycleAttempts;
    uint32_t nextCycleAt;
    bool totalsKnown;
    PumpTotals totals;
    uint32_t totalsRevision;
    uint8_t totalsAttempts;
    uint32_t nextTotalsAt;
    bool faultKnown;
    PumpFaultReport fault;
    uint32_t faultRevision;
    uint8_t faultAttempts;
    uint32_t faultRetryAt;
  };

  struct Intent
  {
    bool desiredValid;
    bool desiredOn;
    bool applyPending;
    uint8_t applyAttempts;
    bool resetPending;
    uint8_t resetAttempts;
    bool refreshNow;
    bool refreshArmed;
    uint8_t refreshAttempts;
    uint32_t nextRefreshAt;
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
   * Forgets a cached state when a slot is not an Online Pump, and
   * when its identity epoch changes. Drops a command when the slot
   * can never be a Pump module.
   *
   * @return Nothing.
   */
  void _syncSessions();

  /**
   * Clears one slot's cached state and poll timer.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _clearCache(uint8_t moduleSlot);

  /**
   * Forgets the desired state and any pending reset for one slot.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _clearIntent(uint8_t moduleSlot);

  /**
   * Starts the silence window on the first pass, and commands every
   * pump off once the window elapses.
   *
   * @return Nothing.
   */
  void _armSilence();

  /**
   * Marks one slot to be driven off. Does not restart the silence
   * window and does not cancel a pending reset.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _armOff(uint8_t moduleSlot);

  /**
   * Reports whether a slot is an Online Pump module.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when pump queries are allowed.
   */
  bool _isActivePump(uint8_t moduleSlot) const;

  /**
   * Reports whether a slot can never host a Pump module.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True for Empty, Fault, Unsupported, or a different type.
   */
  bool _intentTargetIsTerminal(uint8_t moduleSlot) const;

  /**
   * Reads the pump state for one module that does not have one yet.
   *
   * @return True when a state query was issued.
   */
  bool _serviceUnknown();

  /**
   * Sends one pending reset.
   *
   * @return True when a reset was issued.
   */
  bool _serviceReset();

  /**
   * Drives one pump toward the desired state. Skips a pump that
   * already matches, and a pump whose known state is fault.
   *
   * @return True when a set was issued.
   */
  bool _serviceApply();

  /**
   * Sends SET_PUMP on again while the desired state is on and the
   * known state is on. An accepted on command is due immediately.
   * After a successful on, the next one is due at the poll interval.
   *
   * @return True when a refresh was issued.
   */
  bool _serviceRefresh();

  /**
   * Schedules the next on refresh and the next state poll together.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _armOnRefresh(uint8_t moduleSlot);

  /**
   * Reads one due pump state.
   *
   * @return True when a periodic query was issued.
   */
  bool _servicePeriodic();

  /**
   * Sends GET_FAULT once for a fault whose reason is not stored yet.
   *
   * @return True when a fault read was issued.
   */
  bool _serviceFault();

  /**
   * Reads one due now, cycle, or totals sample. Now is first, then
   * cycle, then totals. An earlier slot is served before a later one.
   * On reads follow the info interval. Off reads follow the idle
   * interval, after one info-interval wait when a run has just ended.
   * A fault set stops when each record has succeeded or been given up.
   * A set that is not due yet leaves the pass free.
   *
   * @return True when an info read was issued.
   */
  bool _serviceInfo();

  /**
   * Starts the repeating info period. A period that is already
   * running keeps its due times. A known fault does not start it.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _startPeriodic(uint8_t moduleSlot);

  /**
   * Owes one now, one cycle, and one totals for a fault. delay waits
   * out the on interval before the first read. Replaces a repeating
   * period. The set does not repeat.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param delay True to wait the on interval. False is due now.
   * @return Nothing.
   */
  void _startClosing(uint8_t moduleSlot, bool delay);

  /**
   * Repeats now, cycle, and totals while the pump is off. A period
   * that is already running keeps its due times. delay waits out the
   * on interval before the first read.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param delay True to wait the on interval. False is due now.
   * @return Nothing.
   */
  void _startOff(uint8_t moduleSlot, bool delay);

  /**
   * Moves the info period from a stored state. On starts the
   * repeating on period. Off starts or keeps the idle period, and
   * waits the on interval when a run has just ended. Fault owes one
   * set, with that same wait when a run has just ended.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param state State just stored.
   * @param wasKnown True when a state was already stored.
   * @return Nothing.
   */
  void _followInfo(uint8_t moduleSlot, PumpState state, bool wasKnown);

  /**
   * Reads now once. A one-shot failure is given up after three tries.
   * A repeating failure waits out repeatMs.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param once True when this read belongs to the fault set.
   * @param repeatMs Gap after success, and after three failures,
   *        when once is false.
   * @return Nothing.
   */
  void _queryNow(uint8_t moduleSlot, bool once, uint32_t repeatMs);

  /**
   * Reads cycle once. A one-shot failure is given up after three tries.
   * A repeating failure waits out repeatMs.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param once True when this read belongs to the fault set.
   * @param repeatMs Gap after success, and after three failures,
   *        when once is false.
   * @return Nothing.
   */
  void _queryCycle(uint8_t moduleSlot, bool once, uint32_t repeatMs);

  /**
   * Reads totals once. A one-shot failure is given up after three
   * tries. A repeating failure waits out repeatMs.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param once True when this read belongs to the fault set.
   * @param repeatMs Gap after success, and after three failures,
   *        when once is false.
   * @return Nothing.
   */
  void _queryTotals(uint8_t moduleSlot, bool once, uint32_t repeatMs);

  /**
   * Counts a failed repeating info read or a failed fault read.
   * Three failures wait out intervalMs.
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
   * that record so a dead board does not stay in the set.
   *
   * @param attempts Attempt counter. Reset when the record is dropped.
   * @param owed Cleared after three failures.
   * @return Nothing.
   */
  void _failClosing(uint8_t* attempts, bool* owed);

  /**
   * Stores reason 0 after a faulted pump reports off or on.
   * Does not send GET_FAULT.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return Nothing.
   */
  void _storeFaultNone(uint8_t moduleSlot);

  /**
   * Increases a sample generation. Zero is reserved for "none stored",
   * so the counter skips from the maximum back to 1.
   *
   * @param revision Current generation.
   * @return The next generation.
   */
  uint32_t _bumpRevision(uint32_t revision) const;

  /**
   * Finds a slot whose first state query is due, preferring a
   * commanded slot.
   *
   * @return Slot index, or -1.
   */
  int8_t _slotNeedingState() const;

  /**
   * Finds the slot whose periodic read should run.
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
   * Reports whether a known state already satisfies the desired state.
   * A fault does not match, because on and off are not sent while
   * the pump is faulted.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @return True when no SET is required.
   */
  bool _matches(uint8_t moduleSlot) const;

  /**
   * Stores a state result. A poll that disagrees with the desired
   * state arms another set, except while the pump is faulted.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param state State reported by the module.
   * @param fromPoll True when this store came from a read or a reset,
   *        so a mismatch can arm a set.
   * @return Nothing.
   */
  void _rememberState(uint8_t moduleSlot, PumpState state, bool fromPoll);
};
