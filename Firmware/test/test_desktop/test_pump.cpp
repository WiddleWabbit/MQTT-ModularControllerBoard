#include <unity.h>

#include <cstring>

#include "ModuleCodec.h"
#include "ModuleProtocol.h"
#include "PumpCommands.h"
#include "PumpMqttBridge.h"
#include "PumpPoller.h"
#include "SensorMqttBridge.h"
#include "SolenoidMqttBridge.h"
#include "fakes/EmptyModuleHostFixture.h"
#include "fakes/FakeClock.h"
#include "fakes/FakeModuleDevice.h"
#include "fakes/FakeMqttClient.h"

namespace
{
/**
 * Advances the clock one millisecond at a time and services the host.
 *
 * @param fixture Host fixture.
 * @param milliseconds Duration to pump.
 * @return Nothing.
 */
void pumpMs(EmptyModuleHostFixture& fixture, uint32_t milliseconds)
{
  for (uint32_t i = 0; i < milliseconds; ++i)
  {
    fixture.clock.advance(1);
    fixture.host.update();
  }
}

/**
 * Seats a module and pumps until enumeration can finish.
 *
 * @param fixture Host fixture.
 * @param slotIndex Firmware slot.
 * @param device Simulated module.
 * @param timeoutMs Pump timeout.
 * @return Nothing.
 */
void plugAndPump(EmptyModuleHostFixture& fixture, uint8_t slotIndex,
                 FakeModuleDevice& device, uint32_t timeoutMs = 800)
{
  fixture.bus.attach(device);
  fixture.sense(slotIndex).setPresent(true);
  pumpMs(fixture, timeoutMs);
}

/**
 * Reads the command byte of the latest bus transaction.
 *
 * @param fixture Host fixture.
 * @return Command byte, or 0 when the frame is short.
 */
uint8_t lastCommand(const EmptyModuleHostFixture& fixture)
{
  const FakeI2cOp& op = fixture.bus.ops.back();
  return op.tx.size() > 1 ? op.tx[1] : 0;
}

/**
 * Reads one byte of the latest request frame.
 *
 * @param fixture Host fixture.
 * @param index Frame index.
 * @return Byte, or 0xFF when the frame is shorter.
 */
uint8_t lastTx(const EmptyModuleHostFixture& fixture, size_t index)
{
  const FakeI2cOp& op = fixture.bus.ops.back();
  return index < op.tx.size() ? op.tx[index] : 0xFF;
}

/**
 * Returns a broker config subscribed to the pump command.
 *
 * @return MQTT service configuration.
 */
MqttConfig pumpMqttConfig()
{
  static const MqttSubscription subscriptions[] = {
    {kPumpCommandTopic, 1},
  };
  return {"watering-controller", nullptr, nullptr, subscriptions, 1, 100, 400};
}

/**
 * Pump module, poller, and MQTT bridge wired the way loop() calls them.
 */
struct PumpHarness
{
  FakeClock clock;
  EmptyModuleHostFixture modules;
  FakeModuleDevice device;
  FakeMqttClient client;
  MqttService mqtt;
  PumpPoller poller;
  MqttTopicLayout topics;
  PumpMqttBridge bridge;

  /**
   * Creates an online-ready pump harness with MQTT connected.
   *
   * @param pollIntervalMs State-poll period.
   * @param commandTimeoutMs Silence before a running pump is turned off.
   * @param infoIntervalMs Period between now, cycle, and totals while
   *        on, and the wait after a run ends.
   * @param idleInfoIntervalMs Period of those reads while the pump is off.
   */
  explicit PumpHarness(uint32_t pollIntervalMs = 60000,
                       uint32_t commandTimeoutMs = 3UL * 60UL * 1000UL,
                       uint32_t infoIntervalMs = 15000,
                       uint32_t idleInfoIntervalMs = 15UL * 60UL * 1000UL)
    : modules(clock),
      device(clock, modules.mod1),
      mqtt(client, clock, pumpMqttConfig()),
      poller(modules.host, clock, pollIntervalMs, commandTimeoutMs,
             infoIntervalMs, idleInfoIntervalMs),
      topics("watering"),
      bridge(poller, mqtt, topics)
  {
    device.typeId = module_protocol::kTypePumpModule;
    modules.host.begin();
    mqtt.setBroker("broker.local", 1883);
    mqtt.begin();
    mqtt.update(true);
    mqtt.setMessageHandler(PumpMqttBridge::onMqttMessage, &bridge);
  }
};

/**
 * Counts publishes of one topic.
 *
 * @param client Fake broker.
 * @param topic Expected topic.
 * @return Number of matching messages.
 */
int countTopic(const FakeMqttClient& client, const char* topic)
{
  int count = 0;
  for (size_t i = 0; i < client.publishedMessages.size(); ++i)
  {
    if (client.publishedMessages[i].topic == topic)
    {
      ++count;
    }
  }
  return count;
}

/**
 * Reports whether a payload was published on a topic.
 *
 * @param client Fake broker.
 * @param topic Expected topic.
 * @param payload Expected payload.
 * @param retained Expected retained flag.
 * @return True when a matching message was recorded.
 */
bool published(const FakeMqttClient& client, const char* topic,
               const char* payload, bool retained)
{
  for (size_t i = 0; i < client.publishedMessages.size(); ++i)
  {
    const FakeMqttClient::PublishedMessage& message =
        client.publishedMessages[i];
    if (message.topic == topic && message.payload == payload &&
        message.retained == retained)
    {
      return true;
    }
  }
  return false;
}

/**
 * Reads the pump state once.
 *
 * @param harness Pump harness.
 * @return Nothing.
 */
void learnState(PumpHarness& harness)
{
  harness.poller.update();
}

/**
 * Info interval long enough that a drained round does not return
 * during a state-poll or absence-window test.
 */
const uint32_t kQuietInfoMs = 1000000;

/**
 * Reads now, then cycle, then totals. The state must already be known,
 * and none of those reads may be waiting on a retry.
 *
 * @param harness Pump harness.
 * @return Nothing.
 */
void drainInfo(PumpHarness& harness)
{
  const uint8_t order[] = {
    module_protocol::kCmdGetPumpNow,
    module_protocol::kCmdGetPumpCycle,
    module_protocol::kCmdGetPumpTotals,
  };
  for (size_t i = 0; i < 3; ++i)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(order[i], lastCommand(harness.modules));
  }
}

/**
 * Loads the worked held-pump sample: 12 V, 4 A, enable high.
 *
 * @param device Simulated pump board.
 * @return Nothing.
 */
void loadHeldSample(FakeModuleDevice& device)
{
  device.pumpPhase = module_protocol::kPumpPhaseHeld;
  device.pumpFlags = module_protocol::kPumpFlagEnableHigh;
  device.pumpMillivolts = 12000;
  device.pumpMilliamps = 4000;
  device.pumpRunSeconds = 0;
  device.pumpCyclePeakMillivolts = 12000;
  device.pumpCycleMinimumMillivolts = 0;
  device.pumpCyclePeakMilliamps = 4000;
  device.pumpCycleAverageMillivolts = 0;
  device.pumpCycleAverageMilliamps = 0;
  device.pumpCycleSoftStartMs = 0;
  device.pumpCyclePowerGoodMs = 0;
  device.pumpCycleRunSeconds = 0;
  device.pumpCompletedCycles = 0;
  device.pumpTotalSeconds = 0;
  device.pumpLifetimePeakMillivolts = 12000;
  device.pumpLifetimePeakMilliamps = 4000;
  device.pumpFailedStarts = 0;
  device.pumpLastRunSeconds = 0;
}
}

void testCodecEncodesPumpCommands()
{
  uint8_t tx[8] = {};
  const size_t stateSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdGetPumpState, nullptr, 0, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(3, stateSize);
  TEST_ASSERT_EQUAL(2, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState, tx[1]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 2), tx[2]);

  const uint8_t desired = module_protocol::kPumpStateOn;
  const size_t setSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdSetPump, &desired, 1, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(4, setSize);
  TEST_ASSERT_EQUAL(3, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, tx[1]);
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, tx[2]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 3), tx[3]);

  const size_t resetSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdResetPump, nullptr, 0, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(3, resetSize);
  TEST_ASSERT_EQUAL(2, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, tx[1]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 2), tx[2]);
}

void testHostReadsPumpStateSetAndReset()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  FakeModuleDevice device(clock, fixture.mod1);
  device.typeId = module_protocol::kTypePumpModule;
  device.pumpState = module_protocol::kPumpStateOff;
  fixture.host.begin();
  plugAndPump(fixture, 0, device);
  TEST_ASSERT_EQUAL(module_protocol::kTypePumpModule, fixture.host.typeId(0));
  TEST_ASSERT_EQUAL_STRING("Pump", fixture.host.typeName(0));

  const PumpStateResult off = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, off.status);
  TEST_ASSERT_EQUAL(PumpState::Off, off.state);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState, lastCommand(fixture));

  device.pumpState = module_protocol::kPumpStateOn;
  const PumpStateResult on = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpState::On, on.state);
  device.pumpState = module_protocol::kPumpStateFault;
  const PumpStateResult fault = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpState::Fault, fault.state);

  device.pumpState = module_protocol::kPumpStateOff;
  const PumpStateResult turned = setPump(fixture.host, 0, true);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, turned.status);
  TEST_ASSERT_EQUAL(PumpState::On, turned.state);
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(fixture));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(fixture, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, device.pumpState);

  device.pumpState = module_protocol::kPumpStateFault;
  const PumpStateResult stillFault = setPump(fixture.host, 0, true);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, stillFault.status);
  TEST_ASSERT_EQUAL(PumpState::Fault, stillFault.state);
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, device.pumpState);

  const PumpStateResult reset = resetPump(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, reset.status);
  TEST_ASSERT_EQUAL(PumpState::Off, reset.state);
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, lastCommand(fixture));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, device.pumpState);

  device.pumpState = module_protocol::kPumpStateFault;
  device.pumpResetLeavesFault = true;
  const PumpStateResult stuck = resetPump(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpState::Fault, stuck.state);
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, device.pumpState);

  device.pumpResetLeavesFault = false;
  device.pumpState = 9;
  const PumpStateResult bad = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, bad.status);

  device.pumpState = module_protocol::kPumpStateOff;
  device.forceBusy = true;
  const PumpStateResult busy = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Busy, busy.status);
}

void testHostRejectsPumpQueryUnlessOnlinePump()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  fixture.host.begin();
  const size_t before = fixture.bus.protocolOpCount();
  const PumpStateResult absent = queryPumpState(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, absent.status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, setPump(fixture.host, 0, true).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, resetPump(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, queryPumpNow(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, queryPumpCycle(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected,
                    queryPumpTotals(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected, queryPumpFault(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(before, fixture.bus.protocolOpCount());

  FakeModuleDevice device(clock, fixture.mod1);
  plugAndPump(fixture, 0, device);
  const size_t echo = fixture.bus.protocolOpCount();
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected,
                    queryPumpState(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(echo, fixture.bus.protocolOpCount());

  device.typeId = module_protocol::kTypeSensorModule;
  device.resetToUnconfigured();
  pumpMs(fixture, 4000);
  TEST_ASSERT_EQUAL(module_protocol::kTypeSensorModule, fixture.host.typeId(0));
  const size_t sensor = fixture.bus.protocolOpCount();
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected,
                    queryPumpState(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(sensor, fixture.bus.protocolOpCount());

  device.typeId = module_protocol::kTypePumpModule;
  device.protocolVersion = 2;
  device.resetToUnconfigured();
  pumpMs(fixture, 4000);
  TEST_ASSERT_EQUAL(SlotState::Unsupported, fixture.host.state(0));
  const size_t unsupported = fixture.bus.protocolOpCount();
  TEST_ASSERT_EQUAL(PumpQueryStatus::Rejected,
                    setPump(fixture.host, 0, false).status);
  TEST_ASSERT_EQUAL(unsupported, fixture.bus.protocolOpCount());
}

void testHostRejectsShortPumpPayload()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  FakeModuleDevice device(clock, fixture.mod1);
  device.typeId = module_protocol::kTypePumpModule;
  device.shortPumpPayload = true;
  fixture.host.begin();
  plugAndPump(fixture, 0, device);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpState(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, setPump(fixture.host, 0, true).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, resetPump(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpNow(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpCycle(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpTotals(fixture.host, 0).status);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpFault(fixture.host, 0).status);

  device.shortPumpPayload = false;
  device.pumpPhase = 4;
  TEST_ASSERT_EQUAL(PumpQueryStatus::Failed, queryPumpNow(fixture.host, 0).status);
}

void testPumpTimingDefaultsAreThreeMinutesAndOneMinute()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  PumpPoller poller(fixture.host, clock);
  TEST_ASSERT_EQUAL(60000, poller.pollIntervalMs());
  TEST_ASSERT_EQUAL(3UL * 60UL * 1000UL, poller.commandTimeoutMs());
  TEST_ASSERT_EQUAL(15000, poller.infoIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, poller.idleInfoIntervalMs());
  PumpPoller zeros(fixture.host, clock, 0, 0, 0, 0);
  TEST_ASSERT_EQUAL(60000, zeros.pollIntervalMs());
  TEST_ASSERT_EQUAL(3UL * 60UL * 1000UL, zeros.commandTimeoutMs());
  TEST_ASSERT_EQUAL(15000, zeros.infoIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, zeros.idleInfoIntervalMs());
  PumpPoller custom(fixture.host, clock, 60000, 5000, 1500, 2500);
  TEST_ASSERT_EQUAL(1500, custom.infoIntervalMs());
  TEST_ASSERT_EQUAL(2500, custom.idleInfoIntervalMs());
}

void testPollerReadsPumpStateThenRepeatsAtInterval()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, 120000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  PumpState state = PumpState::Off;
  TEST_ASSERT_TRUE(harness.poller.pumpState(0, &state));
  TEST_ASSERT_EQUAL(PumpState::On, state);
  drainInfo(harness);

  const size_t afterRead = harness.modules.bus.protocolOpCount();
  harness.clock.advance(59999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRead, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRead + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
}

void testPollerRequeriesPumpStateAfterModuleReset()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  const uint32_t firstEpoch = harness.modules.host.identityEpoch(0);
  PumpState state = PumpState::Off;
  TEST_ASSERT_TRUE(harness.poller.pumpState(0, &state));
  TEST_ASSERT_EQUAL(PumpState::On, state);

  harness.device.pumpState = module_protocol::kPumpStateOff;
  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));
  TEST_ASSERT_TRUE(harness.modules.host.identityEpoch(0) > firstEpoch);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  TEST_ASSERT_TRUE(harness.poller.pumpState(0, &state));
  TEST_ASSERT_EQUAL(PumpState::Off, state);
}

void testPollerRetriesBusyPumpStateThenWaits()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                      lastCommand(harness.modules));
  }
  const size_t afterGiveUp = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterGiveUp, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_FALSE(harness.poller.stateKnown(0));

  harness.clock.advance(59999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterGiveUp, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
}

void testPumpCommandSetsOnlyWhenStateDiffers()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  const size_t learned = harness.modules.bus.protocolOpCount();

  harness.client.deliver(kPumpCommandTopic, "1 off");
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);

  const size_t afterOn = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(afterOn + 1, harness.modules.bus.protocolOpCount());

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
}

void testPumpCommandBeforeStateReadsThenSets()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  const size_t plugged = harness.modules.bus.protocolOpCount();

  harness.client.deliver(kPumpCommandTopic, "1 on");
  TEST_ASSERT_EQUAL(plugged, harness.modules.bus.protocolOpCount());
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
}

void testPumpCommandAddressesSlotTwo()
{
  FakeClock clock;
  EmptyModuleHostFixture modules(clock);
  FakeModuleDevice device(clock, modules.mod(1));
  device.typeId = module_protocol::kTypePumpModule;
  device.pumpState = module_protocol::kPumpStateOff;
  FakeMqttClient client;
  MqttService mqtt(client, clock, pumpMqttConfig());
  PumpPoller poller(modules.host, clock, 60000, 3UL * 60UL * 1000UL);
  MqttTopicLayout topics("watering");
  PumpMqttBridge bridge(poller, mqtt, topics);
  modules.host.begin();
  mqtt.setBroker("broker.local", 1883);
  mqtt.begin();
  mqtt.update(true);
  mqtt.setMessageHandler(PumpMqttBridge::onMqttMessage, &bridge);
  plugAndPump(modules, 1, device);
  poller.update();
  const size_t learned = modules.bus.protocolOpCount();

  client.deliver(kPumpCommandTopic, "2 on");
  TEST_ASSERT_EQUAL(learned, modules.bus.protocolOpCount());
  poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(modules, 2));
  bridge.update();
  TEST_ASSERT_TRUE(published(client, "watering/slot/2/pump", "on", false));

  poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow, lastCommand(modules));
  TEST_ASSERT_EQUAL(0x11, modules.bus.ops.back().address);
}

void testPumpFaultIsPublishedAndNotResetUntilCommand()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateFault;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "fault",
                             false));

  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(learned + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
}

void testPumpResetThenTurnsOnWhenDesired()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateFault;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);

  harness.client.deliver(kPumpCommandTopic, "1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
}

void testPumpResetThatStaysFaultDoesNotTurnOn()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpResetLeavesFault = true;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.client.deliver(kPumpCommandTopic, "1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
}

void testPumpResetWhileOffDoesNotTurnOn()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  harness.client.deliver(kPumpCommandTopic, "1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, lastCommand(harness.modules));
  const size_t afterReset = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterReset, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
}

void testPumpCommandRejectsMalformedPayload()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kPumpCommandTopic, "1");
  harness.client.deliver(kPumpCommandTopic, "on");
  harness.client.deliver(kPumpCommandTopic, "1 ON");
  harness.client.deliver(kPumpCommandTopic, "1 on off");
  harness.client.deliver(kPumpCommandTopic, "0 on");
  harness.client.deliver(kPumpCommandTopic, "5 off");
  harness.client.deliver(kPumpCommandTopic, "1 RESET");
  harness.client.deliver(kPumpCommandTopic, "1 reset now");
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.client.deliver(kSensorReadTopic, "1 1");
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
}

void testPumpCommandDroppedForOtherModule()
{
  PumpHarness harness;
  harness.device.typeId = module_protocol::kTypeSolenoidModule;
  plugAndPump(harness.modules, 0, harness.device);
  const size_t online = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  harness.clock.advance(120000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(online, harness.modules.bus.protocolOpCount());
}

void testPumpCommandReappliesAfterModuleReset()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);

  harness.device.pumpState = module_protocol::kPumpStateOff;
  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
}

void testPumpCommandTimeoutTurnsPumpOff()
{
  PumpHarness harness(60000, 5000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.clock.advance(4000);
  drainInfo(harness);
  const size_t learned = harness.modules.bus.protocolOpCount();

  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());

  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  const size_t afterClose = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterClose, harness.modules.bus.protocolOpCount());
}

void testPumpCommandRefreshesAbsenceTimeout()
{
  PumpHarness harness(60000, 5000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  const size_t afterMatch = harness.modules.bus.protocolOpCount();

  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterMatch, harness.modules.bus.protocolOpCount());

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  const size_t afterRepeat = harness.modules.bus.protocolOpCount();

  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRepeat, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);

  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
}

void testPumpResetDoesNotRefreshAbsenceTimeout()
{
  PumpHarness harness(60000, 5000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();

  harness.clock.advance(4000);
  harness.client.deliver(kPumpCommandTopic, "1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump, lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);

  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
}

void testPumpMalformedPayloadDoesNotRefreshAbsenceTimeout()
{
  PumpHarness harness(60000, 5000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.clock.advance(4999);
  harness.client.deliver(kPumpCommandTopic, "1 ON");
  harness.client.deliver(kPumpCommandTopic, "1 on off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
}

void testPumpComingOnlineAfterTimeoutIsTurnedOff()
{
  PumpHarness harness(60000, 1000);
  harness.poller.update();
  harness.clock.advance(1000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
}

void testPumpTimeoutDoesNotResetFault()
{
  PumpHarness harness(60000, 1000);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.clock.advance(1000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
  const size_t afterFault = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(afterFault + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
}

void testPumpCommandWaitsThroughEnumeration()
{
  PumpHarness harness;
  harness.device.pumpState = module_protocol::kPumpStateOff;
  harness.modules.bus.attach(harness.device);
  harness.modules.sense(0).setPresent(true);
  pumpMs(harness.modules, 20);
  TEST_ASSERT_EQUAL(SlotState::Debouncing, harness.modules.host.state(0));
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  const size_t waiting = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(waiting, harness.modules.bus.protocolOpCount());

  pumpMs(harness.modules, 800);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
}

void testPeriodicPumpPublishEachStateAndClearOnUnplug()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, 180000);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "off",
                             false));

  harness.client.publishedMessages.clear();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump"));
  drainInfo(harness);

  harness.device.pumpState = module_protocol::kPumpStateOn;
  harness.clock.advance(60000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "on",
                             false));
  drainInfo(harness);

  harness.client.publishedMessages.clear();
  harness.clock.advance(60000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_EQUAL(1, countTopic(harness.client, "watering/slot/1/pump"));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "on",
                             false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/pump", "",
                              true));

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(SlotState::Empty, harness.modules.host.state(0));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/pump",
                              "unavailable", false));
  const int once = countTopic(harness.client, "watering/slot/1/pump");
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once, countTopic(harness.client, "watering/slot/1/pump"));
}

void testPumpOnRefreshFollowsCommandAndInterval()
{
  PumpHarness harness(1000, 60000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.bridge.update();
  harness.client.publishedMessages.clear();

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "on",
                             false));

  const size_t afterCommand = harness.modules.bus.protocolOpCount();
  harness.clock.advance(400);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(afterCommand + 1, harness.modules.bus.protocolOpCount());

  const size_t afterSecond = harness.modules.bus.protocolOpCount();
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSecond, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, lastTx(harness.modules, 2));
  const size_t afterClose = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterClose, harness.modules.bus.protocolOpCount());
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterClose, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  const size_t afterState = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterState, harness.modules.bus.protocolOpCount());
}

void testPumpOnRefreshRetriesAfterBusy()
{
  PumpHarness harness(1000, 60000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));

  harness.device.forceBusy = true;
  harness.clock.advance(1000);
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump,
                      lastCommand(harness.modules));
  }
  const size_t afterGiveUp = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterGiveUp, harness.modules.bus.protocolOpCount());
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterGiveUp, harness.modules.bus.protocolOpCount());

  harness.device.forceBusy = false;
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);
}

void testPumpOnRefreshLeavesFaultAlone()
{
  PumpHarness harness(1000, 60000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
  drainInfo(harness);
  const size_t afterInfo = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterInfo, harness.modules.bus.protocolOpCount());

  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterInfo, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
}

void testPumpBridgeFollowsDeviceId()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "off",
                             false));
  harness.client.publishedMessages.clear();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump"));
  drainInfo(harness);

  harness.client.publishedMessages.clear();
  harness.topics.setDeviceId("shed");
  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/pump", "off", false));
  TEST_ASSERT_FALSE(published(harness.client, "shed/slot/1/pump", "", true));

  harness.client.deliver(harness.topics.pumpCommand(), "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/pump", "on", false));
}

void testHostDecodesHeldPumpSample()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  FakeModuleDevice device(clock, fixture.mod1);
  device.typeId = module_protocol::kTypePumpModule;
  loadHeldSample(device);
  fixture.host.begin();
  plugAndPump(fixture, 0, device);

  const PumpNowResult now = queryPumpNow(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, now.status);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow, lastCommand(fixture));
  TEST_ASSERT_EQUAL(module_protocol::kPumpPhaseHeld, now.sample.phase);
  TEST_ASSERT_EQUAL(module_protocol::kPumpFlagEnableHigh, now.sample.flags);
  TEST_ASSERT_EQUAL(12000, now.sample.millivolts);
  TEST_ASSERT_EQUAL(4000, now.sample.milliamps);
  TEST_ASSERT_EQUAL(0, now.sample.runSeconds);

  const PumpCycleResult cycle = queryPumpCycle(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, cycle.status);
  TEST_ASSERT_EQUAL(12000, cycle.sample.peakMillivolts);
  TEST_ASSERT_EQUAL(0, cycle.sample.minimumMillivolts);
  TEST_ASSERT_EQUAL(4000, cycle.sample.peakMilliamps);
  TEST_ASSERT_EQUAL(0, cycle.sample.runSeconds);

  const PumpTotalsResult totals = queryPumpTotals(fixture.host, 0);
  TEST_ASSERT_EQUAL(PumpQueryStatus::Ok, totals.status);
  TEST_ASSERT_EQUAL(0, totals.sample.completedCycles);
  TEST_ASSERT_EQUAL(0, totals.sample.totalSeconds);
  TEST_ASSERT_EQUAL(12000, totals.sample.peakMillivolts);
  TEST_ASSERT_EQUAL(4000, totals.sample.peakMilliamps);
}

void testPumpPublishesHeldInfoSamples()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  loadHeldSample(harness.device);
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.poller.update();
  harness.poller.update();
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "on",
                             false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/now",
                             "held 0 1 0 12000 4000 0", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/cycle",
                             "12000 0 4000 0 0 0 0 0", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/totals",
                             "0 0 12000 4000 0 0", false));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump/fault"));
}

void testPumpInfoFollowsItsOwnInterval()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, 15000);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  drainInfo(harness);

  const size_t afterOff = harness.modules.bus.protocolOpCount();
  harness.clock.advance(15000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterOff, harness.modules.bus.protocolOpCount());
  harness.clock.advance(45000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  const size_t afterState = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterState, harness.modules.bus.protocolOpCount());

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  drainInfo(harness);

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  const size_t afterRefresh = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRefresh, harness.modules.bus.protocolOpCount());
  harness.clock.advance(14999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRefresh, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  drainInfo(harness);

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  const size_t afterCommandOff = harness.modules.bus.protocolOpCount();
  harness.clock.advance(14999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterCommandOff, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  drainInfo(harness);
  const size_t afterClose = harness.modules.bus.protocolOpCount();
  harness.clock.advance(15000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterClose, harness.modules.bus.protocolOpCount());
}

void testPumpInfoServesSlotZeroBeforeSlotOne()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  FakeModuleDevice other(harness.clock, harness.modules.mod(1));
  other.typeId = module_protocol::kTypePumpModule;
  other.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 1, other);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0x10, harness.modules.bus.ops.back().address);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0x11, harness.modules.bus.ops.back().address);

  const uint8_t slotZero[] = {
    module_protocol::kCmdGetPumpNow,
    module_protocol::kCmdGetPumpCycle,
    module_protocol::kCmdGetPumpTotals,
  };
  for (size_t i = 0; i < 3; ++i)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(slotZero[i], lastCommand(harness.modules));
    TEST_ASSERT_EQUAL(0x10, harness.modules.bus.ops.back().address);
  }
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0x11, harness.modules.bus.ops.back().address);
}

void testPumpOnAndOffDoNotReadFault()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  drainInfo(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  const size_t afterOff = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterOff, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdGetFault,
                        lastCommand(harness.modules));
}

void testPumpFaultReasonIsPublishedOnce()
{
  PumpHarness harness(1000, 60000, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpFaultReason = module_protocol::kPumpFaultSlowStart;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "fault",
                             false));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump/fault"));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/fault",
                             "1 slow-start", false));
  const int once = countTopic(harness.client, "watering/slot/1/pump/fault");

  const size_t afterFault = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(afterFault + 1, harness.modules.bus.protocolOpCount());
  harness.poller.update();
  harness.poller.update();
  harness.clock.advance(1000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once, countTopic(harness.client,
                                     "watering/slot/1/pump/fault"));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault, harness.device.pumpState);
}

void testPumpFaultReasonZeroAndUnknownArePublished()
{
  PumpHarness none(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  none.device.pumpState = module_protocol::kPumpStateFault;
  none.device.pumpFaultReason = module_protocol::kFaultNone;
  plugAndPump(none.modules, 0, none.device);
  learnState(none);
  none.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(none.modules));
  none.bridge.update();
  TEST_ASSERT_TRUE(published(none.client, "watering/slot/1/pump/fault",
                             "1 none", false));
  const size_t afterNone = none.modules.bus.protocolOpCount();
  none.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow, lastCommand(none.modules));
  TEST_ASSERT_EQUAL(afterNone + 1, none.modules.bus.protocolOpCount());

  PumpHarness unknown(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  unknown.device.pumpState = module_protocol::kPumpStateFault;
  unknown.device.pumpFaultReason = 9;
  plugAndPump(unknown.modules, 0, unknown.device);
  learnState(unknown);
  unknown.poller.update();
  unknown.bridge.update();
  TEST_ASSERT_TRUE(published(unknown.client, "watering/slot/1/pump/fault",
                             "1 9", false));
}

void testPumpResetPublishesNoneWithoutFaultRead()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpFaultReason = module_protocol::kPumpFaultOvercurrent;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 reset");
  const size_t before = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(before + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump", "off",
                             false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/fault",
                             "1 none", false));
}

void testPumpControlPreemptsInfo()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, 15000);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));

  harness.client.deliver(kPumpCommandTopic, "1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetPump,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOff, harness.device.pumpState);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, harness.device.pumpState);

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateOn, lastTx(harness.modules, 2));
}

void testPumpNowBusySkipsToCycleThenRetries()
{
  PumpHarness harness(1000000, 1000000, 1000);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpTotals,
                    lastCommand(harness.modules));
  const size_t quiet = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(quiet, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(quiet, harness.modules.bus.protocolOpCount());

  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump, lastCommand(harness.modules));
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpTotals,
                    lastCommand(harness.modules));
  const size_t waiting = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(waiting, harness.modules.bus.protocolOpCount());
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(waiting, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
}

void testPumpFaultBusyWaitsThenRetries()
{
  PumpHarness harness(1000000, 1000000, 1000);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpFaultReason = module_protocol::kPumpFaultStuckOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
  harness.poller.update();
  harness.poller.update();
  const size_t quiet = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(quiet, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/fault",
                             "1 stuck-on", false));
}

void testPumpInfoTopicsStayQuietOnUnplug()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/now",
                             "off 0 0 0 0 0 0", false));
  const int nowOnce = countTopic(harness.client, "watering/slot/1/pump/now");
  const int cycleOnce =
      countTopic(harness.client, "watering/slot/1/pump/cycle");
  const int totalsOnce =
      countTopic(harness.client, "watering/slot/1/pump/totals");

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(nowOnce, countTopic(harness.client,
                                        "watering/slot/1/pump/now"));
  TEST_ASSERT_EQUAL(cycleOnce, countTopic(harness.client,
                                          "watering/slot/1/pump/cycle"));
  TEST_ASSERT_EQUAL(totalsOnce, countTopic(harness.client,
                                           "watering/slot/1/pump/totals"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump/fault"));
  harness.bridge.update();
  TEST_ASSERT_EQUAL(nowOnce, countTopic(harness.client,
                                        "watering/slot/1/pump/now"));
  TEST_ASSERT_EQUAL(cycleOnce, countTopic(harness.client,
                                          "watering/slot/1/pump/cycle"));
  TEST_ASSERT_EQUAL(totalsOnce, countTopic(harness.client,
                                           "watering/slot/1/pump/totals"));
}

void testPumpFaultTopicStaysQuietOnUnplug()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpFaultReason = module_protocol::kPumpFaultUndercurrent;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/fault",
                             "1 undercurrent", false));
  const int once = countTopic(harness.client, "watering/slot/1/pump/fault");

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once, countTopic(harness.client,
                                     "watering/slot/1/pump/fault"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/pump/now"));
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once, countTopic(harness.client,
                                     "watering/slot/1/pump/fault"));
}

void testPumpReidentifyKeepsRecordsUntilOffline()
{
  PumpHarness harness(60000, 3UL * 60UL * 1000UL, kQuietInfoMs);
  harness.device.pumpState = module_protocol::kPumpStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/now",
                             "off 0 0 0 0 0 0", false));
  const uint32_t firstEpoch = harness.modules.host.identityEpoch(0);

  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));
  TEST_ASSERT_TRUE(harness.modules.host.identityEpoch(0) > firstEpoch);
  harness.client.publishedMessages.clear();
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpState,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/pump/now",
                              "unavailable", false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/pump/cycle",
                              "unavailable", false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/pump/totals",
                              "unavailable", false));

  drainInfo(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/now",
                             "off 0 0 0 0 0 0", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/cycle",
                             "0 0 0 0 0 0 0 0", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/pump/totals",
                             "0 0 0 0 0 0", false));
}

/**
 * A run that ends waits the on interval, publishes that set, then
 * repeats on the idle interval. A second off does not bring the
 * next set forward.
 *
 * @return Nothing.
 */
void testPumpOffWaitsThenRepeatsOnTheIdleInterval()
{
  PumpHarness harness(1000000, 1000000, 15000, 60000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.bridge.update();
  harness.client.publishedMessages.clear();

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump,
                    lastCommand(harness.modules));
  harness.bridge.update();
  harness.client.publishedMessages.clear();

  const size_t waiting = harness.modules.bus.protocolOpCount();
  harness.clock.advance(14999);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(waiting, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(0, countTopic(harness.client,
                                  "watering/slot/1/pump/now"));

  harness.clock.advance(1);
  drainInfo(harness);
  harness.bridge.update();
  TEST_ASSERT_EQUAL(1, countTopic(harness.client,
                                  "watering/slot/1/pump/now"));
  TEST_ASSERT_EQUAL(1, countTopic(harness.client,
                                  "watering/slot/1/pump/cycle"));
  TEST_ASSERT_EQUAL(1, countTopic(harness.client,
                                  "watering/slot/1/pump/totals"));

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  const size_t afterSecondOff = harness.modules.bus.protocolOpCount();
  harness.clock.advance(15000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSecondOff, harness.modules.bus.protocolOpCount());

  harness.clock.advance(44999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSecondOff, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  drainInfo(harness);
  harness.bridge.update();
  TEST_ASSERT_EQUAL(2, countTopic(harness.client,
                                  "watering/slot/1/pump/now"));
  TEST_ASSERT_EQUAL(2, countTopic(harness.client,
                                  "watering/slot/1/pump/cycle"));
  TEST_ASSERT_EQUAL(2, countTopic(harness.client,
                                  "watering/slot/1/pump/totals"));
}

/**
 * An on command during the post-run wait cancels it and reads the
 * on period on the next free passes.
 *
 * @return Nothing.
 */
void testPumpOnDuringOffWaitStartsTheRunPeriod()
{
  PumpHarness harness(1000000, 1000000, 15000, 60000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);

  harness.client.deliver(kPumpCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump,
                    lastCommand(harness.modules));
  harness.clock.advance(1000);
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump,
                    lastCommand(harness.modules));
  drainInfo(harness);

  const size_t afterRun = harness.modules.bus.protocolOpCount();
  harness.clock.advance(14999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterRun, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetPumpNow,
                    lastCommand(harness.modules));
}

/**
 * Fault after a run waits the on interval for one set, then stops.
 * The fault reason is still read on the next pass.
 *
 * @return Nothing.
 */
void testPumpFaultAfterRunWaitsAndStops()
{
  PumpHarness harness(1000000, 1000000, 15000, 60000);
  harness.device.pumpState = module_protocol::kPumpStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnState(harness);
  drainInfo(harness);
  harness.device.pumpState = module_protocol::kPumpStateFault;
  harness.device.pumpFaultReason = module_protocol::kPumpFaultSlowStart;
  harness.client.deliver(kPumpCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetPump,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kPumpStateFault,
                    harness.device.pumpState);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault,
                    lastCommand(harness.modules));

  const size_t afterFault = harness.modules.bus.protocolOpCount();
  harness.clock.advance(14999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterFault, harness.modules.bus.protocolOpCount());

  harness.clock.advance(1);
  drainInfo(harness);
  const size_t afterSet = harness.modules.bus.protocolOpCount();
  harness.clock.advance(60000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSet, harness.modules.bus.protocolOpCount());
}

// ========== Runner ==========

/**
 * Registers the pump command, poller, and bridge cases.
 *
 * @return Nothing.
 */
void runPumpTests()
{
  // UNITY_BEGIN records test_main.cpp, so name this file for the report.
  UnitySetTestFile(__FILE__);
  RUN_TEST(testCodecEncodesPumpCommands);
  RUN_TEST(testHostReadsPumpStateSetAndReset);
  RUN_TEST(testHostRejectsPumpQueryUnlessOnlinePump);
  RUN_TEST(testHostRejectsShortPumpPayload);
  RUN_TEST(testPumpTimingDefaultsAreThreeMinutesAndOneMinute);
  RUN_TEST(testPollerReadsPumpStateThenRepeatsAtInterval);
  RUN_TEST(testPollerRequeriesPumpStateAfterModuleReset);
  RUN_TEST(testPollerRetriesBusyPumpStateThenWaits);
  RUN_TEST(testPumpCommandSetsOnlyWhenStateDiffers);
  RUN_TEST(testPumpCommandBeforeStateReadsThenSets);
  RUN_TEST(testPumpCommandAddressesSlotTwo);
  RUN_TEST(testPumpFaultIsPublishedAndNotResetUntilCommand);
  RUN_TEST(testPumpResetThenTurnsOnWhenDesired);
  RUN_TEST(testPumpResetThatStaysFaultDoesNotTurnOn);
  RUN_TEST(testPumpResetWhileOffDoesNotTurnOn);
  RUN_TEST(testPumpCommandRejectsMalformedPayload);
  RUN_TEST(testPumpCommandDroppedForOtherModule);
  RUN_TEST(testPumpCommandReappliesAfterModuleReset);
  RUN_TEST(testPumpCommandTimeoutTurnsPumpOff);
  RUN_TEST(testPumpCommandRefreshesAbsenceTimeout);
  RUN_TEST(testPumpResetDoesNotRefreshAbsenceTimeout);
  RUN_TEST(testPumpMalformedPayloadDoesNotRefreshAbsenceTimeout);
  RUN_TEST(testPumpComingOnlineAfterTimeoutIsTurnedOff);
  RUN_TEST(testPumpTimeoutDoesNotResetFault);
  RUN_TEST(testPumpCommandWaitsThroughEnumeration);
  RUN_TEST(testPeriodicPumpPublishEachStateAndClearOnUnplug);
  RUN_TEST(testPumpOnRefreshFollowsCommandAndInterval);
  RUN_TEST(testPumpOnRefreshRetriesAfterBusy);
  RUN_TEST(testPumpOnRefreshLeavesFaultAlone);
  RUN_TEST(testPumpBridgeFollowsDeviceId);
  RUN_TEST(testHostDecodesHeldPumpSample);
  RUN_TEST(testPumpPublishesHeldInfoSamples);
  RUN_TEST(testPumpInfoFollowsItsOwnInterval);
  RUN_TEST(testPumpOffWaitsThenRepeatsOnTheIdleInterval);
  RUN_TEST(testPumpOnDuringOffWaitStartsTheRunPeriod);
  RUN_TEST(testPumpFaultAfterRunWaitsAndStops);
  RUN_TEST(testPumpInfoServesSlotZeroBeforeSlotOne);
  RUN_TEST(testPumpOnAndOffDoNotReadFault);
  RUN_TEST(testPumpFaultReasonIsPublishedOnce);
  RUN_TEST(testPumpFaultReasonZeroAndUnknownArePublished);
  RUN_TEST(testPumpResetPublishesNoneWithoutFaultRead);
  RUN_TEST(testPumpControlPreemptsInfo);
  RUN_TEST(testPumpNowBusySkipsToCycleThenRetries);
  RUN_TEST(testPumpFaultBusyWaitsThenRetries);
  RUN_TEST(testPumpInfoTopicsStayQuietOnUnplug);
  RUN_TEST(testPumpFaultTopicStaysQuietOnUnplug);
  RUN_TEST(testPumpReidentifyKeepsRecordsUntilOffline);
}
