#include <unity.h>

#include <cstring>

#include "ModuleCodec.h"
#include "ModuleProtocol.h"
#include "SolenoidCommands.h"
#include "SensorMqttBridge.h"
#include "SolenoidMqttBridge.h"
#include "SolenoidPoller.h"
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
 * Returns a broker config subscribed to the solenoid command.
 *
 * @return MQTT service configuration.
 */
MqttConfig solenoidMqttConfig()
{
  static const MqttSubscription subscriptions[] = {
    {kSolenoidCommandTopic, 1},
  };
  return {"watering-controller", nullptr, nullptr, subscriptions, 1, 100, 400};
}

/**
 * Solenoid module, poller, and MQTT bridge wired the way loop() calls them.
 */
struct SolenoidHarness
{
  FakeClock clock;
  EmptyModuleHostFixture modules;
  FakeModuleDevice device;
  FakeMqttClient client;
  MqttService mqtt;
  SolenoidPoller poller;
  MqttTopicLayout topics;
  SolenoidMqttBridge bridge;

  /**
   * Creates an online-ready solenoid harness with MQTT connected.
   *
   * @param pollIntervalMs State-poll period.
   * @param commandTimeoutMs Silence before every output that is on
   *        is turned off.
   * @param infoIntervalMs Cycle and totals period while an output
   *        is on. Zero selects the poller default.
   * @param idleInfoIntervalMs Cycle and totals period while an
   *        output stays off. Zero selects the poller default.
   */
  explicit SolenoidHarness(uint32_t pollIntervalMs = 60000,
                           uint32_t commandTimeoutMs = 15UL * 60UL * 1000UL,
                           uint32_t infoIntervalMs = 15000,
                           uint32_t idleInfoIntervalMs = 15UL * 60UL * 1000UL)
    : modules(clock),
      device(clock, modules.mod1),
      mqtt(client, clock, solenoidMqttConfig()),
      poller(modules.host, clock, pollIntervalMs, commandTimeoutMs,
             infoIntervalMs, idleInfoIntervalMs),
      topics("watering"),
      bridge(poller, mqtt, topics)
  {
    device.typeId = module_protocol::kTypeSolenoidModule;
    modules.host.begin();
    mqtt.setBroker("broker.local", 1883);
    mqtt.begin();
    mqtt.update(true);
    mqtt.setMessageHandler(SolenoidMqttBridge::onMqttMessage, &bridge);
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
 * Reads the output count and then each output once.
 *
 * @param harness Solenoid harness.
 * @param count Outputs the fake module reports.
 * @return Nothing.
 */
void learnOutputs(SolenoidHarness& harness, uint8_t count)
{
  harness.poller.update();
  for (uint8_t index = 0; index < count; ++index)
  {
    harness.poller.update();
  }
}

/**
 * Services due cycle and totals reads. Stops when the bus is quiet
 * or a different command runs. Call it only when a report is the
 * next exchange.
 *
 * @param harness Solenoid harness.
 * @return Nothing.
 */
void drainReports(SolenoidHarness& harness)
{
  for (int step = 0; step < 40; ++step)
  {
    const size_t before = harness.modules.bus.protocolOpCount();
    harness.poller.update();
    if (harness.modules.bus.protocolOpCount() == before)
    {
      return;
    }
    const uint8_t command = lastCommand(harness.modules);
    if (command != module_protocol::kCmdGetSolenoidCycle &&
        command != module_protocol::kCmdGetSolenoidTotals)
    {
      return;
    }
  }
}
}

void testCodecEncodesSolenoidCommands()
{
  uint8_t tx[8] = {};
  const size_t countSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdGetSolenoidCount, nullptr, 0, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(3, countSize);
  TEST_ASSERT_EQUAL(2, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount, tx[1]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 2), tx[2]);

  const uint8_t index = 3;
  const size_t stateSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdGetSolenoidState, &index, 1, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(4, stateSize);
  TEST_ASSERT_EQUAL(3, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState, tx[1]);
  TEST_ASSERT_EQUAL(3, tx[2]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 3), tx[3]);

  const uint8_t setPayload[2] = {1, module_protocol::kSolenoidStateOn};
  const size_t setSize = ModuleCodec::encodeCommand(
      module_protocol::kCmdSetSolenoid, setPayload, 2, tx, sizeof(tx));
  TEST_ASSERT_EQUAL(5, setSize);
  TEST_ASSERT_EQUAL(4, tx[0]);
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, tx[1]);
  TEST_ASSERT_EQUAL(1, tx[2]);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, tx[3]);
  TEST_ASSERT_EQUAL(module_protocol::crc8Smbus(tx, 4), tx[4]);
}

void testHostReadsSolenoidCountStateAndSet()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  FakeModuleDevice device(clock, fixture.mod1);
  device.typeId = module_protocol::kTypeSolenoidModule;
  device.solenoidCount = 3;
  device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  device.solenoidState[1] = module_protocol::kSolenoidStateOn;
  device.solenoidState[2] = module_protocol::kSolenoidStateDisconnected;
  fixture.host.begin();
  plugAndPump(fixture, 0, device);
  TEST_ASSERT_EQUAL_STRING("Solenoid", fixture.host.typeName(0));

  const SolenoidCountResult count = querySolenoidCount(fixture.host, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Ok, count.status);
  TEST_ASSERT_EQUAL(3, count.count);
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount, lastCommand(fixture));

  const SolenoidStateResult off = querySolenoidState(fixture.host, 0, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Ok, off.status);
  TEST_ASSERT_EQUAL(SolenoidOutputState::Off, off.state);
  const SolenoidStateResult on = querySolenoidState(fixture.host, 0, 1);
  TEST_ASSERT_EQUAL(SolenoidOutputState::On, on.state);
  const SolenoidStateResult open = querySolenoidState(fixture.host, 0, 2);
  TEST_ASSERT_EQUAL(SolenoidOutputState::Disconnected, open.state);

  const SolenoidStateResult turned = setSolenoid(fixture.host, 0, 0, true);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Ok, turned.status);
  TEST_ASSERT_EQUAL(SolenoidOutputState::On, turned.state);
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(fixture));
  TEST_ASSERT_EQUAL(0, lastTx(fixture, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(fixture, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, device.solenoidState[0]);

  const SolenoidStateResult stillOpen = setSolenoid(fixture.host, 0, 2, true);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Ok, stillOpen.status);
  TEST_ASSERT_EQUAL(SolenoidOutputState::Disconnected, stillOpen.state);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateDisconnected,
                    device.solenoidState[2]);

  device.solenoidState[1] = 9;
  const SolenoidStateResult bad = querySolenoidState(fixture.host, 0, 1);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Failed, bad.status);

  device.forceBusy = true;
  const SolenoidStateResult busy = querySolenoidState(fixture.host, 0, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Busy, busy.status);
}

void testHostRejectsSolenoidQueryUnlessOnlineSolenoid()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  fixture.host.begin();
  const size_t before = fixture.bus.protocolOpCount();
  const SolenoidCountResult absent = querySolenoidCount(fixture.host, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Rejected, absent.status);
  TEST_ASSERT_EQUAL(before, fixture.bus.protocolOpCount());

  FakeModuleDevice device(clock, fixture.mod1);
  plugAndPump(fixture, 0, device);
  const size_t online = fixture.bus.protocolOpCount();
  const SolenoidStateResult echo = querySolenoidState(fixture.host, 0, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Rejected, echo.status);
  const SolenoidStateResult set = setSolenoid(fixture.host, 0, 0, true);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Rejected, set.status);
  TEST_ASSERT_EQUAL(online, fixture.bus.protocolOpCount());

  device.typeId = module_protocol::kTypeSensorModule;
  device.resetToUnconfigured();
  pumpMs(fixture, 4000);
  TEST_ASSERT_EQUAL(module_protocol::kTypeSensorModule, fixture.host.typeId(0));
  const size_t sensor = fixture.bus.protocolOpCount();
  const SolenoidCountResult wrong = querySolenoidCount(fixture.host, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Rejected, wrong.status);
  TEST_ASSERT_EQUAL(sensor, fixture.bus.protocolOpCount());

  const SolenoidStateResult outOfRange = querySolenoidState(fixture.host, 
      0, module_protocol::kMaxSolenoidsPerModule);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Rejected, outOfRange.status);
}

void testHostRejectsShortSolenoidPayload()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  FakeModuleDevice device(clock, fixture.mod1);
  device.typeId = module_protocol::kTypeSolenoidModule;
  device.solenoidCount = 1;
  device.shortSolenoidPayload = true;
  fixture.host.begin();
  plugAndPump(fixture, 0, device);
  const SolenoidCountResult count = querySolenoidCount(fixture.host, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Failed, count.status);
  const SolenoidStateResult state = querySolenoidState(fixture.host, 0, 0);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Failed, state.status);
  const SolenoidStateResult set = setSolenoid(fixture.host, 0, 0, false);
  TEST_ASSERT_EQUAL(SolenoidQueryStatus::Failed, set.status);
}

void testSolenoidTimingDefaultsAreFifteenMinutesAndOneMinute()
{
  FakeClock clock;
  EmptyModuleHostFixture fixture(clock);
  SolenoidPoller poller(fixture.host, clock);
  TEST_ASSERT_EQUAL(60000, poller.pollIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, poller.commandTimeoutMs());
  TEST_ASSERT_EQUAL(15000, poller.infoIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, poller.idleInfoIntervalMs());
  SolenoidPoller zeros(fixture.host, clock, 0, 0);
  TEST_ASSERT_EQUAL(60000, zeros.pollIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, zeros.commandTimeoutMs());
  TEST_ASSERT_EQUAL(15000, zeros.infoIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, zeros.idleInfoIntervalMs());
  SolenoidPoller explicitZeros(fixture.host, clock, 0, 0, 0, 0);
  TEST_ASSERT_EQUAL(15000, explicitZeros.infoIntervalMs());
  TEST_ASSERT_EQUAL(15UL * 60UL * 1000UL, explicitZeros.idleInfoIntervalMs());
}

void testPollerQueriesCountThenEachSolenoidAtInterval()
{
  SolenoidHarness harness(60000, 15UL * 60UL * 1000UL, 120000, 120000);
  harness.device.solenoidCount = 2;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateDisconnected;
  plugAndPump(harness.modules, 0, harness.device);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(2, harness.poller.solenoidCount(0));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  SolenoidOutputState state = SolenoidOutputState::Off;
  TEST_ASSERT_TRUE(harness.poller.solenoidState(0, 0, &state));
  TEST_ASSERT_EQUAL(SolenoidOutputState::On, state);

  harness.poller.update();
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_TRUE(harness.poller.solenoidState(0, 1, &state));
  TEST_ASSERT_EQUAL(SolenoidOutputState::Disconnected, state);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));

  const size_t afterCycle = harness.modules.bus.protocolOpCount();
  harness.clock.advance(59999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterCycle, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterCycle + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
}

void testPollerRequeriesSolenoidCountAfterModuleReset()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 2;
  plugAndPump(harness.modules, 0, harness.device);
  harness.poller.update();
  TEST_ASSERT_EQUAL(2, harness.poller.solenoidCount(0));
  const uint32_t firstEpoch = harness.modules.host.identityEpoch(0);

  harness.device.solenoidCount = 4;
  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));
  TEST_ASSERT_TRUE(harness.modules.host.identityEpoch(0) > firstEpoch);

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(4, harness.poller.solenoidCount(0));
}

void testPollerIdleWhenSolenoidCountIsZero()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 0;
  plugAndPump(harness.modules, 0, harness.device);
  harness.poller.update();
  TEST_ASSERT_TRUE(harness.poller.countKnown(0));
  TEST_ASSERT_EQUAL(0, harness.poller.solenoidCount(0));
  const size_t afterCount = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  harness.clock.advance(120000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterCount, harness.modules.bus.protocolOpCount());
}

void testPollerRetriesBusySolenoidStateWithoutGivingUp()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  harness.poller.update();
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 4; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  SolenoidOutputState state = SolenoidOutputState::On;
  TEST_ASSERT_TRUE(harness.poller.solenoidState(0, 0, &state));
  TEST_ASSERT_EQUAL(SolenoidOutputState::Off, state);
}

void testPollerGivesUpOnFailedSolenoidState()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  harness.poller.update();
  harness.device.shortSolenoidPayload = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                      lastCommand(harness.modules));
  }
  const size_t afterGiveUp = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterGiveUp, harness.modules.bus.protocolOpCount());
}

void testSolenoidCommandSetsEveryOnAndOff()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 4;
  for (uint8_t index = 0; index < 4; ++index)
  {
    harness.device.solenoidState[index] = module_protocol::kSolenoidStateOff;
  }
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 4);
  const size_t learned = harness.modules.bus.protocolOpCount();

  harness.client.deliver(kSolenoidCommandTopic, "1 on on off off");
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());

  const uint8_t desired[4] = {
    module_protocol::kSolenoidStateOn,
    module_protocol::kSolenoidStateOn,
    module_protocol::kSolenoidStateOff,
    module_protocol::kSolenoidStateOff
  };
  for (uint8_t index = 0; index < 4; ++index)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid,
                      lastCommand(harness.modules));
    TEST_ASSERT_EQUAL(index, lastTx(harness.modules, 2));
    TEST_ASSERT_EQUAL(desired[index], lastTx(harness.modules, 3));
  }

  const size_t afterSets = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSets + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[0]);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[1]);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, harness.device.solenoidState[2]);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, harness.device.solenoidState[3]);

  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "on", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/2",
                             "on", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/3",
                             "off", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/4",
                             "off", false));
}

void testSolenoidCommandSkipsDisconnectedAndTurnsOffEnergized()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateDisconnected;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 4);

  harness.client.deliver(kSolenoidCommandTopic, "1 off off off off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(2, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));

  const size_t afterSets = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSets + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateDisconnected,
                    harness.device.solenoidState[3]);
}

void testSolenoidCommandBeforeCountReadsStateThenSets()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 2;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  const size_t plugged = harness.modules.bus.protocolOpCount();

  harness.client.deliver(kSolenoidCommandTopic, "1 on off");
  TEST_ASSERT_EQUAL(plugged, harness.modules.bus.protocolOpCount());

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
  const size_t afterSets = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSets + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn,
                    harness.device.solenoidState[0]);
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff,
                    harness.device.solenoidState[1]);
}

void testSolenoidCommandRejectsMalformedPayload()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 2;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 2);
  drainReports(harness);
  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kSolenoidCommandTopic, "1");
  harness.client.deliver(kSolenoidCommandTopic, "on on");
  harness.client.deliver(kSolenoidCommandTopic, "1 ON off");
  harness.client.deliver(kSolenoidCommandTopic, "0 off off");
  harness.client.deliver(kSolenoidCommandTopic, "5 off off");
  harness.client.deliver(kSolenoidCommandTopic, "1 off");
  harness.client.deliver(kSolenoidCommandTopic, "1 on on off off");
  harness.client.deliver("watering/pump", "1 on off");
  harness.client.deliver(kSensorReadTopic, "1 1");
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
}

void testSolenoidPluralCommandTopicIsIgnored()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 2;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 2);
  drainReports(harness);
  harness.bridge.update();
  harness.client.publishedMessages.clear();
  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver("watering/solenoids", "1 on on");
  harness.client.deliver("watering/solenoids/connected", "1");
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/solenoid/1"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/solenoids"));
}

void testSolenoidCommandReappliesAfterModuleReset()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[0]);

  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[0]);
}

void testSolenoidCommandTimeoutTurnsOutputsOff()
{
  SolenoidHarness harness(60000, 5000);
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  drainReports(harness);
  const size_t learned = harness.modules.bus.protocolOpCount();

  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());

  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, harness.device.solenoidState[0]);

  const size_t afterOff = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterOff, harness.modules.bus.protocolOpCount());
}

void testSolenoidCommandRefreshesAbsenceTimeout()
{
  SolenoidHarness harness(60000, 5000);
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  drainReports(harness);

  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  const size_t afterSet = harness.modules.bus.protocolOpCount();
  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSet, harness.modules.bus.protocolOpCount());

  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(afterSet + 1, harness.modules.bus.protocolOpCount());
  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSet + 1, harness.modules.bus.protocolOpCount());

  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
}

void testPeriodicSolenoidPublishEachStateAndClearOnUnplug()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateDisconnected;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "disconnected", false));

  harness.client.publishedMessages.clear();
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  harness.clock.advance(60000);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "off", false));
  const int once = countTopic(harness.client, "watering/slot/1/solenoid/1");
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once,
                    countTopic(harness.client, "watering/slot/1/solenoid/1"));
  harness.poller.update();
  harness.poller.update();

  harness.client.publishedMessages.clear();
  harness.clock.advance(60000);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(1, countTopic(harness.client, "watering/slot/1/solenoid/1"));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "off", false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoid/1",
                              "", true));

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(SlotState::Empty, harness.modules.host.state(0));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoid/1",
                              "unavailable", false));
}

void testConnectedQueryPublishesIndexesWithoutRefreshingSilence()
{
  SolenoidHarness harness(60000, 5000);
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateDisconnected;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 4);
  drainReports(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "4 1 2 4", false));

  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.clock.advance(4999);
  harness.client.deliver(kSolenoidConnectedTopic, "1");
  harness.bridge.update();
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());

  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
}

void testConnectedQueryWaitsUntilEveryStateIsKnown()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateDisconnected;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  harness.client.deliver(kSolenoidConnectedTopic, "1");
  harness.bridge.update();
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoids",
                              "4 1 2 4", false));

  learnOutputs(harness, 4);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "4 1 2 4", false));
}

void testConnectedQueryRejectsMalformedPayload()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  drainReports(harness);
  harness.bridge.update();
  harness.client.publishedMessages.clear();
  const size_t learned = harness.modules.bus.protocolOpCount();

  harness.client.deliver(kSolenoidConnectedTopic, "1 2");
  harness.client.deliver(kSolenoidConnectedTopic, "5");
  harness.client.deliver(kSolenoidConnectedTopic, "on");
  harness.bridge.update();
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/solenoids"));
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
}

void testConnectedInventoryClearsWhenModuleUnplugged()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "1 1", false));

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoids",
                              "unavailable", false));
}

void testSolenoidBridgeFollowsDeviceId()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  drainReports(harness);
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "off", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "1 1", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/cycle",
                             "live 120 4 1 80 160 40 12", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/totals",
                             "3 120 2 40 110", false));
  harness.client.publishedMessages.clear();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(0, countTopic(harness.client,
                                  "watering/slot/1/solenoid/1"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/solenoids"));

  harness.client.publishedMessages.clear();
  harness.topics.setDeviceId("shed");
  const size_t learned = harness.modules.bus.protocolOpCount();
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(learned, harness.modules.bus.protocolOpCount());
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/solenoid/1",
                             "off", false));
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/solenoids",
                             "1 1", false));
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/solenoid/1/cycle",
                             "live 120 4 1 80 160 40 12", false));
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/solenoid/1/totals",
                             "3 120 2 40 110", false));
  TEST_ASSERT_FALSE(published(harness.client, "shed/slot/1/solenoid/1",
                              "", true));

  harness.client.deliver(harness.topics.solenoidCommand(), "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "shed/slot/1/solenoid/1",
                             "on", false));
}

void testSolenoidCommandRepeatsMatchingOnAndOff()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 4);

  harness.client.deliver(kSolenoidCommandTopic, "1 on off off off");
  const uint8_t desired[4] = {
    module_protocol::kSolenoidStateOn,
    module_protocol::kSolenoidStateOff,
    module_protocol::kSolenoidStateOff,
    module_protocol::kSolenoidStateOff
  };
  for (uint8_t index = 0; index < 4; ++index)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid,
                      lastCommand(harness.modules));
    TEST_ASSERT_EQUAL(index, lastTx(harness.modules, 2));
    TEST_ASSERT_EQUAL(desired[index], lastTx(harness.modules, 3));
  }
  const size_t afterFirst = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterFirst + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));

  harness.client.deliver(kSolenoidCommandTopic, "1 on off off off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(afterFirst + 2, harness.modules.bus.protocolOpCount());
}

void testSolenoidCommandSetsMatchingOnAfterUnknownRead()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);

  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  const size_t afterSet = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSet + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[0]);
}

void testSolenoidOnRefreshFollowsInterval()
{
  SolenoidHarness harness(1000, 60000);
  harness.device.solenoidCount = 2;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 2);

  harness.client.deliver(kSolenoidCommandTopic, "1 on off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
  drainReports(harness);

  const size_t afterCommand = harness.modules.bus.protocolOpCount();
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterCommand, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));

  harness.clock.advance(400);
  harness.client.deliver(kSolenoidCommandTopic, "1 off on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  drainReports(harness);
  const size_t afterSecond = harness.modules.bus.protocolOpCount();
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterSecond, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
}

void testSolenoidOnRefreshRetriesAfterBusy()
{
  SolenoidHarness harness(1000, 60000);
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  drainReports(harness);

  harness.device.forceBusy = true;
  harness.clock.advance(1000);
  for (int attempt = 0; attempt < 4; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, harness.device.solenoidState[0]);
}

void testSolenoidCommandReappliesMatchingStateAfterModuleReset()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 2;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 2);
  harness.client.deliver(kSolenoidCommandTopic, "1 on off");
  harness.poller.update();
  harness.poller.update();

  harness.device.resetToUnconfigured();
  pumpMs(harness.modules, 4000);
  TEST_ASSERT_EQUAL(SlotState::Online, harness.modules.host.state(0));

  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCount,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidState,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
}

void testSolenoidFaultStateIsPublishedAndNotCommanded()
{
  SolenoidHarness harness(60000, 5000);
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidFaultReasonSet[3] = true;
  harness.device.solenoidFaultReason[3] = module_protocol::kSolenoidFaultShort;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 4);

  bool ready = false;
  for (int step = 0; step < 8; ++step)
  {
    bool statesKnown = true;
    for (uint8_t index = 0; index < 4; ++index)
    {
      SolenoidOutputState state = SolenoidOutputState::Off;
      if (!harness.poller.solenoidState(0, index, &state))
      {
        statesKnown = false;
      }
    }
    if (statesKnown && harness.poller.faultReportKnown(0))
    {
      ready = true;
      break;
    }
    harness.poller.update();
  }
  TEST_ASSERT_TRUE(ready);
  const size_t afterFault = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_TRUE(harness.modules.bus.protocolOpCount() > afterFault);
  TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdGetFault,
                        lastCommand(harness.modules));

  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/2",
                             "fault", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/4",
                             "fault", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids/fault",
                             "4 none dropout none short", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "4 1 3", false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoids/fault",
                              "4 none dropout none short", true));

  SolenoidHarness held(60000, 5000);
  held.device.solenoidCount = 1;
  held.device.solenoidState[0] = module_protocol::kSolenoidStateFault;
  plugAndPump(held.modules, 0, held.device);
  learnOutputs(held, 1);
  held.client.deliver(kSolenoidCommandTopic, "1 on");
  for (int step = 0; step < 4; ++step)
  {
    held.poller.update();
    TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdSetSolenoid,
                          lastCommand(held.modules));
  }
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateFault,
                    held.device.solenoidState[0]);

  held.clock.advance(5000);
  for (int step = 0; step < 4; ++step)
  {
    held.poller.update();
    TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdSetSolenoid,
                          lastCommand(held.modules));
  }
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateFault,
                    held.device.solenoidState[0]);
}

void testSolenoidPowerFaultsAreNamed()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 4;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidState[2] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidState[3] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidFaultReasonSet[1] = true;
  harness.device.solenoidFaultReason[1] = module_protocol::kSolenoidFaultNoPower;
  harness.device.solenoidFaultReasonSet[2] = true;
  harness.device.solenoidFaultReason[2] = module_protocol::kSolenoidFaultPowerLost;
  harness.device.solenoidFaultReasonSet[3] = true;
  harness.device.solenoidFaultReason[3] = 9;
  plugAndPump(harness.modules, 0, harness.device);

  bool ready = false;
  for (int step = 0; step < 16; ++step)
  {
    bool statesKnown = true;
    for (uint8_t index = 0; index < 4; ++index)
    {
      SolenoidOutputState state = SolenoidOutputState::Off;
      if (!harness.poller.solenoidState(0, index, &state))
      {
        statesKnown = false;
      }
    }
    if (statesKnown && harness.poller.faultReportKnown(0))
    {
      ready = true;
      break;
    }
    harness.poller.update();
  }
  TEST_ASSERT_TRUE(ready);

  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "off", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/2",
                             "fault", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/3",
                             "fault", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/4",
                             "fault", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids/fault",
                             "4 none no-power power-lost 9", false));
  TEST_ASSERT_FALSE(published(harness.client, "watering/slot/1/solenoids/fault",
                              "4 none no-power power-lost 9", true));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids",
                             "4 1", false));
}

void testSolenoidFaultReasonZeroIsNotReread()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateFault;
  harness.device.solenoidFaultReasonSet[0] = true;
  harness.device.solenoidFaultReason[0] = module_protocol::kFaultNone;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoids/fault",
                             "1 none", false));
  const size_t afterList = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  harness.poller.update();
  TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdGetFault,
                        lastCommand(harness.modules));
  TEST_ASSERT_TRUE(harness.modules.bus.protocolOpCount() > afterList);
}

void testSolenoidFaultFailuresWaitAndResetStillRuns()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateFault;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.device.shortSolenoidReport = true;
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault,
                      lastCommand(harness.modules));
  }
  harness.client.deliver(kSolenoidCommandTopic, "1 1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetSolenoid,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff,
                    harness.device.solenoidState[0]);
}

void testSolenoidResetClearsFaultAndRestoresDesiredOn()
{
  SolenoidHarness harness(60000, 5000);
  harness.device.solenoidCount = 2;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.device.solenoidState[1] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 2);
  harness.clock.advance(4000);

  harness.client.deliver(kSolenoidCommandTopic, "1 2 reset extra");
  harness.client.deliver(kSolenoidCommandTopic, "1 0 reset");
  harness.poller.update();
  TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdResetSolenoid,
                        lastCommand(harness.modules));

  harness.client.deliver(kSolenoidCommandTopic, "1 1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetSolenoid,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(0, lastTx(harness.modules, 2));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "off", false));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));

  harness.clock.advance(1000);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(1, lastTx(harness.modules, 2));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff,
                    harness.device.solenoidState[1]);
}

void testSolenoidResetThenSetsDesiredOn()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));

  harness.client.deliver(kSolenoidCommandTopic, "1 1 reset");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdResetSolenoid,
                    lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOff,
                    harness.device.solenoidState[0]);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  const size_t afterFault = harness.modules.bus.protocolOpCount();
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterFault + 1, harness.modules.bus.protocolOpCount());
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn, lastTx(harness.modules, 3));
  TEST_ASSERT_EQUAL(module_protocol::kSolenoidStateOn,
                    harness.device.solenoidState[0]);
}

void testSolenoidReportsFollowOnOffAndFault()
{
  SolenoidHarness harness(60000, 15UL * 60UL * 1000UL, 1000, 5000);
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOff;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
  const size_t afterFirst = harness.modules.bus.protocolOpCount();
  harness.clock.advance(4999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterFirst, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));

  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  harness.client.deliver(kSolenoidCommandTopic, "1 on");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
  const size_t whileOn = harness.modules.bus.protocolOpCount();
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(whileOn, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));

  harness.client.deliver(kSolenoidCommandTopic, "1 off");
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdSetSolenoid, lastCommand(harness.modules));
  const size_t afterOff = harness.modules.bus.protocolOpCount();
  harness.clock.advance(999);
  harness.poller.update();
  TEST_ASSERT_EQUAL(afterOff, harness.modules.bus.protocolOpCount());
  harness.clock.advance(1);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));

  harness.device.solenoidState[0] = module_protocol::kSolenoidStateFault;
  harness.clock.advance(60000);
  bool sawFault = false;
  for (int step = 0; step < 4; ++step)
  {
    harness.poller.update();
    if (lastCommand(harness.modules) == module_protocol::kCmdGetSolenoidState)
    {
      sawFault = true;
      break;
    }
  }
  TEST_ASSERT_TRUE(sawFault);
  SolenoidOutputState state = SolenoidOutputState::Off;
  TEST_ASSERT_TRUE(harness.poller.solenoidState(0, 0, &state));
  TEST_ASSERT_EQUAL(SolenoidOutputState::Fault, state);
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetFault, lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
  const size_t afterFaultSet = harness.modules.bus.protocolOpCount();
  harness.clock.advance(120000);
  harness.poller.update();
  if (harness.modules.bus.protocolOpCount() != afterFaultSet)
  {
    TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                          lastCommand(harness.modules));
    TEST_ASSERT_NOT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                          lastCommand(harness.modules));
  }
}

void testSolenoidReportBusyDoesNotBurnFailures()
{
  SolenoidHarness harness(60000, 15UL * 60UL * 1000UL, 1000, 5000);
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.device.forceBusy = true;
  for (int attempt = 0; attempt < 4; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                      lastCommand(harness.modules));
  }
  harness.device.forceBusy = false;
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                    lastCommand(harness.modules));
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/cycle",
                             "live 120 4 1 80 160 40 12", false));

  harness.device.solenoidCyclePhase = 9;
  harness.clock.advance(1000);
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    harness.poller.update();
    TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidCycle,
                      lastCommand(harness.modules));
  }
  harness.poller.update();
  TEST_ASSERT_EQUAL(module_protocol::kCmdGetSolenoidTotals,
                    lastCommand(harness.modules));
}

void testSolenoidUnplugPublishesNoReport()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.poller.update();
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1",
                             "on", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/cycle",
                             "live 120 4 1 80 160 40 12", false));
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/totals",
                             "3 120 2 40 110", false));
  harness.client.publishedMessages.clear();

  harness.modules.sense(0).setPresent(false);
  pumpMs(harness.modules, 80);
  harness.poller.update();
  harness.bridge.update();
  TEST_ASSERT_EQUAL(0, countTopic(harness.client, "watering/slot/1/solenoid/1"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client,
                                  "watering/slot/1/solenoid/1/cycle"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client,
                                  "watering/slot/1/solenoid/1/totals"));
  TEST_ASSERT_EQUAL(0, countTopic(harness.client,
                                  "watering/slot/1/solenoids/fault"));
}

void testSolenoidRejectedReportStaysPending()
{
  SolenoidHarness harness;
  harness.device.solenoidCount = 1;
  harness.device.solenoidState[0] = module_protocol::kSolenoidStateOn;
  plugAndPump(harness.modules, 0, harness.device);
  learnOutputs(harness, 1);
  harness.poller.update();
  harness.client.publishResult = false;
  const int before = harness.client.publishCallCount;
  harness.bridge.update();
  harness.bridge.update();
  TEST_ASSERT_TRUE(harness.client.publishCallCount > before + 1);
  harness.client.publishResult = true;
  harness.client.publishedMessages.clear();
  harness.bridge.update();
  TEST_ASSERT_TRUE(published(harness.client, "watering/slot/1/solenoid/1/cycle",
                             "live 120 4 1 80 160 40 12", false));
  const int once = countTopic(harness.client,
                              "watering/slot/1/solenoid/1/cycle");
  harness.bridge.update();
  TEST_ASSERT_EQUAL(once, countTopic(harness.client,
                                    "watering/slot/1/solenoid/1/cycle"));
}

// ========== Runner ==========

/**
 * Registers the solenoid command, poller, and bridge cases.
 *
 * @return Nothing.
 */
void runSolenoidTests()
{
  // UNITY_BEGIN records test_main.cpp, so name this file for the report.
  UnitySetTestFile(__FILE__);
  RUN_TEST(testCodecEncodesSolenoidCommands);
  RUN_TEST(testHostReadsSolenoidCountStateAndSet);
  RUN_TEST(testHostRejectsSolenoidQueryUnlessOnlineSolenoid);
  RUN_TEST(testHostRejectsShortSolenoidPayload);
  RUN_TEST(testSolenoidTimingDefaultsAreFifteenMinutesAndOneMinute);
  RUN_TEST(testPollerQueriesCountThenEachSolenoidAtInterval);
  RUN_TEST(testPollerRequeriesSolenoidCountAfterModuleReset);
  RUN_TEST(testPollerIdleWhenSolenoidCountIsZero);
  RUN_TEST(testPollerRetriesBusySolenoidStateWithoutGivingUp);
  RUN_TEST(testPollerGivesUpOnFailedSolenoidState);
  RUN_TEST(testSolenoidCommandSetsEveryOnAndOff);
  RUN_TEST(testSolenoidCommandRepeatsMatchingOnAndOff);
  RUN_TEST(testSolenoidCommandSetsMatchingOnAfterUnknownRead);
  RUN_TEST(testSolenoidOnRefreshFollowsInterval);
  RUN_TEST(testSolenoidOnRefreshRetriesAfterBusy);
  RUN_TEST(testSolenoidCommandSkipsDisconnectedAndTurnsOffEnergized);
  RUN_TEST(testSolenoidCommandBeforeCountReadsStateThenSets);
  RUN_TEST(testSolenoidCommandRejectsMalformedPayload);
  RUN_TEST(testSolenoidPluralCommandTopicIsIgnored);
  RUN_TEST(testSolenoidCommandReappliesAfterModuleReset);
  RUN_TEST(testSolenoidCommandReappliesMatchingStateAfterModuleReset);
  RUN_TEST(testSolenoidCommandTimeoutTurnsOutputsOff);
  RUN_TEST(testSolenoidCommandRefreshesAbsenceTimeout);
  RUN_TEST(testPeriodicSolenoidPublishEachStateAndClearOnUnplug);
  RUN_TEST(testConnectedQueryPublishesIndexesWithoutRefreshingSilence);
  RUN_TEST(testConnectedQueryWaitsUntilEveryStateIsKnown);
  RUN_TEST(testConnectedQueryRejectsMalformedPayload);
  RUN_TEST(testConnectedInventoryClearsWhenModuleUnplugged);
  RUN_TEST(testSolenoidBridgeFollowsDeviceId);
  RUN_TEST(testSolenoidFaultStateIsPublishedAndNotCommanded);
  RUN_TEST(testSolenoidPowerFaultsAreNamed);
  RUN_TEST(testSolenoidFaultReasonZeroIsNotReread);
  RUN_TEST(testSolenoidFaultFailuresWaitAndResetStillRuns);
  RUN_TEST(testSolenoidResetClearsFaultAndRestoresDesiredOn);
  RUN_TEST(testSolenoidResetThenSetsDesiredOn);
  RUN_TEST(testSolenoidReportsFollowOnOffAndFault);
  RUN_TEST(testSolenoidReportBusyDoesNotBurnFailures);
  RUN_TEST(testSolenoidUnplugPublishesNoReport);
  RUN_TEST(testSolenoidRejectedReportStaysPending);
}
