#include "SolenoidPoller.h"

// ========== Construction ==========

SolenoidPoller::SolenoidPoller(ModuleHost& moduleHost, IClock& clock,
                               uint32_t pollIntervalMs,
                               uint32_t commandTimeoutMs,
                               uint32_t infoIntervalMs,
                               uint32_t idleInfoIntervalMs)
  : _moduleHost(moduleHost),
    _clock(clock),
    _intervalMs(pollIntervalMs == 0 ? kDefaultPollIntervalMs : pollIntervalMs),
    _commandTimeoutMs(commandTimeoutMs == 0 ? kDefaultCommandTimeoutMs
                                            : commandTimeoutMs),
    _infoIntervalMs(infoIntervalMs == 0 ? kDefaultInfoIntervalMs
                                        : infoIntervalMs),
    _idleInfoIntervalMs(idleInfoIntervalMs == 0 ? kDefaultIdleInfoIntervalMs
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
 * Issues at most one solenoid query. No-op when nothing is due.
 * Call after ModuleHost::update() returns.
 *
 * @return Nothing.
 */
void SolenoidPoller::update()
{
  _syncSessions();
  _armSilence();
  if (_serviceCount())
  {
    return;
  }
  if (_serviceFault())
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
  if (_continueCycle())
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
bool SolenoidPoller::commandStates(uint8_t moduleSlot, const bool* desiredOn,
                                   uint8_t count)
{
  if (moduleSlot >= module_protocol::kSlotCount || desiredOn == nullptr ||
      count < 1 || count > module_protocol::kMaxSolenoidsPerModule)
  {
    return false;
  }
  _silenceStarted = true;
  _silenceAnchor = _clock.millis();
  _failsafeActive = false;
  Intent& intent = _intent[moduleSlot];
  intent.kind = IntentKind::States;
  intent.tokenCount = count;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    intent.desiredOn[index] = index < count ? desiredOn[index] : false;
    intent.deliver[index] = index < count;
  }
  intent.pending = true;
  intent.applying = false;
  intent.index = 0;
  intent.attempts = 0;
  return true;
}

/**
 * Records a reset for one output. Does not touch I2C and does not
 * restart the absence window.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return False when the slot or index is out of range.
 */
bool SolenoidPoller::commandReset(uint8_t moduleSlot, uint8_t solenoidIndex)
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return false;
  }
  _intent[moduleSlot].resetPending[solenoidIndex] = true;
  _intent[moduleSlot].resetAttempts = 0;
  return true;
}

/**
 * Reports whether the output count for a slot is known.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True after a successful count query for the current identity.
 */
bool SolenoidPoller::countKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return false;
  }
  return _runtime[moduleSlot].countKnown;
}

/**
 * Reads the cached output count.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Count, or 0 when it is not known.
 */
uint8_t SolenoidPoller::solenoidCount(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].countKnown)
  {
    return 0;
  }
  return _runtime[moduleSlot].count;
}

/**
 * Reads the cached state of one output.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param state Set when a state has been stored.
 * @return False when the count is unknown, the index is outside
 *         that count, or no state has been stored.
 */
bool SolenoidPoller::solenoidState(uint8_t moduleSlot, uint8_t solenoidIndex,
                                   SolenoidOutputState* state) const
{
  if (state == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_runtime[moduleSlot].countKnown ||
      solenoidIndex >= _runtime[moduleSlot].count)
  {
    return false;
  }
  const Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  if (!output.known)
  {
    return false;
  }
  *state = output.state;
  return true;
}

/**
 * Reads how many states have been stored for one output.
 * The value increases each time a state is stored, including when
 * the state is unchanged. Zero means no state is stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return State generation, or 0 when none has been stored.
 */
uint32_t SolenoidPoller::stateRevision(uint8_t moduleSlot,
                                       uint8_t solenoidIndex) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return 0;
  }
  return _runtime[moduleSlot].outputs[solenoidIndex].revision;
}

/**
 * Reads the poll interval in use.
 *
 * @return Poll interval in milliseconds.
 */
uint32_t SolenoidPoller::pollIntervalMs() const
{
  return _intervalMs;
}

/**
 * Reads the command-absence timeout in use.
 *
 * @return Timeout in milliseconds.
 */
uint32_t SolenoidPoller::commandTimeoutMs() const
{
  return _commandTimeoutMs;
}

/**
 * Reads the cycle and totals interval used while an output is on.
 *
 * @return Interval in milliseconds.
 */
uint32_t SolenoidPoller::infoIntervalMs() const
{
  return _infoIntervalMs;
}

/**
 * Reads the cycle and totals interval used while an output is off.
 *
 * @return Interval in milliseconds.
 */
uint32_t SolenoidPoller::idleInfoIntervalMs() const
{
  return _idleInfoIntervalMs;
}

/**
 * Reports whether a cycle sample is stored for the current identity.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return True when a sample can be published.
 */
bool SolenoidPoller::cycleKnown(uint8_t moduleSlot,
                                uint8_t solenoidIndex) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule ||
      !_isActiveSolenoid(moduleSlot))
  {
    return false;
  }
  return _runtime[moduleSlot].outputs[solenoidIndex].cycleKnown;
}

/**
 * Reads the cached cycle sample.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param sample Set when a sample is stored.
 * @return False when no sample is stored.
 */
bool SolenoidPoller::solenoidCycle(uint8_t moduleSlot, uint8_t solenoidIndex,
                                   SolenoidCycle* sample) const
{
  if (sample == nullptr || !cycleKnown(moduleSlot, solenoidIndex))
  {
    return false;
  }
  *sample = _runtime[moduleSlot].outputs[solenoidIndex].cycle;
  return true;
}

/**
 * Reads how many cycle samples have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t SolenoidPoller::cycleRevision(uint8_t moduleSlot,
                                       uint8_t solenoidIndex) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return 0;
  }
  return _runtime[moduleSlot].outputs[solenoidIndex].cycleRevision;
}

/**
 * Reports whether a totals sample is stored for the current identity.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return True when a sample can be published.
 */
bool SolenoidPoller::totalsKnown(uint8_t moduleSlot,
                                 uint8_t solenoidIndex) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule ||
      !_isActiveSolenoid(moduleSlot))
  {
    return false;
  }
  return _runtime[moduleSlot].outputs[solenoidIndex].totalsKnown;
}

/**
 * Reads the cached totals sample.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param sample Set when a sample is stored.
 * @return False when no sample is stored.
 */
bool SolenoidPoller::solenoidTotals(uint8_t moduleSlot, uint8_t solenoidIndex,
                                    SolenoidTotals* sample) const
{
  if (sample == nullptr || !totalsKnown(moduleSlot, solenoidIndex))
  {
    return false;
  }
  *sample = _runtime[moduleSlot].outputs[solenoidIndex].totals;
  return true;
}

/**
 * Reads how many totals samples have been stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return Generation, or 0 when none has been stored.
 */
uint32_t SolenoidPoller::totalsRevision(uint8_t moduleSlot,
                                        uint8_t solenoidIndex) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      solenoidIndex >= module_protocol::kMaxSolenoidsPerModule)
  {
    return 0;
  }
  return _runtime[moduleSlot].outputs[solenoidIndex].totalsRevision;
}

/**
 * Reports whether the fault list can be published.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when every current fault has a stored reason.
 */
bool SolenoidPoller::faultReportKnown(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount ||
      !_isActiveSolenoid(moduleSlot))
  {
    return false;
  }
  const SlotRuntime& runtime = _runtime[moduleSlot];
  if (runtime.faultRevision == 0 || !runtime.countKnown)
  {
    return false;
  }
  for (uint8_t index = 0; index < runtime.count; ++index)
  {
    const Output& output = runtime.outputs[index];
    if (output.known && output.state == SolenoidOutputState::Fault &&
        !output.faultKnown)
    {
      return false;
    }
  }
  return true;
}

/**
 * Reads the fault-list generation.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Generation, or 0 when the list has not been stored.
 */
uint32_t SolenoidPoller::faultRevision(uint8_t moduleSlot) const
{
  if (moduleSlot >= module_protocol::kSlotCount)
  {
    return 0;
  }
  return _runtime[moduleSlot].faultRevision;
}

/**
 * Reads one stored fault reason.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param reason Set when the list has been stored.
 * @return False when the list is not stored or the index is
 *         outside the count.
 */
bool SolenoidPoller::faultReason(uint8_t moduleSlot, uint8_t solenoidIndex,
                                 uint8_t* reason) const
{
  if (reason == nullptr || moduleSlot >= module_protocol::kSlotCount ||
      !_isActiveSolenoid(moduleSlot))
  {
    return false;
  }
  const SlotRuntime& runtime = _runtime[moduleSlot];
  if (runtime.faultRevision == 0 || !runtime.countKnown ||
      solenoidIndex >= runtime.count)
  {
    return false;
  }
  *reason = runtime.faultReason[solenoidIndex];
  return true;
}


// ========== Session Sync ==========

/**
 * Forgets cached outputs when a slot is not an Online Solenoid,
 * and when its identity epoch changes. Drops a desired-state
 * command when the slot can never be a Solenoid module.
 *
 * @return Nothing.
 */
void SolenoidPoller::_syncSessions()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (!_isActiveSolenoid(slot))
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
      if (saved.kind != IntentKind::None)
      {
        _intent[slot].pending = true;
        _intent[slot].applying = false;
        _intent[slot].index = 0;
        _intent[slot].attempts = 0;
      }
      if (saved.kind == IntentKind::States)
      {
        for (uint8_t index = 0;
             index < module_protocol::kMaxSolenoidsPerModule; ++index)
        {
          _intent[slot].deliver[index] = index < saved.tokenCount;
        }
      }
    }
  }
}

/**
 * Clears one slot's cached count, cycle, and outputs.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_clearCache(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  runtime.epoch = 0;
  runtime.countKnown = false;
  runtime.count = 0;
  runtime.countAttempts = 0;
  runtime.countRetryAt = 0;
  runtime.inCycle = false;
  runtime.index = 0;
  runtime.stepAttempts = 0;
  runtime.nextPollAt = 0;
  runtime.faultRefresh = false;
  runtime.faultRevision = 0;
  runtime.faultAttempts = 0;
  runtime.faultRetryAt = 0;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    runtime.faultReason[index] = module_protocol::kFaultNone;
    _blankOutput(runtime.outputs[index]);
  }
}

/**
 * Forgets a desired-state command for one slot.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_clearIntent(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  intent.kind = IntentKind::None;
  intent.tokenCount = 0;
  intent.pending = false;
  intent.applying = false;
  intent.index = 0;
  intent.attempts = 0;
  intent.resetAttempts = 0;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    intent.desiredOn[index] = false;
    intent.deliver[index] = false;
    intent.resetPending[index] = false;
  }
}

/**
 * Starts the silence window on the first pass, and commands every
 * output off once the window elapses.
 *
 * @return Nothing.
 */
void SolenoidPoller::_armSilence()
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
    if (_intent[slot].kind != IntentKind::AllOff)
    {
      _armAllOff(slot);
    }
  }
}

/**
 * Marks one slot to be driven off. Does not restart the silence window.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_armAllOff(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  intent.kind = IntentKind::AllOff;
  intent.tokenCount = 0;
  intent.pending = true;
  intent.applying = false;
  intent.index = 0;
  intent.attempts = 0;
  for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
       ++index)
  {
    intent.desiredOn[index] = false;
    intent.deliver[index] = false;
  }
}

/**
 * Reports whether a slot is an Online Solenoid module.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when solenoid queries are allowed.
 */
bool SolenoidPoller::_isActiveSolenoid(uint8_t moduleSlot) const
{
  return _moduleHost.state(moduleSlot) == SlotState::Online &&
         _moduleHost.typeId(moduleSlot) == module_protocol::kTypeSolenoidModule;
}

/**
 * Reports whether a slot can never host a Solenoid module.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True for Empty, Fault, Unsupported, or a different type.
 */
bool SolenoidPoller::_intentTargetIsTerminal(uint8_t moduleSlot) const
{
  const SlotState state = _moduleHost.state(moduleSlot);
  if (state == SlotState::Empty || state == SlotState::Fault ||
      state == SlotState::Unsupported)
  {
    return true;
  }
  return state == SlotState::Online &&
         _moduleHost.typeId(moduleSlot) !=
             module_protocol::kTypeSolenoidModule;
}


// ========== Commands ==========

/**
 * Queries the output count for one module that still needs it.
 *
 * @return True when a count query was issued.
 */
bool SolenoidPoller::_serviceCount()
{
  const int8_t slot = _slotNeedingCount();
  if (slot < 0)
  {
    return false;
  }
  SlotRuntime& runtime = _runtime[slot];
  const SolenoidCountResult count = querySolenoidCount(
      _moduleHost, static_cast<uint8_t>(slot));
  if (count.status == SolenoidQueryStatus::Ok)
  {
    runtime.countKnown = true;
    runtime.count = count.count;
    runtime.countAttempts = 0;
    runtime.countRetryAt = 0;
    runtime.inCycle = false;
    runtime.index = 0;
    runtime.stepAttempts = 0;
    runtime.nextPollAt = 0;
    return true;
  }
  if (!_failed(count.status))
  {
    return true;
  }

  runtime.countAttempts = static_cast<uint8_t>(runtime.countAttempts + 1);
  if (runtime.countAttempts >= kSolenoidQueryAttempts)
  {
    runtime.countAttempts = 0;
    runtime.countRetryAt = _clock.millis() + _intervalMs;
  }
  return true;
}

/**
 * Drives one output of the accepted command. An unknown output is
 * read first. On and off are then sent even when the known state
 * already matches. A disconnected output is skipped.
 *
 * @return True when a query was issued.
 */
bool SolenoidPoller::_serviceApply()
{
  while (true)
  {
    const int8_t selected = _applySlot();
    if (selected < 0)
    {
      return false;
    }
    const uint8_t slot = static_cast<uint8_t>(selected);
    SlotRuntime& runtime = _runtime[slot];
    Intent& intent = _intent[slot];
    if (intent.kind == IntentKind::States &&
        intent.tokenCount != runtime.count)
    {
      _clearIntent(slot);
      continue;
    }
    if (runtime.count == 0)
    {
      intent.pending = false;
      intent.applying = false;
      continue;
    }
    if (!intent.applying)
    {
      intent.applying = true;
      intent.index = 0;
      intent.attempts = 0;
    }
    if (intent.index >= runtime.count)
    {
      intent.pending = false;
      intent.applying = false;
      intent.index = 0;
      intent.attempts = 0;
      continue;
    }

    Output& output = runtime.outputs[intent.index];
    if (!output.known)
    {
      const SolenoidStateResult reading = querySolenoidState(
          _moduleHost, slot, intent.index);
      if (reading.status == SolenoidQueryStatus::Ok)
      {
        _rememberState(slot, intent.index, reading.state);
        intent.attempts = 0;
        return true;
      }
      if (!_failed(reading.status))
      {
        return true;
      }
      intent.attempts = static_cast<uint8_t>(intent.attempts + 1);
      if (intent.attempts >= kSolenoidQueryAttempts)
      {
        _advanceApply(slot);
      }
      return true;
    }

    const bool deliver = intent.kind == IntentKind::States &&
                         intent.deliver[intent.index];
    if (output.state == SolenoidOutputState::Disconnected ||
        output.state == SolenoidOutputState::Fault ||
        (_matches(slot, intent.index) && !deliver))
    {
      _advanceApply(slot);
      continue;
    }

    const SolenoidStateResult written = setSolenoid(
        _moduleHost, slot, intent.index, _desiredOn(slot, intent.index));
    if (written.status == SolenoidQueryStatus::Ok)
    {
      _rememberState(slot, intent.index, written.state);
      if (intent.kind == IntentKind::States)
      {
        _postponePoll(slot);
      }
      if (_matches(slot, intent.index) ||
          written.state == SolenoidOutputState::Fault ||
          written.state == SolenoidOutputState::Disconnected)
      {
        _advanceApply(slot);
      }
      else
      {
        intent.attempts = static_cast<uint8_t>(intent.attempts + 1);
        if (intent.attempts >= kSolenoidQueryAttempts)
        {
          _advanceApply(slot);
        }
      }
      return true;
    }
    if (!_failed(written.status))
    {
      return true;
    }
    intent.attempts = static_cast<uint8_t>(intent.attempts + 1);
    if (intent.attempts >= kSolenoidQueryAttempts)
    {
      _advanceApply(slot);
    }
    return true;
  }
}

/**
 * Forgets the forced send for the current output and steps to the
 * next one.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_advanceApply(uint8_t moduleSlot)
{
  Intent& intent = _intent[moduleSlot];
  if (intent.index < module_protocol::kMaxSolenoidsPerModule)
  {
    intent.deliver[intent.index] = false;
  }
  intent.index = static_cast<uint8_t>(intent.index + 1);
  intent.attempts = 0;
}

/**
 * Holds the periodic cycle off for one poll interval. A cycle that
 * is already running is left to finish.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_postponePoll(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  if (!runtime.inCycle)
  {
    runtime.nextPollAt = _clock.millis() + _intervalMs;
  }
}

/**
 * Finds a slot whose count query is due, preferring a commanded slot.
 *
 * @return Slot index, or -1.
 */
int8_t SolenoidPoller::_slotNeedingCount() const
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    const Intent& intent = _intent[slot];
    const SlotRuntime& runtime = _runtime[slot];
    if (intent.kind != IntentKind::None &&
        (intent.pending || intent.applying) && _isActiveSolenoid(slot) &&
        !runtime.countKnown && _isDue(runtime.countRetryAt))
    {
      return static_cast<int8_t>(slot);
    }
  }
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    const SlotRuntime& runtime = _runtime[slot];
    if (_isActiveSolenoid(slot) && !runtime.countKnown &&
        _isDue(runtime.countRetryAt))
    {
      return static_cast<int8_t>(slot);
    }
  }
  return -1;
}

/**
 * Finds a slot with a desired state still to apply.
 *
 * @return Slot index, or -1.
 */
int8_t SolenoidPoller::_applySlot() const
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    const Intent& intent = _intent[slot];
    if (intent.kind == IntentKind::None ||
        (!intent.pending && !intent.applying) ||
        !_isActiveSolenoid(slot) || !_runtime[slot].countKnown)
    {
      continue;
    }
    return static_cast<int8_t>(slot);
  }
  return -1;
}

/**
 * Reports the desired energised state of one output.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return True when the output should be on.
 */
bool SolenoidPoller::_desiredOn(uint8_t moduleSlot,
                                uint8_t solenoidIndex) const
{
  if (_intent[moduleSlot].kind == IntentKind::AllOff)
  {
    return false;
  }
  return _intent[moduleSlot].desiredOn[solenoidIndex];
}

/**
 * Reports whether a known state already satisfies the desired state.
 * Disconnected outputs match, because the host cannot energise them.
 * A fresh command still sends on and off once.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return True when the known state already matches.
 */
bool SolenoidPoller::_matches(uint8_t moduleSlot, uint8_t solenoidIndex) const
{
  const Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  if (!output.known)
  {
    return false;
  }
  if (output.state == SolenoidOutputState::Disconnected)
  {
    return true;
  }
  if (_desiredOn(moduleSlot, solenoidIndex))
  {
    return output.state == SolenoidOutputState::On;
  }
  return output.state == SolenoidOutputState::Off;
}

/**
 * Stores a state result. Off, while the command still wants that
 * output on, is queued again. A walk that has already passed the
 * output returns to it.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param state State reported by the module.
 * @return Nothing.
 */
void SolenoidPoller::_rememberState(uint8_t moduleSlot, uint8_t solenoidIndex,
                                    SolenoidOutputState state)
{
  Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  const bool wasKnown = output.known;
  _noteFault(moduleSlot, solenoidIndex, state);
  output.known = true;
  output.state = state;
  output.revision = _bump(output.revision);
  _followInfo(moduleSlot, solenoidIndex, state, wasKnown);
  if (_intent[moduleSlot].kind == IntentKind::AllOff &&
      state == SolenoidOutputState::On && !_intent[moduleSlot].applying)
  {
    _intent[moduleSlot].pending = true;
  }
  if (_intent[moduleSlot].kind == IntentKind::States &&
      _intent[moduleSlot].desiredOn[solenoidIndex] &&
      state == SolenoidOutputState::Off)
  {
    Intent& intent = _intent[moduleSlot];
    intent.deliver[solenoidIndex] = true;
    intent.pending = true;
    if (intent.applying && intent.index > solenoidIndex)
    {
      intent.index = solenoidIndex;
      intent.attempts = 0;
    }
  }
}


// ========== Count And Periodic ==========

/**
 * Continues a state cycle that has already started. A new cycle
 * waits behind a due report.
 *
 * @return True when a state step was issued.
 */
bool SolenoidPoller::_continueCycle()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (_runtime[slot].inCycle)
    {
      return _stepPeriodic(slot);
    }
  }
  return false;
}

/**
 * Reads one due cycle or totals sample. Cycle is first, then totals.
 * An earlier slot and an earlier index are served first. On reads
 * follow the info interval. Off reads follow the idle interval,
 * after one info-interval wait when a hold has just ended. A fault
 * set stops when each record has succeeded or been given up.
 *
 * @return True when a report read was issued.
 */
bool SolenoidPoller::_serviceInfo()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    SlotRuntime& runtime = _runtime[slot];
    if (!_isActiveSolenoid(slot) || !runtime.countKnown)
    {
      continue;
    }
    for (uint8_t index = 0; index < runtime.count; ++index)
    {
      Output& output = runtime.outputs[index];
      if (output.infoMode == InfoMode::Idle)
      {
        continue;
      }
      if (output.infoMode == InfoMode::Closing)
      {
        if (output.cycleOwed)
        {
          if (!_isDue(output.nextCycleAt))
          {
            continue;
          }
          _queryCycle(slot, index, true, 0);
          return true;
        }
        if (output.totalsOwed)
        {
          if (!_isDue(output.nextTotalsAt))
          {
            continue;
          }
          _queryTotals(slot, index, true, 0);
          return true;
        }
        output.infoMode = InfoMode::Idle;
        continue;
      }
      const uint32_t repeat = output.infoMode == InfoMode::Off
                                  ? _idleInfoIntervalMs
                                  : _infoIntervalMs;
      if (_isDue(output.nextCycleAt))
      {
        _queryCycle(slot, index, false, repeat);
        return true;
      }
      if (_isDue(output.nextTotalsAt))
      {
        _queryTotals(slot, index, false, repeat);
        return true;
      }
    }
  }
  return false;
}

/**
 * Reads the next due output, or sends SET on when that output is
 * already on and the accepted command still wants it on.
 *
 * @return True when a periodic query was issued.
 */
bool SolenoidPoller::_servicePeriodic()
{
  const int8_t slot = _periodicSlot();
  if (slot < 0)
  {
    return false;
  }
  return _stepPeriodic(static_cast<uint8_t>(slot));
}

/**
 * Issues the periodic step for one slot.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when a query was issued.
 */
bool SolenoidPoller::_stepPeriodic(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  if (!runtime.inCycle)
  {
    runtime.inCycle = true;
    runtime.index = 0;
    runtime.stepAttempts = 0;
  }

  const Output& output = runtime.outputs[runtime.index];
  const bool refreshOn = _intent[moduleSlot].kind == IntentKind::States &&
                         _desiredOn(moduleSlot, runtime.index) &&
                         output.known &&
                         output.state == SolenoidOutputState::On;
  const SolenoidStateResult reading = refreshOn
      ? setSolenoid(_moduleHost, moduleSlot, runtime.index, true)
      : querySolenoidState(_moduleHost, moduleSlot, runtime.index);
  if (reading.status == SolenoidQueryStatus::Ok)
  {
    _rememberState(moduleSlot, runtime.index, reading.state);
  }
  else if (!_failed(reading.status))
  {
    return true;
  }
  else
  {
    runtime.stepAttempts = static_cast<uint8_t>(runtime.stepAttempts + 1);
    if (runtime.stepAttempts < kSolenoidQueryAttempts)
    {
      return true;
    }
  }
  runtime.stepAttempts = 0;
  _advancePeriodic(moduleSlot);
  return true;
}

/**
 * Finds the slot whose periodic cycle should run.
 *
 * @return Slot index, or -1.
 */
int8_t SolenoidPoller::_periodicSlot() const
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (_runtime[slot].inCycle)
    {
      return static_cast<int8_t>(slot);
    }
  }
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    const SlotRuntime& runtime = _runtime[slot];
    if (runtime.countKnown && runtime.count > 0 && _isDue(runtime.nextPollAt))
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
bool SolenoidPoller::_isDue(uint32_t due) const
{
  if (due == 0)
  {
    return true;
  }
  return static_cast<uint32_t>(_clock.millis() - due) < 0x80000000u;
}

/**
 * Advances the periodic cursor after a finished step.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return Nothing.
 */
void SolenoidPoller::_advancePeriodic(uint8_t moduleSlot)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  runtime.index = static_cast<uint8_t>(runtime.index + 1);
  if (runtime.index >= runtime.count)
  {
    runtime.inCycle = false;
    runtime.index = 0;
    runtime.nextPollAt = _clock.millis() + _intervalMs;
  }
}


// ========== Fault And Reports ==========

/**
 * Sends GET_FAULT when a faulted output has no stored reason, or
 * when a reset asked for a fresh list.
 *
 * @return True when a fault read was issued.
 */
bool SolenoidPoller::_serviceFault()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (!_needsFaultRead(slot))
    {
      continue;
    }
    SlotRuntime& runtime = _runtime[slot];
    const SolenoidFaultResult reading =
        querySolenoidFault(_moduleHost, slot, runtime.count);
    if (reading.status == SolenoidQueryStatus::Ok)
    {
      for (uint8_t index = 0; index < runtime.count; ++index)
      {
        runtime.faultReason[index] = reading.report.reason[index];
        runtime.outputs[index].faultKnown = true;
      }
      runtime.faultRefresh = false;
      runtime.faultAttempts = 0;
      runtime.faultRetryAt = 0;
      runtime.faultRevision = _bump(runtime.faultRevision);
      return true;
    }
    if (!_failed(reading.status))
    {
      return true;
    }
    runtime.faultAttempts = static_cast<uint8_t>(runtime.faultAttempts + 1);
    if (runtime.faultAttempts >= kSolenoidQueryAttempts)
    {
      runtime.faultAttempts = 0;
      runtime.faultRetryAt = _clock.millis() + _intervalMs;
    }
    return true;
  }
  return false;
}

/**
 * Sends RESET_SOLENOID for one accepted reset.
 *
 * @return True when a reset was issued.
 */
bool SolenoidPoller::_serviceReset()
{
  for (uint8_t slot = 0; slot < module_protocol::kSlotCount; ++slot)
  {
    if (!_isActiveSolenoid(slot) || !_runtime[slot].countKnown)
    {
      continue;
    }
    Intent& intent = _intent[slot];
    SlotRuntime& runtime = _runtime[slot];
    for (uint8_t index = 0; index < module_protocol::kMaxSolenoidsPerModule;
         ++index)
    {
      if (!intent.resetPending[index])
      {
        continue;
      }
      if (index >= runtime.count)
      {
        intent.resetPending[index] = false;
        continue;
      }
      const SolenoidStateResult written =
          resetSolenoid(_moduleHost, slot, index);
      if (written.status == SolenoidQueryStatus::Ok)
      {
        _rememberState(slot, index, written.state);
        runtime.faultRefresh = true;
        runtime.faultAttempts = 0;
        runtime.faultRetryAt = 0;
        intent.resetPending[index] = false;
        intent.resetAttempts = 0;
        return true;
      }
      if (!_failed(written.status))
      {
        return true;
      }
      intent.resetAttempts = static_cast<uint8_t>(intent.resetAttempts + 1);
      if (intent.resetAttempts >= kSolenoidQueryAttempts)
      {
        intent.resetAttempts = 0;
        intent.resetPending[index] = false;
      }
      return true;
    }
  }
  return false;
}

/**
 * Reports whether a status should spend one of the three tries.
 * Busy does not.
 *
 * @param status Query status.
 * @return True when the status is a failed attempt.
 */
bool SolenoidPoller::_failed(SolenoidQueryStatus status) const
{
  return status != SolenoidQueryStatus::Ok &&
         status != SolenoidQueryStatus::Busy;
}

/**
 * Increases a sample generation. Zero is reserved for "none stored".
 *
 * @param revision Current generation.
 * @return The next generation.
 */
uint32_t SolenoidPoller::_bump(uint32_t revision) const
{
  revision += 1;
  if (revision == 0)
  {
    revision = 1;
  }
  return revision;
}

/**
 * Notes a transition into or out of fault before the state is stored.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param state State about to be stored.
 * @return Nothing.
 */
void SolenoidPoller::_noteFault(uint8_t moduleSlot, uint8_t solenoidIndex,
                                SolenoidOutputState state)
{
  Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  const bool wasFault = output.known &&
                        output.state == SolenoidOutputState::Fault;
  const bool nowFault = state == SolenoidOutputState::Fault;
  if (wasFault && !nowFault)
  {
    _storeFaultNone(moduleSlot, solenoidIndex);
    return;
  }
  if (nowFault && !wasFault)
  {
    SlotRuntime& runtime = _runtime[moduleSlot];
    output.faultKnown = false;
    runtime.faultAttempts = 0;
    runtime.faultRetryAt = 0;
  }
}

/**
 * Stores reason 0 for one output. Does not send GET_FAULT.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @return Nothing.
 */
void SolenoidPoller::_storeFaultNone(uint8_t moduleSlot, uint8_t solenoidIndex)
{
  SlotRuntime& runtime = _runtime[moduleSlot];
  runtime.faultReason[solenoidIndex] = module_protocol::kFaultNone;
  runtime.outputs[solenoidIndex].faultKnown = true;
  runtime.faultAttempts = 0;
  runtime.faultRetryAt = 0;
  runtime.faultRevision = _bump(runtime.faultRevision);
}

/**
 * Reports whether this slot should send GET_FAULT now.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @return True when a fault read is due.
 */
bool SolenoidPoller::_needsFaultRead(uint8_t moduleSlot) const
{
  if (!_isActiveSolenoid(moduleSlot) || !_runtime[moduleSlot].countKnown ||
      !_isDue(_runtime[moduleSlot].faultRetryAt))
  {
    return false;
  }
  const SlotRuntime& runtime = _runtime[moduleSlot];
  if (runtime.faultRefresh)
  {
    return true;
  }
  for (uint8_t index = 0; index < runtime.count; ++index)
  {
    const Output& output = runtime.outputs[index];
    if (output.known && output.state == SolenoidOutputState::Fault &&
        !output.faultKnown)
    {
      return true;
    }
  }
  return false;
}

/**
 * Moves the report period from a stored state.
 *
 * @param moduleSlot Firmware slot 0..3.
 * @param solenoidIndex Zero-based output.
 * @param state State just stored.
 * @param wasKnown True when a state was already stored.
 * @return Nothing.
 */
void SolenoidPoller::_followInfo(uint8_t moduleSlot, uint8_t solenoidIndex,
                                 SolenoidOutputState state, bool wasKnown)
{
  Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  if (state == SolenoidOutputState::On)
  {
    _startPeriodic(output);
    return;
  }
  if (state == SolenoidOutputState::Disconnected)
  {
    output.infoMode = InfoMode::Idle;
    output.cycleOwed = false;
    output.totalsOwed = false;
    return;
  }
  const InfoMode mode = output.infoMode;
  if (state == SolenoidOutputState::Off)
  {
    if (mode == InfoMode::Off)
    {
      return;
    }
    if (mode == InfoMode::Closing)
    {
      output.infoMode = InfoMode::Off;
      output.cycleAttempts = 0;
      output.totalsAttempts = 0;
      if (!output.cycleOwed)
      {
        output.nextCycleAt = _clock.millis() + _idleInfoIntervalMs;
      }
      if (!output.totalsOwed)
      {
        output.nextTotalsAt = _clock.millis() + _idleInfoIntervalMs;
      }
      return;
    }
    _startOff(output, wasKnown && mode == InfoMode::Periodic);
    return;
  }
  if (mode == InfoMode::Periodic)
  {
    _startClosing(output, true);
    return;
  }
  if (mode != InfoMode::Closing)
  {
    _startClosing(output, false);
  }
}

/**
 * Starts the repeating on period. A period that is already running
 * keeps its due times.
 *
 * @param output Output cache.
 * @return Nothing.
 */
void SolenoidPoller::_startPeriodic(Output& output)
{
  if (output.infoMode == InfoMode::Periodic)
  {
    return;
  }
  output.infoMode = InfoMode::Periodic;
  output.cycleOwed = false;
  output.totalsOwed = false;
  output.cycleAttempts = 0;
  output.totalsAttempts = 0;
  output.nextCycleAt = 0;
  output.nextTotalsAt = 0;
}

/**
 * Owes one cycle and one totals. delay waits out the on interval.
 *
 * @param output Output cache.
 * @param delay True to wait the on interval. False is due now.
 * @return Nothing.
 */
void SolenoidPoller::_startClosing(Output& output, bool delay)
{
  const uint32_t due = delay ? _clock.millis() + _infoIntervalMs : 0;
  output.infoMode = InfoMode::Closing;
  output.cycleOwed = true;
  output.totalsOwed = true;
  output.cycleAttempts = 0;
  output.totalsAttempts = 0;
  output.nextCycleAt = due;
  output.nextTotalsAt = due;
}

/**
 * Repeats cycle and totals while the output is off.
 *
 * @param output Output cache.
 * @param delay True to wait the on interval. False is due now.
 * @return Nothing.
 */
void SolenoidPoller::_startOff(Output& output, bool delay)
{
  if (output.infoMode == InfoMode::Off)
  {
    return;
  }
  const uint32_t due = delay ? _clock.millis() + _infoIntervalMs : 0;
  output.infoMode = InfoMode::Off;
  output.cycleOwed = false;
  output.totalsOwed = false;
  output.cycleAttempts = 0;
  output.totalsAttempts = 0;
  output.nextCycleAt = due;
  output.nextTotalsAt = due;
}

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
void SolenoidPoller::_queryCycle(uint8_t moduleSlot, uint8_t solenoidIndex,
                                 bool once, uint32_t repeatMs)
{
  Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  const SolenoidCycleResult reading =
      querySolenoidCycle(_moduleHost, moduleSlot, solenoidIndex);
  if (reading.status == SolenoidQueryStatus::Ok)
  {
    output.cycle = reading.sample;
    output.cycleKnown = true;
    output.cycleAttempts = 0;
    output.cycleRevision = _bump(output.cycleRevision);
    if (once)
    {
      output.cycleOwed = false;
    }
    else
    {
      output.nextCycleAt = _clock.millis() + repeatMs;
    }
    return;
  }
  if (!_failed(reading.status))
  {
    return;
  }
  if (once)
  {
    _failClosing(&output.cycleAttempts, &output.cycleOwed);
    return;
  }
  _failInfo(&output.cycleAttempts, &output.nextCycleAt, repeatMs);
}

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
void SolenoidPoller::_queryTotals(uint8_t moduleSlot, uint8_t solenoidIndex,
                                  bool once, uint32_t repeatMs)
{
  Output& output = _runtime[moduleSlot].outputs[solenoidIndex];
  const SolenoidTotalsResult reading =
      querySolenoidTotals(_moduleHost, moduleSlot, solenoidIndex);
  if (reading.status == SolenoidQueryStatus::Ok)
  {
    output.totals = reading.sample;
    output.totalsKnown = true;
    output.totalsAttempts = 0;
    output.totalsRevision = _bump(output.totalsRevision);
    if (once)
    {
      output.totalsOwed = false;
    }
    else
    {
      output.nextTotalsAt = _clock.millis() + repeatMs;
    }
    return;
  }
  if (!_failed(reading.status))
  {
    return;
  }
  if (once)
  {
    _failClosing(&output.totalsAttempts, &output.totalsOwed);
    return;
  }
  _failInfo(&output.totalsAttempts, &output.nextTotalsAt, repeatMs);
}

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
void SolenoidPoller::_failInfo(uint8_t* attempts, uint32_t* nextAt,
                               uint32_t intervalMs)
{
  *attempts = static_cast<uint8_t>(*attempts + 1);
  if (*attempts >= kSolenoidQueryAttempts)
  {
    *attempts = 0;
    *nextAt = _clock.millis() + intervalMs;
  }
}

/**
 * Counts a failed read in the closing set. Three failures drop
 * that record.
 *
 * @param attempts Attempt counter. Reset when the record is dropped.
 * @param owed Cleared after three failures.
 * @return Nothing.
 */
void SolenoidPoller::_failClosing(uint8_t* attempts, bool* owed)
{
  *attempts = static_cast<uint8_t>(*attempts + 1);
  if (*attempts >= kSolenoidQueryAttempts)
  {
    *attempts = 0;
    *owed = false;
  }
}

/**
 * Clears one output's cached state and report schedule.
 *
 * @param output Output cache.
 * @return Nothing.
 */
void SolenoidPoller::_blankOutput(Output& output)
{
  output.known = false;
  output.state = SolenoidOutputState::Off;
  output.revision = 0;
  output.faultKnown = false;
  output.infoMode = InfoMode::Idle;
  output.cycleOwed = false;
  output.totalsOwed = false;
  output.cycleKnown = false;
  output.cycle.phase = module_protocol::kSolenoidCycleNone;
  output.cycle.averageHoldMilliamps = 0;
  output.cycle.averageRippleMilliamps = 0;
  output.cycle.falls = 0;
  output.cycle.minimumMilliamps = 0;
  output.cycle.maximumMilliamps = 0;
  output.cycle.averageDropMilliamps = 0;
  output.cycle.seconds = 0;
  output.cycleRevision = 0;
  output.cycleAttempts = 0;
  output.nextCycleAt = 0;
  output.totalsKnown = false;
  output.totals.holds = 0;
  output.totals.seconds = 0;
  output.totals.falls = 0;
  output.totals.averageDropMilliamps = 0;
  output.totals.averageHoldMilliamps = 0;
  output.totalsRevision = 0;
  output.totalsAttempts = 0;
  output.nextTotalsAt = 0;
}
