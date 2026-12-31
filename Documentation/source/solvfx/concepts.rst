How a picture works
===================

.. container:: lead

   Channels, alpha, premultiplied, format and box. Most problems in a comp come from one of these.

Channels and layers
-------------------

A picture is a stack of channels. Red, green, blue and alpha make the layer *rgba*. A render can bring many more: depth,
normals, motion, light passes.

- See them with :kbd:`PgUp` and :kbd:`PgDn`, or in the layer menu at the top left of the viewer.
- **Shuffle** moves channels from one place to another, also between two pictures.
- **Copy** takes channels of A into B. This is how a matte gets into a plate.
- **Remove** keeps only what you need. Fewer channels, faster comp.

Alpha
-----

Alpha says how much the pixel covers: 1 is solid, 0 is empty, grey is an edge, hair or glass.

.. drawing:: premult

   Premultiplied: the colours are already multiplied by the alpha

- **Merge** (over) wants premultiplied pictures. 3D renders nearly always are.
- **Colour nodes** want the opposite, or edges change colour. Set *(un)premult by* to alpha in the node: it divides, grades
  and multiplies again.
- Bright edges after a Merge: premultiply is missing. Dark edges: it was done twice.

Colours above 1
---------------

SOLVFX works in 32 bit linear light. A lamp can be 50 and black can be below 0. This is why blur, glow and motion blur look
real. Nothing is cut off until the file is written. Look at bright areas with the exposure of the viewer down.

Format and box
--------------

.. drawing:: bbox

   The format is the frame of the shot. The box is the part that has pixels.

- The **format** comes from the file, or from the Comp Settings for things made in SOLVFX.
- The **box** (dotted line in the viewer) can be smaller or larger. Larger is useful: a picture that moves in from outside still
  has its pixels.
- A box that is far too large makes everything slow. **Crop** cuts it. *set bbox to* in the Merge decides which box goes on.
- **Reformat** changes the format. **Transform** does not.
