.. _developers-guide:

Python
======

.. container:: lead

   Change comps, make tools and panels, and render with scripts.

.. code-block:: python

   # a Read, a Blur and a Write, connected
   read = app.createReader("D:/show/plates/shot010.####.exr")
   blur = app.createNode("net.sf.cimg.CImgBlur")
   blur.connectInput(0, read)
   blur.getParam("size").set(8, 8)
   write = app.createWriter("D:/show/renders/shot010_blur.####.exr")
   write.connectInput(0, blur)
   app.render(write, 1001, 1010)

Open the *Script Editor* (the menu of any pane has it) and write ``app1`` instead of ``app`` there: the first comp that is open.

- In the Script Editor and in scripts, the modules are called ``NatronEngine`` and ``NatronGui``. The names were kept, so scripts and
  PyPlugs written for Natron still work.
- The *script name* of a parameter is at the top of its note under the mouse, in bold. The list on the page of a node (``?`` in its panel) has all
  of them.

.. toctree::
   :maxdepth: 2

   introduction
   gettingstarted
   tutorials
   devel-faq
   APIReference
