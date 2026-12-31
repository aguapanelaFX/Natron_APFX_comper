Colour, lens and film
=====================

.. compare:: town.jpg zdefocus.jpg
   :labels: plate, ZDefocus

   Blur from a depth pass, with six aperture blades.

Lens
----

- **ZDefocus** blurs by distance. :doc:`tut-depth` shows how to use it.
- **Defocus** blurs everything the same, with the shape of the iris. *aspect* below 1 gives tall ovals (anamorphic).
- **Convolve** uses any picture as the shape of the blur or glow.

.. shots::
   glow.jpg | **ExpoGlow**: *intensity*, *size* and *falloff*. The light fades like real light, no threshold needed.
   halation.jpg | **Halation**: the red glow of film around bright lights. Start from a preset.
   aberration.jpg | **ChromaticAberration**: colour edges that grow to the corners (shown strong).
   grain.jpg | **Grain**: presets, or measured from the plate.

**Vignette** darkens the corners from the lens data (*physical*) or as you like (*artistic*).

Colour
------

.. compare:: town.jpg look.jpg
   :labels: plate, Look

   One node: exposure, contrast, cooler, more saturation.

- **Look** has everything for a quick grade: temperature, exposure, contrast, highlights and shadows, saturation, tints
  and wheels. Save it as a ``.look`` file, or as a ``.cube`` for other programs.
- **Toe** lifts only the blacks, for haze or to match a plate.
- **Grade** and **ColorCorrect** are there for matching with black point and white point.

Grain: match the plate
----------------------

A comp needs the grain of the plate on everything that was added.

.. nodes:: Grain works at the end of the comp.

   plate: Read image 1.6,0 "plate"
   comp: Merge merge 0,1 "the comp"
   grain: Grain draw 0,2
   plate > comp
   comp > grain
   plate > grain.plate

.. steps::

   1. Set *mode* to *match* and connect the original plate to *Plate*. If you have a version without grain, connect it to
      *Degrain*.
   2. Press *analyse*.
   3. Look at *output: grain (QC)*: it must look the same everywhere. *replace mask (QC)* shows where new grain goes: only
      where the comp is different from the plate.

.. note:: The film and camera presets are good starting points. They are not measurements of the real stocks.

Order at the end of a comp
--------------------------

The way light goes: defocus, motion blur, glow and halation, chromatic aberration and distortion, vignette, grain.
