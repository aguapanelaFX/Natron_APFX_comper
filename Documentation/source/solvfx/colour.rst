Colour correction
=================

.. nodes:: Correct the element first, then the comp

   el: Read image 0,0 "element"
   gr: Grade color 0,1 "match to the plate"
   m: Merge merge 0,2.2
   bg: Read image 1.6,1.2 "plate"
   lk: Look color 0,3.2 "look of the shot"
   el > gr
   gr > m.A
   bg > m.B
   m > lk

Which node
----------

================== ===========================================================================
Node               For
================== ===========================================================================
**Grade**          matching. Black point, white point, gain, gamma, offset
**ColorCorrect**   shadows, midtones and highlights apart from each other
**HueCorrect**     one colour only: the green of leaves, skin, a jacket
**ColorLookup**    free curves
**Saturation**     more or less colour
**HSVTool**        turns one colour into another
**ColorMatrix**    mixes channels
**Look**           a whole grade in one node. :doc:`look`
**OCIO nodes**     from one colour space to another, camera looks and LUT files
================== ===========================================================================

Match an element to a plate
---------------------------

.. steps::

   1. Put a **Grade** under the element. *(un)premult by* alpha when it has soft edges.
   2. Take *blackpoint* from the darkest place of the element, and set *black* to the darkest place of the plate near by.
   3. The same for white: *whitepoint* from the element, *white* from the plate.
   4. Look at one channel after another (:kbd:`R`, :kbd:`G`, :kbd:`B`). In grey it is easy to see if red is too bright. Correct it with
      *gain* for bright and *gamma* for middle parts.
   5. Move the exposure of the viewer up and down. The element must not come out on any of them.

Colour spaces
-------------

Files are made linear in the Read and changed back in the Write. The list of spaces comes from an OCIO config. Choose the one of the show in
*Preferences > Color Management*, or with the ``OCIO`` variable of the computer.

- Never put a view transform (sRGB, film look) into the comp to make it look right. It belongs in the viewer.
- A LUT from a client: put it into an OCIO file transform at the end, and turn it off for the render unless they want it in.
- Pictures for data (depth, normals, position, STMaps) are *raw*: no conversion.
