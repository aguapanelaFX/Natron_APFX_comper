Focus and lens effects from a depth pass
========================================

.. compare:: town.jpg zdefocus.jpg
   :labels: render, with focus

   The towers are sharp, the lamps near and the town far are not

.. nodes:: Lens effects in the order of a real camera

   beauty: Read image 0,0 "beauty"
   depth: Read image 1.5,0 "depth pass"
   z: ZDefocus filter 0,1.2
   hal: Halation filter 0,2.2
   ca: ChromaticAberration filter 0,3.2
   vig: Vignette filter 0,4.2
   gr: Grain draw 0,5.2
   beauty > z
   depth > z.depth
   z > hal
   hal > ca
   ca > vig
   vig > gr

Focus
-----

.. drawing:: focus

   Blur grows on both sides of the focal plane.

.. steps::

   1. Connect the picture and the depth to **ZDefocus** and choose the *depth channel*. Everything in one EXR? A **Shuffle** puts
      the depth layer in red for the *depth* input.
   2. *math*: *depth* when the pass holds distances, *far = 0* when it is black far away (ScanlineRender: *1/z*). *direct* when the
      pass is the size of the blur.
   3. Set *output* to *focal plane* and move *focal plane* until the thing you want is green. Red is in front, blue behind.
   4. Back to *result*. *size* is the strength, *maximum* the limit. *blades* and *roundness* shape the highlights.

.. shots::
   depth.jpg | The depth pass
   zdefocus_plane.jpg | *output: focal plane*. Green is sharp
   zdefocus.jpg | The result

.. tip:: Animate *focal plane* for a rack focus. Read the distance in the viewer: the numbers under the cursor, on the pass.

Lens and film
-------------

.. shots::
   halation.jpg | **Halation**, after the blur: bright lights bleed red
   aberration.jpg | **ChromaticAberration**: keep it so low that you only see it when you turn it off
   grain.jpg | **Grain** goes last

A depth pass must not be smoothed at the edges. When edges look dirty, ask for the depth without anti-aliasing, or use deep:
:doc:`tut-deep`.
