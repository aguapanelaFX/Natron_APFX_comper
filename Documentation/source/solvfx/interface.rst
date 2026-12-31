.. _solvfx-interface:

The window
==========

.. drawing:: interface

   1 toolbar with all nodes, 2 viewer, 3 player and timeline, 4 Node Graph, 5 properties

Hotkeys follow the mouse: the window under the cursor gets the key. :kbd:`Space` makes that window full size and back.

Node Graph
----------

.. nodes:: Colours show the kind of node. Masks go in from the side.

   a: Read image 0,0
   b: ColorCorrect color 0,1
   c: Blur filter 0,2
   d: Merge merge 0,3
   e: Transform transform 1,1
   f: Read image 1,0
   g: Roto draw -1.2,2
   h: Keyer keyer 1,2
   i: Write write 0,4
   a > b
   b > c
   c > d.B
   f > e
   e > h
   h > d.A
   g > c.mask
   d > i

- **Drag a node onto a pipe** to put it in. A Dot, or a Merge with only A connected, goes in on its B side. Hold
  :kbd:`Ctrl` to move without joining.
- **Merge** puts A over B. Keep B as the main line of the comp: a disabled Merge then lets B through.
- **Connect fast**: select two nodes or more and press :kbd:`Y`. The first one selected gets the others: B first, then A.
- **Stamps** (:kbd:`F10`): make an Anchor under a node, then Stamps from the Anchor. A Stamp brings the picture to any
  place without a long pipe. Right-click a Stamp to go to its Anchor.
- A selected node has a yellow outline, a disabled one a dark cross, one with a problem a red outline and ``ERROR``.
- *Render > Show Node Timings* (:kbd:`Shift+F2`) writes on every node how long it took.

Properties
----------

- Double-click a node, or select it and press :kbd:`Return`, to open its panel.
- Type ``=`` in a field to write an expression.
- :kbd:`Alt` + click a field to set a key at the current frame.
- The small curve button next to a value opens the animation menu: keys, curve editor, expressions, links, import and
  export of values.
- Most nodes end with the same block: *mask*, *(un)premult by*, *mix*.

================= =========================
Field colour      Meaning
================= =========================
brown             animated
orange            a key on this frame
teal              an expression
purple            linked to another value
================= =========================

Curve Editor and Dope Sheet
---------------------------

Animated values show up in both. Change the shape of the selected keys with one key: :kbd:`Z` smooth, :kbd:`L` linear,
:kbd:`K` constant, :kbd:`H` flat, :kbd:`C` cubic, :kbd:`X` break.
