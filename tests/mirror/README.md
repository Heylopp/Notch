# Tests for the screen-mirroring receiver
Run on Linux or WSL (needs g++, gcc, Python 3 with the `cryptography` package), from this folder.
`../..` is the project root.

    gcc -std=c99 -w -c ../../playfair/*.c && gcc -std=c99 -w -fPIC -shared -o libplayfair.so ../../playfair/*.c
    g++ -std=c++17 -O1 -I../.. -o test_crypto test_crypto.cpp && python3 run_crypto_tests.py
    g++ -std=c++17 -O2 -pthread -I../.. -o mirror_test_server mirror_test_server.cpp ../../AirPlayMirror.cpp ../../FairPlayBlobs.cpp *.o
    python3 fake_iphone.py      # a stand-in iPhone does the whole handshake and streams encrypted video
    python3 fuzz_mirror.py      # ~850 hostile sessions; the receiver must keep answering

fake_iphone.py checks /info, pair-verify (real signatures both ways), FairPlay, SETUP, the clock requests,
the encrypted video stream (decrypt + Annex-B), TEARDOWN, and that bad input is refused instead of crashing.
What no test here can check is Apple's real FairPlay data - that needs a real iPhone.
