# Codec2, a module of Radio

Codec2 3200 in software, for the [Radio app](../radio): M17's voice. Once it is installed, Radio offers M17. It runs only while Radio uses it.

It's a codec module, as [MODULES.md](../radio/MODULES.md) describes: about 120 lines, most of it the protocol. It's also a starting point for another codec.

Codec2 is David Rowe's, under the LGPL 2.1 ([LICENSE.codec2](https://github.com/drowe67/codec2/blob/main/COPYING), shipped beside the program). It's built here from its 1.2.0 release, by [../radio/codec2.mk](../radio/codec2.mk).

```
make                 # build/arm/radio.codec2 for the phone, build/host/radio.codec2 for the simulator
make package         # build/radio.codec2-VERSION.t48app
```

Its tests are Radio's: `make check` in `../radio`.
