#pragma once

#include <cstdint>

#include "IClock.h"
#include "PumpMqttBridge.h"
#include "PumpPoller.h"

class ModuleBus;
class Network;

/**
 * Pump daughter behaviour: state polls, on/off and reset commands,
 * the repeated on refresh, the absence cutoff, the info samples,
 * the fault reason, and publication with retain off. update()
 * issues at most one bus exchange and then publishes what that
 * exchange stored.
 */
class PumpModule
{
public:
  /**
   * Creates a pump module and registers its MQTT command handler.
   *
   * @param bus Module bus. Must outlive this object.
   * @param network MQTT client, topics, and inbound fan-out.
   * @param clock Monotonic clock.
   * @param pollIntervalMs Period between state polls, and between
   *        repeated on commands. Zero selects the poller's default.
   * @param commandTimeoutMs Silence after which a pump that is on is
   *        commanded off. Zero selects the poller's default.
   * @param infoIntervalMs Period between now, cycle, and totals
   *        reads while the pump is on, and the wait after a run
   *        ends. Zero selects the poller's default.
   * @param idleInfoIntervalMs Period between those reads while the
   *        pump is off. Zero selects the poller's default.
   */
  PumpModule(ModuleBus& bus, Network& network, IClock& clock,
             uint32_t pollIntervalMs, uint32_t commandTimeoutMs,
             uint32_t infoIntervalMs, uint32_t idleInfoIntervalMs);

  /**
   * Issues at most one pump exchange, then publishes the stored state.
   *
   * @return Nothing.
   */
  void update();

private:
  PumpPoller _poller;
  PumpMqttBridge _bridge;
};
