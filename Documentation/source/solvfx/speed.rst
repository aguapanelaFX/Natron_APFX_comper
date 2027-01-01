Keep it fast
============

Find the slow node
------------------

Turn on *Render > Show Node Timings* (:kbd:`Shift+F2`) and play. Every node shows its time. Nearly always one or two nodes
take most of it.

What helps
----------

- **Write it out.** When the heavy part is done (key, denoise, Inpaint, 3D), render it to EXR and go on from the file.
- **Work on a part.** :kbd:`Shift+W` limits the viewer to a box, :kbd:`Ctrl+P` works at a lower size.
- **Crop** big elements. Nodes work on the whole picture they get, also the empty part.
- **EXR with one part per pass** reads much faster than all the passes in one part, when your renderer lets you choose.
- **Vector nodes**: *vector detail* 0.25 while you work, 0.5 for the final.
- **3D**: *samples* 1 while you place things, 16 or more for the final.

Graphics card
-------------

The heavy nodes have *use GPU if available* at the top of their panel, with the name of the card next to it. It is on at first.

- Nodes: Defocus, ZDefocus, Convolve, ChromaticAberration, MotionBlur, MotionVectors, VectorWarp, VectorBlend, FlowRetime.
- The picture is the same with and without it, apart from rounding. A render machine without a card makes the same picture.
- It pays off with large pictures and long blurs. Small jobs stay on the processor by themselves.
- To compare, turn on *Show Node Timings* and switch the box on and off.
- When the card has too little memory or something goes wrong, the processor does the work.

It needs the normal driver of an NVIDIA or AMD card, nothing else. Graphics inside of the processor are not used.

Files on a server
-----------------

A Read copies files from network drives to your disk in the background and uses them from there. *local copy* in the Read
turns this on or off. *Preferences > Caching* sets the folder and how much space it may take. The comp keeps the original
paths.

Memory
------

SOLVFX remembers the nodes that are slow to work out again and forgets the cheap ones. When it gets full it keeps unused
pictures at half precision, renders to disk are not touched by this. :kbd:`Ctrl+Shift+K` empties everything.
