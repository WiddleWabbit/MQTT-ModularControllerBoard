# Solenoid reference

[Home](../home.md) · Guide: [Solenoid module](../solenoid-module.md)

Source: `lib/Logic/Solenoid/SolenoidModule.h`, `SolenoidPoller.h`, `SolenoidMqttBridge.h`, `SolenoidCommands.h`. Shared framing is in [the daughter contract](../daughter/contract.md). Command bytes are in `lib/Interfaces/ModuleProtocol.h`.

## Purpose

Type `0x0100` drives up to 16 outputs. The host learns the count when the module is identified, reads each output, and publishes the state. `{id}/solenoid` names the desired on/off state of every output, and it also carries one reset. Each accepted on/off command sends `SET_SOLENOID` for every `on` and every `off`, including when the known state already matches. A known fault or a disconnected output is not sent `SET`.

The host sends these commands only while the slot is `Online`, the type is `0x0100`, and the protocol version is 1. `ECHO` is not part of this type.

## Classes

`SolenoidModule::update()` runs `SolenoidPoller`, then `SolenoidMqttBridge`. The constructor registers one MQTT handler. That handler serves both `{id}/solenoid` and `{id}/solenoid/connected`.

The poller decides the query. The bridge records desired state and reset, and publishes. Neither calls `I2cMaster`.

## Commands

Indexes on the wire are 0-based. MQTT slot and solenoid numbers are 1-based. Solenoid 1 is wire index 0. Module 1 is firmware slot 0, address `0x10`.

| Cmd | Name | Request payload | Ok response payload |
| --- | --- | --- | --- |
| `0x50` | GET_SOLENOID_COUNT | empty | `count` (`u8`, 0..16) |
| `0x51` | GET_SOLENOID_STATE | `index` (`u8`) | `index`, `state` (`u8`) |
| `0x52` | SET_SOLENOID | `index`, `desired` (`u8`, 0 or 1) | `index`, `state` (`u8`) |
| `0x53` | RESET_SOLENOID | `index` (`u8`) | `index`, `state` (`u8`) |
| `0x54` | GET_SOLENOID_CYCLE | `index` (`u8`) | 16 bytes, below |
| `0x55` | GET_SOLENOID_TOTALS | `index` (`u8`) | 16 bytes, below |
| `0x04` | GET_FAULT | empty | `count` records of `reason`, `index` |

| Value | Name | Meaning |
| ---: | --- | --- |
| 0 | off | Output is off |
| 1 | on | Output is on |
| 2 | disconnected | Nothing is connected to that output |
| 3 | fault | The output is latched faulted |

`SET_SOLENOID` accepts only off or on. A disconnected output stays disconnected and reports state 2. A faulted output stays faulted and reports state 3. The host does not send `SET_SOLENOID` to an output it already knows is disconnected or faulted. `RESET_SOLENOID` is the clear. The reply is the state frame, and a successful clear is off.

GET_FAULT reasons:

| Value | Word | Meaning |
| ---: | --- | --- |
| 0 | none | No fault stored for that output |
| 1 | dropout | The hold current fell away |
| 2 | short | The channel shorted |
| 3 | undercurrent | The hold current stayed low |
| 4 | no-power | The hold rail did not become good |
| 5 | power-lost | The hold rail was good, then dropped |

Any other reason byte is published as that number. `4 none no-power power-lost 9` is four outputs: the second has no power, the third lost power, and the fourth's reason is the unnamed byte 9. A reply whose length is not `count * 2`, or whose index byte does not match its position, is a failed read. An empty payload is valid only when the count is 0.

GET_SOLENOID_CYCLE, big-endian. A phase above 2 is a failed read.

| Offset | Field |
| ---: | --- |
| 0 | index |
| 1 | phase: 0 none, 1 live, 2 closed |
| 2 | average hold mA, `u16` |
| 4 | average ripple mA, `u16` |
| 6 | falls, `u16` |
| 8 | minimum quiet mA, `u16` |
| 10 | maximum quiet mA, `u16` |
| 12 | average drop peak mA, `u16` |
| 14 | seconds, `u16` |

GET_SOLENOID_TOTALS, big-endian. Byte 1 must be 0. A non-zero pad is a failed read.

| Offset | Field |
| ---: | --- |
| 0 | index |
| 1 | 0 |
| 2 | holds, `u32` |
| 6 | seconds held, `u32` |
| 10 | falls, `u16` |
| 12 | average drop peak mA, `u16` |
| 14 | average hold mA, `u16` |

Milliamps are the numbers on the wire. The controller does not scale them again.

## Sequences

A first connection, and a module that is identified again, both start with `GET_SOLENOID_COUNT`. The previous count, states, fault list, and reports are forgotten. A desired-state command already accepted for that slot is applied again after the new count is known, when the new count matches the command.

After the count is known, the first state cycle starts on the following poller pass unless a fault read, a reset, a command, or a due report comes first. The cycle reads outputs from index 0 upward, one exchange per pass. When the last output finishes, the next cycle is due `kSolenoidPollIntervalMs` later. A cycle that has already started (`inCycle`) finishes before a report. A cycle that is only due waits behind a due report.

A count of 0 stores that count and does not start a state cycle.

Leaving `Online` drops the cache. A sense gap that leaves the slot `Online` keeps it.

`SolenoidPoller::update()` picks one query in this order:

1. `GET_SOLENOID_COUNT` for an online solenoid that has not reported a count. Slot 1 before slot 2. A desired-state command or a reset for a slot with no count yet makes that slot the next count query, ahead of another slot's periodic read.
2. `GET_FAULT` when `faultRefresh` is set, or when a known faulted output has `faultKnown` clear, and `faultRetryAt` is due. One list for the slot.
3. `RESET_SOLENOID` for one `resetPending` index that is inside the count. An index outside the count is dropped with no exchange.
4. A command step for a slot with a pending desired state. Unknown outputs are read first. `SET_SOLENOID` is then sent, lowest index first, for every `on` and every `off`, except a disconnected or faulted output. A state that already matches is still sent when `deliver` is set. One exchange per pass.
5. The next output of a state cycle that has already started. An output that is on, and still desired on, is sent `SET_SOLENOID` on. Every other output is read with `GET_SOLENOID_STATE`.
6. One due cycle or totals read. Lower slot, then lower index, cycle before totals.
7. A new periodic state step, same exchange as step 5, when `nextPollAt` is due.

```text
topic:   {id}/solenoid
payload: 1 on on off off
```

That asks slot 1 for on, on, off, off. The first number is the slot, 1..4. Each following word is `on` or `off`, lowercase. The number of words must equal the count the module reported. Anything else is ignored, including a missing slot number, `ON`, a slot outside 1..4, or a different topic.

The callback records the desired state and restarts the absence window. It does not touch I2C. A desired state whose length does not match the count is not applied. A command that arrives before the count or the states are known waits through the count, then through each unknown state, then sends every `on` and every `off`. A command for a slot that is still enumerating waits. A command for an empty, faulted, unsupported, or different module is dropped.

A newer command for the same slot replaces the previous desired state and is sent in full, even when nothing changed. The same map is sent again after the module is identified again.

```text
solenoid 1 on,  desired on  -> SET on
solenoid 2 off, desired on  -> SET on
solenoid 3 off, desired off -> SET off
solenoid 4 disconnected or fault, desired off -> no SET
```

### Reset

`{id}/solenoid` with `N M reset` asks to clear output `M` on slot `N`. Both numbers are 1-based. `1 2 reset` clears solenoid 2 on slot 1, which is wire index 1. The payload must end after `reset`. An extra token, a solenoid number of 0, or a number above 16 is ignored. The handler calls `commandReset` and does not call `commandStates`, so the absence window stays where it is and the other outputs keep their desired state.

After the reply is off, a later pass sends `SET` on when that output is still desired on. A successful reset sets `faultRefresh`, so the next pass reads `GET_FAULT` before that `SET`.

### Fault list

`GET_FAULT` is one list for the board. It is sent when a faulted output has no stored reason, and once after a reset even when nothing is faulted. It is not sent at identification when no output is faulted. A reason of 0 stored while the state is still fault is kept and is not read again until that output leaves fault and enters it again. Leaving fault stores reason 0 locally without a read. The reset path still asks for a fresh list.

Three failed list reads wait `kSolenoidPollIntervalMs`. That wait does not hold a reset or a `SET`. `Busy` does not spend one of the three tries.

The list is published when `faultReportKnown` is true: a list has been stored, and every output whose state is fault has `faultKnown`. `fault` is published on the state topic as soon as the state is stored, without waiting for the list.

### Cycle and totals

There is no request topic for these reads. Each output has its own schedule.

| State just stored | Schedule |
| --- | --- |
| On, and the on period is not already running | Cycle and totals are due now, then every `kSolenoidInfoIntervalMs` |
| On, and the on period is already running | The existing due times stay |
| Off, and the output was on | Wait `kSolenoidInfoIntervalMs`, then every `kSolenoidIdleInfoIntervalMs` |
| Off, first time, or after idle | The first pair is due now, then every `kSolenoidIdleInfoIntervalMs` |
| Fault after on | Wait `kSolenoidInfoIntervalMs`, one cycle and one totals, then stop |
| Fault first seen, or from off | One cycle and one totals on the next free passes, then stop |
| Disconnected | No cycle or totals |

An on that arrives during the off wait returns to the 15-second period immediately. Three failed repeating reads wait the current repeat interval, 15 seconds while on and 15 minutes while off. Three failed reads in the fault set drop that record. A successful read bumps the revision, so an unchanged sample is published again. These reads do not restart the absence window.

`Busy` on a count, state, set, reset, fault, cycle, totals, or periodic step does not spend a try. The same step is retried on a later pass. A failed frame still counts. Three failures end that step.

### Connected outputs

`{id}/solenoid/connected` with payload `N` asks for the connected-output list of slot `N`. The handler records that request. It does not record desired state, and it does not restart the absence window. Extra tokens are ignored.

The reply is published on `{id}/slot/N/solenoids` with retain off. The text is the count, then each connected index, 1-based. An index is listed when that output is `on` or `off`. A `disconnected` or `fault` output is omitted. Four outputs with 1, 2, and 4 connected is `4 1 2 4`. A count of 0 is `0`. All disconnected is the count alone, such as `4`.

### Command absence

`{id}/solenoid` on/off commands are expected about once a minute. Each accepted command is forwarded in full, so the solenoid board's hold restarts on either an `on` or an `off`. While the window stays open, an output that remains on is sent `SET_SOLENOID` on again at `kSolenoidPollIntervalMs`. An output that should stay off is not repeated on that interval. If no accepted on/off command arrives for 15 minutes, the controller turns every output that is on off. An output that is already off, disconnected, or fault is not commanded. A reset does not restart the window.

The window is `kSolenoidCommandTimeoutMs` in `src/main.cpp` (`15UL * 60UL * 1000UL`). It starts when the poller first runs. Each accepted on/off command restarts it, including a command whose length later does not match the module. A malformed payload does not. A module that comes online after the window has elapsed is turned off once its count is known, for outputs that are on. The next accepted on/off command restarts the window.

The window is one timer for the whole controller. Any accepted on/off command, for any slot, restarts it.

### More than one module

Each solenoid slot has its own count, states, fault list, reports, and poll timer. The poller still runs one query per pass. Applying a command takes the bus ahead of reports and periodic reads, after any missing count, fault list, and reset. Unplugging one module publishes nothing on that module's topics. `ModuleBus` publishes the new slot line.

## Publication

`{id}` is the device id from [Configuration](../configuration.md). A new id publishes the current output states, the connected-output list, the fault list, and the stored cycle and totals samples once. See the [network reference](networking.md) for the generation counter. A copy-paste publish for each topic is in the [MQTT reference](mqtt.md).

| Topic | Direction | Payload |
| --- | --- | --- |
| `{id}/slot/N` | publish, QoS 0, retain off | Slot status from `ModuleSlotPublisher`, such as `Online Solenoid addr=0x10 board 1 firmware 3` |
| `{id}/slot/N/solenoid/M` | publish, QoS 0, retain off | `on`, `off`, `disconnected`, or `fault` |
| `{id}/solenoid` | subscribe, QoS 1 | `N on off ...` or `N M reset` |
| `{id}/solenoid/connected` | subscribe, QoS 1 | `N` |
| `{id}/slot/N/solenoids` | publish, QoS 0, retain off | count, then connected indexes, such as `4 1 2 4` |
| `{id}/slot/N/solenoids/fault` | publish, QoS 0, retain off | count, then one reason word per output, such as `4 none dropout none short` |
| `{id}/slot/N/solenoid/M/cycle` | publish, QoS 0, retain off | `live 120 4 1 80 160 40 12` |
| `{id}/slot/N/solenoid/M/totals` | publish, QoS 0, retain off | `3 120 2 40 110` |

`{id}/slot/N` is the slot snapshot. It is not a solenoid state. Outbound publishes are QoS 0. There is no new subscription. `kSubscriptionCount` stays 6. A rejected publish stays pending.

Cycle words are `phase`, average hold mA, average ripple mA, falls, minimum quiet mA, maximum quiet mA, average drop peak mA, and seconds. Phase is `none`, `live`, or `closed`. An unknown phase is omitted. Totals words are holds, seconds held, falls, average drop peak mA, and average hold mA. The wire index and the totals pad byte are omitted.

Each stored state or report is published, including a repeat of the same text, on the bridge pass after it was stored. The next pass, with no new sample, does not publish that output again.

| Event | Topic | Payload | Retained |
| --- | --- | --- | --- |
| Periodic `GET_SOLENOID_STATE` or `SET_SOLENOID` succeeds | `{id}/slot/N/solenoid/M` | `on`, `off`, `disconnected`, or `fault` | no |
| `GET_FAULT` completes, a fault clears, or a reset's list returns | `{id}/slot/N/solenoids/fault` | `4 none dropout none short` | no |
| `GET_SOLENOID_CYCLE` succeeds | `{id}/slot/N/solenoid/M/cycle` | `live 120 4 1 80 160 40 12` | no |
| `GET_SOLENOID_TOTALS` succeeds | `{id}/slot/N/solenoid/M/totals` | `3 120 2 40 110` | no |
| Count and every output state are known, the connected set changes, or `{id}/solenoid/connected` asks again | `{id}/slot/N/solenoids` | `4 1 2 4` | no |
| Slot is no longer an online solenoid | — | state, inventory, fault list, cycle, and totals are left as last published | — |
| Bridge pass with no new sample | — | those topics are not repeated | — |

Output states, the lists, the reports, and the slot line are not retained. A copy already stored on the broker stays until it is removed there. The retain rule is in the [MQTT reference](mqtt.md).

The inventory text is the count, then each connected index. It is compared as text. An unchanged inventory is not sent again unless `{id}/solenoid/connected` asked. A fault list that is waiting for a new reason keeps the last payload.

A failed periodic step publishes nothing for that output. The next successful read or set is published with retain off.

### Example

Slot 1, four outputs, all off. Then `1 on on off off`. After the sets, the next passes read cycle and totals for the outputs that are on or off. The trace below shows the commands and the state publishes. The report publishes follow the same retain-off rule.

```text
I2C  GET_SOLENOID_COUNT
I2C  GET_SOLENOID_STATE index 0
MQTT {id}/slot/1/solenoid/1  "off"
I2C  GET_SOLENOID_STATE index 1
MQTT {id}/slot/1/solenoid/2  "off"
I2C  GET_SOLENOID_STATE index 2
MQTT {id}/slot/1/solenoid/3  "off"
I2C  GET_SOLENOID_STATE index 3
MQTT {id}/slot/1/solenoid/4  "off"

MQTT {id}/solenoid  payload "1 on on off off"
I2C  SET_SOLENOID index 0 on
MQTT {id}/slot/1/solenoid/1  "on"
I2C  SET_SOLENOID index 1 on
MQTT {id}/slot/1/solenoid/2  "on"
I2C  SET_SOLENOID index 2 off
MQTT {id}/slot/1/solenoid/3  "off"
I2C  SET_SOLENOID index 3 off
MQTT {id}/slot/1/solenoid/4  "off"
```

The same payload received again sends those four `SET` commands again. About one poll interval later, outputs that are still on are sent `SET` on again, and the others are read. Both publish even when the text is unchanged. If no accepted on/off command arrives for `kSolenoidCommandTimeoutMs`, outputs that are on are commanded off.

## Errors

An index outside the reported count is `BadLength`. The host treats a count above 16, a state byte other than 0, 1, 2, or 3, a cycle phase above 2, a totals pad that is not 0, or a mismatched index as a failed query. `Busy` repeats the same command and does not spend one of the three tries. A busy solenoid query does not, by itself, move the slot to `Fault`.

A command on `{id}/solenoids` or `{id}/solenoids/connected` is ignored. Those topics are not subscribed, and the absence window is not restarted.

A failed query is tried up to three times for that step. The cycle then moves on. Three failed count queries wait `kSolenoidPollIntervalMs`. Three failed fault-list reads wait that same interval, and a waiting reset still runs. Three failed on refreshes end that step, and the next cycle tries the on again while that output is still on. A later state poll that still shows an output on, while the absence cutoff is in effect, tries off again. A poll that shows an output off while the command still wants it on sends `SET` on again. A reply of fault or disconnected ends that `SET` immediately.

## Configuration

| Constant in `src/main.cpp` | Value | Role |
| --- | --- | --- |
| `kSolenoidPollIntervalMs` | 60 seconds | Gap after a finished state cycle, the repeated on while an output should stay on, the wait after three failed count queries, and the wait after three failed fault-list reads |
| `kSolenoidCommandTimeoutMs` | 15 minutes | Absence window that turns every output that is on off |
| `kSolenoidInfoIntervalMs` | 15 seconds | Cycle and totals while an output is on, and the wait after a hold ends |
| `kSolenoidIdleInfoIntervalMs` | 15 minutes | Cycle and totals while an output stays off |

A zero argument selects the poller's own default for that argument. It does not disable the poll, the cutoff, or the report reads.

## Tests

`test/test_desktop/test_solenoid.cpp` covers the count, state, and set frames, host rejection unless the slot is an online solenoid, count-then-poll ordering, the immediate cycle and totals after an on or off sample, the 60 second state repeat, a module reset that reads the count again and sends the command again when the state already matches, a count of 0, busy state and on-refresh retries that do not give up, three failed state reads that do give up, a desired state that sets every on and every off, the same command sent again when nothing changed, an on refreshed at the poll interval, disconnected outputs left uncommanded, the 15 minute and 15 second defaults, a configured absence cutoff, fault published as `fault` with a reason list, `testSolenoidPowerFaultsAreNamed` publishing `no-power`, `power-lost`, and an unnamed byte as a decimal, a reason of 0 that is not reread, three failed fault reads that still allow a reset, `N M reset` clearing one output without restarting the window and restoring a desired on, cycle and totals across on, off, and one fault set, a busy report that does not burn the three tries, a bad cycle frame, silence on the state, fault, cycle, and totals topics after unplug, a rejected report that stays pending, and a new device id. A payload on `{id}/solenoids` or `{id}/solenoids/connected` is ignored: `testSolenoidPluralCommandTopicIsIgnored`. The slot line is published by the bus. The tests use one solenoid module. `test_deep_modules.cpp` drives `SolenoidModule::update()`.

## Source

`lib/Logic/Solenoid/SolenoidCommands.cpp` encodes the exchanges and decodes the replies. `SolenoidPoller.cpp` owns the schedule. `SolenoidMqttBridge.cpp` parses `N on off ...` and `N M reset`, and formats the state, inventory, fault list, cycle, and totals text.
