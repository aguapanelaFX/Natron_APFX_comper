Put a picture on a screen
=========================

.. drawing:: surface

   Follow the plane, then pin a picture to it.

For everything flat: phones, monitors, posters, car doors.

.. nodes:: The track sits in SolvRoto. The corner pin comes from its export.

   plate: Read image 1.5,0 "plate"
   roto: SolvRoto draw 1.5,1
   img: Read image 0,1 "new picture"
   pin: CornerPin2D transform 0,2 "made by export"
   merge: Merge merge 1.5,3.2
   matte: Roto draw 2.9,3.2 "fingers in front"
   plate > roto
   img > pin
   pin > merge.A
   roto > merge.B
   matte > merge.mask

.. steps::

   1. Connect a **SolvRoto** to the plate. Go to a frame where the screen is large and sharp.
   2. Draw a shape around it. Take the frame of the monitor too: a black screen has nothing to follow, its edges have.
   3. A hand passes in front? Draw it in a layer with ``exclude`` in the name.
   4. On the *Track* page set *motion* to *perspective* and press *set to current frame*. Track forward, go back, track
      backward.
   5. Turn on *surface* and drag its four corners to the corners of the screen. Play. If a corner slides, turn on *adjust track*
      and put it right on that frame.
   6. *Export*: *CornerPin2D (use transform ref frame)*, press *create*.
   7. Connect the new picture to the CornerPin. In its *From* part press *Set to input rod*: now the corners of the picture go
      to the corners of the screen.
   8. **Merge** it over the plate.

Make it real
------------

- Screens glow: *screen* or *plus* over the black of the plate keeps reflections on the glass.
- The black of a screen is never black. Lift it to the plate with **Grade**.
- Turn on the motion blur of the CornerPin for fast moves.
- Blur the edge a little. No edge in the plate is perfectly sharp.
- The hand goes back over it: a Roto as mask.
