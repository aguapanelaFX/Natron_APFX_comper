Take something off a wall
=========================

.. compare:: wall.jpg inpaint.jpg
   :labels: plate, clean

   Sign and cable are gone

.. nodes:: One Roto, one node

   plate: Read image 0,0 "plate"
   roto: Roto draw 1.6,0.6 "sign, shadow, cable"
   fill: Inpaint filter 0,1.2
   plate > fill
   roto > fill.matte

A still, or a camera that stands
--------------------------------

.. steps::

   1. Draw the **Roto** around the sign. Take the shadow with it. For the cable an open line or a thin shape is enough.
   2. Put **Inpaint** under the plate, the Roto into *matte*.
   3. Set *fill* to *texture* and *quality* to *high*.
   4. Joins that do not fit? Change *patch size*: about one and a half bricks is a good size here. *grow matte* helps when a
      rest of the edge is still there.

.. shots::
   wall_matte.jpg | The matte, a little larger than the thing
   inpaint_smooth.jpg | *smooth*: good for the cable, wrong for the sign
   inpaint.jpg | *texture*: both gone

A camera that moves
-------------------

.. steps::

   1. Track the wall and let the Roto go with it: with **SolvRoto** the shape follows by itself, see :ref:`solvfx-planar`.
   2. In Inpaint turn on *follow one frame*. Go to a frame where the fill looks good and press *set to current frame*.
   3. Play. The fill stays on the wall. Light and grain of every frame are matched.

Somebody walks through the picture
----------------------------------

Turn on *use other frames*: what is hidden now can be seen on another frame, and that is taken. *frames each side* says how far
to look. Use it when things move, not for a sign that hangs on the wall.
