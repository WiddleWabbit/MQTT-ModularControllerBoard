# Solenoid module

[Home](home.md) · Reference: [Solenoid](reference/solenoid-module.md)

## Summary

`SolenoidModule` talks to daughter boards of type `0x0100`. A board drives up to 16 outputs. The module learns that count when the board is identified, reads each output, and publishes `on`, `off`, `disconnected`, or `fault`. An MQTT command names the desired on/off state of every output. Each accepted command sends `SET_SOLENOID` for every `on` and every `off`, including when that output already matches. A faulted or disconnected output is left alone.

If no accepted on/off command arrives for `kSolenoidCommandTimeoutMs` (15 minutes), every output that is on is turned off. The cutoff does not clear a fault. `N M reset` on the same command topic is the clear. It does not restart the 15-minute window. Commands are expected about once a minute, and each on/off command names the full set. While that window is still open, an output that is on is sent `SET` on again at `kSolenoidPollIntervalMs`, and that reply is the state sample.

While an output is on, its cycle and totals are read every `kSolenoidInfoIntervalMs` (15 seconds). When a hold ends, the next set waits that same 15 seconds, then repeats every `kSolenoidIdleInfoIntervalMs` (15 minutes) while the output stays off. A fault takes one set and then those reads stop. The fault list is read when a faulted output has no stored reason, and once more after a reset. It is not on the 15-second period.

## Where it sits

`main.cpp` constructs it with `ModuleBus`, `Network`, the clock, `kSolenoidPollIntervalMs` (60 seconds), the absence window, `kSolenoidInfoIntervalMs`, and `kSolenoidIdleInfoIntervalMs`. The constructor registers the handler for `{id}/solenoids` and `{id}/solenoids/connected`. `loop()` calls `solenoidModule.update()` after the sensor module.

## What it creates

```text
main.cpp
  SolenoidModule
    SolenoidPoller         one query per pass; per-slot count, states, faults, and reports
    SolenoidMqttBridge     records desired state and reset; publishes stored samples
```

The callback only records the request. It does not touch I2C. `ModuleHost` is the only I2C caller. This exchange is separate from the host transaction and from the sensor query, so one `loop()` can carry one of each.

## One update

```mermaid
flowchart TD
  upd["SolenoidModule.update()"] --> poll["SolenoidPoller: at most one exchange"]
  poll --> order["Count, else the fault list, else a reset, else one on or off, else a report, else the next state"]
  order --> mem["Store the count, state, reason, or report"]
  mem --> bridge["SolenoidMqttBridge"]
  bridge --> pub{"A sample was stored, or the inventory changed?"}
  pub -->|yes| mqtt["Publish the output, the list, the fault list, or the report with retain off"]
  pub -->|no| quiet["Do not repeat them"]
```

A command step reads an output whose state is still unknown, then sends `SET_SOLENOID` for that `on` or `off` even when the known state already matches. A disconnected or faulted output is left alone. A command whose word count does not match the module count is not applied. The next state cycle sends `SET` on again for an output that is still on, and reads the others. A state cycle that has already started finishes before a report. A report that is due waits for that cycle, and it runs ahead of a state cycle that has not started.

## What is stored, and who reads it

Each slot keeps its own count, output states, desired state, fault reasons, cycle and totals samples, and poll timer. The absence window is one timer for the whole controller: any accepted on/off command restarts it. A reset, a connected-output query, the fault list, and the cycle and totals reads do not. The bridge publishes `{id}/slot/N/solenoid/M` from the stored state, `{id}/slot/N/solenoids` as the count plus the connected indexes, `{id}/slot/N/solenoids/fault` as the reason list, and `{id}/slot/N/solenoid/M/cycle` and `/totals` from the stored reports. Those publishes are not retained. Unplug publishes nothing on the solenoid topics. `{id}/slot/N` is updated by the bus, also with retain off. The retain rule is in the [solenoid reference](reference/solenoid-module.md).

Serial status prints the slot line only.

## See also

- [Solenoid reference](reference/solenoid-module.md) — commands, the cutoff, the reports, tests.
- [MQTT reference](reference/mqtt.md) — the solenoid topics, and a payload to publish when testing.
- [Daughter contract](daughter/contract.md)
- [Module bus](module-bus.md)
- [Architecture](architecture.md)
