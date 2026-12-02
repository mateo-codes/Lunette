# Two-key signing

Why the firmware trusts more than one key, where the second one lives, and what
to do on the day it is needed.

`security.md` covers how signing works. This document covers the one property
signing did not have until now: **a way out if the key is lost or leaked.**

---

## The problem it solves

A watch can only be taught a new key by firmware signed with a key it
**already** trusts. That single sentence is the whole reason this exists.

With one key, the failure has no exit:

```
key lost or stolen
      │
      ▼
ship firmware carrying a new key ──► refused: signed by nobody the watch trusts
      │
      ▼
recovery is USB, on every watch, permanently
```

The fix cannot be applied after the fact, because the mechanism that would
deliver it is the mechanism that broke. So the second key has to be in the
firmware *before* anything goes wrong — which is why this landed before the
repo went public rather than when it was first needed.

## The model

`Signing.h` carries a **set** of public keys. An artifact installs if **any** of
them verifies its signature. Two keys, with deliberately different jobs:

|              | `KEYS[0]` — active                             | `KEYS[1]` — recovery                        |
|--------------|------------------------------------------------|---------------------------------------------|
| Private half | `~/.lunette/signing-key.pem`, on the build Mac | **Offline.** USB stick, out of the building |
| Signs        | every release, every catalog                   | nothing, ever, until the active key is gone |
| Public half  | `Signing.h`, committed                         | `Signing.h`, committed                      |
| Exercised by | daily use                                      | a committed test vector (below)             |

`Verify.h` tries them in order and stops at the first that verifies, so the
routine case matches on attempt one and a second key costs one extra ECDSA
verify, once, at the end of a download that already took tens of seconds.

### Adding a key is safe. Removing one is not.

This asymmetry is the thing to keep in your head:

- **Adding** — the new firmware is signed with the key watches already trust, so
  it ships over ordinary OTA. Nothing is at risk, and it is reversible.
- **Removing** — a watch that has dropped a key cannot be told to trust it
  again over the air. One-way, permanently.

Which is why the set is built up while everything is fine, and only narrowed in
an actual emergency.

### A backup is not a recovery key

They cover different failures and neither substitutes for the other:

| Failure | A backup of the active key | A recovery anchor |
|---|---|---|
| Key lost, backup intact | Restores it | not needed |
| Key lost, backup also gone | nothing to restore | **the way out** |
| Key **leaked** — someone else has a copy | useless; the key still works, that *is* the problem | **the way out** |

Back up the active key as well. The recovery anchor is not a substitute for
`security.md`'s "back this up before you sign anything."

## Custody

The rules, and the reasoning, because each one is load-bearing:

- **The recovery private half never touches the build machine** beyond the
  minutes it is created in. If both private halves live in `~/.lunette/`, then
  every event that takes out the active key — stolen laptop, wiped disk, malware
  reading the folder — takes out the anchor stored beside it. That is one key
  with extra steps.
- **Only its public half stays here**, at `~/.lunette/recovery-key.pub`. That
  file is public; it ends up in `Signing.h` and in the repo.
- **`pubkey --check` refuses a header whose two slots hold the same key.** The
  mistake it catches looks like success: the header says two anchors, the fleet
  has one, and nobody finds out until a rotation that cannot happen.
- **No passphrase, by decision.** Matches the active key. A passphrase would
  protect a stolen USB stick and adds something to forget in the exact emergency
  the key exists for. The stick's physical security is the control instead — so
  the place it is stored is part of the design, not an afterthought.
- **Nothing about the recovery key goes in CI**, for the same reason the active
  key does not: a key anything automated can reach is a key anyone with access
  to that thing can sign with.

## Setting it up

Once, on the machine that holds the active key. Steps 1–3 are the only moments
the recovery private half exists on this disk.

```bash
cd Lunette

# 1. create the anchor
python3 tools/signing.py keygen --out ~/.lunette/recovery-key.pem

# 2. take the public half (this is what stays here)
python3 tools/signing.py export-pub --key ~/.lunette/recovery-key.pem \
                                    --out ~/.lunette/recovery-key.pub

# 3. sign the test vector WHILE THE KEY IS STILL IN HAND — see below
python3 tools/signing.py vector --key ~/.lunette/recovery-key.pem --label recovery
```

Now move `~/.lunette/recovery-key.pem` onto the USB stick, verify you can read
it back, and delete the local copy. Then:

```bash
# 4. build the two-key header
python3 tools/signing.py pubkey --key ~/.lunette/signing-key.pem \
                                --recovery ~/.lunette/recovery-key.pub

# 5. confirm, then publish as normal — signed with the ACTIVE key
./tools/preflight.sh
```

Commit `Signing.h` and `tools/testdata/keys/recovery-*.json` together. Build,
sign with the active key, and ship it over OTA: every watch in the field already
trusts that key, so the firmware that teaches them the anchor installs like any
other update. **No cable required** — that only applies to the *first* signed
build, which has already happened.

### Getting step 3 wrong is the expensive mistake

If the private half leaves before the vector is made, there is no way to check
years later whether the key on the stick still matches the public key in the
firmware, short of bringing it back online. Make the vector first.

## The test vector

A recovery anchor has a problem no other key has: **it is never used.** It sits
in a drawer for years, and without a vector the first time anyone learns whether
it still works is the emergency it exists for — by which point the active key is
already gone.

So at creation time it signs one fixed message, and the result is committed:

```
tools/testdata/keys/recovery-<fingerprint>.json
    { label, fingerprint, message, digest, sig }
```

`signing.py verify-vectors` — wired into `preflight.sh` — checks that signature
against the public key in `Signing.h`, using no private material at all. What
that proves, every time you publish:

- the public half in the firmware is genuinely the partner of a private half
  that existed
- the pair round-trips under the same algorithm the device uses
- neither has been silently altered since

What it **cannot** prove is that the USB stick is still readable. Nothing on
this machine can. Read the stick occasionally; that is a calendar item, not a
check.

A vector for a key that is no longer trusted is reported and skipped, not failed
— a retired key's vector outlives the trust, and deleting it would erase the
record of what that key was.

---

## Rotation runbook

Read this when something has gone wrong. Both cases end with the recovery anchor
becoming the active key and a **new** anchor taking its place, so the fleet is
never left with one key again.

### Before anything: which case is this?

| | Active key **lost** | Active key **leaked** |
|---|---|---|
| Someone else can sign | no | **yes** |
| Must the old key be dropped? | no — leave it, it harms nothing | **yes**, and that is the one-way step |
| Urgency | whenever | immediately |

### Steps

```bash
# 1. bring the recovery private half out of the drawer
#    Confirm it is the key the firmware expects BEFORE relying on it:
python3 tools/signing.py verify-vectors

# 2. create the NEXT anchor, so you do not end up single-keyed again
python3 tools/signing.py keygen     --out ~/.lunette/recovery2-key.pem
python3 tools/signing.py export-pub --key ~/.lunette/recovery2-key.pem \
                                    --out ~/.lunette/recovery2-key.pub
python3 tools/signing.py vector     --key ~/.lunette/recovery2-key.pem --label recovery
#    → move recovery2-key.pem to a stick, delete the local copy

# 3. recovery becomes active; the new anchor goes in the second slot
python3 tools/signing.py pubkey --key ~/.lunette/recovery-key.pem \
                                --recovery ~/.lunette/recovery2-key.pub
```

Step 3 is where the **leaked** case differs from the **lost** case: the command
above emits a header holding only the two new keys, which *drops* the old one.
That is correct for a leak and unnecessary for a loss — but harmless either way,
so there is only one procedure.

```bash
# 4. build, then sign with the key that the FIELDED firmware trusts —
#    the recovery key, which is now also your active key
./tools/preflight.sh
python3 tools/generate_manifest.py --notes "key rotation" \
        --sign-key ~/.lunette/recovery-key.pem
```

Publish, and let it reach the fleet. Every watch accepts it because the recovery
anchor was compiled into the firmware they are already running.

### The catalog during the transition

This is the part that is easy to get wrong under pressure.

Mid-rotation there are two generations of firmware in the field:

```
old firmware trusts  { leaked-or-lost, recovery }
new firmware trusts  { recovery,       recovery2 }
```

**`recovery` is the only key both generations trust.** So while the rotation is
propagating, sign the catalog with it:

```bash
python3 tools/generate_catalog.py --sign-key ~/.lunette/recovery-key.pem
```

Signing with `recovery2` would work on updated watches and break the store on
every watch that has not taken the update yet. Once you are satisfied the fleet
has moved, re-sign with whatever the active key is then.

`generate_catalog.py --check` reports apps still signed with a non-active key
for exactly this reason — they verify today and stop the moment that key leaves
`Signing.h`.

### Afterwards

- Put the recovery private half back offline. It is your active key now, so it
  lives on the build machine — and `recovery2` is what goes in the drawer.
- Rename as you like. The labels are strings in `Signing.h` and nothing depends
  on them except the log lines.
- A watch that never takes the rotation update stays on the old trust set. There
  is no way to force it, and in the leaked case it stays exposed. That is the
  residual risk, and the reason urgency matters.

---

## What this deliberately does not do

- **No revocation.** Dropping a key from `Signing.h` stops *future* installs
  signed by it on *updated* watches. There is no message that reaches a watch
  and says "distrust this key" — that would need a channel the watch does not
  have.
- **No key expiry.** Certificate-style validity windows need a clock, and
  `security.md` already documents the clock as unavailable on a cold boot away
  from WiFi. A key that expired while the watch could not check the time would
  brick updates for a reason nobody could diagnose.
- **No anti-rollback**, unchanged from `security.md`. Someone on the network path
  can still pin a watch to an older release you signed.
- **No more than two keys.** Nothing in the code stops a third — `KEYS[]` is an
  array and `KEY_COUNT` is derived — but two with crisp roles beats three with
  vague ones, and every extra key is another private half someone has to not
  lose.
- **Nothing about a compromised build machine.** Anything that can read the
  active key can sign releases until you notice. The recovery anchor is what
  makes noticing survivable; it does not make it detectable.

## Design notes

**A malformed key is skipped, not fatal.** This is the one place `Verify.h`
departs from the fail-closed rule it follows everywhere else, and the reasoning
is asymmetric cost: refusing every artifact because a spare anchor is malformed
would take OTA down across the whole fleet to punish a key nobody was using —
and OTA is how that fix would ship. The failure is caught at build time instead,
where it is cheap: `Signing.h` is generated, `preflight.sh` parses every key in
it, and a header with no keys at all fails a `static_assert`.

`Result::BadKey` therefore means **no key parsed at all** — a build catastrophe,
and a different thing from every key parsing and none of them having signed the
artifact, which stays `BadSignature`.

**`Verify::check` reports which key verified.** With one key, "signature ok" said
everything. With two it would hide the event most worth seeing in a log: the
fleet accepting something signed by the recovery anchor, which is either a
rotation in progress or somebody else holding the offline key. The serial log
now names the key on success and the whole set that was tried on failure.

**`signing.py` reads keys out of `Signing.h`, not out of key files.** Unchanged
in principle from before, and it matters more now: the question that needs
answering is "would a watch built from this tree accept this?", which is about
the header. It also means every check runs on public material, so none of them
need a private key — the property `ci.md` insists on keeping.

**The old single-key layout still parses.** `public_ders_from_header` accepts a
header with one `PUBKEY_DER`, so a tree that has not been regenerated reads
correctly instead of looking corrupted. `pubkey --from-header` re-emits it in the
current format and needs no key at all.

## Failure messages

Additions to the table in [security.md](security.md):

| Message | Cause |
|---|---|
| `SIGNATURE INVALID` | No trusted key verified it. The serial log names every key that was tried |
| `Bad signing key in firmware` | *No* key in `Signing.h` parsed — a build problem, not an attack |
| `[verify] key <label> did not parse - skipped` | One anchor is malformed; the others were still tried. Re-run `pubkey`, and ask how a generated file got edited |
| `[ota] signature ok (key recovery ...)` | **Not routine.** Either you are mid-rotation, or someone else has the offline key |
