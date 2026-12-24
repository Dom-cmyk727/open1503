# `data/effects/`

`building_fire.png` is the loop every burning building shows: 60 frames, 20 a second, in four sizes
(tiles 84, 42, 20 and 10 pixels wide); a fire that grows or dies down is drawn in the sizes between
them. It is our own work, a recording of the fire simulated in
`tools/fire_showcase/`, medium size with a light wind; nothing in it comes from the original game.
The holes it burns out of, the embers, the soot and the light on the house are not in the picture:
`src/app/src/burning_building.cpp` paints them into each building. When several holes burn in one
building, the smoke leaves through one of them; the game takes it off the other flames.

Make it again after changing that fire (from `tools/fire_showcase/`):

    python capture.py game ../../data/effects/building_fire.png

The game loads it from `data/effects/` next to `data/ui/`. If it is missing, the original fire is drawn.
