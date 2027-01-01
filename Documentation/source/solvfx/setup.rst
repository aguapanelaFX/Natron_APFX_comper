Setup, plug-ins, render farm
============================

Computer
--------

- Windows 10 or 11, 64 bit.
- 16 GB of memory work, 32 GB or more is better for 4K, deep and splats.
- A graphics card with OpenGL 3.3 for the viewer and the 3D view. Most nodes work on the processor: more cores, faster. The heavy ones can use the card, see :doc:`speed`.
- A fast disk (SSD) for the cache and for local copies.

Preferences
-----------

*Edit > Preferences*. Every setting has a note under the mouse, and the button for help opens the full list.

=============================== ================================================
Page                            First things to set
=============================== ================================================
General                         auto-save
Color Management                the OCIO config of the show
Caching                         folder and size, and local copies from the network
Viewer                          what new viewers start with
Plug-ins                        more folders for plug-ins
=============================== ================================================

A comp that was not saved comes back after a crash: SOLVFX asks for it at the next start.

Plug-ins
--------

- **OpenFX** plug-ins, also bought ones, go into ``C:\Program Files\Common Files\OFX\Plugins``.
- **PyPlugs** go into ``.SOLVFX`` in your home folder. :doc:`groups`
- A new plug-in does not appear? *Cache > Clear Plug-ins Load Cache*, then start again.

Render without the window
-------------------------

``SOLVFXRenderer.exe`` renders comps from the command line, for a farm or over night::

    SOLVFXRenderer.exe -w Write1 1001-1200 D:\show\comps\shot010_comp_v003.solv

============================ ===================================================
Option                       Does
============================ ===================================================
``-w Write1``                only this Write. Several are possible
``-w Write1 file.####.exr``  writes to another file
``-i Read1 file.####.exr``   reads another file
``1001-1200:2``              frames, with a step
``1001,1050,1100``           single frames
``-l script.py``             runs a script after loading
``-s``                       writes the time of every node next to the frames
``--clear-cache``            starts with an empty cache
``-h``                       all options
============================ ===================================================

Render only the last comps over night with a ``.bat`` file: one line like this for each comp.

Environment variables
---------------------

============================== =============================================================
Variable                       Does
============================== =============================================================
``OCIO``                       config for the colour spaces. Goes over the preferences
``OFX_PLUGIN_PATH``            more folders with OpenFX plug-ins
``NATRON_PLUGIN_PATH``         more folders with PyPlugs and scripts
``NATRON_DISK_CACHE_PATH``     folder of the cache. Goes over the preferences
``PYTHONPATH``                 more folders with Python modules
============================== =============================================================

Several folders are separated with ``;`` on Windows. Set them in Windows with *Edit environment variables for your account*, then start SOLVFX
again.
