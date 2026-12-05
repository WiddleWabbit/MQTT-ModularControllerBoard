#pragma once

#include <cstdint>

#include "MqttService.h"
#include "MqttTopicLayout.h"
#include "SolenoidPoller.h"

/**
 * Solenoid desired-state topic when the device id is watering.
 * Payload is "<moduleSlot> <on|off> ...", module slot 1-based.
 * One state word per output, in solenoid order. Module slot 1 is
 * firmware index 0. Solenoid 1 is wire index 0.
 */
static const char kSolenoidCommandTopic[] = "watering/solenoids";

/**
 * Solenoid connected-output topic when the device id is watering.
 * Payload is the 1-based module slot, for example "1".
 * This is not a desired-state command and does not restart the
 * 15-minute silence window.
 */
static const char kSolenoidConnectedTopic[] = "watering/solenoids/connected";

/**
 * Publishes solenoid states, the fault list, and the cycle and totals
 * samples, and turns the command topic into a poller request. The
 * command handler only records the request; it does not touch I2C.
 * States are published at "{prefix}/{moduleSlot}/solenoid/{solenoid}".
 * The fault list is "{prefix}/{moduleSlot}/solenoids/fault". Cycle and
 * totals use the state stem with /cycle and /totals.
 */
class SolenoidMqttBridge
{
public:
  /**
   * Creates a bridge for solenoid commands and state publication.
   *
   * @param poller Scheduler and state cache.
   * @param mqttService Connected-only publication path.
   * @param topics Topic tree. Solenoid 1 on module slot 1 is
   *        "{id}/slot/1/solenoid/1".
   */
  SolenoidMqttBridge(SolenoidPoller& poller, MqttService& mqttService,
                     MqttTopicLayout& topics);

  /**
   * Records desired states, or one reset, when the topic and payload
   * name one module. Ignores every other message. Safe to call from
   * the MQTT callback.
   *
   * @param topic Received topic.
   * @param payload Payload bytes. Not necessarily NUL-terminated.
   * @param length Payload length.
   * @param context SolenoidMqttBridge instance.
   * @return Nothing.
   */
  static void onMqttMessage(const char* topic, const uint8_t* payload,
                            size_t length, void* context);

  /**
   * Publishes each new state, fault list, cycle, and totals,
   * including a repeated value, with retain off. An output that
   * disappears publishes nothing. The slot status line is the notice
   * that the board has left. Cycle, totals, and the fault list are
   * left as last published. A rejected publish stays pending. A new
   * device id sends the current values once on the new topics.
   *
   * @return Nothing.
   */
  void update();

private:
  SolenoidPoller& _poller;
  MqttService& _mqttService;
  MqttTopicLayout& _topics;
  uint32_t _seenGeneration;
  bool _publishedOk[module_protocol::kSlotCount]
                   [module_protocol::kMaxSolenoidsPerModule];
  uint32_t _publishedRevision[module_protocol::kSlotCount]
                             [module_protocol::kMaxSolenoidsPerModule];
  char _published[module_protocol::kSlotCount]
                 [module_protocol::kMaxSolenoidsPerModule][16];
  bool _inventoryPending[module_protocol::kSlotCount];
  bool _inventoryOk[module_protocol::kSlotCount];
  char _inventoryPayload[module_protocol::kSlotCount][80];
  bool _faultOk[module_protocol::kSlotCount];
  uint32_t _faultRevision[module_protocol::kSlotCount];
  uint32_t _cycleRevision[module_protocol::kSlotCount]
                         [module_protocol::kMaxSolenoidsPerModule];
  uint32_t _totalsRevision[module_protocol::kSlotCount]
                          [module_protocol::kMaxSolenoidsPerModule];

  /**
   * Parses a desired-state command or one reset and records it.
   *
   * @param topic Received topic.
   * @param payload Payload bytes.
   * @param length Payload length.
   * @return Nothing.
   */
  void _handleMessage(const char* topic, const uint8_t* payload,
                      size_t length);

  /**
   * Forgets accepted states and reports when the device id has changed.
   *
   * @return Nothing.
   */
  void _syncTopicGeneration();

  /**
   * Records a request to publish one slot's connected outputs.
   * Does not record desired state and does not touch the silence window.
   *
   * @param payload Payload bytes.
   * @param length Payload length.
   * @return Nothing.
   */
  void _handleConnectedQuery(const uint8_t* payload, size_t length);

  /**
   * Publishes each stored state that has not been published yet.
   *
   * @return Nothing.
   */
  void _publishSnapshots();

  /**
   * Publishes the output list for each slot that can answer.
   * A slot that could answer and no longer can publishes nothing.
   * The payload is not retained.
   *
   * @return Nothing.
   */
  void _publishInventories();

  /**
   * Publishes the fault list for each slot that has one stored.
   * A forgotten list publishes nothing. A list that is waiting
   * for a new reason keeps the last payload.
   *
   * @return Nothing.
   */
  void _publishFaultLists();

  /**
   * Publishes each stored cycle and totals sample that has not
   * been published yet. A forgotten sample publishes nothing.
   *
   * @return Nothing.
   */
  void _publishReports();

  /**
   * Formats "<count> <connected indexes...>" for one slot.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param out Destination buffer.
   * @param outCap Destination capacity.
   * @return False until the count and every output state are known.
   */
  bool _formatInventory(uint8_t moduleSlot, char* out, size_t outCap) const;

  /**
   * Publishes the inventory topic for one slot with retain off.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param payload Text payload.
   * @return True when publication was accepted.
   */
  bool _publishInventory(uint8_t moduleSlot, const char* payload);

  /**
   * Publishes the fault-list topic for one slot with retain off.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param payload Text payload.
   * @return True when publication was accepted.
   */
  bool _publishFault(uint8_t moduleSlot, const char* payload);

  /**
   * Publishes one cycle or totals topic with retain off.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param suffix "/cycle" or "/totals".
   * @param payload Text payload.
   * @return True when publication was accepted.
   */
  bool _publishReport(uint8_t moduleSlot, uint8_t solenoidIndex,
                      const char* suffix, const char* payload);

  /**
   * Publishes one solenoid topic with retain off.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param payload Text payload.
   * @return True when publication was accepted.
   */
  bool _publish(uint8_t moduleSlot, uint8_t solenoidIndex,
                const char* payload);

  /**
   * Formats the text for a cached state.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param out Destination buffer.
   * @param outCap Destination capacity.
   * @return False when no state has been stored.
   */
  bool _formatState(uint8_t moduleSlot, uint8_t solenoidIndex, char* out,
                    size_t outCap) const;

  /**
   * Formats "<count> <reason>..." for one slot.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param out Destination buffer.
   * @param outCap Destination capacity.
   * @return False until the fault list is ready to publish.
   */
  bool _formatFaultList(uint8_t moduleSlot, char* out, size_t outCap) const;

  /**
   * Formats one cached cycle sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param out Destination buffer.
   * @param outCap Destination capacity.
   * @return False when no sample is stored or the phase is unknown.
   */
  bool _formatCycle(uint8_t moduleSlot, uint8_t solenoidIndex, char* out,
                    size_t outCap) const;

  /**
   * Formats one cached totals sample.
   *
   * @param moduleSlot Firmware slot 0..3.
   * @param solenoidIndex Zero-based output.
   * @param out Destination buffer.
   * @param outCap Destination capacity.
   * @return False when no sample is stored.
   */
  bool _formatTotals(uint8_t moduleSlot, uint8_t solenoidIndex, char* out,
                     size_t outCap) const;
};
