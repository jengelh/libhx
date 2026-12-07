v5.8 (2026-12-07)
=================

* `HXproc_run_async` etc. now internally use `posix_spawn` when possible


v5.7 (2026-12-03)
=================

* string: fix wrong result for `HX_basename("")`
* opt: add new flag HXOPT_NOABBR
* io: drop fixed-size buffers from HX_mkdir, HX_shconfig_pv
* io: make HX_copy_dir actually work


v5.6 (2026-11-19)
=================

* socket: reinstate SO_DOMAIN/SO_PROTOCOL checks for Linux
  when exercising socket takeover from environment.
  (These got lost in version 5.4.)
* socket: takeover of AF_UNIX sockets on OpenBSD works now.
* build: basic support for building on POSIX systems without
  a pipe2 syscall.


v5.5 (2026-10-29)
=================

* io, proc, rand: set O_CLOEXEC on all newly generated file descriptors


v5.4 (2026-03-25)
=================

* Resolved some compile warnings/errors with newer
  compilers, libcs, and -std modes.


v5.3 (2026-01-29)
=================

Enhancements:

* Added the ``<libHX/tie.hpp>`` include together with the
  ``HX::unique_tie`` function

Fixes:

* Make ``HX_isascii`` work in C23 mode
* Drop symbols from libHX.map that no longer exist,
  these caused a build failure with llvm-ld (lld)


v5.2 (2025-10-19)
=================

Fixes:

* Cure buffer overflows in HXdir_read, HX_getopt6 and a use-after-free
  in conjunction with HX_getopt6's result struct.


v5.1 (2025-10-11)
=================

Enhancements:

* getopt6: ``HXTYPE_STRP`` can now be used for HXoption::type. This will
  perform assignment without strdup.
* io: handle undocumented return code from FreeBSD/OpenBSD mkdir("/")

Fixes:

* map: resolve corruption of HXmap::items field


v5.0 (2025-10-01)
=================

Enhancements:

* getopt6: new function set ``HX_getopt6`` which allows for parsing options
  with an iterative style.
* getopt6: the result set no longer forces strdup-ed results on the user.

Changes:

* Deleted functions ``HX_getopt``, ``HX_getopt5`` (use ``HX_getopt6`` instead),
  ``HX_strnlen`` (use ``strnlen`` instead), ``HX_strsep`` (use ``strtok_r``
  instead), ``HX_stpltrim`` (no replacement).
* The struct members ``HXclist::items``, ``HXdeque::items``, ``HXmap::items``
  have changed from ``unsigned int`` to ``size_t``. The function
  ``HXdeque_to_vec`` has accordingly changed the result parameter type.
