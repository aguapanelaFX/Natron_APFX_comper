When something is wrong
=======================

The picture
-----------

================================== ===============================================================
What you see                       What to look at
================================== ===============================================================
black, or old                      :kbd:`U` refreshes. Is the viewer paused (:kbd:`P`) or
                                   limited to a box (:kbd:`Shift+W`)?
only one channel, or grey          press :kbd:`R`, :kbd:`G`, :kbd:`B` or :kbd:`A` again
too dark or too bright             *f/8* and *gamma* of the viewer, then the colour space of the
                                   Read
right in the viewer, wrong         colour space of the Write, or a view transform in the comp
in the file
dark or bright edges               premultiplied or not. :doc:`concepts`
cut off at the frame               the box was cropped too early
soft after moving                  several filtering nodes. Put the Transforms together
a node is red with ``ERROR``       open its panel: the message is at the top. Often a file that
                                   is not there
================================== ===============================================================

*Display > Show Project Errors Log...* has all messages.

It is slow
----------

:kbd:`Shift+F2` shows which node. Then :doc:`speed`.

It hangs or stops
-----------------

.. steps::

   1. Wait a moment: a DeepWrite, a large solve or a first look at a heavy file can take a while.
   2. Start again. SOLVFX offers the last auto-save.
   3. *Cache > Clear All Caches* (:kbd:`Ctrl+Shift+K`).
   4. Find the node: disable (:kbd:`D`) the lower half of the comp, then the half of what is left.
   5. A plug-in from somewhere else? Take it out of its folder and try again.
   6. Render single frames to EXR, not to a movie. Then go on from the frame where it stopped.

Tell us
-------

What helps most: the comp (as small as possible), one frame of the files, the version (*Help > About*), and what you did right before. *Display > Show/Hide
Application Console* sometimes has a line that says why.
