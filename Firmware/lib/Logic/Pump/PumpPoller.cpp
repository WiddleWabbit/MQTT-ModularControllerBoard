#include "PumpPoller.h"

// ========== Construction ==========

PumpPoller::PumpPoller(ModuleHost& moduleHost, IClock& clock,
                       uint32_t pollIntervalMs, uint32_t commandTimeoutMs,
                       uint32_t infoIntervalMs, uint32_t idleInfoIntervalMs)
  : _moduleHost(moduleHost),
    _clock(clock),
    _intervalMs(pollIntervalMs == 0 ? kDefaultPollIntervalMs : pollIntervalMs),
    _commandTimeoutMs(commandTimeoutMs == 0 ? kDefaultCommandTimeoutMs
                                            : commandTimeoutMs),
    _infoIntervalMs(infoIntervalMs == 0 ? kDefaultInfoIntervalMs
                                        : infoIntervalMs),
    _idleInfoIntervalMs(idleInfoIntervalMs == 0
                            ? kDefaultIdleInfoIntervalMs
                            : idleInfoIntervalMs),
    _silenceStarted(false),
    _silenceAnchor(0),
    _failsafeActive(false)
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    _clearCache(slot);
    _clearIntent(slot);
  }
}


// ========== Public API ==========

/**
 * Issues at most one pump query. No-op when nothing is due.
 * Call after ModuleHost::update() returns.
 *
 * @return Nothing.
 */
void PumpPoller::update()
{
  _syncSessions();
  _armSilence();
  if (_serviceUnknown())
  {
    return;
  }
  if (_serviceReset())
  {
    return;
  }
  if (_serviceApply())
  {
    return;
  }
  if (_serviceRefresh())
  {
    return;
  }
  if (_serviceFault())
  {
    return;
  }
  if (_serviceInfo())
  {
    return;
  }
  _servicePeriodic();
}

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
bool PumpPoller::commandState(uint8_t moduleSlot, bool on)
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  _silenceStarted = true;
  _silenceAnchor = _clock.millis();
  _failsafeActive = false;
  Intent& intent = _intent[moduleSlot];
  intent.desiredValid = true;
  intent.desiredOn = on;
  intent.applyPending = true;
  intent.applyAttempts = 0;
  if (on)
  {
    intent.refreshNow = true;
    intent.refreshAttempts = 0;
    _startPeriodic(moduleSlot);
  }
  else
  {
    intent.refreshNow = false;
    intent.refreshArmed = false;
    intent.refreshAttempts = 0;
    intent.nextRefreshAt = 0;
  }
  return true;
}

/**
 * Records a reset for one module. Does not touch I2C and does not
 * restart the command-absence timer. The desired on/off state is
 * left as it was.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return False when the slot is out of range.
 */
bool PumpPoller::commandReset(uint8_t moduleSlot)
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  Intent& intent = _intent[moduleSlot];
  intent.resetPending = true;
  intent.resetAttempts = 0;
  return true;
}

/**
 * Reports whether the pump state for a slot is known.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True after a successful state query for the current identity.
 */
bool PumpPoller::stateKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].stateKnown;
}

/**
 * Reads the cached pump state.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param state Set when a state has been stored.
 * @return False when no state has been stored.
 */
bool PumpPoller::pumpState(uint8_t moduleSlot, PumpState* state) const
{
  if (state == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].stateKnown)
  {
    return false;
  }
  *state = _runtime[moduleSlot].state;
  return true;
}

/**
 * Reads how many states have been stored for one pump.
 * The value increases each time a state is stored, including when
 * the state is unchanged. Zero means no state is stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return State generation, or 0 when none has been stored.
 */
uint32_t PumpPoller::stateRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].revision;
}

/**
 * Reads the poll interval in use.
 *
 * @return Poll interval in milliseconds.
 */
uint32_t PumpPoller::pollIntervalMs() const
{
  return _intervalMs;
}

/**
 * Reads the command-absence timeout in use.
 *
 * @return Timeout in milliseconds.
 */
uint32_t PumpPoller::commandTimeoutMs() const
{
  return _commandTimeoutMs;
}

/**
 * Reads the now, cycle, and totals interval in use.
 *
 * @return Interval in milliseconds.
 */
uint32_t PumpPoller::infoIntervalMs() const
{
  return _infoIntervalMs;
}

/**
 * Reads the now, cycle, and totals interval used while the pump
 * is off.
 *
 * @return Interval in milliseconds.
 */
uint32_t PumpPoller::idleInfoIntervalMs() const
{
  return _idleInfoIntervalMs;
}

/**
 * Reports whether a now sample is stored for the current identity.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True after a successful GET_PUMP_NOW.
 */
bool PumpPoller::nowKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].nowKnown;
}

/**
 * Reads the cached now sample.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param sample Set when a sample has been stored.
 * @return False when no sample has been stored.
 */
bool PumpPoller::pumpNow(uint8_t moduleSlot, PumpNow* sample) const
{
  if (sample == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].nowKnown)
  {
    return false;
  }
  *sample = _runtime[moduleSlot].now;
  return true;
}

/**
 * Reads how many now samples have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t PumpPoller::nowRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].nowRevision;
}

/**
 * Reports whether a cycle sample is stored for the current identity.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True after a successful GET_PUMP_CYCLE.
 */
bool PumpPoller::cycleKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].cycleKnown;
}

/**
 * Reads the cached cycle sample.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param sample Set when a sample has been stored.
 * @return False when no sample has been stored.
 */
bool PumpPoller::pumpCycle(uint8_t moduleSlot, PumpCycle* sample) const
{
  if (sample == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].cycleKnown)
  {
    return false;
  }
  *sample = _runtime[moduleSlot].cycle;
  return true;
}

/**
 * Reads how many cycle samples have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t PumpPoller::cycleRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].cycleRevision;
}

/**
 * Reports whether a totals sample is stored for the current identity.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True after a successful GET_PUMP_TOTALS.
 */
bool PumpPoller::totalsKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].totalsKnown;
}

/**
 * Reads the cached totals sample.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param sample Set when a sample has been stored.
 * @return False when no sample has been stored.
 */
bool PumpPoller::pumpTotals(uint8_t moduleSlot, PumpTotals* sample) const
{
  if (sample == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].totalsKnown)
  {
    return false;
  }
  *sample = _runtime[moduleSlot].totals;
  return true;
}

/**
 * Reads how many totals samples have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t PumpPoller::totalsRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].totalsRevision;
}

/**
 * Reports whether a fault reason is stored for the current episode.
 * A cleared fault stores reason 0 without a read.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when a reason can be published.
 */
bool PumpPoller::faultReportKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].faultKnown;
}

/**
 * Reads the cached fault reason.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param report Set when a reason has been stored.
 * @return False when no reason has been stored.
 */
bool PumpPoller::pumpFaultReport(uint8_t moduleSlot,
                                 PumpFaultReport* report) const
{
  if (report == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].faultKnown)
  {
    return false;
  }
  *report = _runtime[moduleSlot].fault;
  return true;
}

/**
 * Reads how many fault reasons have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t PumpPoller::faultRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].faultRevision;
}

/**
 * Reports whether the slot is an online pump.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when pump queries are allowed.
 */
bool PumpPoller::moduleOnline(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _isActivePump(moduleSlot);
}


// ========== Session Sync ==========

/**
 * Forgets a cached state when a slot is not an Online Pump, and
 * when its identity epoch changes. Drops a command when the slot
 * can never be a Pump module.
 *
 * @return Nothing.
 */
void PumpPoller::_syncSessions()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (!_isActivePump(slot))
    {
      _clearCache(slot);
      if (_intentTargetIsTerminal(slot))
      {
        _clearIntent(slot);
      }
      continue;
    }
    const uint32_t epoch = _moduleHost.identityEpoch(slot);
    if (_runtime[slot].epoch != epoch)
    {
      const Intent saved = _intent[slot];
      _clearCache(slot);
      _runtime[slot].epoch = epoch;
      _intent[slot] = saved;
      _intent[slot].applyAttempts = 0;
      _intent[slot].resetAttempts = 0;
      _intent[slot].refreshAttempts = 0;
      if (saved.desiredValid)
      {
        _intent[slot].applyPending = true;
      }
      if (saved.desiredOn)
      {
        _intent[slot].refreshNow = true;
      }
    }
  }
}

/**
 * Clears one slot's cached state and poll timer.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_clearCache(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  runtime.epoch = 0;
  runtime.stateKnown = false;
  runtime.state = PumpState::Off;
  runtime.revision = 0;
  runtime.readAttempts = 0;
  runtime.readRetryAt = 0;
  runtime.nextPollAt = 0;
  runtime.infoMode = InfoMode::Idle;
  runtime.nowOwed = false;
  runtime.cycleOwed = false;
  runtime.totalsOwed = false;
  runtime.nowKnown = false;
  runtime.now = PumpNow();
  runtime.nowRevision = 0;
  runtime.nowAttempts = 0;
  runtime.nextNowAt = 0;
  runtime.cycleKnown = false;
  runtime.cycle = PumpCycle();
  runtime.cycleRevision = 0;
  runtime.cycleAttempts = 0;
  runtime.nextCycleAt = 0;
  runtime.totalsKnown = false;
  runtime.totals = PumpTotals();
  runtime.totalsRevision = 0;
  runtime.totalsAttempts = 0;
  runtime.nextTotalsAt = 0;
  runtime.faultKnown = false;
  runtime.fault = PumpFaultReport();
  runtime.faultRevision = 0;
  runtime.faultAttempts = 0;
  runtime.faultRetryAt = 0;
}

/**
 * Forgets the desired state and any pending reset for one slot.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_clearIntent(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  intent.desiredValid = false;
  intent.desiredOn = false;
  intent.applyPending = false;
  intent.applyAttempts = 0;
  intent.resetPending = false;
  intent.resetAttempts = 0;
  intent.refreshNow = false;
  intent.refreshArmed = false;
  intent.refreshAttempts = 0;
  intent.nextRefreshAt = 0;
}

/**
 * Starts the silence window on the first pass, and commands every
 * pump off once the window elapses.
 *
 * @return Nothing.
 */
void PumpPoller::_armSilence()
{
  if (!_silenceStarted)
  {
    _silenceStarted = true;
    _silenceAnchor = _clock.millis();
  }
  if (!_failsafeActive)
  {
    const uint32_t elapsed =
        static_cast<uint32_t>(_clock.millis() - _silenceAnchor);
    if (elapsed < _commandTimeoutMs)
    {
      return;
    }
    _failsafeActive = true;
  }
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    _armOff(slot);
  }
}

/**
 * Marks one slot to be driven off. Does not restart the silence
 * window and does not cancel a pending reset.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_armOff(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  intent.refreshNow = false;
  intent.refreshArmed = false;
  intent.refreshAttempts = 0;
  intent.nextRefreshAt = 0;
  if (intent.desiredValid && !intent.desiredOn)
  {
    return;
  }
  intent.desiredValid = true;
  intent.desiredOn = false;
  intent.applyPending = true;
  intent.applyAttempts = 0;
}

/**
 * Reports whether a slot is an Online Pump module.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when pump queries are allowed.
 */
bool PumpPoller::_isActivePump(uint8_t moduleSlot) const
{
  return _moduleHost.state(moduleSlot) == SlotState::Online &&
         _moduleHost.typeId(moduleSlot) == module_protocol::kTypePumpModule;
}

/**
 * Reports whether a slot can never host a Pump module.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True for Empty, Fault, Unsupported, or a different type.
 */
bool PumpPoller::_intentTargetIsTerminal(uint8_t moduleSlot) const
{
  const SlotState state = _moduleHost.state(moduleSlot);
  if (state == SlotState::Empty || state == SlotState::Fault ||
      state == SlotState::Unsupported)
  {
    return true;
  }
  return state == SlotState::Online &&
         _moduleHost.typeId(moduleSlot) != module_protocol::kTypePumpModule;
}


// ========== Commands ==========

/**
 * Reads the pump state for one module that does not have one yet.
 *
 * @return True when a state query was issued.
 */
bool PumpPoller::_serviceUnknown()
{
  const int8_t slot = _slotNeedingState();
  if (slot < 0)
  {
    return false;
  }
  SlotRuntime& runtime = _runtime[slot];
  const PumpStateResult reading =
      queryPumpState(_moduleHost, static_cast<uint8_t>(slot));
  if (reading.status == PumpQueryStatus::Ok)
  {
    _rememberState(static_cast<uint8_t>(slot), reading.state, true);
    runtime.readAttempts = 0;
    runtime.readRetryAt = 0;
    runtime.nextPollAt = _clock.millis() + _intervalMs;
    return true;
  }

  runtime.readAttempts = static_cast<uint8_t>(runtime.readAttempts + 1);
  if (runtime.readAttempts >= kPumpQueryAttempts)
  {
    runtime.readAttempts = 0;
    runtime.readRetryAt = _clock.millis() + _intervalMs;
  }
  return true;
}

/**
 * Sends one pending reset.
 *
 * @return True when a reset was issued.
 */
bool PumpPoller::_serviceReset()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    Intent& intent = _intent[slot];
    if (!intent.resetPending || !_isActivePump(slot) ||
        !_runtime[slot].stateKnown)
    {
      continue;
    }
    const PumpStateResult reset = resetPump(_moduleHost, slot);
    if (reset.status == PumpQueryStatus::Ok)
    {
      _rememberState(slot, reset.state, true);
      intent.resetPending = false;
      intent.resetAttempts = 0;
      return true;
    }
    intent.resetAttempts = static_cast<uint8_t>(intent.resetAttempts + 1);
    if (intent.resetAttempts >= kPumpQueryAttempts)
    {
      intent.resetPending = false;
      intent.resetAttempts = 0;
    }
    return true;
  }
  return false;
}

/**
 * Drives one pump toward the desired state. Skips a pump that
 * already matches, and a pump whose known state is fault.
 *
 * @return True when a set was issued.
 */
bool PumpPoller::_serviceApply()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    Intent& intent = _intent[slot];
    SlotRuntime& runtime = _runtime[slot];
    if (!intent.applyPending || intent.resetPending || !_isActivePump(slot) ||
        !runtime.stateKnown)
    {
      continue;
    }
    if (runtime.state == PumpState::Fault)
    {
      continue;
    }
    if (_matches(slot))
    {
      intent.applyPending = false;
      intent.applyAttempts = 0;
      continue;
    }

    const PumpStateResult written = setPump(_moduleHost, slot, intent.desiredOn);
    if (written.status == PumpQueryStatus::Ok)
    {
      _rememberState(slot, written.state, false);
      if (written.state == PumpState::Fault || _matches(slot))
      {
        intent.applyPending = false;
        intent.applyAttempts = 0;
        if (intent.desiredOn && written.state == PumpState::On)
        {
          _armOnRefresh(slot);
        }
      }
      else
      {
        intent.applyAttempts = static_cast<uint8_t>(intent.applyAttempts + 1);
        if (intent.applyAttempts >= kPumpQueryAttempts)
        {
          intent.applyPending = false;
          intent.applyAttempts = 0;
        }
      }
    }
    else
    {
      intent.applyAttempts = static_cast<uint8_t>(intent.applyAttempts + 1);
      if (intent.applyAttempts >= kPumpQueryAttempts)
      {
        intent.applyPending = false;
        intent.applyAttempts = 0;
      }
    }
    return true;
  }
  return false;
}

/**
 * Sends SET_PUMP on again while the desired state is on and the
 * known state is on. An accepted on command is due immediately.
 * After a successful on, the next one is due at the poll interval.
 *
 * @return True when a refresh was issued.
 */
bool PumpPoller::_serviceRefresh()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    Intent& intent = _intent[slot];
    SlotRuntime& runtime = _runtime[slot];
    if (intent.resetPending || !intent.desiredValid || !intent.desiredOn ||
        !_isActivePump(slot) || !runtime.stateKnown ||
        runtime.state != PumpState::On)
    {
      continue;
    }
    const bool due = intent.refreshNow ||
                     (intent.refreshArmed && _isDue(intent.nextRefreshAt));
    if (!due)
    {
      continue;
    }

    const PumpStateResult written = setPump(_moduleHost, slot, true);
    if (written.status == PumpQueryStatus::Ok)
    {
      _rememberState(slot, written.state, true);
      if (written.state == PumpState::On)
      {
        _armOnRefresh(slot);
      }
      else if (written.state == PumpState::Fault)
      {
        intent.refreshNow = false;
        intent.refreshArmed = false;
        intent.refreshAttempts = 0;
        intent.nextRefreshAt = 0;
        runtime.nextPollAt = _clock.millis() + _intervalMs;
      }
      else
      {
        intent.refreshNow = false;
        intent.refreshAttempts = 0;
      }
    }
    else
    {
      intent.refreshAttempts =
          static_cast<uint8_t>(intent.refreshAttempts + 1);
      if (intent.refreshAttempts >= kPumpQueryAttempts)
      {
        _armOnRefresh(slot);
      }
      else
      {
        intent.refreshNow = true;
      }
    }
    return true;
  }
  return false;
}

/**
 * Schedules the next on refresh and the next state poll together.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_armOnRefresh(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  const uint32_t due = _clock.millis() + _intervalMs;
  intent.refreshNow = false;
  intent.refreshAttempts = 0;
  intent.refreshArmed = true;
  intent.nextRefreshAt = due;
  _runtime[moduleSlot].nextPollAt = due;
}

/**
 * Finds a slot whose first state query is due, preferring a
 * commanded slot.
 *
 * @return Slot index, or -1.
 */
int8_t PumpPoller::_slotNeedingState() const
{
  for (uint8_t pass = 0; pass < 2; ++pass)
  {
    for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
    {
      const Intent& intent = _intent[slot];
      const SlotRuntime& runtime = _runtime[slot];
      if (!_isActivePump(slot) || runtime.stateKnown ||
          !_isDue(runtime.readRetryAt))
      {
        continue;
      }
      const bool commanded =
          intent.resetPending || intent.applyPending || intent.desiredValid;
      if (pass == 0 && !commanded)
      {
        continue;
      }
      return static_cast<int8_t>(slot);
    }
  }
  return -1;
}

/**
 * Reports whether a known state already satisfies the desired state.
 * A fault does not match, because on and off are not sent while
 * the pump is faulted.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when no SET is required.
 */
bool PumpPoller::_matches(uint8_t moduleSlot) const
{
  const SlotRuntime& runtime = _runtime[moduleSlot];
  const Intent& intent = _intent[moduleSlot];
  if (!runtime.stateKnown || !intent.desiredValid ||
      runtime.state == PumpState::Fault)
  {
    return false;
  }
  if (intent.desiredOn)
  {
    return runtime.state == PumpState::On;
  }
  return runtime.state == PumpState::Off;
}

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
void PumpPoller::_rememberState(uint8_t moduleSlot, PumpState state,
                                bool fromPoll)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  const bool wasFault =
      runtime.stateKnown && runtime.state == PumpState::Fault;
  const bool wasKnown = runtime.stateKnown;
  runtime.stateKnown = true;
  runtime.state = state;
  runtime.revision = _bumpRevision(runtime.revision);
  _followInfo(moduleSlot, state, wasKnown);
  if (state == PumpState::Fault)
  {
    if (!wasFault)
    {
      runtime.faultKnown = false;
      runtime.faultAttempts = 0;
      runtime.faultRetryAt = 0;
    }
  }
  else if (wasFault)
  {
    _storeFaultNone(moduleSlot);
  }
  if (!fromPoll || !_intent[moduleSlot].desiredValid ||
      state == PumpState::Fault)
  {
    return;
  }
  if (!_matches(moduleSlot))
  {
    _intent[moduleSlot].applyPending = true;
    _intent[moduleSlot].applyAttempts = 0;
  }
}


// ========== Periodic Read ==========

/**
 * Reads one due pump state.
 *
 * @return True when a periodic query was issued.
 */
bool PumpPoller::_servicePeriodic()
{
  const int8_t slot = _periodicSlot();
  if (slot < 0)
  {
    return false;
  }
  SlotRuntime& runtime = _runtime[slot];
  const PumpStateResult reading =
      queryPumpState(_moduleHost, static_cast<uint8_t>(slot));
  if (reading.status == PumpQueryStatus::Ok)
  {
    _rememberState(static_cast<uint8_t>(slot), reading.state, true);
    runtime.readAttempts = 0;
    runtime.nextPollAt = _clock.millis() + _intervalMs;
    return true;
  }
  runtime.readAttempts = static_cast<uint8_t>(runtime.readAttempts + 1);
  if (runtime.readAttempts >= kPumpQueryAttempts)
  {
    runtime.readAttempts = 0;
    runtime.nextPollAt = _clock.millis() + _intervalMs;
  }
  return true;
}

/**
 * Finds the slot whose periodic read should run.
 *
 * @return Slot index, or -1.
 */
int8_t PumpPoller::_periodicSlot() const
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    const SlotRuntime& runtime = _runtime[slot];
    if (_isActivePump(slot) && runtime.stateKnown && runtime.nextPollAt != 0 &&
        _isDue(runtime.nextPollAt))
    {
      return static_cast<int8_t>(slot);
    }
  }
  return -1;
}

/**
 * Reports whether an absolute due time has been reached.
 * A due time of 0 is always due.
 *
 * @param due Absolute monotonic time, or 0.
 * @return True when the time is due.
 */
bool PumpPoller::_isDue(uint32_t due) const
{
  if (due == 0)
  {
    return true;
  }
  return static_cast<uint32_t>(_clock.millis() - due) < 0x80000000u;
}


// ========== Info ==========

/**
 * Sends GET_FAULT once for a fault whose reason is not stored yet.
 *
 * @return True when a fault read was issued.
 */
bool PumpPoller::_serviceFault()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    SlotRuntime& runtime = _runtime[slot];
    if (!_isActivePump(slot) || !runtime.stateKnown ||
        runtime.state != PumpState::Fault || runtime.faultKnown ||
        !_isDue(runtime.faultRetryAt))
    {
      continue;
    }
    const PumpFaultResult reading = queryPumpFault(_moduleHost, slot);
    if (reading.status == PumpQueryStatus::Ok)
    {
      runtime.fault = reading.report;
      runtime.faultKnown = true;
      runtime.faultAttempts = 0;
      runtime.faultRevision = _bumpRevision(runtime.faultRevision);
      return true;
    }
    _failInfo(&runtime.faultAttempts, &runtime.faultRetryAt,
              _infoIntervalMs);
    return true;
  }
  return false;
}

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
bool PumpPoller::_serviceInfo()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    SlotRuntime& runtime = _runtime[slot];
    if (!_isActivePump(slot) || !runtime.stateKnown ||
        runtime.infoMode == InfoMode::Idle)
    {
      continue;
    }
    if (runtime.infoMode == InfoMode::Closing)
    {
      if (runtime.nowOwed)
      {
        if (!_isDue(runtime.nextNowAt))
        {
          continue;
        }
        _queryNow(slot, true, 0);
        return true;
      }
      if (runtime.cycleOwed)
      {
        if (!_isDue(runtime.nextCycleAt))
        {
          continue;
        }
        _queryCycle(slot, true, 0);
        return true;
      }
      if (runtime.totalsOwed)
      {
        if (!_isDue(runtime.nextTotalsAt))
        {
          continue;
        }
        _queryTotals(slot, true, 0);
        return true;
      }
      runtime.infoMode = InfoMode::Idle;
      continue;
    }
    const uint32_t repeat = runtime.infoMode == InfoMode::Off
                                ? _idleInfoIntervalMs
                                : _infoIntervalMs;
    if (_isDue(runtime.nextNowAt))
    {
      _queryNow(slot, false, repeat);
      return true;
    }
    if (_isDue(runtime.nextCycleAt))
    {
      _queryCycle(slot, false, repeat);
      return true;
    }
    if (_isDue(runtime.nextTotalsAt))
    {
      _queryTotals(slot, false, repeat);
      return true;
    }
  }
  return false;
}

/**
 * Starts the repeating info period. A period that is already
 * running keeps its due times. A known fault does not start it.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_startPeriodic(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  if (runtime.infoMode == InfoMode::Periodic)
  {
    return;
  }
  if (runtime.stateKnown && runtime.state == PumpState::Fault)
  {
    return;
  }
  runtime.infoMode = InfoMode::Periodic;
  runtime.nowOwed = false;
  runtime.cycleOwed = false;
  runtime.totalsOwed = false;
  runtime.nowAttempts = 0;
  runtime.cycleAttempts = 0;
  runtime.totalsAttempts = 0;
  runtime.nextNowAt = 0;
  runtime.nextCycleAt = 0;
  runtime.nextTotalsAt = 0;
}

/**
 * Owes one now, one cycle, and one totals for a fault. delay waits
 * out the on interval before the first read. Replaces a repeating
 * period. The set does not repeat.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param delay True to wait the on interval. False is due now.
 * @return Nothing.
 */
void PumpPoller::_startClosing(uint8_t moduleSlot, bool delay)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  const uint32_t due = delay ? _clock.millis() + _infoIntervalMs : 0;
  runtime.infoMode = InfoMode::Closing;
  runtime.nowOwed = true;
  runtime.cycleOwed = true;
  runtime.totalsOwed = true;
  runtime.nowAttempts = 0;
  runtime.cycleAttempts = 0;
  runtime.totalsAttempts = 0;
  runtime.nextNowAt = due;
  runtime.nextCycleAt = due;
  runtime.nextTotalsAt = due;
}

/**
 * Repeats now, cycle, and totals while the pump is off. A period
 * that is already running keeps its due times. delay waits out the
 * on interval before the first read.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param delay True to wait the on interval. False is due now.
 * @return Nothing.
 */
void PumpPoller::_startOff(uint8_t moduleSlot, bool delay)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  if (runtime.infoMode == InfoMode::Off)
  {
    return;
  }
  const uint32_t due = delay ? _clock.millis() + _infoIntervalMs : 0;
  runtime.infoMode = InfoMode::Off;
  runtime.nowOwed = false;
  runtime.cycleOwed = false;
  runtime.totalsOwed = false;
  runtime.nowAttempts = 0;
  runtime.cycleAttempts = 0;
  runtime.totalsAttempts = 0;
  runtime.nextNowAt = due;
  runtime.nextCycleAt = due;
  runtime.nextTotalsAt = due;
}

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
void PumpPoller::_followInfo(uint8_t moduleSlot, PumpState state,
                             bool wasKnown)
{
  if (state == PumpState::On)
  {
    _startPeriodic(moduleSlot);
    return;
  }
  const InfoMode mode = _runtime[moduleSlot].infoMode;
  if (state == PumpState::Off)
  {
    if (mode == InfoMode::Off)
    {
      return;
    }
    if (mode == InfoMode::Closing)
    {
      SlotRuntime& runtime = _runtime[moduleSlot];
      runtime.infoMode = InfoMode::Off;
      runtime.nowAttempts = 0;
      runtime.cycleAttempts = 0;
      runtime.totalsAttempts = 0;
      if (!runtime.nowOwed)
      {
        runtime.nextNowAt = _clock.millis() + _idleInfoIntervalMs;
      }
      if (!runtime.cycleOwed)
      {
        runtime.nextCycleAt = _clock.millis() + _idleInfoIntervalMs;
      }
      if (!runtime.totalsOwed)
      {
        runtime.nextTotalsAt = _clock.millis() + _idleInfoIntervalMs;
      }
      return;
    }
    _startOff(moduleSlot, wasKnown && mode == InfoMode::Periodic);
    return;
  }
  if (mode == InfoMode::Periodic)
  {
    _startClosing(moduleSlot, true);
    return;
  }
  if (!wasKnown || mode == InfoMode::Off)
  {
    _startClosing(moduleSlot, false);
  }
}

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
void PumpPoller::_queryNow(uint8_t moduleSlot, bool once, uint32_t repeatMs)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  const PumpNowResult reading = queryPumpNow(_moduleHost, moduleSlot);
  if (reading.status == PumpQueryStatus::Ok)
  {
    runtime.now = reading.sample;
    runtime.nowKnown = true;
    runtime.nowAttempts = 0;
    runtime.nowRevision = _bumpRevision(runtime.nowRevision);
    if (once)
    {
      runtime.nowOwed = false;
    }
    else
    {
      runtime.nextNowAt = _clock.millis() + repeatMs;
    }
    return;
  }
  if (once)
  {
    _failClosing(&runtime.nowAttempts, &runtime.nowOwed);
    return;
  }
  _failInfo(&runtime.nowAttempts, &runtime.nextNowAt, repeatMs);
}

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
void PumpPoller::_queryCycle(uint8_t moduleSlot, bool once,
                             uint32_t repeatMs)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  const PumpCycleResult reading = queryPumpCycle(_moduleHost, moduleSlot);
  if (reading.status == PumpQueryStatus::Ok)
  {
    runtime.cycle = reading.sample;
    runtime.cycleKnown = true;
    runtime.cycleAttempts = 0;
    runtime.cycleRevision = _bumpRevision(runtime.cycleRevision);
    if (once)
    {
      runtime.cycleOwed = false;
    }
    else
    {
      runtime.nextCycleAt = _clock.millis() + repeatMs;
    }
    return;
  }
  if (once)
  {
    _failClosing(&runtime.cycleAttempts, &runtime.cycleOwed);
    return;
  }
  _failInfo(&runtime.cycleAttempts, &runtime.nextCycleAt, repeatMs);
}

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
void PumpPoller::_queryTotals(uint8_t moduleSlot, bool once,
                              uint32_t repeatMs)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  const PumpTotalsResult reading =
      queryPumpTotals(_moduleHost, moduleSlot);
  if (reading.status == PumpQueryStatus::Ok)
  {
    runtime.totals = reading.sample;
    runtime.totalsKnown = true;
    runtime.totalsAttempts = 0;
    runtime.totalsRevision = _bumpRevision(runtime.totalsRevision);
    if (once)
    {
      runtime.totalsOwed = false;
    }
    else
    {
      runtime.nextTotalsAt = _clock.millis() + repeatMs;
    }
    return;
  }
  if (once)
  {
    _failClosing(&runtime.totalsAttempts, &runtime.totalsOwed);
    return;
  }
  _failInfo(&runtime.totalsAttempts, &runtime.nextTotalsAt, repeatMs);
}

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
void PumpPoller::_failInfo(uint8_t* attempts, uint32_t* nextAt,
                           uint32_t intervalMs)
{
  *attempts = static_cast<uint8_t>(*attempts + 1);
  if (*attempts >= kPumpQueryAttempts)
  {
    *attempts = 0;
    *nextAt = _clock.millis() + intervalMs;
  }
}

/**
 * Counts a failed read in the closing set. Three failures drop
 * that record so a dead board does not stay in the set.
 *
 * @param attempts Attempt counter. Reset when the record is dropped.
 * @param owed Cleared after three failures.
 * @return Nothing.
 */
void PumpPoller::_failClosing(uint8_t* attempts, bool* owed)
{
  *attempts = static_cast<uint8_t>(*attempts + 1);
  if (*attempts >= kPumpQueryAttempts)
  {
    *attempts = 0;
    *owed = false;
  }
}

/**
 * Stores reason 0 after a faulted pump reports off or on.
 * Does not send GET_FAULT.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void PumpPoller::_storeFaultNone(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  runtime.fault.reason = module_protocol::kFaultNone;
  runtime.fault.index = 0;
  runtime.faultKnown = true;
  runtime.faultAttempts = 0;
  runtime.faultRevision = _bumpRevision(runtime.faultRevision);
}

/**
 * Increases a sample generation. Zero is reserved for "none stored",
 * so the counter skips from the maximum back to 1.
 *
 * @param revision Current generation.
 * @return The next generation.
 */
uint32_t PumpPoller::_bumpRevision(uint32_t revision) const
{
  revision += 1;
  if (revision == 0)
  {
    revision = 1;
  }
  return revision;
}
