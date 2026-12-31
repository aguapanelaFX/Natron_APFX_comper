Motion: retime, blur, vectors
=============================

These nodes measure how every pixel moves. You do not have to render vectors first.

=================== ==========================================================================
Node                Does
=================== ==========================================================================
**Retime**          plain speed changes and frame ranges: loop, reverse, hold
**FlowRetime**      slow motion with new frames built along the motion
**MotionBlur**      blur from the footage, from a motion pass, or from another plate
**VectorWarp**      paint on one frame follows the surface through the shot
**VectorBlend**     mixes frames along the motion: flicker, noise, jitter
**MotionVectors**   writes the motion to files
=================== ==========================================================================

MotionBlur
----------

.. drawing:: shutter

   *shutter* 0.5 is the usual film look (180 degrees). *shutter offset* says where it lies around the frame.

- **Footage**: connect it, done. Moving things blur over their edges and the background behind them is rebuilt.
- **A still element on a moving shot**: connect the shot to *plate*. The element gets the blur of the shot.
- **A 3D render**: *motion from: vectors input*, then connect the motion pass. When the blur goes the wrong way, set
  *multiply* to -1 for x or y: renderers do not agree on this.

VectorWarp
----------

.. nodes:: Paint on a held frame, warped back over the shot.

   plate: Read image 2.2,0 "plate"
   hold: FrameHold time 0,1 "frame 1040"
   paint: RotoPaint draw 0,2
   warp: VectorWarp transform 0,3
   merge: Merge merge 2.2,4
   plate > hold
   hold > paint
   paint > warp
   plate > warp.plate
   warp > merge.A
   plate > merge.B

- Set *reference frame* to the painted frame. *hide when covered* takes the patch away when something passes in front.
- *match light* follows changes of the light.
- *mode: hold the surface still* gives you a still picture to paint on.
- For long shots paint a second frame and add its number to *more frames*.

VectorBlend
-----------

*frame blending* with *median* and *temporal radius* 2 removes dust and flicker. *frame smoothing* calms jitter.

Try it: :doc:`tut-retime`.
