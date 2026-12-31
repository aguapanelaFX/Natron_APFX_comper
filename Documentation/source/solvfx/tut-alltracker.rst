A texture on cloth or skin
==========================

.. drawing:: grid

   Green goes with the surface, red is not sure.

A print on a T-shirt, a tattoo, make-up: things on a surface that bends. For flat things take :doc:`tut-screen`, for a very short
shot **VectorWarp** may be enough. You need the AI pack once, see :doc:`alltracker`.

.. nodes:: Texture on the left, plate in the middle

   plate: Read image 1.5,0 "plate"
   area: Roto draw 3.4,0 "the shirt, one frame"
   track: APFX_AllTracker transform 2.6,1.3
   tex: Read image 0,0 "print with alpha"
   place: Transform transform 0,1.2
   warp: AllTracker_Warp transform 0,2.6
   light: Merge merge 0,3.6 "multiply with the folds"
   m: Merge merge 1.5,4.6
   front: Roto draw 3,4.6 "arms, hair"
   plate > track
   area > track.area
   tex > place
   place > warp
   track > warp.track
   warp > light
   light > m.A
   plate > m.B
   front > m.mask

.. steps::

   1. Find the frame where the cloth is seen flat, large and sharp. In **APFX_AllTracker** press *set*.
   2. Draw a **Roto** around the shirt on this frame and connect it to *area*. A bit larger than the print is best.
   3. An arm goes over it? A second Roto, over time, into *ignore*.
   4. *surface: bends*, then *track*. This takes a while. You can watch the status in the panel.
   5. Set *show* to *grid* and play. Where it slips use *put right by hand*, then *refine only*.
   6. Put the print in its place with a **Transform**, on the reference frame. Then **APFX_AllTracker_Warp**, *mode: stick*.
   7. **Merge** it over the plate.

Make it part of the cloth
-------------------------

- **Folds and light.** Take the plate, make it grey, divide it by its own soft blur and multiply the print with it.
- **Not white, not black.** A print never is. Grade it to the colours of the shirt.
- **Edges.** Hair and arms go in front with a real matte. *hide when not sure* only helps with short moments.
- **Sharpness and grain** like the plate next to it.

Clean something instead
-----------------------

*mode: hold still* in one Warp gives you a surface that does not move. Paint on it once, then a second Warp with *stick* puts it
back on the shot.
