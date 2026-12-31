RotoPaint
=========

:kbd:`P`. All shapes of :doc:`roto`, and brushes.

=================== ======================= ===========================================
Brush               Key                     Does
=================== ======================= ===========================================
Solid paint         :kbd:`N`                colour
Pencil, Eraser      :kbd:`N` again          hard line, takes paint away
Clone               :kbd:`C`                copies from another place
Reveal              :kbd:`C` again          shows another input or frame
Blur, Smear         :kbd:`X`                softens, pulls
Dodge, Burn         :kbd:`B`                brighter, darker
=================== ======================= ===========================================

Pressing the key again takes the next tool of the group. A long click on the button shows all of them.

Clone something away
--------------------

.. steps::

   1. Choose *Clone Tool*. :kbd:`Ctrl` + drag moves the place it copies from.
   2. *Life Time*: *Single* for one frame, *All* for a shot that stands still.
   3. *Time Offset* takes the picture from another frame: good for dust and for things that move away.
   4. Paint in short strokes. Every stroke is in the list and can be changed or deleted later.

- The bar over the viewer has size, hardness and opacity. :kbd:`Shift` + drag changes the size, :kbd:`Ctrl+Shift` + drag the opacity.
- With a pen, *pressure* can work on size, opacity and hardness.
- **Moving shots:** do not paint frame by frame, it flickers. Paint one frame and let it follow: :doc:`tut-projection`, :doc:`motion`,
  or stabilise first (:doc:`tracker`).
- **Large areas:** :doc:`inpaint` is faster.
