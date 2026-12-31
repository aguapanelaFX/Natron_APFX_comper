A 3D object in a moving shot
============================

.. drawing:: tracking

   First the camera, then the object.

.. nodes:: *scene + render* in CameraTracker makes most of this for you. The Card catches the shadow.

   card: Card 3d 0,0
   geo: ReadGeo 3d 1,0
   sun: DirectLight 3d 2,0
   scene: Scene 3d 1,1.5
   plate: Read image 3.3,0
   track: CameraTracker 3d 4.7,0
   cam: Camera 3d 4.7,1.5
   r: ScanlineRender 3d 2.3,2.7
   m: Merge merge 3.3,3.9
   plate > track.src
   track > cam
   geo > scene
   sun > scene
   card > scene
   scene > r.obj/scn
   cam > r.cam
   r > m.A
   plate > m.B

The camera
----------

.. steps::

   1. Look at the plate first. Does the camera travel? Is there a zoom? What moves by itself? Mask that with a **Roto**.
   2. Connect the plate to **CameraTracker**, the Roto to *mask*. Choose a *preset*, press *track*, then *solve*.
   3. The error should be below 1 pixel. If not: *delete rejected*, *refine*. More help: :doc:`camera-tracker`.
   4. Select three or more points on the ground and press *ground plane*. One in the place of the object: *origin*. Two with a
      known distance: *scale*.
   5. *Output*: *scene + render*, *create*.

Test it before you go on
------------------------

Put a **Card** with a checkerboard on the ground (*orientation: ZX*) and a **Cube** at the origin. Render and play it. They must
stay glued. If they slide now, every object will.

The object
----------

.. steps::

   1. **ReadGeo**, connected to the Scene. It is at the origin already. *snap* in its panel puts it on the ground.
   2. **HDRILight** with a 360 picture of the place. None there? A blurred frame of the plate gives a usable start.
   3. **DirectLight** for the sun, *cast shadows* on. Turn it until its shadow lies like the ones in the plate.
   4. A large **Card** on the ground with *shadow catcher* on.
   5. *samples* 16, *motion blur samples* 8.

Into the plate
--------------

- Compare the darkest and the brightest place of the object with things near it in the plate. **Grade**.
- Give it the focus of its place (**ZDefocus** with the depth of ScanlineRender) and the grain of the plate (**Grain**, *match*).
- Something passes in front? Roto on the Merge.
