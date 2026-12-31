Groups, toolsets, templates
===========================

- **Backdrop**: a coloured area behind nodes. Moving its title moves everything on it. Give every part of the comp one: key, 3D, grade.
- **Toolset**: nodes that you use again. Select them, right-click, *Toolsets > Create toolset...* A ``/`` in the name makes a sub-menu:
  ``keying/screen setup``. They are in the same menu and in the :kbd:`Tab` search. *Open toolsets folder* shows the files: copy them
  to another computer to share them.
- **Group**: many nodes in one. Select them and press :kbd:`Ctrl+G`. Its button in the panel opens the inside.
- **PyPlug**: a Group saved as a node of its own, with a place in the menus.

Make your own node
------------------

.. steps::

   1. Make a Group. Inside, every *Input* node is an arrow, *Output* is the end. Rename an Input to change the label of its arrow.
   2. Choose what is seen from outside: right-click a parameter inside and choose *Create alias on group*.
   3. Order them with *Manage user parameters...* in the panel of the Group.
   4. Save it with *Export as PyPlug* on the *Node* page of the Group. Give it a name of its own (``com.yourname.nodename``), a label and a menu.
   5. Put the ``.py`` file into the folder ``.SOLVFX`` of your home folder and start SOLVFX again.

More about it, with scripts: :doc:`../devel/groups`.

A comp as a template
--------------------

Keep comps for what you do every week: a green screen with its nodes and backdrops, a delivery with all Writes. Open it, *Save Comp As...*, change
the Reads. Paths with ``$PRJ`` and ``$SCN`` fit again by themselves. :doc:`project`
