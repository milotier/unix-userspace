# Unix userpace core

This repository contains an implementation of (a small portion of) the core Unix userspace.
This includes a few core command-line utilities, a basic shell, 
a very primitive C compiler, and a part of the C standard library
(also some bonus programs).

The utilities can be found in `bin/` (with the C compiler in `bin/cc/`), 
while the standard library implementation resides in `lib/libc/`.
The header files for the standard library are stored in `include/`.
Note that because the standard library implementation is obviously very incomplete,
the host system's library is used for the unimplemented functions.

To run, simply do `./run.sh` in this directory.
This will build the entire system, place it inside the `build` directory, and `chroot`
into the shell.
This does of course require running a Unix operating system in the first place.
From there, you are able to use it as a regular Unix environment, albeit with very
limited features.
