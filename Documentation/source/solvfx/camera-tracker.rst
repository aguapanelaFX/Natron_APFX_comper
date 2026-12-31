CameraTracker
=============

.. drawing:: tracking

   Many points seen from many places give the path of the camera, its lens and the points in 3D.

**CameraTracker** (3D > Camera) finds how the camera of a shot moved.

.. nodes:: Connect the plate as it was shot. The mask keeps moving things out.

   plate: Read image 0,0
   mask: Roto draw 1.4,0.5 "people, cars, water, sky"
   track: CameraTracker 3d 0,1.2
   plate > track.src
   mask > track.mask

From plate to camera
--------------------

.. steps::

   1. **Main.** Choose what you know: *camera motion* (does it travel, or only turn on a tripod?) and *focal length* (a zoom
      needs *unknown zoom*). When you know nothing, leave everything as it is.
   2. **Settings.** Choose a *preset*: handheld, drone, tripod pan, low light, fast action.
   3. Press *track*. Look at the tracks while it runs: they have to be on things that stand still.
   4. Press *solve*. The solve error is in pixels: below 1 is good, below 0.5 is very good.
   5. **Refine.** Lower *max track error*, press *delete rejected*, then *refine*. Do it once or twice, not until nothing is
      left. *re-track* searches again with the help of the solve.
   6. **Scene.** Select three or more tracks on the floor and press *ground plane*. Select one and press *origin*. Select two
      whose distance you know, type it, press *scale*.
   7. **Output.** Choose *scene + render* and press *create*: Camera, points, Scene and a ScanlineRender over the plate.

When it does not solve
----------------------

================================ ==============================================================
What you see                     What to do
================================ ==============================================================
points swim on some frames       a moving thing was tracked: mask it, or select and delete
                                 those tracks, then *refine*
very few points                  more *number of features*, less *spread*, preset *low light*
the camera shakes                fast pans with a phone or small camera: *rolling shutter*
the focal length is strange      type the real one in *focal length*. A camera that only turns
                                 needs *rotation only*
walls look bent                  *Lens* tab: draw lines along edges that are straight in
                                 reality, then *calculate lens*
================================ ==============================================================

By hand
-------

:kbd:`Ctrl+Alt` + click on the plate makes a user track. Choose *bright marker* or *dark marker* for tracking markers.
Then *track >* and *< track*. Good user tracks on the thing you add help more than a thousand automatic ones.

Survey: you know the place
--------------------------

Connect a model of the place to *geo*. On the *Survey* tab, select a track and click the same spot on the model in the 3D
view, or draw lines on the plate along edges of the model. *solve with survey* gives a camera in the space of the model,
with the right size.

Lens
----

When the lens was solved, the plate is bent a little and the 3D is not. *scene + render* takes care of it. By hand:
*lens undistort* and *lens redistort* make the two nodes.

Step by step: :doc:`tut-camera`.
