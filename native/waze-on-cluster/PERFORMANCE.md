# The upload ceiling, measured on the car

A record of what the cluster's map actually costs per frame and what that
bounds the frame rate to, measured on a G08 (iDrive 7, ID7 profile, panel
`1920x720`, map `1632x608`, `always_packed` 1) while navigating, so that the
next change to the packing or the budget starts from numbers rather than from
a guess. The reasoning that produced the defaults lives in
`waze-on-cluster.conf`; this is the evidence underneath it.

## What was measured

| | |
|---|---|
| pictures the phone sends | 2155 a minute decoded (**36 a second**) |
| of those, genuinely different | 1275 a minute (**21 a second**) |
| writes that reached the cluster | **8.7 a second** (170 in 20 s) |
| bytes per write | **370 KB** |
| upload | **3.2 MB/s** of the 5.2 MB/s ceiling (62 %) |
| frames dropped instead of written | `superseded` 3/s, `budget holds` 1.3/s |
| CPU, 6 s delta | waze-on-cluster **0.67 core**, cluster-render **0.58 core** |
| CPU, whole unit | **94 % busy**, 5.6 % idle |

How it was read: `status.txt` under `/run/cluster-render/`, the line pair whose
header is `... video of waze-on-cluster on panel, content z 0` (the map layer;
its number changes at every restart, the text does not). Two samples 20 s
apart give the rates, because the counters are rewritten **once a second** --
see "Pitfalls". Per-process CPU comes from `/proc/<pid>/stat` fields 14+15
over the same interval, not from `top`.

## The arithmetic that explains it

The packed format carries a 4x4 block as **8 bytes**, so one full repaint of
the map layer is

    1632x608 / 16 blocks x 8 B = 496,128 B     (484 KiB)

and against the 5200 KB/s ceiling that is

    5200 / 484 = 10.7 full-panel writes a second

which is the ceiling on a map where every block changes -- city driving at
speed. A gentler pan changes part of the picture, so 370 KB a write and 8.7
writes a second is what the same car did, i.e. the budget was ~62 % used and
something else took the rest (below). The same arithmetic for the stock
1088-wide slot is `1088x480 / 16 x 8 = 261,120 B`, about 255 KiB, and 20
writes a second -- cluster-render's own README has carried that figure since
before this measurement.

Exact writes for comparison: 1632x720 I420 is 1721 KiB, so an exact budget
carries 3.2 frames a second, which is why `dirty_threshold` was ever taken up
to 18.

## What that leaves

Three costs, none of them free, in the order they are worth considering:

1. **Find the missing 2-3 frames a second.** At 8.7 writes of 370 KB the
   upload is 3.2 MB/s, so the budget allows 11; `superseded` (3/s) and
   `budget holds` (1.3/s) are taking it, not the ceiling. Cheapest win, no
   picture change, not yet diagnosed.
2. **Give up the full panel.** The stock slot is 47 % of the pixels (261 KB a
   write, ~21 a second) but is not the product: `fullview_mode = stock` puts
   the map back in the 1088x480 box under the gauges.
3. **Pack coarser than 4x4.** 8x8 blocks would carry 124 KB for the same
   repaint, i.e. 0.125 B a pixel instead of 0.5, and put the ceiling at ~40 a
   second. It is a protocol and both-sides change (cluster-render's
   `VideoOptions` and the planner here), and it makes the picture visibly
   blockier on gradients; the map is largely flat colour, which is why it is
   worth measuring rather than dismissing. A hybrid -- coarse where the
   picture is still, 4x4 where it moves -- is the version that would ship.

The 94 % busy unit is the other half of the story: our two processes use 1.25
of the cores, and the rest goes to the KOMBI's own renderer, the SOME/IP
stack and the AVB handler. On a saturated unit, dropping a frame can also be
the scheduler's doing rather than the budget's, which is why (1) is worth
doing before (3).

## Pitfalls, so the next measurement is not wasted

- **`status.txt` is rewritten once a second.** A half-second sampler reads the
  same numbers twice and looks like a write cadence of one batch a second; it
  is the counter's refresh, not the writes'. Compare totals at least a few
  seconds apart.
- **Frames per minute come from the service log**, `waze: N frames decoded in
  the last minute ... M changed`, and are the only per-second rate the tool
  reports for what the phone actually sent.
- **Restarting `waze-on-cluster` leaves the map hidden.** It starts
  `state: idle`, receives packets, does not decode ("receiving, not decoding"),
  and does not come out of that by itself: the phone's CarPlay session has to
  be re-plugged. Budget a re-plug for every restart-based experiment.
- **The `cluster` key in `map.state.conf` has come back as 0** after a restart
  at least once, which sends the map to the HUD at 452x168. Check it after any
  restart.
- **The control socket can answer `EPIPE`/`ECONNRESET`** at high load even
  though it is listening (`/proc/net/unix` shows the entry), so a hot mode
  switch cannot be relied on; the fallback is a restart plus a re-plug.
- **`nc -U` and `base64` do not exist** on this unit's BusyBox; there is
  `node`. Moving a script onto the car: `ssh root@car 'cat > /tmp/x.sh' < x.sh`.
