Paint one frame, use it for the shot
====================================

.. drawing:: projection

   The paint is thrown from the camera of one frame onto simple geometry. The moving camera looks at it.

For walls, floors, buildings and everything that holds still while the camera moves. You need a solved camera:
:doc:`camera-tracker`.

.. nodes:: Paint on the left, geometry in the middle, the shot camera at the end

   plate: Read image -1.2,0 "plate"
   hold: FrameHold time 0,1 "frame 1040"
   paint: RotoPaint draw 0,2 "paint with alpha"
   card: Card 3d 1.5,1.6
   cam: Camera 3d 3,1.2 "tracked camera"
   proj: Project3D 3d 1.5,3
   r: ScanlineRender 3d 1.5,4.2
   m: Merge merge -1.2,5.2
   plate > hold
   hold > paint
   paint > proj.img
   card > proj.geo
   cam > proj.cam
   proj > r.obj/scn
   cam > r.cam
   r > m.A
   plate > m.B

.. steps::

   1. Choose the frame where you see most of the place, large and sharp. Say 1040.
   2. In **CameraTracker** select three or more points on the wall and press *card*: the Card lies on the wall already.
   3. **FrameHold** on 1040, then paint in **RotoPaint**. Clone, or draw. Only the paint should go out, with its alpha.
   4. **Project3D**: the Card in *geo*, the paint in *img*, the tracked camera in *cam*. Turn on *frame hold* and type 1040. The
      camera of the projection now stands still.
   5. **ScanlineRender** with the same camera, without *frame hold*. Merge over the plate.
   6. Play it. The paint stays on the wall.

If something is wrong
---------------------

================================== ============================================================
What you see                       Why
================================== ============================================================
the paint slides                   the Card is not where the wall is. Make it again from more
                                   points
it is seen twice, on things behind *occlusion mode: self*
it gets soft or stretched          the camera went too far from frame 1040. Paint a second frame
                                   there with its own Project3D and blend the two
the paint does not follow light    **Grade** with keys, or **VectorWarp** with *match light*
================================== ============================================================

.. tip:: The wall is not flat? Use a **Cube** for a house, bend the **Card**, or pull points with **EditGeo**.
