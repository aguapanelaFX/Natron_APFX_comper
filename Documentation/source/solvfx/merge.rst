Merge, Transform, Reformat
==========================

Merge
-----

A lies over B. B is the main line of the comp.

================ ==================================================================================
Operation        For
================ ==================================================================================
**over**         everything with an alpha
**plus**         light: fire, lens flares, light passes of a render
**screen**       light that must not get brighter than white
**multiply**     shadows, dirt, ambient occlusion
**in**, **mask** in: A only inside of the alpha of B. mask: B only inside of the alpha of A
**stencil**      B with a hole where A is
**difference**   shows what is different between two pictures
**max**, **min** joins mattes, or keeps only where both are
================ ==================================================================================

- *mix* fades A. The *mask* input limits it.
- *set bbox to* decides which box goes on: union, intersection, A or B.
- More than two pictures: the next pipe goes to A2.
- **Edges with a thin line** between two mattes that fit together: use *disjoint-over*.

Transform
---------

:kbd:`T`. The handle in the viewer moves, turns, scales and skews. The centre is the point it turns around: :kbd:`Ctrl` + drag moves it.

- Several Transforms in a row are worked out as one: the picture is filtered only once and stays sharp. A colour or filter node between
  them breaks this.
- *filter*: cubic for most things, *impulse* for whole pixels and ids, sharper ones (Mitchell, Rifman) for making smaller.
- *motion blur* on the Transform costs little and looks right for things that you move.
- **CornerPin** fits a picture to four points. **AllTracker_Warp** and **VectorWarp** follow surfaces that bend.
- **STMap** and **LensDistortion** are for lenses. Undistort, work, distort again.

Reformat
--------

Fits a picture into another format: *resize type* width, height, fit (all of it), fill (no borders) or none. Put it right under a Read that has a
different size than the shot.
