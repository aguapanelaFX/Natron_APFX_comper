Deep pixels
===========

.. drawing:: deep

   A deep pixel keeps everything that lies on its way, with the distance.

A normal pixel has one colour. A deep pixel has a list: at 3 metres a bit of smoke, at 5 metres more, at 9 metres the wall.
So two renders go into each other without holdout mattes, and it stays right when something moves.

.. nodes:: Deep nodes hold together the elements. DeepToImage makes a normal picture for the rest of the comp.

   a: DeepRead deep 0,0 "smoke"
   b: DeepRead deep 1.5,0 "character"
   m: DeepMerge deep 0.75,1
   f: DeepToImage deep 0.75,2
   g: Grade color 0.75,3 "2D goes on from here"
   a > m.A
   b > m.B
   m > f
   f > g

=================== =======================================================================
Node                Does
=================== =======================================================================
**DeepRead**        reads deep EXR
**DeepWrite**       writes deep EXR
**DeepMerge**       *combine*, or *holdout*: B is cut by A
**DeepToImage**     flat picture and depth
**DeepFromImage**   gives a flat picture a depth. With *thickness* it becomes a volume
**DeepRecolor**     puts a graded flat picture back on the deep samples
**DeepGrade**       colour, everywhere or only in a DeepMatte
**DeepMatte**       matte from a ball or cube in 3D, a depth range or object ids
**DeepFog**         haze between two depths
**DeepDefocus**     depth of field that sees behind edges
**DeepTransform**   moves; **DeepReformat** and **DeepCrop** change size and range
**DeepSimplify**    fewer samples, lighter files
**DeepSample**      shows the list of one pixel
**DeepToPoints**    the samples as points in the 3D view
=================== =======================================================================

- **ScanlineRender** goes straight into any deep node.
- Grade first in 2D: DeepToImage, your grade, then **DeepRecolor** with the deep file in *deep* and the grade in *color*.
- Two renders have to use the same camera and units. *depth scale* in DeepTransform fixes different units.
- DeepWrite writes in ZIPS. SOLVFX does not answer while it writes.

Step by step: :doc:`tut-deep`.
