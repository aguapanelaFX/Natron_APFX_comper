Sparks and weather
==================

.. shots::
   vortex.jpg | Particles3D, embers, with a ForceVortex
   colliders.jpg | They hit mattes and objects

Sparks on a plate (2D)
----------------------

.. nodes:: Two mattes and one node

   plate: Read image 0,0 "plate"
   p: Particles2D draw 0,1.4
   hit: Roto draw 1.6,0.3 "floor or table"
   glow: ExpoGlow filter 0,2.4
   plate > p
   hit > p.collide
   p > glow

.. steps::

   1. Put **Particles2D** under the plate, *preset: sparks*.
   2. *emit from: point*. Drag the point to where they come out. Animate it, or link it to a tracker.
   3. Draw what they fall on with a **Roto** and connect it to *collide*. *on hit: bounce*.
   4. Does the camera move? Link *move* to the translate of a **Tracker**: near ones move more than far ones.
   5. *output: particles only* when you want to grade them on their own.

Rain around the camera (3D)
---------------------------

.. nodes:: The tracked camera is used twice: for the place of the rain and for the render.

   geo: Card 3d 1.6,0 "ground, a roof"
   cam: Camera 3d 3,0.3 "tracked"
   p: Particles3D 3d 0,1.4
   s: Scene 3d 0,2.4
   r: ScanlineRender 3d 0,3.6
   geo > p.collide
   cam > p.cam
   p > s
   s > r.obj/scn
   cam > r.cam

.. steps::

   1. **Particles3D**, *preset: rain*, *emit from: around the camera*. Connect the camera.
   2. *collide with: ground* and set *ground height*. *on hit: disappear*, *splash* 4.
   3. Something keeps the rain off (a roof, a car)? Connect simple geometry to *collide*.
   4. Render over the plate. Things in the scene hide the rain behind them: put a rough Cube where a real house is and render it
      black, or use :doc:`deep`.

.. tip::

   Use three layers: near (few, large, soft), middle and far (many, small). It looks deeper than one layer with a lot of
   particles.
