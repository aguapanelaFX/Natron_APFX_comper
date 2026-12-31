Particles
=========

.. drawing:: particles

   Where they come out, what pushes them, what they hit, and how they change over their life

**Particles2D** (Draw) works straight on a plate. **Particles3D** (3D > Geometry) lives in the 3D scene, with your tracked
camera, and goes behind and in front of things. Both have the same presets.

.. shots::
   particles3d.jpg | Particles3D: dust, bokeh dust, snow, rain, sparks, embers, ash, smoke puffs, debris
   vortex.jpg | Embers in a ForceVortex
   colliders.jpg | Snow and rain that hit mattes (2D) and objects (3D)

How to work
-----------

.. steps::

   1. Choose a *preset*. It sets everything.
   2. Choose *emit from*. For weather: *whole frame* in 2D, *around the camera* in 3D. For sparks: *point*, or an object.
   3. Change *amount*, *size*, *speed*, *gravity*, *wind*, *turbulence*.
   4. The *random* fields make every particle different. The curves change them over their life: size, opacity, colour.

Your own pictures
-----------------

Set *shape* to *image* and connect one to eight pictures (*img1* and on): leaves, paper, sparks. Every particle takes one.

Things they hit
---------------

- **2D**: connect a matte to *collide*, for example a Roto of a person or an umbrella. It may move.
- **3D**: connect geometry to *collide*. It may be animated. *collide with: ground* needs no geometry.
- *on hit*: bounce, slide, stick (snow), or disappear with a *splash* (rain).

Forces in 3D
------------

ForceWind, ForceTurbulence, ForceVortex, ForceAttract and ForceDrag go into the *forces* input, one after the other. Each
has a place, a size and a falloff in the 3D view.

.. note:: With forces every particle is followed from its birth. Many of them with a long life take time.

Step by step: :doc:`tut-particles`.
