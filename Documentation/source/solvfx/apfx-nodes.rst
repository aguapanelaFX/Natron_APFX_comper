.. _solvfx-apfx-nodes:

APFX nodes
==========

Nodes written for SOLVFX. The ``?`` in the title of a node panel opens the page with all its parameters.

Color and look
--------------

=========================== ================================================================
Node                        Does
=========================== ================================================================
**Look**                    grade in one node, ``.look`` and ``.cube`` files. :doc:`look`
**Toe**                     lifts only the blacks
**GradeEdge**               grades the inner edge of an alpha
**Grain**                   presets, or the grain of the plate
=========================== ================================================================

Filter
------

=========================== ================================================================
Node                        Does
=========================== ================================================================
**ZDefocus**                blur by depth. :doc:`tut-depth`
**Defocus**                 fast lens blur
**Convolve**                any picture as the shape of the blur
**ExpoGlow**                natural glow
**Halation**                red glow of film
**ChromaticAberration**     colour edges of a lens
**Vignette**                darker corners, physical or artistic
**EdgeExtend**              pushes clean edge colours out
**Inpaint**                 removes things. :doc:`inpaint`
=========================== ================================================================

Keyer
-----

=========================== ================================================================
Node                        Does
=========================== ================================================================
**ScreenKey**               screen keyer that measures the shot. :doc:`keying`
**DifScreenColour**         clean screen from the plate
**DifScreenKey**            keys against the clean screen
**Keyer**                   matte from brightness, channels and more
**Despill**                 takes the screen colour out, keeps the light
**DespillPro**              the classic formulas
**DespillToColour**         spill becomes a colour you choose
**Cryptomatte**             click objects of a render: :kbd:`Ctrl` + click adds,
                            :kbd:`Ctrl+Shift` + click removes
**PMatte**                  matte from a position pass
**Remove**                  keeps or removes channels
=========================== ================================================================

Time and motion
---------------

=========================== ================================================================
Node                        Does
=========================== ================================================================
**Retime**                  speed and ranges
**FlowRetime**              slow motion with new frames. :doc:`tut-retime`
**MotionBlur**              blur from footage, vectors or another plate
**VectorWarp**              paint follows the surface. :doc:`motion`
**VectorBlend**             removes flicker, noise and jitter
**MotionVectors**           motion to files
=========================== ================================================================

Transform, merge, draw
----------------------

=========================== ================================================================
Node                        Does
=========================== ================================================================
**APFX_AllTracker**         follows a surface that bends, with three nodes that use the
                            track. :doc:`alltracker`
**Crop**                    crop with soft edges
**STMapGradient**           neutral map for STMap
**Copy**                    channels from A into B
**ContactSheet**            many pictures on one sheet
**Particles2D**             dust, snow, rain, sparks and more. :doc:`particles`
**Noise_APFX**              fractal noise that moves and loops
=========================== ================================================================
