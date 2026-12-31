.. _solvfx-roto:

Roto and planar tracking
========================

Draw
----

.. steps::

   1. :kbd:`O` makes a Roto. Its shapes work as soon as its panel is open.
   2. :kbd:`V`, then click around the object. Drag while you click for a curve. :kbd:`Return` closes the shape.
   3. Go to another frame and move points: every change is a key.

- **Use few points.** Put them where the outline turns, and animate moving parts (arm, hand, head) as their own shapes.
- Start with the first, the last and the middle frame, then go halfway between them again and again.
- :kbd:`Z` makes points smooth, :kbd:`Shift+Z` sharp. :kbd:`T` shows a box to move, turn and scale the selection.

Soft edges
----------

Every point has its own feather point. Drag it, or :kbd:`Ctrl` + drag the point itself to pull it out. :kbd:`E` pushes
the feather of everything selected out by one step; hold :kbd:`E` and drag to set it. :kbd:`Shift+E` puts it back.

.. _solvfx-planar:

Planar tracking: SolvRoto
-------------------------

**SolvRoto** (Draw menu) is a Roto that can also track. The shapes say where to look; the blue surface shows how the
plane moves.

.. drawing:: surface

   The shape (yellow) can be anywhere on the plane. The surface (blue) shows where a picture would land.

- The *Track* page has the buttons, and so does the bar of the viewer. *motion* says what the surface may do: from
  translation only up to perspective.
- **Something passes in front?** Draw it too, in a layer with ``exclude`` in its name. It is left out.
- **The track slides?** Turn on *adjust track* and drag a corner of the surface on the frames that are off. The
  corrections are blended between those frames.
- **Export** makes a CornerPin2D or a Transform (linked to the track, or baked as keys), a Tracker with the four corners,
  or a Roto with the movement in its shapes.

Try it: :doc:`tut-screen`. For things that bend, use :doc:`alltracker`.
