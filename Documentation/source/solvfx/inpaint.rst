Inpaint
=======

.. compare:: wall.jpg inpaint.jpg
   :labels: plate, Inpaint

   Sign, shadow and cable removed with *fill: texture*.

**Inpaint** (Filter menu) fills what is under a matte. Connect a Roto to *matte*, or use the alpha of the source.

Which setting
-------------

========================= ==================================================================
Setting                   For
========================= ==================================================================
*fill: smooth*            markers, wires, skin, sky. Fast
*fill: texture*           brick, grass, stone, cloth
*follow one frame*        moving shots: one good frame is filled and stays on the surface
*use other frames*        something moves in front: takes the real background from frames
                          where it can be seen
*surface in perspective*  walls and floors seen at an angle: put the four corners on them
========================= ==================================================================

.. shots::
   wall_matte.jpg | The matte. It has to cover soft edges, blur and shadow: *grow matte* helps
   inpaint_smooth.jpg | *smooth* is wrong for a hole this big in a pattern
   inpaint.jpg | *texture* puts bricks back

Good to know
------------

- **It flickers** with *texture* on a moving shot. That is normal: turn on *follow one frame*.
- **Wrong things are copied.** Paint white where the texture may come from and connect it to *copy from*, or lower
  *search area*.
- **It looks too clean.** *grain* gives it the grain of the plate, *detail* takes fine structure from next to the hole.
- **It cannot invent** things that exist only once, such as a face or a logo. Paint them on one frame and use
  :doc:`VectorWarp <motion>` or :doc:`alltracker`.
- *output: real or made* shows what comes from other frames and what was filled.

Step by step: :doc:`tut-cleanup`.
