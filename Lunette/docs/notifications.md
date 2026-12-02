# Notifications

The watch shows your iPhone's notifications. A new one appears as a banner over
whatever is on screen and buzzes. The **Notifications** app lists recent ones and
shows the full text, and for calls and some other notifications it offers the
phone's own buttons (Accept/Decline, Dismiss). No companion app is involved: the
watch uses Apple's Notification Center Service (ANCS), which iOS exposes to any
paired Bluetooth accessory the user allows.

**iPhone only.** Android has no ANCS equivalent and would need a companion phone
app. An Android phone, or a Mac, simply never offers the service, and nothing
else is affected. **No replies:** iOS does not let accessories reply to
notifications, only trigger the actions the phone itself offers.

How it works, and why, is under [How it works](#how-it-works). The Lua API is in
[writing-apps.md](writing-apps.md#sysnotify---the-phones-notifications).

---

## Setting it up

Notifications ride on the same Bluetooth connection as the media remote and the
Music app, so the phone has to be paired with the watch (Settings → Bluetooth
on the watch, then `Lunette-XXXX` in the iPhone's Bluetooth settings).

**iOS asks for permission once, while pairing.** It shows **Share System
Notifications**; allow it. Without that permission the phone hides the service
and the watch cannot see a single notification, however long it stays connected.

## Settings

Settings → **Notifications** on the watch. The same six values are on the dev
server's Settings tab ([dev-server.md](dev-server.md)).

| Setting | Default | What it does |
|---|---|---|
| Notifications | on | Off: notifications are dropped, not even stored, and sleep behaves exactly as it did before this feature existed. |
| Buzz | on | Off: banners still appear, silently. |
| Do not disturb | off | On: notifications are still stored and listed, but nothing buzzes and no banner appears. This includes calls and notifications the phone marks important. |
| Message preview | off | Off: the banner shows only the app and the title. On: up to three lines of the message as well. Never shown for calls. The full text is always in the app. |
| Delivery | Batched | See below. |
| Check every | 15 min | Batched mode's interval: 5, 15, 30 or 60 minutes. |

Changes apply as you make them and are saved when you tap Save or leave the page.

## Batched or Instant

Deep sleep ends the Bluetooth connection, so **nothing reaches the watch while
it is in deep sleep.** The Delivery setting decides what to do about that.

**Batched** (the default) keeps deep sleep as it is and adds a timer wake every
*Check every* minutes. That wake is quiet: the screen stays off and Wi-Fi is not
started. The phone reconnects and re-sends everything in its Notification Center;
anything the watch has not seen before causes **one buzz and one "N new"
banner**, and the watch goes back to deep sleep. Good for battery, but a
notification can be up to one interval late. While the watch is awake or only in
light sleep (screen off, within the deep-sleep timeout), it is connected and
notifications arrive immediately in either mode.

**Instant** keeps the watch out of deep sleep while an iPhone that shares
notifications is connected. It uses light sleep instead: the screen goes off, the
radio stays on, and banners arrive immediately and wake the screen. It costs the
most battery. If the phone goes out of range the watch deep-sleeps as usual and
still uses the batch timer to find the phone again.

A quiet batched wake ends on its own:

- 40 s after boot if the phone never reconnected,
- 4 s after the last change once the notification service is up, or
- 30 s after the phone reconnected, whichever comes first.

It never ends while a banner is showing or an alarm rings. Touching the watch,
pressing PWR, or an alarm going off turns it into an ordinary wake: Wi-Fi comes
back and the normal sleep timers apply. The timings are `NOTIFY_QUIET_*` in
`Config.h`.

## What buzzes and what doesn't

Every notification the phone sends is stored, up to 20, unless notifications are
turned off. Whether it also shows a banner and buzzes is decided in this order:

| Case                                            | Stored | Banner          | Buzz          |
|-------------------------------------------------|--------|-----------------|---------------|
| Notifications off                               | no     | no              | no            |
| Re-sent on reconnect and already alerted before | yes    | no              | no            |
| Phone marks it silent (live only, see below)    | yes    | no              | no            |
| Do not disturb is on                            | yes    | no              | no            |
| An alarm is ringing                             | yes    | after the alarm | no            |
| Anything else                                   | yes    | yes             | if Buzz is on |

**Why "live only".** When the phone reconnects it marks *everything* it re-sends
as silent, including a notification that arrived while the watch was in deep
sleep and has never been shown on it. Honouring the flag there would mean a
batched check never buzzes, so for re-sent notifications the watch ignores it
and goes by whether it has seen that notification before. This was found on
hardware: an email sent during deep sleep came back with the silent flag set.

Incoming calls get a different, longer ring that repeats. It stops when you
answer or decline, swipe the banner away, press PWR, the call ends on the phone,
or after 30 s.

When several notifications arrive together, which is typical right after a
reconnect, they fold into **one** banner reading "N new" with a single buzz,
rather than N banners in a row.

Notifications stay in RAM only. A reboot or a disconnect empties the list; the
phone re-sends the current set when it reconnects. What persists across deep
sleep is small: which notifications have already alerted, and which you have
read, so nothing buzzes twice and a notification you opened stays read.

## The banner

The banner is a card at the top of the screen, over the current app.

- **Tap** it to open the Notifications app on that notification ("N new" opens
  the list).
- **Swipe** in any direction to dismiss it. That hides the banner only; the
  notification stays in the list.
- It closes on its own after 6 s. Call banners stay until the call ends, capped
  at 30 s.
- Call banners have the phone's two buttons (usually Accept and Decline). Other
  notifications' actions are inside the app, which keeps the banner small.
- An alarm always wins. A ringing alarm hides the banner, and banners wait until
  it is dismissed.

The display font is ASCII only. Accented letters are shown as their base letter,
curly quotes and dashes as plain ones, and emoji are dropped.

## The Notifications app

Seeded on every watch, id `notify`, shown as **Notifications** in the launcher.
It lists notifications newest first with a dot on unread ones. Tapping one shows
the whole message and marks it read, and the phone's buttons appear at the
bottom when the phone offers them and is connected. Swipe up to go back. It
shows "No notifications", or "iPhone not connected" when the service is down.

It is an ordinary Lua app (`lua/notify/main.lua`) using the public API, so it is
also the reference example for `sys.notify`.

## Privacy

Reading notifications is the most sensitive permission on the watch: messages,
email previews, two-factor codes. So it has its own grant, `notify`, and the
store's install screen warns in plain words ("Reads ALL your phone's
notifications & messages") before any app that asks for it is installed. Apps
without the grant do not get `sys.notify` at all. Banners hide the message text
unless Message preview is on.

## Troubleshooting

**Nothing arrives at all.** Nearly always the sharing permission; see [Setting
it up](#setting-it-up). Re-pairing fixes it. Also check Delivery: in Batched mode
a watch in deep sleep only checks every *Check every* minutes. Switch to Instant
to test.

**Arrives late.** Batched mode, working as designed. Use a shorter interval or
Instant.

**Listed in the app, but no banner or buzz.** Do not disturb is on, Buzz is off,
an alarm was ringing, the phone marked it silent, or it was re-sent on reconnect
after already alerting once.

**The serial log.** Open the Serial Monitor at 115200 baud. Everything the
notification client does starts with `[ancs]`:

| Line | Meaning |
|---|---|
| `[ancs] ready in NNNms` | Connected to the phone's notification service; everything works from here. |
| `[ancs] +UID bundle.id cat C fl 0xFF date "title" msg NB -> #ID` | One notification fetched and stored as store id `#ID`. `-> dropped` means the store did not keep it: notifications are off, or it is older than all 20 kept. |
| `[ancs] service not found (attempt n/8)` | The phone is connected but not offering the service. |
| `[ancs] giving up - no ANCS …` | After 8 attempts, 5 s apart. Not an iPhone, or sharing is off: re-pair. It tries again on the next connection. |
| `[ancs] attributes for UID timed out` | The phone did not answer within 2 s. The next failure retries it once. |
| `[ancs] link down, cleared` | Disconnected. The list empties and refills on reconnect. |

The quiet batched wake logs with `[notify]`: `phone back after NNNms` when the
phone reconnects, then `check done (reason, N stored, N unread)`. Set
`ANCS_VERBOSE` to `0` in `Ancs.h` to keep only the errors.

---

## How it works

For whoever changes this code next.

### The pieces

The system owns the data and apps only read it, the same split as alarms. A Lua
VM only exists while its app is in the foreground, so a notification can never be
delivered *to* an app; it lands in a store that apps read.

| File | Role |
|---|---|
| `AncsParse.h` | Arduino-free protocol code: parses the 8-byte events, reassembles attribute replies, builds requests. Host-tested by `tools/test_ancs.cpp`. |
| `Ancs.h` | The ANCS client: discovery, subscriptions, fetching, actions. Feeds the store. |
| `Notifications.h` | The store: 20 entries in PSRAM, the alert policy, burst folding, and the two deep-sleep-surviving key rings. Host-tested by `tools/test_notifications.cpp`. |
| `NotifyOverlay.h` | The banner, its buzz and call ring, and its input. Wired by hand in `Lunette.ino` next to `AlarmOverlay`. |
| `SoundPattern.h` | `notificationPattern` and `callPattern`. Deliberately not in the `cue()` table, so no app can imitate a phone notification. |
| `LuaVm.h` | `sys.notify`, behind the `G_NOTIFY` grant. |
| `lua/notify/` | The Notifications app. |
| `Settings.h`, `AppSettings.h`, `WebSettings.h` | The six settings (NVS keys `ntfen`, `ntfbuzz`, `ntfdnd`, `ntfprev`, `ntfinst`, `ntfbatch`). |
| `Lunette.ino` | Wiring, the batch timer wake and the quiet wake. |

### One notification, end to end

1. **Event.** The phone notifies the *Notification Source* characteristic with
   8 bytes: added, modified or removed, plus flags, category and a UID. The UID is
   only valid for this connection.
2. **Queue.** The NimBLE callback only pushes those 8 bytes into a FreeRTOS
   queue. Callbacks never block and never touch the store.
3. **Fetch.** The main loop drains the queue. A removal deletes the entry
   straight away. An addition or modification queues the UID, and the loop writes
   a *Get Notification Attributes* request to the *Control Point*: app id,
   title, subtitle, message, date, and the two action labels. One request is in
   flight at a time, at most two writes go out per loop tick, and a request
   times out after 2 s.
4. **Reassemble.** The reply comes back on *Data Source*, often split across
   several packets at any byte. The callback feeds each packet to
   `AncsParse::Reassembler` and, once every attribute is complete, queues the
   finished record.
5. **Store.** The main loop computes the notification's `key` (a hash of bundle
   id, date and title, which unlike the UID is the same on every reconnect),
   fills in the app's display name if known, and calls `Notifications::upsert()`.
   The store applies the policy above and, if it warrants one, queues an alert.
6. **Banner.** `NotifyOverlay::update()` takes the alert, wakes the screen if
   needed, draws the banner and buzzes.

App display names come from a separate *Get App Attributes* request, once per
app per connection, cached in 12 slots. Until a name arrives the bundle id is
shown, and stored entries are updated in place once it does.

### Things that are not obvious

- **Music and notifications share one Bluetooth client.** NimBLE keeps a single
  client per server, and `NimBLEServer::getClient()` wipes its discovered
  services on every call. If AMS (music) and ANCS each called it, the second
  would free the first's characteristics from under it. Both go through
  `Bt::peerClient()`, which calls it once per connection. Do not call
  `getClient()` directly.
- **Permission is asked in the scan response.** The watch solicits ANCS in its
  advertising so iOS offers the sharing prompt. The advertising packet is already
  exactly 31 of 31 bytes, so the 18-byte solicitation is the scan response's only
  field. The byte budget is in a comment in `Bt.h`.
- **Two rings in RTC memory.** "Already alerted" keys stop a re-sent notification
  from buzzing again; "read" keys keep a notification you opened read after a
  reconnect. They are separate on purpose: alerting is not reading. 64 keys each,
  because iOS re-sends all of Notification Center, not just the 20 the watch
  keeps.
- **The store orders by date, not by arrival.** A reconnect burst arrives in any
  order, and eviction must drop the oldest notification, not the last to arrive.
- **Store ids, not UIDs.** Lua and the banner hold a store id that is never
  reused within a boot, so a script can never hold a number that quietly starts
  meaning a different notification after a reconnect.
- **A burst is held briefly before it alerts.** A re-sent notification's alert
  waits until nothing new has arrived for 2.5 s (8 s at most), which is what
  folds a reconnect into one "N new" banner.
- **`G_NOTIFY` is the last free bit** of the 8-bit grant mask. The next new
  permission has to widen it first.

### Testing

`./tools/preflight.sh` runs both host tests (`test_ancs`, `test_notifications`)
along with everything else. `test_ancs.cpp` defines Arduino's `bit`, `min` and
`max` macros before including the parser, because a parser function once named
`bit()` compiled on the host and broke every device build.

What only hardware can test, and worth checking after any change here:

- Notifications arrive from a real iPhone, and a watch paired before this
  firmware shows "Share System Notifications" once it is forgotten and paired
  again.
- Music (AMS) keeps working alongside notifications on the same connection.
- A reconnect burst of 20+ notifications folds into one banner without
  stalling the UI.
- A notification during a ringing alarm is stored, and its banner waits until
  the alarm is dismissed.
- Removing a notification on the phone removes it on the watch, and a call
  banner closes when the call ends.
- A long message split across many packets arrives complete.
- Free heap stays above `BT_MIN_HEAP` throughout.
- Batched: a notification sent during deep sleep buzzes once on the next check
  and not again on the one after, and an alarm armed close to a batch wake
  still rings.
