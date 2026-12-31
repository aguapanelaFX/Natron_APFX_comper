Slow motion and motion blur
===========================

.. drawing:: retime

   The curve says which frame of the clip is seen. Flat is slow, steep is fast.

A speed ramp
------------

.. nodes:: Retime first, blur after

   clip: Read image 0,0
   re: FlowRetime time 0,1
   mb: MotionBlur time 0,2
   matte: Roto draw 1.6,1 "the thing in front, if edges tear"
   clip > re
   re > mb
   matte > re.matte

.. steps::

   1. Put a **FlowRetime** under the clip. For one speed all through: *timing: speed*, for example 0.4.
   2. For a ramp: *timing: frame*. Set a key on *frame* where the slow part starts and where it ends (:kbd:`Alt` + click).
   3. Open the Curve Editor. Pull the middle flatter and smooth the keys with :kbd:`Z`.
   4. *method: motion* builds the new frames.

When it tears
-------------

- Thin or fast things in front of a busy background: give the thing a rough Roto in *matte*. It and the background then move on
  their own.
- Flat or noisy pictures: raise *smoothness*.
- Compare with *method: blend* on bad frames. Sometimes a mix of two frames is what nobody notices.
- Motion blur in the clip gets slow too. Nothing can take it out: shoot slow motion with a short shutter.

Motion blur
-----------

.. drawing:: shutter

   *shutter* is the time the camera is open, in frames.

- Slow motion made of sharp frames flickers: **MotionBlur** after the retime, *shutter* 0.5.
- An animated still or a logo on a moving plate: element to the source, the plate to *plate*. It gets the blur of the shot.
