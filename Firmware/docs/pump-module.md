# Pump module

[Home](home.md) · Reference: [Pump](reference/pump-module.md)

## Summary

`PumpModule` talks to daughter boards of type `0x0300`. A board drives one pump. The module reads the state when the board is identified, reads it again on the poll interval, and publishes `on`, `off`, or `fault`. Held and running are both `on` on that topic. `{id}/pump` names the desired on or off state, or asks for a reset. Each accepted `on` sends `SET_PUMP` on, including when the pump is already on. While that command is still inside the absence window, the same on command is sent again every `kPumpPollIntervalMs`, and that reply is the state sample. Off is sent when the known state differs. `SET_PUMP` is not sent while the pump is faulted.

While the pump is on, the module also reads the live sample, the open cycle, and the lifetime totals. Each of those repeats every `kPumpInfoIntervalMs` (15 seconds). An accepted on starts that period on the next free pass, and a repeated on does not restart it. A pump that is already on when its state is first read starts the same way. When a run ends, the next set waits `kPumpInfoIntervalMs`, so the sample is taken after the pump has stopped. While the pump stays off, the set repeats every `kPumpIdleInfoIntervalMs` (15 minutes). A later off does not restart that wait. A pump that is already off when its state is first read takes the first set on the next free passes, then follows the 15-minute gap. Fault is read once: after that same wait when a run has just ended, or on the next free passes when the fault is first seen. Further time while it stays faulted does not read them again. A fault state is followed by one `GET_FAULT`, and the reason is published. That read is not repeated until the fault clears and a new one appears.

If no accepted on/off command arrives for `kPumpCommandTimeoutMs` (3 minutes), a pump that is on is turned off. A reset does not refresh that window, and it does not clear a fault by itself. `RESET_PUMP` is sent only after `{id}/pump` says `reset`. The info reads do not refresh the window either.

## Where it sits

`main.cpp` constructs it with `ModuleBus`, `Network`, the clock, `kPumpPollIntervalMs` (60 seconds), `kPumpCommandTimeoutMs` (3 minutes), `kPumpInfoIntervalMs` (15 seconds), and `kPumpIdleInfoIntervalMs` (15 minutes). The constructor registers the `{id}/pump` handler. There is no subscription for the info topics. `loop()` calls `pumpModule.update()` after the solenoid module.

## What it creates

```text
main.cpp
  PumpModule
    PumpPoller         one query per pass; per-slot state, info samples, fault reason
    PumpMqttBridge     records on, off, or reset; publishes the stored samples
```

The callback only records the request. `ModuleHost` is the only I2C caller. This exchange is separate from the host transaction and from the sensor and solenoid queries.

## One update

```mermaid
flowchart TD
  upd["PumpModule.update()"] --> poll["PumpPoller: at most one exchange"]
  poll --> order["Missing state, else RESET, else SET, else held on, else one fault or info read, else the periodic state"]
  order --> mem["Store that result"]
  mem --> bridge["PumpMqttBridge"]
  bridge --> pub{"A new sample was stored?"}
  pub -->|yes| mqtt["Publish it with retain off"]
  pub -->|no| quiet["Do not repeat it"]
```

Control still wins the pass. A reset waits until the state is known. When it returns off or on and the desired state still differs, a later pass sends `SET_PUMP`. A reset that still returns fault is published and not followed by `SET_PUMP`. Leaving a fault publishes `1 none` on the fault topic without another I2C read.

## What is stored, and who reads it

Each slot keeps its own state, desired on/off, poll timer, and the latest now, cycle, totals, and fault reason. The absence window is one timer for every pump: any accepted on/off command restarts it. Faulted pumps are not reset when the window elapses. The bridge publishes `{id}/slot/N/pump`, and `/now`, `/cycle`, `/totals`, and `/fault`, with retain off. Unplug publishes nothing on those topics. `{id}/slot/N` is updated by the bus, also with retain off. The now, cycle, totals, and fault topics keep the last sample and are not published again until the next one is stored. The retain rule is in the [pump reference](reference/pump-module.md).

Serial status prints the slot line only. The pump state is the MQTT payload.

## See also

- [Pump reference](reference/pump-module.md) — commands, info reads, reset, the cutoff, tests.
- [MQTT reference](reference/mqtt.md) — the pump topics, and a payload to publish when testing.
- [Daughter contract](daughter/contract.md)
- [Module bus](module-bus.md)
- [Architecture](architecture.md)
