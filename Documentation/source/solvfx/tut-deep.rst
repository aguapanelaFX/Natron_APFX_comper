Put a character into smoke
==========================

.. drawing:: deep

   The element goes between the samples of the smoke.

.. nodes:: Smoke and character were rendered apart

   smoke: DeepRead deep 0,0 "smoke"
   ch: DeepRead deep 1.6,0 "character"
   flat: DeepToImage deep 2.9,1
   gr: Grade color 2.9,2 "grade in 2D"
   rec: DeepRecolor deep 1.6,3
   m: DeepMerge deep 0,4
   fog: DeepFog deep 0,5
   out: DeepToImage deep 0,6
   ch > flat
   flat > gr
   ch > rec.deep
   gr > rec.color
   smoke > m.A
   rec > m.B
   m > fog
   fog > out

.. steps::

   1. Read both files with **DeepRead**. They need the same camera and the same size.
   2. **DeepMerge**, *combine*. That is all: the character stands in the smoke, not in front of it.
   3. Is it all in front, or all behind? The units are different. **DeepSample** shows the depths under a point in both files.
      Fix it with *depth scale* in **DeepTransform**.
   4. Grade the character: **DeepToImage**, any 2D nodes, then **DeepRecolor** puts the colours back on the samples.
   5. **DeepFog** adds haze between two depths. For patches that drift, connect the camera and raise *amount* on its *Noise* page.
   6. **DeepToImage** makes a normal picture. It has the depth too, for **ZDefocus**.

A 2D element in between
-----------------------

A filmed element is flat. **DeepFromImage** with *depth from: one distance* puts all of it at one *distance*. With some *thickness* it
mixes softly with the smoke.

Your own 3D
-----------

Connect a **ScanlineRender** to DeepMerge: it gives deep pixels by itself.
