# What the demo recordings show

Text version of the recordings in `site/casts/`, for people who can't see them.
Each one plays at three font sizes (10x20, 12x24, 16x32) with the same keys.
The file shown is `render.c`, the code that draws the Tab5's terminal.

## vim

A C source file opens in vim with syntax colours on a dark background:
keywords green, numbers violet, comments light blue, line numbers yellow.
The cursor moves down the file, then a search for "find" lights up every match
in yellow and jumps from one to the next.

After that a short comment, "// LE", is typed at the end of line 5, which
appears at once. One undo takes it away again, and the view goes back to the
top of the file, ready to start over.

## tmux

The screen is split in two. On the left is a shell with the prompt
`user@host:~$`. It lists the folder (one file, `render.c`) and runs `grep` to
show the four lines of `render.c` that call `rd16(d`.

Then the focus moves to the right pane, where vim shows the same file read-only
with the same colours. A search for "find" and a few page-down keys scroll
through it, and one jump goes back to line 1. A plain status line at the bottom
says "cyberdeck" on the left and "demo" on the right.
