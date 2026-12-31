Panels, keys and expressions
============================

The panel of a node
-------------------

- The buttons in its title find the node in the graph, undo and redo only this node, set everything back to default, and open its
  help page.
- The small colours change the node in the graph and its handles in the viewer.
- *Show/Hide all parameters without modifications* leaves only what you changed.
- The menu button saves and loads presets, sets or removes keys on everything, and has *Manage user parameters...*
- The *Node* page has the label (it is written on the node), *Preview*, *Disable*, *Hide inputs*, *Force caching* and the *Lifetime
  Range*, outside of which the node does nothing.

Every value
-----------

- Drag a slider, or click into the field and use the :kbd:`Up` and :kbd:`Down` keys. The place of the cursor in the number
  decides which digit changes.
- Right-click for copy, paste, links and reset.

Keys
----

.. steps::

   1. Go to the first frame. :kbd:`Alt` + click the field: a key. The field is orange now.
   2. Go to another frame and change the value. This makes the next key by itself.
   3. Open the Curve Editor from the animation menu next to the value. Drag keys and handles there.

The animation menu also has: *Move keys*, *Generate keys*, *Loop*, *Ping-pong*, *Reverse*, *Negate*, *Smooth*, and *Import* and *Export
ascii* for curves from other programs.

Links
-----

*Copy Link* on one value, *Paste Link* on another: both are the same from now on. To let a whole node follow another one, make a clone
(:kbd:`Alt+K`).

Expressions
-----------

Type ``=`` in a field, or choose *Set expression...* in the animation menu. An expression is one line of Python.

==================================== =============================================================
Expression                           Does
==================================== =============================================================
``frame``                            the current frame
``(frame-1001)/24.0``                seconds since 1001
``Blur1.size.getValue(0)``           value of another node, first dimension
``Transform1.translate.get()[0]``    the same for a value with x and y
``sin(frame*0.2)*10``                goes up and down
``1 if frame > 1050 else 0``         a switch at frame 1050
``curve(frame-5)``                   its own curve, 5 frames later
``random(0,1)``                      another value on every frame
==================================== =============================================================

:kbd:`Shift+E` in the Node Graph draws a line between nodes that use each other. More: :doc:`../devel/paramExpressions`.

Your own parameters
-------------------

*Manage user parameters...* adds sliders, colours, switches and pages to a node. Use one of them in several expressions: one slider then
moves many values. A **NoOp** node is a good place for them.
