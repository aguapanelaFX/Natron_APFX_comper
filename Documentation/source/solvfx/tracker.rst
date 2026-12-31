Point tracker
=============

**Tracker** (Transform menu) follows points in the picture. Use it to stabilise a shot or to make something follow it.

============================= ==========================================================
What you follow               Use
============================= ==========================================================
one to four points            **Tracker**
something flat                **SolvRoto**. :ref:`solvfx-planar`
something that bends          **APFX_AllTracker**. :doc:`alltracker`
the camera                    **CameraTracker**. :doc:`camera-tracker`
============================= ==========================================================

Track
-----

.. steps::

   1. :kbd:`Ctrl+Alt` + click on a corner or spot with contrast. Straight edges do not work: the point slides along them.
   2. The inner box is the pattern, the outer box is where it looks on the next frame. Make the outer one larger for fast moves.
   3. :kbd:`V` tracks forward, :kbd:`Z` backward, :kbd:`Esc` stops.
   4. Look at the zoom window while it goes. When it jumps, stop, go to the last good frame, put the point right and go on.

- **The thing turns or gets larger?** Set the *motion model* of the track to rotation and scale.
- **It goes out of the picture?** Turn off *Enabled* on that frame. Others take over.
- *Show Error* draws the path green to red.

Use it
------

.. steps::

   1. On the *Transform* page set the *Reference Frame*: there nothing moves.
   2. *Motion Type*: *stabilize* holds the shot still, *match-move* lets something follow it.
   3. *Transform Type*: *transform* needs one point to move and two to turn and scale. *corner pin* needs four or more. More points make it
      steadier.
   4. *Export* makes a Transform or CornerPin. With *Link* on it follows changes in the Tracker, off gives keys.

*Smooth* takes out shake only. This is the way to calm a hand-held shot: *Motion Type: remove jitter*.

Stabilise, work, put it back
----------------------------

.. nodes:: Paint on a shot that stands still, then give the movement back

   plate: Read image 0,0
   st: Tracker transform 0,1 "stabilize"
   paint: RotoPaint draw 0,2
   mm: Tracker transform 0,3 "clone, match-move"
   m: Merge merge 1.6,4 "only the painted part"
   plate > st
   st > paint
   paint > mm
   mm > m.A
   plate > m.B

Merge only the painted part back. The rest of the plate then keeps its sharpness.
