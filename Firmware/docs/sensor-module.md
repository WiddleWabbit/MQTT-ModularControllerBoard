# Sensor module

[Home](home.md) · Reference: [Sensor](reference/sensor-module.md)

## Summary

`SensorModule` talks to daughter boards of type `0x0200`. A board reports up to 16 inputs. Each input stays off until `{id}/sensor` turns it on. The module reads that input's state, and it reads a raw value only while the state is on. Off, fault, and an empty jack are published from the state. A fault state is followed by one `GET_FAULT`. The reply is one reason per input, and that list is published. A fault stays until an MQTT reset.

Wire indexes are 0-based. MQTT slot and sensor numbers are 1-based. The controller does not scale the value.

## Where it sits

`main.cpp` constructs it with `ModuleBus`, `Network`, the clock, `kSensorPollIntervalMs` (60 seconds), and `kSensorReadingDelayMs` (1 second). The constructor registers one handler for `{id}/sensor`, `{id}/sensor/read`, and `{id}/sensor/connected`, before `Network::begin()`. `loop()` calls `sensorModule.update()` after `moduleBus.update()` and before the solenoid module.

## What it creates

```text
main.cpp
  SensorModule
    SensorPoller         one query per pass; per-slot count, desired state, samples, and fault reasons
    SensorMqttBridge     records commands and publishes stored state
```

`ModuleHost`, inside the bus, is the only I2C caller. The poller's exchange is separate from the one transaction inside `moduleBus.update()`.

## One update

```mermaid
flowchart TD
  upd["SensorModule.update()"] --> poll["SensorPoller: at most one exchange"]
  poll --> order["Count, fault list, reset, set, confirm, reading, demand, else the state cycle"]
  order --> mem["Store the count, the state, or the fault reasons"]
  mem --> bridge["SensorMqttBridge"]
  bridge --> pub{"A state, a reading, the connected list, or the fault list changed?"}
  pub -->|yes| mqtt["Publish with retain off"]
  pub -->|no| quiet["Do not repeat them"]
```

`{id}/sensor` with `N M on`, `N M off`, or `N M reset` only records the request. A missing fault reason is read before that reset, set, or confirm. Each accepted `on` then sends `SET_SENSOR` on, including when the stored state is already on or disconnected. An `off` sends `SET_SENSOR` only when the stored state is not off. After an `on`, `GET_SENSOR_STATE` waits `kSensorReadingDelayMs` so the published state is the sample the daughter has by then. The previous payload stays during that wait. An `off` confirm runs on the next pass. An on result is followed by `GET_SENSOR_READING` on the pass after the state read. A periodic cycle that is due during the wait skips that input and reads the others. A later poll that is still on or disconnected does not send `on` again. `{id}/sensor/read` asks for one input and does not turn it on. `{id}/sensor/connected` only asks for the list of inputs whose state is on.

## What is stored, and who reads it

Each slot keeps its own count, the desired on or off for each input, a pending reset, the last state, a reading when that state is on, and the fault reason for each input. The bridge publishes `{id}/slot/N/sensor/M` as `off`, `fault`, `disconnected`, or `on` and the raw number, `{id}/slot/N/sensors` as the count plus the indexes whose state is on, and `{id}/slot/N/sensors/fault` as the count plus one reason word per input. Those publishes are not retained. Unplug publishes nothing on the sensor topics. The slot line from `ModuleBus` becomes `Empty`. Another slot keeps its own cache.

There is no silence timer. An input that was turned on stays on until an off command, a fault, or the slot is cleared. On and off are ignored while the input is faulted. `reset` is the only command that clears a fault, and the module leaves that input off. If it is still desired on, a later pass sends `SET_SENSOR` on.

Serial status prints the slot line (`Online Sensor addr=0x10 board 2 firmware 1`). It does not print individual inputs.

## See also

- [Sensor reference](reference/sensor-module.md) — commands, poll order, publish rules, tests.
- [MQTT reference](reference/mqtt.md) — the sensor topics, and a payload to publish when testing.
- [Daughter contract](daughter/contract.md)
- [Module bus](module-bus.md)
- [Architecture](architecture.md)
