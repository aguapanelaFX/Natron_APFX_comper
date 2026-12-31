Work with a scanned place
=========================

.. drawing:: splats

   A 3D ball stands in the grass of a scan and throws a shadow on it.

.. nodes:: Splats and geometry go into the same Scene.

   sp: ReadGeo 3d 0,0 "scan.ply"
   crop: SplatCrop 3d 0,1
   grade: SplatGrade 3d 0,2
   ball: ReadGeo 3d 1.6,1 "your object"
   sun: DirectLight 3d 3,1.6
   s: Scene 3d 0.8,3.2
   cam: Camera 3d 2.4,4
   r: ScanlineRender 3d 0.8,4.6
   sp > crop
   crop > grade
   grade > s
   ball > s
   sun > s
   s > r.obj/scn
   cam > r.cam

.. steps::

   1. **ReadGeo**: open the file. Go to the 3D view (:kbd:`Tab`) and press :kbd:`A` to see all of it. Upside down? *turn upright*.
   2. **Size.** Scans have no units. Put a **TransformGeo** under it and scale until a door is about 200 units high.
   3. **SplatCrop**: the box is around everything already. Make it smaller. *loose bits* 200. The rest goes with *cut* in the bar of the
      3D view.
   4. **SplatGrade** to match the plate or the look of the shot.
   5. Read your object, connect it and the scan to a **Scene**.
   6. **DirectLight**, *cast shadows* on. Turn it like the sun in the scan: look at the shadows there. *shadows on them* in the
      ReadGeo of the scan says how dark the new shadow is.
   7. Shiny object? *scene reflections* in ScanlineRender shows the scan in it.
   8. **ScanlineRender**, *samples* 16. Add the focus with **ZDefocus** and the depth pass.

.. tip::

   Stay near the places where the photos were taken. Far away from them every scan falls apart: that is the scan, not the
   render.

To make a scan from your own shot: CameraTracker writes a COLMAP model (*Output > export COLMAP*). Most splat trainers start from it.
