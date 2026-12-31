Green screen, start to end
==========================

.. compare:: green.jpg comp.jpg
   :labels: plate, comp

   Pull the line

.. nodes:: Matte on the left, colour on the right

   plate: Read image 1,0 "plate"
   key: ScreenKey keyer 0,1
   desp: Despill keyer 1.4,1
   copy: Copy channel 1,2
   pre: Premult merge 1,3
   ext: EdgeExtend filter 1,4
   pre2: Premult merge 1,5
   merge: Merge merge 1,6.2
   bg: Read image 2.8,4 "background"
   def: Defocus filter 2.8,5
   plate > key
   plate > desp
   key > copy.A
   desp > copy.B
   copy > pre
   pre > ext
   ext > pre2
   pre2 > merge.A
   bg > def
   def > merge.B

The matte
---------

.. steps::

   1. Put a **ScreenKey** under the plate. Go to a normal frame and press *analyse*.
   2. Press :kbd:`A` in the viewer. White has to be white, the screen black. Look with the exposure up (:kbd:`.`): grey
      dirt shows now.
   3. Dirt in the screen: raise *clip black* a little. Holes in the subject: lower *clip white* a little. When the edges
      get hard you went too far.
   4. Lamps, stands, the end of the screen: a rough Roto into *outside*.

.. shots::
   green.jpg | Plate
   key_alpha.jpg | Matte: hair is grey, not cut off

The colour
----------

.. steps::

   1. Put a **Despill** under the plate, not under the key. The green rim goes and the skin stays.
   2. Set *replace with* to *bg input* and connect the background: the edges take its light.
   3. **Copy** the alpha of ScreenKey (A) into the despilled plate (B), then **Premult**.

.. shots::
   despill.jpg | After Despill: the screen is grey, the skin is still skin
   comp.jpg | In the comp

Put it together
---------------

.. steps::

   1. **Merge** over the background. A little **Defocus** on the background puts it far away.
   2. A dark or light rim? **EdgeExtend** pushes clean colours out under the edge. Set *width* to the size of the rim. Its
      output is unpremultiplied: put a **Premult** under it.
   3. Match: black point and white point of the subject to the background, with a **Grade** before the Premult.
   4. **Grain** at the end, in *match* mode with the plate. See :doc:`look`.

.. tip:: Always look at it moving. An edge that looks good on one frame can still buzz. *stabilise* in ScreenKey calms it.
