.. _devel-faq:

Questions
=========

**Where is SOLVFX installed?**

.. code-block:: python

   import sys
   print(sys.executable)

**Which version is running?**

.. code-block:: python

   import NatronEngine
   print(NatronEngine.natron.getNatronVersionString())

**How do I get the ID of a node type?**

Select a node and write ``print(app1.getSelectedNodes()[0].getPluginID())``.

**How do I get the widgets of a** :doc:`modal dialog <PythonReference/NatronGui/PyModalDialog>` **?**

It is a ``QDialog``: use ``dialog.children()``.
