.. _natronPath:

Folders for scripts and PyPlugs
===============================

SOLVFX looks for start-up scripts and PyPlugs in these folders, in this order:

1. ``Plugins/PyPlugs`` in the folder of SOLVFX
2. ``.SOLVFX`` in your home folder: ``C:\Users\<name>\.SOLVFX`` on Windows, ``~/.SOLVFX`` on Linux. **Put your own things here**
3. the folder for all users of the computer
4. the folders in the environment variable ``NATRON_PLUGIN_PATH``, separated with ``;`` on Windows and ``:`` on Linux
5. the search paths in *Preferences > Plug-ins*

*Prefer bundled plug-ins over system-wide plug-ins* off: the first folder comes last. OpenFX plug-ins have their own folders:
:doc:`../solvfx/setup`.
