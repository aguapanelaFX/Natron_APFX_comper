.. _solvfx-keying:

Keying
======

.. shots::
   green.jpg | The plate
   key_alpha.jpg | Matte from ScreenKey
   despill.jpg | Colours from Despill
   comp.jpg | Both over a background

.. nodes:: The matte and the colour are made separately and come together at the end.

   plate: Read image 1,0 "green screen"
   key: ScreenKey keyer 0,1
   desp: Despill keyer 1.4,1
   copy: Copy channel 1,2 "alpha from ScreenKey"
   pre: Premult merge 1,3
   merge: Merge merge 1,4
   bg: Read image 2.6,3 "background"
   plate > key
   plate > desp
   key > copy.A
   desp > copy.B
   pre > merge.A
   copy > pre
   bg > merge.B

Which keyer
-----------

=================== ==========================================================================
Node                Use it for
=================== ==========================================================================
**ScreenKey**       green and blue screens, also from phones, compressed video and generated
                    clips. It measures the screen itself
**DifScreenKey**    hair, smoke and glass on a good screen: works with a clean picture of the
                    screen made by DifScreenColour
**Keyer**           a matte from brightness, a channel or a colour difference: skies, screens,
                    fire, helper mattes
**Cryptomatte**     renders that come with it: click the objects you want
=================== ==========================================================================

ScreenKey
---------

Press *analyse* on a typical frame. It measures the colour, noise and compression of the screen and sets a start. Then:

- *screen gain* up: more of the screen goes, edges get thinner.
- *clip black* and *clip white*: clean the grey rest of the screen and the holes in the subject. Small steps.
- *core matte*: a hard matte inside, so the edge matte can stay soft.
- *plate*, *inside*, *outside* are inputs for a clean screen, for what is always solid and for what is always gone.
- *output: status* shows what is solid, clear and in between.

Despill
-------

- **Despill** takes out the colour of the screen and keeps the brightness. *replace with: bg input* puts the blurred
  colours of the new background where the spill was. This is what makes edges sit.
- **DespillPro** has the classic formulas (average, red limit and others) with fine tuning.
- **DespillToColour** turns the spill into a colour of your choice.

Edges
-----

- **EdgeExtend** pushes clean colours from inside the subject out under the soft edge: the cure for dark or green rims.
- **GradeEdge** changes only the inner edge.

DifScreenColour and DifScreenKey
--------------------------------

**DifScreenColour** makes the clean screen. Raise *size* until nothing of the subject is left, *patch black* fills what
is still empty. Connect it to the *c* input of **DifScreenKey**, the plate to the plate input and the background to the
background input, then balance the weights while you look at the edges.

Keyer
-----

.. drawing:: key-range

   Drag A, B, C and D in the graph. Between A and B, and between C and D, the matte is soft.

Go through it step by step: :doc:`tut-greenscreen`.
