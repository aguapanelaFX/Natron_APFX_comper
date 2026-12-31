Files: Read and Write
=====================

Read
----

:kbd:`R`, or drag files or whole folders from your file browser into the Node Graph. Numbered files become one sequence.

=========================== ===============================================================
Parameter                   What it is for
=========================== ===============================================================
*Frame Range*               the frames that are used. Shorten it to cut head or tail
*Frame Mode*                move the clip in time, by an offset or to a starting frame
*Before*, *After*           hold, loop, bounce or black outside of the range
*On Missing Frame*          the nearest frame, black or an error for a gap
*File Colorspace*           how the file was made. sRGB for most pictures, the log or gamut of
                            the camera for footage, linear for renders
*File Premult*              what the file is: premultiplied, unpremultiplied or opaque
*local copy*                copy from the network to your disk. :doc:`speed`
=========================== ===============================================================

- **A frame was changed on disk?** Press *Reload* in the panel.
- **Every layer of an EXR** is read. The layer menu of the viewer shows them.
- **Sequences are better than movies**: faster to go through, and one bad frame does not cost the whole clip. Movies in H.264 and
  H.265 are slow, because most of their frames are only differences.

Write
-----

:kbd:`W` under the last node. The ending of the file name chooses the type.

====================== =========================================================================
For                    Take
====================== =========================================================================
the next department    EXR, 16 bit half, ZIP or PIZ, linear or what the show asks for
deep pixels            **DeepWrite**. :doc:`deep`
a quick look           MOV or MP4, sRGB or Rec.709
a movie for editing    MOV with ProRes or DNxHR
the web, a still       PNG or JPG, sRGB
====================== =========================================================================

- ``####`` is the frame number with four digits: ``shot010.####.exr``.
- *Output Colorspace* and *File Colorspace*: linear goes in, the space of the file comes out. The viewer has nothing to do with it.
- *Layer(s)* writes more than rgba into one EXR. *Parts* puts every layer in its own part: faster to read.
- *Overwrite* off keeps frames that exist. Good for filling gaps after a stop.

Heavy parts
-----------

- **Write and read again.** The simplest way to make a comp fast.
- **DiskCache** keeps the result of the nodes above on your disk. Press *Pre-cache* once.
- **Precomp** brings another comp in as one node.

Two eyes
--------

The *Views* page in the Comp Settings makes a left and a right view. A Read takes both from one EXR, or from two files with ``%V`` in
the name (``shot_%V.####.exr``). **JoinViews** puts two streams together, **OneView** takes one out.
