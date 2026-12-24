# NMEA 0183

What a GPS receiver sends, and what the `gps` module reads of it. `modules/gps/include/sihd/gps/nmea.hpp` decodes one sentence, `NmeaTracker` groups the sentences into a `Fix`.

## Sentence

```
$GPGSV,1,1,00*79\r\n
```

| Part | Meaning |
|---|---|
| `$` | start |
| `GP` | talker, who speaks |
| `GSV` | sentence type |
| `,1,1,00` | fields, comma separated; an empty field means unknown |
| `*79` | checksum: XOR of every byte between `$` and `*`, two hex digits. Optional for the decoder, refused when wrong |
| `\r\n` | end of line, optional for the decoder |

Talkers: `GP` GPS, `GL` GLONASS, `GA` Galileo, `GB` BeiDou, `GQ` QZSS, `GN` several constellations together.

An address starting with `P` is proprietary (`$PGRMC`, `$PUBX`): the talker is `P`, the type is the rest, and it is never taken for a standard sentence.

## Decoded sentences

Field counts are minimums: newer versions of the standard append fields.

| Type | Fields |
|---|---|
| GGA | time, latitude, `N`/`S`, longitude, `E`/`W`, quality, satellites used, HDOP, altitude above mean sea level, `M`, geoid separation, `M`, DGPS age, DGPS station |
| RMC | time, status `A` valid / `V` warning, latitude, `N`/`S`, longitude, `E`/`W`, speed in knots, course from true north, date, magnetic variation, `E`/`W`; then mode (NMEA 2.3) and navigational status (4.1) |
| GSA | `M`/`A` selection, fix `1` none / `2` 2D / `3` 3D, 12 satellite ids, PDOP, HDOP, VDOP; then system id (4.11) |
| GSV | number of messages, message number, satellites in view, up to 4 times (id, elevation, azimuth, SNR); then signal id (4.11) |

- Time: `hhmmss.ss`, UTC. Second 60 is a leap second.
- Date: `ddmmyy`. Years 80 to 99 are 19xx, the others 20xx.
- Latitude `ddmm.mmmm`, longitude `dddmm.mmmm`: degrees then decimal minutes, both with their leading zeros. `4807.038,N` is 48 + 7.038 / 60 degrees.
- Speed: one knot is 1852 m per hour.

## Epochs

A receiver sends a burst of sentences per measurement, in an order of its own. `NmeaTracker` gathers them:

- an epoch closes on a GGA or RMC whose time differs from the pending one, or whose type the pending epoch already holds; that sentence opens the next epoch,
- the fix is therefore published when the next epoch starts, one report period late,
- every value belongs to its epoch, except the satellites in view, kept through an epoch without GSV,
- the UTC date and time need the RMC: a GGA carries no date,
- RMC status `V` or GGA quality 0: mode `none`,
- mode `none`: no position, no altitude, no motion,
- the mode is the best of the GSA sentences; without GSA, a position is 3D with an altitude, else 2D,
- satellites in view are counted by distinct (talker, id): with NMEA 4.11 a satellite is listed once per signal.

GSA and GSV carry no time: they belong to the GGA or RMC before them, and those received before the first one are dropped. A receiver sending GSA or GSV first in its cycle has its DOP, mode and satellites one cycle early.
