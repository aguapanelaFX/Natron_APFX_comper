.. _solvfx-alltracker:

APFX_AllTracker
===============

A set of nodes that follows a whole surface instead of single points: cloth, skin, a wall. They are in
*Transform / AllTracker* and do not touch any other node. The AI pack is optional: without it everything else in
SOLVFX works as before.

How it works
------------

1. Go to a frame where the surface is seen well and sharp. In **APFX_AllTracker** press *set*: this is the
   reference frame. Textures are made for this frame.
2. Draw the area on that frame with a Roto and connect it to *area*, or use the box in the viewer. What passes in
   front (a hand, hair) can go into *ignore*, over time.
3. Choose *bends* or *flat* and press **track**.

   * The AI looks at the clip once, in a small program of its own. When it ends, the memory of the graphics card is
     free again.
   * Then the refining makes the track steady: every frame is compared with the reference frame and with its
     neighbours, and all frames are solved together. This is maths only.

4. The grid shows the result: green is sure, red is not. The track is a file: **no AI runs while comping**.

*refine only* repeats the second part without the AI: after changing *steady*, the surface type, the area, or after
putting points right by hand. Every run saves a new file; choose an older one under *files* to go back.

Put right by hand
-----------------

Open *put right by hand*, set *points* to 1 and drag *point 1* to something easy to see on the reference frame. Go
to a frame that slips, press *key*, drag *is here 1* to the right place, press *refine only*.

Flat surfaces
-------------

*flat* solves one plane seen by one camera (lens, movement, and the time the camera takes to read a picture). A bare
wall has nothing to follow in its middle: draw the area a bit over its edges, sockets or frames, and cut out screens
and reflections.

The other nodes
---------------

Connect APFX_AllTracker to their *track* input.

**APFX_AllTracker_Warp**
  *stick*: a texture placed on the reference frame bends with the surface. *hold still*: the surface stands as on the
  reference frame, to paint it; *stick* puts the work back. STMap output for other nodes. Motion blur is off unless
  you turn it on.

**APFX_AllTracker_Transform**
  One movement for the whole area: matchmove or stabilize, with translate / rotate / scale or perspective. *bake*
  writes keys.

**APFX_AllTracker_CornerPin**
  Puts a picture on four corners that go with the surface. *bake* writes the corners as keys.

The AI pack
-----------

Unzip it so that the folder is ``%LOCALAPPDATA%\SOLVFX\alltracker``, or choose its folder in the node under *AI*. It
runs on any DirectX 12 graphics card, or on the processor (much slower). To remove it, delete the folder.

Credits
-------

* **AllTracker: Efficient Dense Point Tracking at High Resolution**, ICCV 2025. Adam W. Harley, Yang You, Xinglong Sun,
  Yang Zheng, Nikhil Raghuraman, Yunqi Gu, Sheldon Liang, Wen-Hsuan Chu, Achal Dave, Pavel Tokmakov, Suya You, Rares
  Ambrus, Katerina Fragkiadaki, Leonidas J. Guibas. Code and weights under the MIT licence:
  `github.com/aharley/alltracker <https://github.com/aharley/alltracker>`_,
  `paper <https://arxiv.org/abs/2506.07310>`_.
* **Data the authors trained it on**, as they list it: Kubric, Dynamic Replica, PointOdyssey, FlyingChairs,
  FlyingThings3D, Monkaa, Driving, AutoFlow, Spring, VIPER, HD1K, KITTI, TartanAir. SOLVFX contains none of this data.
* **ONNX Runtime** (MIT licence) and **DirectML**, Microsoft: run the model.
* The refining is SOLVFX's own code. Ideas that helped: flow over several distances in time (MFT: Neoral, Šerých,
  Matas), non-rigid surface tracking by matching to a reference picture (Hilsmann, Eisert).

The full licence texts are in *About / Third-Party components*.
