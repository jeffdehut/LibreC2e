# Changes

## 24 December 2026

### Creatures 1

Fixes for bugs in the original game, adapted from LibreCreatures v1.3 (its rows 88 to 111;
see `third_party/librecreatures/NOTICE.md`). They're in the shared engine code, so they
work the same on macOS, Windows and Linux.

- Reaching: a norn gives up on an object more than one reach above its stretched body,
  instead of taking anything overhead as touched.
- The shower gives Hotness Decrease, as the game's other cooling remedy does, instead of
  Hotness Increase.
- The Lay Egg script sets the egg's timer before placing it, so the egg can't be left
  unable to grow or hatch. An egg already stuck that way gets its timer when the world
  loads.
- The spinning top's pick-up script clears its active state, so norns can play with it
  again. Its pictures are redrawn with even pixels, in memory, when `stop.spr` is the
  shipped file.
- A dropped lemon lands on a plane in front of the plants and scenery, instead of behind
  them, out of sight. A lemon that grows back on the tree draws as before.
- The angry face's black box (the stock `A020.spr`) is cleared. A creature saved with the
  box is rebuilt when the world loads.
- `mcrt` and `slim` make the hand let go of what they move, instead of freezing the hand.
- `sys: cmra` and `sys: camt` turn Track Norn off, as in the original.
- Removing a COB also removes copies that the original Object Injector filed under a
  misread classifier, now worked out as the game does it.

## 23 December 2026

### Creatures 2

- LibreC2e now plays Creatures 2 from your own copy. It covers:
  - the world, with rooms, floor profiles, doors, lifts, vehicles, water and weather;
  - creatures with their genomes, chemistry, organs, brains, instincts, dreams and
    language;
  - plants, critters and their populations;
  - eggs and the Hatchery, agents and the Injector, and creature import and export;
  - history and the graveyard;
  - saving in the original's world format.
- The classic layout shows the original's interface: menus, the toolbar, the status bar
  pictures, and the kits' pages, including the Science Kit's physical and biochemistry
  pages and the Hatchery's egg nest. The modern layout works as it does for Creatures 1.
- Each world has its own rules: Original, Repaired or Improved, or a custom choice of
  individual fixes. The rules are saved beside the world.
- Fixes for problems players met:
  - a hatched Norn could be released inside a floor;
  - something already stuck inside a floor is set back on top of it;
  - creating a new world failed;
  - choosing Open, or another world, now switches worlds properly.

### Both games

- One program plays both games, and the folder chooser accepts either game's folder. To
  switch, use File > Choose Another Game or start with `--choose-game`.

### Maintenance

- Creatures 2's script corrections and interface wording hold no text of the original:
  passages are found by fingerprint in your copy, as for Creatures 1.
- A new test runs every Creatures 2 script correction on the shipped world and agent
  files, when `OPENC2_GAME_DATA` names a Creatures 2 folder.

Creatures 2 support is new. Some details still differ from the original, mainly rarely
used script commands and a few timing and sense details.

## 27 October 2026

### Creatures and breeding

- Hungry Norns periodically bring usable nearby food to mind, helping them eat
  rather than remain distracted by other creatures.
- The optional wolfling food assistance targets hungry Norns without food in sight,
  serving the hungriest first while retaining the food-per-Norn cap.
- Both layouts lift population gates on conception, egg hatching and incubator use.
- Genes needed for reproduction, pregnancy and laying, including reproductive hormone
  half-lives, pass on intact. Other genes continue to mutate normally. This is an
  intentional playability policy, rather than a claim of original genetic behavior.

### Interface and wolfling runs

- Creature medallions display health colour, pregnancy progress and an egg badge;
  tooltips include an approximate time to laying.
- Grendels receive their own names during wolfling runs.
- Runs end and pause when all creatures have died, no eggs remain and no population
  floor can supply a replacement. Active recordings stop with the run.

### Maintenance

- Updated attribution for the integrated LibreCreatures work.
- Made the synthetic lift decision regression independent of random speech and
  installed game artwork.

This update retains the GPLv3 licensing and existing build/packaging instructions.
No game data, personal worlds, internal research or local-only ports are included.
Unattended survival varies with the world and population; complete original-game
compatibility has not been established.
