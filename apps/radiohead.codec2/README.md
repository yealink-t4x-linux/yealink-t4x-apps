# Codec2, a module of RadioHead

Codec2 3200 in software, for the [RadioHead app](../radiohead): M17's voice. Once it is installed, RadioHead offers M17. It runs only while RadioHead uses it.

It's a codec module, as [MODULES.md](../radiohead/MODULES.md) describes: about 120 lines, most of it the protocol. It's also a starting point for another codec.

Codec2 is David Rowe's, under the LGPL 2.1 ([LICENSE.codec2](https://github.com/drowe67/codec2/blob/main/COPYING), shipped beside the program). It's built here from its 1.2.0 release, by [../radiohead/codec2.mk](../radiohead/codec2.mk).

```
make                 # build/arm/radiohead.codec2 for the phone, build/host/radiohead.codec2 for the simulator
make package         # build/radiohead.codec2-VERSION.t48app
```

Its tests are RadioHead's: `make check` in `../radiohead`.
