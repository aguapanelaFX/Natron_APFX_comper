Fog and haze
============

.. container:: lead

   **FogBank** (3D > Geometry) puts fog into the 3D scene. It stays in its place when the camera moves, and things stand in it softly.

.. compare:: fogbank_off.jpg fogbank_bank.jpg
   :labels: scene, with a fog bank

   One FogBank with the preset *fog bank*

.. nodes:: FogBank goes into the Scene like any other object.

   geo: ReadGeo 3d 0,0
   fog: FogBank 3d 1.6,0
   scene: Scene 3d 0,1.4
   cam: Camera 3d 1.6,2.6
   render: ScanlineRender 3d 0,2.6
   geo > scene
   fog > scene
   scene > render.obj/scn
   cam > render.cam

How to work
-----------

.. steps::

   1. Choose a *preset*, connect FogBank to the Scene and look at it in the 3D view. Move the box with its handle: it stands on its position.
   2. Scene not in centimetres? Set *scene scale* first: 0.01 for metres. For a tracked camera, change it until the fog has the right size.
   3. *density* is how thick it is. *limit* keeps it from hiding everything.
   4. Pick *far color* from the plate, near the horizon.
   5. Shape the sides on the **Feather** page and the patches on the **Noise** page.

.. shots::
   fogbank_ground.jpg | *ground fog*
   fogbank_haze.jpg | *distance haze*: depth for a flat scene
   fogbank_wisps.jpg | *mist wisps*

Shape
-----

- **box** and **ball** stand in the scene. Use them for banks and ground fog.
- **camera view** is everything the camera sees between *from* and *to*. Use it for haze. Connect the camera to *cam* to see it in the 3D view.
- *fade at the lens* lets the sheets fade before they reach the camera, so it can fly through the fog.

Soft sides
----------

- *feather x, y, z*: each side of the box on its own.
- *frame x, y*: fades to the edges of the picture. This works for every shape, also together with the other one.
- *break up*: noise eats into the soft sides, so they do not look like a gradient.
- **Ramps** page: more or less fog along x, y or z, for example dense at the ground.

Noise
-----

Three layers, each with its own look, size, *wind* and *evolve*. *multiply* makes holes, *add* makes more, *subtract* takes away, *max* keeps the
denser one. Large clouds in the first and small ones in the second is a good start.

Fast or fine
------------

- **cards**: 16 sheets, each one with a thickness. Quick, and good enough for most shots.
- **volume**: looks into every sheet several times. Smoother in the depth, and about as many times slower as it has *looks per sheet*.
- *resolution: half* only makes the fog itself softer. The borders of objects stay sharp.

Light
-----

.. compare:: fogbank_night.jpg fogbank_lights.jpg
   :labels: without fog, with fog and lights

   *use the lights* on, *method: volume*, 40 sheets

Turn on *use the lights* (**Light** page) for beams and for shadows in the fog. The lights need *cast shadows* for that. For lamps set *falloff* to
linear or quadratic. It takes more time, so it is off at first.

.. note:: The fog does not throw a shadow on objects, and it is not seen in reflections.

Deep
----

Connect ScanlineRender to a deep node: every sheet is a sample with a thickness. **DeepMerge** with *holdout* cuts something out of the fog later, and
**DeepWrite** keeps it. Fog for a deep render that has no 3D scene: :doc:`DeepFog <deep>`.
