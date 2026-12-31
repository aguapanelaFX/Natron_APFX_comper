SOLVFX
======

.. container:: lead

   Node-based compositing by AGUAPANELA FX: keying, roto and tracking, 3D, particles, deep pixels and
   Gaussian splats in one node graph.

.. compare:: green.jpg comp.jpg
   :labels: plate, comp

   Pull the line. ScreenKey for the matte, Despill for the colour, ZDefocus on the background: the pictures in this
   manual were made with the real nodes.

New here
--------

.. cards::

   solvfx/get-started | drawing:stream | From an empty window to a rendered file.
   solvfx/interface | drawing:interface | Where everything is.
   solvfx/shortcuts | drawing:handles | The keys, by window.

Tutorials
---------

.. cards::

   solvfx/tut-first-comp | glow.jpg | Read, grade, glow, merge, write.
   solvfx/tut-greenscreen | comp.jpg | Key, despill, edges, background.
   solvfx/tut-cleanup | inpaint.jpg | Take a sign and a cable off a wall.
   solvfx/tut-screen | drawing:surface | Follow a flat surface and put a picture on it.
   solvfx/tut-depth | zdefocus.jpg | Depth pass, focus and lens effects.
   solvfx/tut-retime | drawing:retime | Slow motion with new frames, and motion blur.
   solvfx/tut-camera | drawing:tracking | Track the camera and place a 3D object.
   solvfx/tut-projection | drawing:projection | Paint one frame, project it in 3D.
   solvfx/tut-alltracker | drawing:grid | A texture that bends with cloth or skin.
   solvfx/tut-particles | vortex.jpg | Sparks that hit the floor, in 2D and 3D.
   solvfx/tut-deep | drawing:deep | Put things between smoke without holdouts.
   solvfx/tut-splats | drawing:splats | A scanned place with 3D objects in it.

.. toctree::
   :hidden:
   :caption: Start

   solvfx/get-started
   solvfx/interface
   solvfx/concepts
   solvfx/viewer-timeline
   solvfx/project
   solvfx/files
   solvfx/panels
   solvfx/shortcuts

.. toctree::
   :hidden:
   :caption: Tutorials

   solvfx/tut-first-comp
   solvfx/tut-greenscreen
   solvfx/tut-cleanup
   solvfx/tut-screen
   solvfx/tut-depth
   solvfx/tut-retime
   solvfx/tut-camera
   solvfx/tut-projection
   solvfx/tut-alltracker
   solvfx/tut-particles
   solvfx/tut-deep
   solvfx/tut-splats

.. toctree::
   :hidden:
   :caption: 2D

   solvfx/merge
   solvfx/colour
   solvfx/roto
   solvfx/paint
   solvfx/tracker
   solvfx/keying
   solvfx/look
   solvfx/inpaint
   solvfx/motion
   solvfx/alltracker

.. toctree::
   :hidden:
   :caption: 3D and deep

   solvfx/3d
   solvfx/camera-tracker
   solvfx/particles
   solvfx/fog
   solvfx/splats
   solvfx/deep

.. toctree::
   :hidden:
   :caption: Reference

   solvfx/apfx-nodes
   Every node <_group>
   solvfx/groups
   solvfx/speed
   solvfx/setup
   solvfx/trouble
   solvfx/about

.. toctree::
   :hidden:
   :caption: Python

   devel/index
