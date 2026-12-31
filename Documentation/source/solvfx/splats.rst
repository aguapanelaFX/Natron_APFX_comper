Gaussian splats
===============

.. drawing:: splats

   A splat scene is made of soft little ellipses. 3D objects stand between them.

A splat scene is a real place scanned from photos or video. SOLVFX renders it with your 3D objects, shadows and
reflections in one ScanlineRender.

Files
-----

=================================== =======================================================
Read (ReadGeo)                      ``.ply`` ``.splat`` ``.spz`` ``.gltf`` ``.glb`` ``.usd``
Write (WriteGeo)                    ``.ply`` (everything), ``.splat`` (no shine), ``.spz``
                                    (small), ``.usd``
one file per frame                  turn on *numbered files*
=================================== =======================================================

In ReadGeo
----------

- **Upside down?** *turn upright*.
- **Colours wrong?** *colour*: nearly all scans are sRGB. Use *as in the file* for sets trained on linear pictures.
- **Shimmers?** Turn *shine* off or down.
- *shadows on them* and *throw shadows* tie them to the 3D objects. *relight* uses the lights of the scene. The light of the
  day of the scan stays in the colours, so small changes look best.

Clean and grade
---------------

- **SplatCrop** keeps or removes a box or a ball. *loose bits* 200 removes floating dirt. The *cut* button in the bar of
  the 3D view removes what you drag over: :kbd:`Shift` keeps only that, :kbd:`Ctrl` brings it back.
- **SplatGrade** changes colour, size and opacity everywhere or in one place.
- **TransformGeo** moves and scales, **Scene** puts several sets together.

.. tip:: Crop the sky and the far background away before you turn on *throw shadows*: they block the light.

Step by step: :doc:`tut-splats`.
