# Notch Video (AirPlay screen mirroring) - notices

The notch's AirPlay screen-mirroring receiver ("Notch Video") is written for this app and uses no external
libraries. Parts of it come from other projects:

* **playfair/** and **FairPlayBlobs.cpp** - the FairPlay handshake. From UxPlay (https://github.com/FDH2/UxPlay),
  originally from the "playfair" project. GPL-3.0, see `Notch/playfair/LICENSE.md`. This is why the app is GPL-3.0
  (see the top-level `LICENSE`). The recorded reply bytes in FairPlayBlobs.cpp are Apple's output and are shared
  on the same basis UxPlay / RPiPlay / shairport-sync share them.
* **MirrorCrypto.h** - X25519 and Ed25519 follow TweetNaCl (public domain; D. J. Bernstein, T. Lange,
  P. Schwabe et al.). SHA-512 and AES-128 are plain implementations of the standards.
* The protocol itself (pairing, SETUP, the stream format) was worked out by the UxPlay, RPiPlay and
  AirPlay-Windows projects; this code follows their documented behaviour.

Not affiliated with or endorsed by Apple. "AirPlay" and "FairPlay" are Apple trademarks.
