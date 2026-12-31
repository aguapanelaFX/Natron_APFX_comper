.. _solvfx-guide:

Get started
===========

.. container:: lead

   A comp is a chain of nodes. Pictures go in at the top, every node changes one thing, the viewer shows the end.

.. nodes:: The smallest useful comp: a picture, a correction, a file. The viewer can look at any node.

   read: Read image 0,0 "the plate"
   grade: Grade color 0,1
   write: Write write 0,2 "the file"
   view: Viewer viewer 1.6,1
   read > grade
   grade > write
   grade > view

Five minutes
------------

.. steps::

   1. Start SOLVFX. A new comp is UHD 4K, frames 1001 to 1200, 24 fps. Change that with :kbd:`S` (*Comp Settings*).
   2. Press :kbd:`R` in the Node Graph and choose a picture sequence.
   3. Select the Read and press :kbd:`1`. The Viewer shows it.
   4. Press :kbd:`G`. A Grade appears under the Read, already connected. Move *gain* in its panel.
   5. Press :kbd:`Tab`, type the start of a name (for example *glow*) and press :kbd:`Return`: this finds every node.
   6. Press :kbd:`W`, choose a file, then press *Render* in the panel.

Colour
------

.. drawing:: stream

   Files become linear when they are read. Nodes work on linear 32 bit pictures. The viewer changes the look only on screen.

Choose the colour space of the file in the Read and in the Write. When a comp looks right in the viewer but wrong in the
file, it is nearly always one of these two.

Get help inside SOLVFX
----------------------

- Keep the mouse on any parameter or button: a note says what it does.
- The ``?`` in the title of a node panel opens the page of that node.
- *Help > Documentation* opens this manual. It is on your computer, no internet needed.

Next: :doc:`tut-first-comp`.
