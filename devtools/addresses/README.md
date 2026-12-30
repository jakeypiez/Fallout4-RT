# Address files

The 1.11 port names every place in the game by its address in the Steam build 1.11.240.0. For another build of the same
source, a file in `<game>\f4rt_addresses\` says where these places are. Several files may lie there. Each one names the
executable it is for (time stamp, checksum and size of the image), and only the file of the running executable is used.
Without one nothing is hooked, and `f4rt_111.log` says why.

`rhi\steam111\build.ps1` makes the file by itself when the executable is not Steam's. To make one alone, for example after
an update of the game (nothing has to be compiled again):

    python devtools\addresses\make_addresses.py --exe "<game>\Fallout4.exe" --store Epic --out "<game>\f4rt_addresses"

It needs the Address Library file of the game's version in `Data\F4SE\Plugins`. For a later version than 1.11.240 it also
needs `version-1-11-240-0.bin`; that route is written and has not been tried. If a function the port hooks has changed, the
tool names it and writes nothing: the port itself then has to be updated.

After a change to the port's own addresses: `make_addresses.py --write-keys`, build both DLLs, make the files again.

Test: `rhi\steam111\test\build.ps1 -Game <game> -Dist <staged folder> -Work <new folder>` lays the executable out in memory,
without running it, and installs every hook.
