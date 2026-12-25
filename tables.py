"""Fixed-point lookup tables for the predictor. Generated once at build time."""

import math

with open("table.h", "w") as f:
    print("static const short logit[4096]={", file=f)
    for i in range(4096):
        print(round(128 * math.log((i + 0.5) / (4095.5 - i))), end=",", file=f)
    print("};\nstatic const unsigned short prob[3073]={", file=f)
    for i in range(-1536, 1537):
        print(
            min(65534, max(2, round(65536 / (1 + math.exp(-i / 128))))), end=",", file=f
        )
    print("};", file=f)
