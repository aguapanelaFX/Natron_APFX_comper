Your first comp
===============

.. compare:: town.jpg glow.jpg
   :labels: plate, with glow

   The end of this tutorial, before the title goes on

You learn to read, grade, glow, merge with a mask and render. Any picture sequence will do; one with lights at night is
nice.

.. nodes:: What you will build

   plate: Read image 0,0
   grade: Grade color 0,1
   glow: ExpoGlow filter 0,2
   roto: Roto draw 1.5,2
   merge: Merge merge 0,3
   el: Read image -2,2 "title or logo"
   write: Write write 0,4
   plate > grade
   grade > glow
   glow > merge.B
   el > merge.A
   roto > merge.mask
   merge > write

.. steps::

   1. **Read.** :kbd:`R`, choose the first frame of the sequence. :kbd:`1` shows it. Right-click the Read and choose *Set Comp
      range from this Read*. Set the size in Comp Settings (:kbd:`S`).
   2. **Grade.** With the Read selected press :kbd:`G`. Raise *blackpoint* until the darkest place is nearly black, then set
      *gain*. :kbd:`D` turns the node off and on: compare often.
   3. **Glow.** :kbd:`Tab`, type *expo*, :kbd:`Return`. Start with *intensity* 0.5 and a small *size*.
   4. **Merge.** Read the element with :kbd:`R`. Select first the ExpoGlow, then the element, and press :kbd:`M`. If they are
      the wrong way round press :kbd:`Shift+X`. The element (A) lies over the plate (B).
   5. **Mask.** :kbd:`O` makes a Roto. Draw a shape with :kbd:`V`, then connect the arrow on the side of the Merge to the Roto.
      Pull its feather with :kbd:`E`. The element shows only inside the shape.
   6. **Write.** Select the Merge, press :kbd:`W`. File: ``$OUT/first/first_comp_v001.####.exr``. Press *Render*.
   7. **Check.** Read the file you rendered and look at it. It has to look exactly like the comp.
   8. **Save** with :kbd:`Ctrl+S`, and :kbd:`Alt+Shift+S` before you try something big.

.. tip::

   Dark edges around the element? Its colours are not multiplied by its alpha. Put a *Premult* under it.

Next: :doc:`tut-greenscreen`.
