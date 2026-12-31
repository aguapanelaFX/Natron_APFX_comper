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
**DeepFog**         haze between two depths, even or in drifting patches
**DeepNoise**       noise in 3D space: breaks up smoke and clouds, or makes a matte
**DeepKeymix**      A in one part of the picture, B in the rest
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

Fog that is not even
--------------------

.. compare:: fog_even.jpg fog_noise.jpg
   :labels: even, with noise

   DeepFog over the same town. The patches stand in 3D space, behind and in front of the towers.

- Connect the camera of the shot to *cam* and raise *amount* on the *Noise* page. The patches are in the scene: when the camera moves, they stay
  where they are.
- *size* is in scene units (1 = 1 cm). A low y gives flat layers, like fog over a field.
- *coverage* says how much is filled, *softness* how clear the borders are.
- *wind* lets it drift, *evolve* changes the shapes. Both work without keys.
- *slices*: 6 for haze. Raise it when things stand inside of thick patches.

Is there a 3D scene? :doc:`FogBank <fog>` makes fog in it, and ScanlineRender gives it to the deep nodes.

**DeepNoise** does the same to smoke and clouds that you have already: it makes them thinner where the noise is empty. With *mode: matte* it only
writes a channel, for DeepGrade. *when it exists: multiply* keeps the noise inside of a shape from DeepMatte.

A fix in one part
-----------------

**DeepKeymix** puts a new version (A) into the old one (B) where the mask is white. Soft masks work: the flat picture is exactly the mix of the two
flat pictures.

Step by step: :doc:`tut-deep`.
