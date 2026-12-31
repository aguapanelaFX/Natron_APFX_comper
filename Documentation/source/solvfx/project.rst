.. _solvfx-project:

Comps, folders and renders
==========================

.. drawing:: folders

   *File > Set Project* takes the folder of the show and makes the folders that are missing.

Paths that move with the show
-----------------------------

============ ================================ ==========================
Variable     Folder                           Default
============ ================================ ==========================
``$PRJ``     the project                      chosen with Set Project
``$SCN``     the comp file that is open       its folder
``$OUT``     renders                          ``$PRJ/05_renders``
``$AST``     assets                           ``$PRJ/01_assets``
============ ================================ ==========================

Use them in any file field: ``$PRJ/plates/shot010.####.exr``. The full path is kept too, so the comp still opens on a
computer without the variables. *File > Edit Project Variables* sends a variable to another folder. They belong to this
computer, not to the comp.

Comps
-----

- Comps are ``.solv`` files. ``.ntp`` files open too.
- :kbd:`Alt+Shift+S` saves a new version: ``v003`` becomes ``v004``.
- :kbd:`Ctrl+Shift+R` loads the comp again from disk.
- Reading a file never changes the comp. To take its range: right-click the Read, *Set Comp range from this Read*.

Render
------

.. steps::

   1. Press :kbd:`W` under the last node and choose the file. A sequence needs ``####`` for the frame number:
      ``$OUT/shot010/shot010_comp_v003.####.exr``.
   2. Set the file type and the colour space. For the next step in the work: EXR, half, ZIP. For somebody to look at: a
      movie or PNG in sRGB.
   3. Press *Render* and choose the frames: all, the range of the input, in and out, or your own.

:kbd:`F7` renders the selected Writes, :kbd:`F5` all of them. SOLVFX asks before it writes over files that exist.

.. tip::

   Render long shots as single frames, not as a movie. If something stops at frame 1180, only the last frames have to
   be rendered again.
