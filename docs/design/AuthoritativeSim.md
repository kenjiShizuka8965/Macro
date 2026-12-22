# Authoritative servers for compute-heavy games (mil-sim ballistics, MMOs)

The question (22 Dec): a 100-player mil-sim where everyone can fire 25 rounds/s, bullets flown with drag, wind,
air pressure and humidity - can a server keep up, decide the order of events fairly, and stay low-latency?

## 1. Where the cost actually is

100 players x 25 rounds/s = 2,500 new bullets/s; with 1-3 s of flight, up to ~7,500 in the air.

- **Flight physics is cheap.** Point-mass ballistics (drag from a Cd(Mach) table, air density from pressure /
  temperature / humidity per atmosphere cell, wind per cell, gravity), structure-of-arrays, 240 Hz fixed step:
  **~700 M bullet-steps/s on one core** of a 2.3 GHz Xeon (measured 22 Dec; vectorised). 7,500 bullets at 240 Hz =
  1.8 M steps/s = **0.3% of a core**. The atmosphere is computed per cell per tick (not per bullet): negligible.
- **Collision is the real cost.** Every step a bullet sweeps a segment that must be tested against the world (BVH)
  and against player hitboxes: 1.8 M segment queries/s. A good BVH does a few to tens of millions of rays/s/core, so
  this is roughly 0.1-1 core - parallel across cores on the job system, and cheaper with: coarse steps far from
  anything (a bullet in open air needs one long segment per tick, not 4), hitbox tests only for players in a broad
  phase near the segment, and terrain as a heightfield (one 2D DDA, not a BVH walk). To be measured once the
  projectile system exists.
- **Lag compensation** adds history: each player's hitboxes for the last ~1 s (100 players x 60 ticks x ~20 capsules =
  120k capsules, ~4 MB) and tests against the pose the shooter saw. Memory, not compute.
- **Bandwidth is not per bullet.** See section 3.

So a single server process copes with this lobby comfortably; the design work is in ordering, fairness and
replication, not raw flops.

## 2. Order of events: shared time + sub-tick timestamps

- **Shared clock** (`ClockSync.hpp`): each client keeps an estimate of the server clock, good to ~1 ms (measured
  in the module test: mean 1.05 ms / max 1.44 ms error with 20 ms links, 2 ms route asymmetry, jittery queues; the
  asymmetry is the floor), slewed so it never jumps or runs backwards.
- **Inputs carry exact times**: "trigger pulled at server time 12345.678 ms" rather than "during tick 740". The client
  sends each input `InputLeadMs()` ahead (half the 95th-percentile round trip + 1 ms) so it arrives before its tick.
- **The server orders by timestamp, not arrival.** Within a tick, events are sorted by (time, player id); a burst's
  rounds are spawned at their exact fire times (25 r/s = one every 40 ms, inside or across ticks) and flown from that
  moment (the first partial step is integrated exactly). Ties are rare and resolved deterministically.
- **Trust, but clamp**: a timestamp may be at most ~(one-way latency + margin) in the past and never in the future;
  anything else is clamped to arrival time. This stops a client claiming it fired earlier than it could have.
- **Who hit first** (two players shooting each other): the hit whose bullet was fired earlier (by timestamp) wins;
  a player killed at server time T cannot fire after T even if the packet arrives later.

## 3. Replication: send causes, not bullets

- A client never receives 2,500 bullet states per second. It receives **fire events**: (shooter, weapon, start time,
  muzzle pose, rate, spread seed) when the trigger goes down and (stop time) when it comes up - one event per burst,
  ~30 bytes. Every client flies the tracers itself with the same ballistics code, the same atmosphere (pressure /
  temperature / humidity / wind field: a few bytes per cell, updated every few seconds) and the same seed. Visual
  tracers do not need to match bit-for-bit; the server's flight is the truth.
- The server sends **outcomes**: impacts and hits (where, what, damage), interest-filtered to who can see or hear
  them. A worst case of 2,500 impacts/s across the map is ~10-50 per second for a given player after interest
  filtering: a few kB/s.
- Players' bodies: the IK-target snapshots of report D (distance tiers 10/5/1 Hz, ~124 B) over our transport.

## 4. Low latency and efficiency on the wire (what we already have)

- Per-packet AEAD with the vectorised ChaCha20 path, batched sends (UDP GSO on Linux), allocation-free hot path.
- Lanes: inputs / fire events on a top-priority lane that may exceed the congestion window by a few packets, so they
  never wait behind bulk (map downloads, voice).
- Congestion control that keeps router queues short (ping p95 18 ms under a full-rate transfer on 20 Mbit/s, was
  149 ms) and ignores random radio loss.
- Interest management everywhere (each player sees ~45 others; the emulator shows a server handles 512 players'
  avatar traffic at 99% delivery).
- Still to do for this kind of game: server tick scheduler that waits on the socket (idle cores sleep), input jitter
  buffer per player, per-lane bandwidth budgets, delta-compressed entity snapshots (Serialize.hpp has the bit tools).

## 5. Bigger than one machine (MMO scale)

- **Partition space**: the world is split into cells, each simulated by one process (a core or a machine). Players
  are owned by the cell they stand in; near a border, neighbouring cells exchange a "ghost" band so bullets and
  players crossing it are seen on both sides, and ownership hands over with hysteresis.
- **Bullets crossing cells** are handed over with their state (or, simpler, flown by the cell where they were fired,
  with world and hitbox queries forwarded across the border band).
- **Shared clock across servers**: the same ClockSync between cell servers (they are on one LAN: tens of
  microseconds), so timestamps compare across cells.
- **Interest management across cells**: a client's gateway (or its home cell) merges what the cells in its view range
  publish.
- One 100-player battle does not need this; a persistent world with thousands does.

## 6. Plan

1. ClockSync (done, tested).
2. Projectile system: SoA ballistics + atmosphere field, swept-segment queries (BVH / heightfield) on the job
   system, hitbox history + lag-compensated tests, fire events and impact replication. Benchmark at 7,500 bullets.
3. Server tick loop: timestamped input buffer per player, deterministic in-tick ordering, socket wait instead of a
   sleep loop.
4. Emulator scenario: 100 players firing bursts over the global profile (fire-event bandwidth, hit-confirmation
   latency, fairness of first-hit decisions under different latencies).
